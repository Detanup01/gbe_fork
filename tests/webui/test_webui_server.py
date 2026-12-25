#!/usr/bin/env python3
"""Minimal integration test client for WebUI_Server (requires `websockets`)."""
import asyncio
import base64
import json
import os
import socket
import sys
import urllib.request
import websockets


def http_json(url, method="GET", payload=None, token=None):
    data = json.dumps(payload).encode() if payload is not None else None
    req = urllib.request.Request(url, data=data, method=method)
    if data is not None:
        req.add_header("Content-Type", "application/json")
    if token:
        req.add_header("Authorization", "Bearer " + token)
    try:
        with urllib.request.urlopen(req, timeout=5) as resp:
            return resp.status, json.loads(resp.read().decode())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read().decode())


def raw_http(port, request):
    with socket.create_connection(("127.0.0.1", port), timeout=5) as sock:
        sock.sendall(request.encode())
        sock.shutdown(socket.SHUT_WR)
        chunks = []
        while True:
            data = sock.recv(4096)
            if not data:
                break
            chunks.append(data)
        return b"".join(chunks)


async def main(port):
    base = f"http://127.0.0.1:{port}"
    status, info = http_json(base + "/api/info")
    assert status == 200 and info.get("service") == "gbe-webui", (status, info)
    assert info.get("port") == port and info.get("requires_auth") is True, (status, info)
    # /api/info must not leak identifying fields without authentication
    assert "name" not in info and "steamid" not in info and "lobby_id" not in info, (status, info)
    status, body = http_json(base + "/api/state")
    assert status == 401, (status, body)
    status, body = http_json(base + "/api/login", "POST", {"password": "wrong"})
    assert status == 401, (status, body)
    status, body = http_json(base + "/api/login", "POST", {"password": "testpass"})
    assert status == 200 and body.get("token"), (status, body)
    token = body["token"]

    status, state = http_json(base + "/api/state", token=token)
    assert status == 200, (status, state)
    assert state["self"]["name"] == "Tester"
    assert len(state["friends"]) == 1 and state["friends"][0]["id"] == 1002
    assert state["friends"][0].get("id_str") == "1002", state["friends"][0]

    status, body = http_json(base + "/api/action", "POST", {"op": "invite", "friend_id": 1002}, token=token)
    assert status == 200 and body.get("ok"), (status, body)

    status, body = http_json(base + "/api/action", "POST", {"op": "refuse", "friend_id": "1002"}, token=token)
    assert status == 200 and body.get("ok"), (status, body)
    status, body = http_json(base + "/api/action", "POST", {"op": "save_settings", "account_name": "Tester2", "language": "schinese"}, token=token)
    assert status == 200 and body.get("ok"), (status, body)
    status, body = http_json(base + "/api/action", "POST", {"op": "dismiss_warnings"}, token=token)
    assert status == 200 and body.get("ok"), (status, body)

    for bad_id in ["", "-1", "1002abc", "99999999999999999999999999"]:
        status, body = http_json(base + "/api/action", "POST", {"op": "invite", "friend_id": bad_id}, token=token)
        assert status == 400, (bad_id, status, body)

    # Multi-byte UTF-8 chat messages must be truncated on a character boundary.
    long_message = "中" * 300
    status, body = http_json(base + "/api/action", "POST",
                             {"op": "chat", "friend_id": "1002", "message": long_message}, token=token)
    assert status == 200 and body.get("ok"), (status, body)
    status, state = http_json(base + "/api/state", token=token)
    assert status == 200, (status, state)
    history = state["friends"][0]["chat_history"]
    assert history == "Tester: " + ("中" * 255) + "\n", repr(history)

    async with websockets.connect(f"ws://127.0.0.1:{port}/ws") as ws:
        await ws.send(json.dumps({"op": "auth", "token": token}))
        auth = json.loads(await asyncio.wait_for(ws.recv(), 5))
        assert auth["type"] == "auth_ok", auth
        state_msg = json.loads(await asyncio.wait_for(ws.recv(), 5))
        assert state_msg["type"] == "state", state_msg
        await ws.send(json.dumps({"op": "join", "friend_id": 1002}))
        ack = json.loads(await asyncio.wait_for(ws.recv(), 5))
        assert ack["type"] == "ack" and ack["ok"], ack

    # Malformed unauthenticated WebSocket input should error and close.
    async with websockets.connect(f"ws://127.0.0.1:{port}/ws") as ws:
        await ws.send("not json")
        err = json.loads(await asyncio.wait_for(ws.recv(), 5))
        assert err["type"] == "error", err
        try:
            await asyncio.wait_for(ws.recv(), 5)
        except websockets.ConnectionClosed:
            pass
        else:
            raise AssertionError("unauthenticated invalid JSON did not close the connection")

    # Non-text frames from unauthenticated clients must close as well.
    async with websockets.connect(f"ws://127.0.0.1:{port}/ws") as ws:
        await ws.send(b"\x01\x02\x03")
        try:
            await asyncio.wait_for(ws.recv(), 5)
        except websockets.ConnectionClosed:
            pass
        else:
            raise AssertionError("unauthenticated binary frame did not close the connection")

    # Cross-origin WebSocket handshake must be rejected.
    key = base64.b64encode(os.urandom(16)).decode()
    ws_request = (
        "GET /ws HTTP/1.1\r\n"
        f"Host: 127.0.0.1:{port}\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        f"Sec-WebSocket-Key: {key}\r\n"
        "Sec-WebSocket-Version: 13\r\n"
        "Origin: http://evil.example\r\n"
        "\r\n"
    )
    bad_origin = raw_http(port, ws_request)
    assert not bad_origin.startswith(b"HTTP/1.1 101"), bad_origin

    # HEAD responses must advertise Content-Length but not send a body.
    head_response = raw_http(port, f"HEAD / HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nConnection: close\r\n\r\n")
    head, sep, body = head_response.partition(b"\r\n\r\n")
    assert sep and b"Content-Length: " in head and body == b"", (head, body[:64])

    # Logout must invalidate the token server-side.
    status, body = http_json(base + "/api/logout", "POST", token=token)
    assert status == 200 and body.get("ok"), (status, body)
    status, body = http_json(base + "/api/state", token=token)
    assert status == 401, (status, body)

    # Repeated bad logins are rate-limited for the client address.
    for _ in range(5):
        status, body = http_json(base + "/api/login", "POST", {"password": "wrong"})
        assert status == 401, (status, body)
    status, body = http_json(base + "/api/login", "POST", {"password": "wrong"})
    assert status == 429, (status, body)

    print("webui integration test: PASS")


if __name__ == "__main__":
    asyncio.run(main(int(sys.argv[1])))
