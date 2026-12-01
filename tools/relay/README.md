# GBE relay

Lets players connect over the internet without port forwarding.

- Each emulator registers at the relay with its steam ids, appid and (optional) room.
- The relay tells every client its public address and the other players of the same game and room.
- The clients then try to connect directly with UDP hole punching.
- Until that works, or if it never does (e.g. symmetric NAT / CGNAT), the relay forwards the traffic.

Reliable messages use [KCP](https://github.com/skywind3000/kcp) over UDP. LAN discovery keeps working as before.

## Running the relay

Run it on a machine that is reachable from the internet (e.g. a VPS), and open its UDP port in the firewall:

```
gbe_relay_x64 --port 27999 --password secret
```

| Argument | Description |
|---|---|
| `--port` | UDP port, default `27999` |
| `--password` | optional, clients without the same password are rejected |
| `--verbose` | log more details |

## Emulator configuration

In `steam_settings/configs.main.ini` of every player:

```ini
[main::connectivity]
relay_server=relay.example.com:27999
relay_room=myroom
relay_password=secret
```

Everyone must use the same `relay_server`, `relay_room` and `relay_password`.

## Diagnostics

The friends list in the experimental overlay shows how each player is connected:

| Tag | Meaning |
|---|---|
| `[LAN]` | local network (TCP) |
| `[P2P]` | direct over the internet, NAT hole punching worked |
| `[Relay]` | through the relay server |

Reliable messages to a player always use one path at a time. When a player is found on the LAN while
messages are still in flight over the relay/KCP path, the emulator only switches to LAN TCP once all of
them were acknowledged, so messages can't arrive out of order.

Setting the environment variable `GBE_RELAY_FORCE_RELAY=1` before starting the game disables hole punching,
so all traffic goes through the relay. The debug build of the emulator logs the relay state
(registration, peers, direct connections) in its `STEAM_LOG_*.log`.

## Limitations

- No encryption, the relay and the network can see the game traffic.
- No rate limiting on the relay.
- IPv4 only.
- Only traffic sent through the Steam networking interfaces goes through the relay. Games that connect to
  an IP address by themselves (e.g. a dedicated server) still need that address to be reachable.
