# Changes

The relay keeps working with the discs of every version: protocols 1 and 2 are served as they always were.

## 1.1.0, 2026-11-26

**Protocol 3**, spoken by `netplay.c` (`NP_VERSION` 10100). It needs this relay; discs of protocols 1 and 2 meet as before.

- **The relay chooses the input delay.** In the hall it times each console's round trip (`P`, every 250 ms), and at the
  start it takes the smallest delay that lets the two slowest consoles keep up, with a margin, up to the consoles'
  `NP_DELAY_MAX` (now 15). `np_delay` is 0 by default: before, it was 2 for every line, which a game over the Internet
  had to change by hand or play in slow motion. A game gives its step length in `np_step_ms`; `np_game_delay` is the
  delay chosen. On the link cable, player 0 times the cable and chooses. Measured: with 120 ms between two PC consoles
  the relay chose 11, and the game waited about as little as with 15 (what is left is the PC's own jitter), where a
  delay of 2 waited eight times as long; two Mednafens whose line held what it brought 50 ms got 6 and played 59.6
  steps a second; two on the cable got 1 and played 59.8.
- **The inputs of a step come in one frame** (`J`): the relay sends each console the others' records once all have
  come, 4 + (C - 1) x (1 + R) bytes instead of (C - 1) x (6 + R). At four players with 4-byte records, 19 bytes a step
  instead of 30, so four players fit a Japanese NetLink at 14400 baud. A console that leaves: `Q` carries its last step.
- **`np_ahead(k)`**: the records this console already sent for the coming steps, which every console will play. Drawing
  the local player from them hides the delay without guessing anything (from Aguzzino's view ahead). The example draws
  your square this way and shows the delay.
- `saturn/pc/`: a proxy that holds every byte back (a long line), a pace of one step a field as on a Saturn (`--paced`),
  and `nl_recv` no longer sleeps: on Windows its 1 ms was 15 and cost steps that had their records.

## 1.0.1, 2026-11-26

**Console side** (`NP_VERSION` 10001)

- Through a DreamPi, no console would have reached a game: `np_connect` sent its hello right after `CONNECT`, when the
  DreamPi still throws away what it receives (it sleeps 0.2 s, then empties its serial input before it calls the relay),
  and the relay closed the line 2 s later (`NP_FAIL_RELAY`). `np_connect` now waits `np_hello_wait` fields
  (`NP_HELLO_WAIT`, 60: 1 s) first. Found by reading the DreamPi's code: no DreamPi has tried it yet. Mednafen and the PC
  bridge never threw anything away, which is why every test passed.
- `saturn/pc/`: `NL_PC_DREAMPI=1` throws the first bytes away the way a DreamPi does; a test plays a game through it, and
  checks that a hello sent at once is lost.

## 1.0.0, 2026-11-25

From the review of a game that integrated the kit, checked one point at a time in the code and by tests.

**Relay**

- Sockets never block. A console that stopped reading used to freeze the whole relay for 2 s at each send, every game
  included (measured: a round trip in another game went from a few ms to 1.9 s). Each console now has its own queue; it
  is dropped when the queue has not moved for 2 s or passes 64 KB, and nobody else waits.
- `--start` is 10 s by default: a game of 2 to 4 players used to wait for 4 forever unless the relay was started with
  `--start`.
- TCP keepalive: a console whose line vanished without closing leaves the hall after about 90 s.
- IPv6 (`--host ::`), and `--hide-addresses` to log a hash instead of each address.
- A game's progress is logged once a minute, not every 2000 frames (a console that floods could fill the log).

**Console side** (`NP_VERSION` 10000)

- `np_connect` calls the waiting screen during the modem's start and the call too, not only in the hall, and the player
  can cancel the call. The answer to the dial now comes by interrupt, so the waiting screen may wait for a frame.
- `np_fail` says why `np_connect` found no game (no NetLink, no line, busy, no answer, relay closed the line, nobody
  came, bytes lost). `nl_error` does the same for `nl_open` and `nl_dial`.
- A lost byte ends the game at once (`NP_END_LOST`) instead of 30 s of silence; so does a frame that cannot be (another
  build with the same game id).
- A console that leaves: the game ends at the first step it did not send, the same on every console. With
  `np_play_on` it goes on without it, `np_present()` telling from which step.
- `np_delay` chooses the input delay when connecting (`NP_DELAY` is its default): a long line no longer caps the game
  at 2 steps of its latency.
- `np_share()`: player 0 sends the game's settings (track, seed, options) to every console before the first step.
- `np_waiting`: a hook called while `np_step` waits for another console, to draw and to give up.
- `NP_MAXP` (players at most) can be changed, up to the relay's 16; the build checks that the receive buffer holds what
  the others can send meanwhile (`NL_RX_BYTES`, now 2048).
- `nl_close` sends what is queued before hanging up: a console that stopped right after its last step could lose it.
- `np_rec()` of a player out of range gives zeros; `nl_lost` and `nl_bytes_in` are volatile; the code compiles as C89
  to C++23 without a warning.
- `saturn/pc/`: the console side on a PC, over TCP, and `run_tests.py`, which plays games against the relay.

**Three more links** (from Aguzzino's NETSCI.C and NETUSB.C, the latter asked for by XL2), chosen by `nl_use`:

- `nl_usbcart` (`nlusb.c`): antime's USB dev cartridge, to a PC.
- `nl_serial` (`nlserial.c`): the rear serial port, to a PC through a USB serial adapter.
- `nl_taisen` (`nlserial.c`): the link cable between two Saturns, two players, no relay and no PC; each console plays the
  relay's part, and checks that the other plays the same game with the same settings.
- `nlpipe.c`, which they share: the call to the PC bridge and the cable's game. It also runs on a PC (`pc/`, `NL_PC_LINK`),
  so both are tested without a Saturn. What Aguzzino's versions lacked: the cable compares the hellos; it no longer takes
  a map's ten silent seconds for a lost line; two identical consoles (two emulators) that draw the same number draw
  again, where they waited for ever; the waiting screen, not a pad read in the driver, cancels.
- `bridge/serial_bridge.py`, the PC bridge: finds the cartridge itself (libusb as SatLink does, or FTDI's driver; never a
  PC's own serial port), reads without the 50 ms wait a serial read of 4096 bytes had, closes the relay's connection
  gently (a reset could lose the last frames), and waits for the cartridge again when it goes away. Its tests play the
  cartridge's chip with a stand-in for pyusb. (XL2's first try found the first two.)

**Mednafen**: the patch adds antime's USB cartridge (`-ss.cart usbcart`) and the rear serial port (`MDFN_SCILINK`), both
bridged to TCP: two Mednafens make a link cable. The README gives the source's address and hash, and a Saturn-only build
(faster, 14 MB once stripped). The Release carries it built for Windows (x64) and macOS (Apple Silicon), with the
licence of every library it ships, and the Squares discs.

## 0.1.0, 2026-11-24

First publication: the relay (protocols 1 and 2), the Mednafen NetLink cartridge, the console side and the Squares
example.
