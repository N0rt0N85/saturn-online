# Relay

A small, game-agnostic TCP relay for Sega Saturn games played online through the NetLink modem. A real console reaches it
through a DreamPi or a PC bridge, Mednafen through the [NetLink modem cartridge](../mednafen/). The relay gathers consoles into
games and forwards each console's frames to the others of its game. It has no game logic and no clock: the consoles run the
game in lockstep.

One file, `relay.py`, Python 3.8+ standard library only. MIT licence. Wire protocol: [PROTOCOL.md](../PROTOCOL.md).

## Run it

    python3 relay.py                  # 127.0.0.1:4822, games of 2
    python3 test_relay.py             # the tests, about a minute

One log line per event on standard output. Options:

| Option | Default | Meaning |
|--------|---------|---------|
| `--host H` | `127.0.0.1` | Address to listen on. `0.0.0.0`: every interface. |
| `--port P` | `4822` | TCP port. The relay exits with an error if the port is busy. |
| `--players N` | `2` | Seats of a protocol 1 game, 2..16 (protocol 2 games declare theirs). |
| `--start S` | `0` | Seconds without a new human after which a hall with enough players starts. 0: only when full. With `--start`, only humans fill a hall; bots complete the game when the countdown ends. |
| `--bots-per-game N` | `1` | Bots in one game at most, 0: no limit. |
| `--max N` | `200` | Connections at most (0: no limit). |
| `--per-ip N` | `8` | Connections from one IP address at most (0: no limit). |
| `--pending-per-ip N` | `4` | Connections from one IP address with no AUTH or hello yet, at most (0: no limit). |
| `--secret S` | none | AUTH secret. Prefer the environment variable `RELAY_SECRET`: the command line shows in `ps`. |

A hall never starts without a human. When the last human of a game leaves, its bots are closed (they redial). A console that
sends no hello within 2 s is closed.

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

Your console code, once the line is up:

1. Send `B` (protocol 2: `[2][flags][delay][min seats][max seats][game id]`). Read `W`, then `L` frames for a waiting screen,
   then the final `W` and `G`. Keep the last `W` before `G`: your player number and the number of players.
2. In the game, send frames (254 payload bytes at most) and read the others', each prefixed by its sender's number. React to `Q`.
   Close the connection to leave.

The relay holds no game state, so run a lockstep game on the consoles:

- **Input delay.** At step `s`, send your input for step `s + D` (D a few steps, the same everywhere; put it in the hello's
  `delay` so differently configured consoles never meet).
- **Wait for everyone.** Do not simulate step `s` before you hold every console's input for step `s`. Number frames by step.
- **Agree the step's duration.** Every console plays the step length of player 0 (in video fields), carried by its frames.
  Do not take the maximum of the consoles' own measures: the game then runs fast.
- **Exchange checksums.** Every few steps send a checksum of your game state; on a mismatch, tell the player (and stop, if
  you prefer that to a diverged game).
- **Determinism.** Share the random seed (player 0 sends it in its first frame), avoid anything machine-dependent, read input
  only through your frames.

### Example: Sonic Z-Treme (XL2)

The first console-side client is Sonic Z-Treme, XL2's Saturn game. Its hello is

    'B' [2][0][delay 2][min 2][max 2]"SONICZT1"

(a human, input delay 2, exactly two players), then in the game

    'I' [step lo][step hi][fields][6-byte record]       the input of a step
    'H' [step lo][step hi][4-byte sum][4-byte sum]      a state check

which the other console receives with the sender number first in the payload, for example `'I' [sender][step lo]...`.
`test_relay.py` plays this layout.

## Compatibility

Protocol 1 is wire-compatible with Aguzzino's `relais.py` for discs that send `B` (all public Aguzzino discs do). Consoles
that never send `B` are not served.
