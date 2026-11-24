# saturn-online

Online play for Sega Saturn games through the NetLink modem, on real consoles and in an emulator.

| Folder | What | Licence |
|---|---|---|
| [relay/](relay/) | A game-agnostic TCP relay: groups consoles by game, starts games, forwards frames | MIT |
| [mednafen/](mednafen/) | The NetLink modem cartridge for Mednafen 1.32.1: dialing becomes a TCP connection | GPL-2.0-or-later |
| [PROTOCOL.md](PROTOCOL.md) | The relay's wire protocol, enough to write a game's side | |

The relay has no clock and no game state: the consoles play in lockstep, sending only their inputs. The relay's README
explains how to build a game on it.

## Quick start (emulator)

    python3 relay/relay.py                                                  # 127.0.0.1:4822
    MDFN_NLMODEM=127.0.0.1:4822 mednafen -ss.cart nlmodem game.cue         # each console, its own MEDNAFEN_HOME

A real Saturn reaches the relay through its NetLink and a DreamPi, or a PC with a USB voice modem running a NetLink bridge.

## Games

- **Aguzzino** (Doom engines on the Saturn): protocol 1, 2 to 4 players, bots.
- **Sonic Z-Treme** (XL2): protocol 2, 2 players.
