# saturn-online

Online play for your Sega Saturn homebrew, through the NetLink modem: on real consoles and in an emulator.

## How it works

The NetLink is the Saturn's modem cartridge: a game dials a phone number and gets a serial line. Nobody answers those
numbers any more, so a small box at home (a DreamPi, or a PC with a USB modem) answers the call and carries it over the
Internet to a **relay**. The relay puts the consoles of a game together and passes their messages along. Each console
runs the whole game and only the players' pads travel: this is **lockstep**, how Doom played over modems.

```
  Saturn + NetLink ── phone line ── DreamPi or PC bridge ── Internet ──┐
                                                                      relay
  Mednafen + NetLink cartridge ───────────── TCP ─────────────────────┘
```

In an emulator there is no phone line: [Mednafen's NetLink cartridge](mednafen/) turns the call into a TCP connection
to the relay.

## What is here

| Folder | What | Licence |
|---|---|---|
| [saturn/](saturn/) | **The console side**: the NetLink driver and the lockstep, plain C for any SDK, and an example game | MIT |
| [relay/](relay/) | The relay: one Python file, no dependencies | MIT |
| [mednafen/](mednafen/) | The NetLink cartridge for Mednafen 1.32.1 | GPL-2.0-or-later |
| [PROTOCOL.md](PROTOCOL.md) | The relay's messages, to write a console side of your own | |

## Try it in five minutes, in an emulator

You need Python 3.8 or later, a Mednafen built with the NetLink cartridge ([mednafen/README.md](mednafen/README.md)),
the Saturn BIOS, and a disc: [the example](saturn/README.md#the-example) or your game.

1. Start the relay. It answers `relay: listening on 127.0.0.1:4822`.

       python3 relay/relay.py

2. Start two consoles. Each needs its own Mednafen folder, with the BIOS in its `firmware` folder (`mpr-17933.bin` for a
   US or European console).

   Windows (PowerShell):

       $env:MDFN_NLMODEM = "127.0.0.1:4822"
       $env:MEDNAFEN_HOME = "C:\mdn1"; Start-Process mednafen.exe "-ss.cart nlmodem game.cue"
       $env:MEDNAFEN_HOME = "C:\mdn2"; Start-Process mednafen.exe "-ss.cart nlmodem game.cue"

   macOS and Linux:

       MDFN_NLMODEM=127.0.0.1:4822 MEDNAFEN_HOME=~/mdn1 mednafen -ss.cart nlmodem game.cue &
       MDFN_NLMODEM=127.0.0.1:4822 MEDNAFEN_HOME=~/mdn2 mednafen -ss.cart nlmodem game.cue &

3. Press START in each window. The first console waits in the hall, the second one joins, and the game starts: in the
   example, each window moves its own square, and both show both squares.

## On a real Saturn

You need a NetLink (the Japanese modem runs at 14400 baud, the driver takes both) and something to answer its call:

- a **DreamPi** (a Raspberry Pi, a USB modem and a line voltage inducer, sold for the Dreamcast). Its NetLink tunnel,
  from [eaudunord/Netlink](https://github.com/eaudunord/Netlink), connects each dialed number to a relay
  ([saturn/README.md](saturn/README.md#the-number-and-the-game-id) tells how a game gets its number);
- or a **PC with a USB voice modem** and a phone line simulator, running the same tunnel, or a bridge such as the one of
  [DisasteroidsNetlink](https://github.com/likeagfeld/DisasteroidsNetlink) (`tools/netlink_bridge`).

This kit has not been tried on a real console yet.

## Run a relay for other players

On a LAN, on the Internet, with a secret, as a Linux service: [relay/README.md](relay/README.md).

## Words used here

| Word | Meaning |
|---|---|
| NetLink | Sega's modem cartridge for the Saturn, 28800 baud |
| Relay | The server in the middle. It knows nothing about your game: it groups consoles and forwards their messages |
| Hall | Where consoles wait until a game has enough players |
| Lockstep | Every console runs the same game from the same inputs, one step at a time; a step waits for every console's input |
| Input delay | An input read now is played a few steps later, so it has time to cross the line |
| Desync | Two consoles' games have drifted apart. Checksums exchanged during the game detect it |
| DreamPi | A Raspberry Pi that answers a console's modem call and connects it to the Internet |

## Games

- **Sonic Z-Treme** (XL2): 2 players.
- **Aguzzino** (Doom engines on the Saturn): 2 to 4 players, with bots. It speaks protocol 1, the relay's first
  version; new games use protocol 2, which `saturn/netplay.c` speaks.
