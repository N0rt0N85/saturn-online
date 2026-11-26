# Relay

A small, game-agnostic TCP relay for Sega Saturn games played online through the NetLink modem. A real console reaches it
through a DreamPi or a PC bridge, Mednafen through the [NetLink modem cartridge](../mednafen/). The relay gathers consoles into
games and forwards each console's frames to the others of its game. It has no game logic: the consoles run the game in
lockstep. For protocol 3 games it also times each console's line in the hall, chooses the input delay, and sends each
console the others' inputs of a step in one frame.

One file, `relay.py`, Python 3.8+ standard library only. MIT licence. Wire protocol: [PROTOCOL.md](../PROTOCOL.md).

## Run it

    python3 relay.py                  # 127.0.0.1:4822 (Windows: py relay.py)
    python3 test_relay.py             # the tests, about a minute

One log line per event on standard output. Sockets never block: a console that stops reading is dropped without slowing
anyone else down. Options:

| Option | Default | Meaning |
|--------|---------|---------|
| `--host H` | `127.0.0.1` | Address to listen on. `0.0.0.0`: every IPv4 interface. An IPv6 address works too; `::` takes IPv4 and IPv6 where the system allows it. |
| `--port P` | `4822` | TCP port. The relay exits with an error if the port is busy. |
| `--players N` | `2` | Seats of a protocol 1 game, 2..16 (later protocols declare theirs). |
| `--start S` | `10` | Seconds without a new human after which a hall with enough players (the game's minimum) starts. 0: only when full. With a countdown, only humans fill a hall; bots complete the game when it ends. |
| `--bots-per-game N` | `1` | Bots in one game at most, 0: no limit. |
| `--max N` | `200` | Connections at most (0: no limit). |
| `--per-ip N` | `8` | Connections from one IP address at most (0: no limit). |
| `--pending-per-ip N` | `4` | Connections from one IP address with no AUTH or hello yet, at most (0: no limit). |
| `--secret S` | none | AUTH secret. Prefer the environment variable `RELAY_SECRET`: the command line shows in `ps`. |
| `--hide-addresses` | off | Log a short hash (`#3fa2c19b`) instead of each console's address: the same address gives the same hash during one run, and nothing after. |

A hall never starts without a human. When the last human of a game leaves, its bots are closed (they redial). A console that
sends no hello within 2 s is closed. A console the relay cannot write to for 2 s, or that falls 64 KB behind, is dropped and
its game gets a `Q`. TCP keepalive drops a console whose line vanished without closing, after about 90 s.

## Secret

With a secret, every connection must start with `b"AUTH" + <length byte> + <secret>` within 5 s and the relay answers `0x01`.
DreamPi and the PC bridge send exactly that when a secret is configured. The secret only keeps port scanners out. Without a
secret, do not send AUTH.

## LAN and Internet

LAN: `python3 relay.py --host 0.0.0.0 --players 4 --start 15`. On Windows, `0.0.0.0` makes the firewall ask: do it on purpose.

Internet: run it on a machine with a public address (a VPS is simplest), or at home: forward the TCP port on your router, open it
in the firewall, and give players your public address or a dynamic DNS name. Behind CGNAT (the router's WAN address differs
from what "what is my IP" shows, or is in 100.64.0.0/10) you cannot forward ports: ask your provider for a public address,
or use a VPS or a tunnel.

## Linux service

See [relay.service](relay.service):

    sudo mkdir -p /opt/saturn-relay && sudo cp relay.py /opt/saturn-relay/
    echo 'RELAY_SECRET=your-secret' | sudo tee /etc/saturn-relay.env && sudo chmod 600 /etc/saturn-relay.env
    sudo cp relay.service /etc/systemd/system/saturn-relay.service
    sudo systemctl daemon-reload && sudo systemctl enable --now saturn-relay
    journalctl -u saturn-relay -f

The secret goes through the environment file, never on the `ExecStart` line.

## Consoles

Mednafen with the [NetLink modem cartridge](../mednafen/):

    MDFN_NLMODEM=127.0.0.1:4822 MDFN_NLMODEM_SECRET=your-secret mednafen -ss.cart nlmodem game.cue

`MDFN_NLMODEM_SECRET` is only needed when the relay has a secret. A real console dials a DreamPi or a PC bridge configured with
the relay's address and the same secret.

## Integrating your game

Use [saturn/](../saturn/): its `netplay.c` speaks protocol 3 and runs the lockstep, and its README gives the rules a game
must follow. To write a console side of your own, [PROTOCOL.md](../PROTOCOL.md) has every message.

`netplay.c` sends these frames, with your game id and record (and `'S'` for `np_share`), and `test_relay.py` plays
them too:

    'B' [3][0][delay 0][min 2][max 2][15][17]"MYGAME01"  the hello: a human, the relay chooses the delay (15 at most),
                                                         exactly two players, 17 ms per step
    'P' [n]                                              in the hall, the answer to the relay's 'P' [n]
    'I' [step lo][step hi][fields][record]               the input of a step
    'H' [step lo][step hi][4-byte sums]                  a state check

The others get the inputs of each step in one `'J'` frame, and every other frame with the sender's number first in the
payload, for example `'H' [sender][step lo]...`. Sonic Z-Treme speaks protocol 2: its `'I'` frames are forwarded one by
one, `'I' [sender][step lo]...`.

## Compatibility

Protocol 1 is wire-compatible with Aguzzino's `relais.py` for discs that send `B` (all public Aguzzino discs do). Consoles
that never send `B` are not served. Protocols 1 and 2 work as before 1.1.0; discs of protocol 3 need this relay, 1.1.0 or
later.
