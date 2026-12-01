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
| `--max-clients` | clients in total, default `10000` |
| `--max-clients-per-ip` | clients behind one public IP, default `64` (players behind a carrier NAT share one IP) |
| `--max-group-size` | clients per game + room, default `64` |
| `--client-rate` | relayed data per client in KB/s, default `2048`, `0` = unlimited |
| `--total-rate` | relayed data of the whole relay in KB/s, default `0` = unlimited |
| `--register-rate` | registrations per IP and second, default `30` |
| `--verbose` | log more details |

Every 60 seconds the relay logs a stats line: clients, groups, relayed packets/s and KB/s, and how much was
dropped by the limits.

### Running it for many players

The relay can serve many groups at once. Players are grouped by game (AppID) and room, and every player connects
to every other player of their group, so **use rooms** (`relay_room`) to split players into lobbies instead of
putting everyone of a game into one big group. `--max-group-size` protects both the relay and the clients from
oversized groups.

- Relaying a packet and building a group's peer list don't depend on the total number of clients.
  Locally measured with the release build: 3000 clients in groups of 32 relaying 60,000 packets/s used about a
  third of one CPU core and 5 MB of memory.
- A client has to prove that it receives packets at its address before it is registered (cookie handshake), so
  nobody can register with a spoofed address or make the relay send peer lists to someone else.
- A player's id can only move to another address (e.g. after a NAT change) with the secret token of the same
  emulator instance, other clients can't take over or kick someone.
- Limits per IP, per group and in total, plus bandwidth limits per client and in total, keep single clients from
  using up the relay.
- An emulator without these changes is rejected with "emulator too old for this relay, please update".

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

- No encryption, the relay and the network can see the game traffic, including the room password.
- One relay process uses one CPU core. For more load, run several relays and split the players between them.
- IPv4 only.
- Only traffic sent through the Steam networking interfaces goes through the relay. Games that connect to
  an IP address by themselves (e.g. a dedicated server) still need that address to be reachable.
