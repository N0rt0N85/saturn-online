# Console side

Small C files to put in your Saturn game:

- **`netplay.c`** plays an online game: it says hello to the [relay](../relay/), waits in the hall, then runs the game in
  lockstep. Every step, each console sends its player's pad and plays everyone's pads.
- **`netlink.c`** is the line under it, by default the NetLink modem: power it on, dial, send and receive bytes. From the
  dial on, received bytes are taken by interrupt, so nothing is lost while your game draws or loads.
- **Other links**, if your game offers them ([The links](#the-links)): `nlusb.c` (antime's USB dev cartridge, to a PC),
  `nlserial.c` (the rear serial port, to a PC or to another Saturn by the link cable), both with `nlpipe.c`.

Plain C (C89 to C++23), with no SDK and no C library. MIT licence. [`example/`](example/) is a whole game in about 300
lines: each console moves a square. [`pc/`](pc/) runs the same `netplay.c` on a PC, without a Saturn or an emulator.

## Add it to your game

**1. Compile `netplay.c` and `netlink.c` with your game**, and the files of the other links you offer. C++ games include
the headers as they are.

**2. Give the kit its clock.** Call `nl_vblank()` once per video field, from your V-blank interrupt:

| SDK | One line in your init |
|---|---|
| Jo Engine | `jo_core_add_vblank_callback(nl_vblank);` |
| SRL | `SRL::Core::OnVblank += nl_vblank;` |
| SGL | `slIntFunction(nl_vblank);` (it holds one function: if yours is taken, call `nl_vblank()` from it) |
| Yaul | `vdp_sync_vblank_in_set(my_vblank, NULL);` with `static void my_vblank(void *w) { (void)w; nl_vblank(); }` |

Without it, `np_connect` never gets past "starting the modem".

**3. Connect**, from your menu:

```c
#define MY_NUMBER "1994XX"                      /* your relay's number: see "The number and the game id" */
int r = np_connect(MY_NUMBER, "MYGAME01", 2, 2, my_waiting_screen);
/* 1: the game starts, np_players and np_local are set. 0: no game, np_fail says why. -1: the player cancelled */
```

`my_waiting_screen(state)` is called about once a field while the kit waits: while the modem starts (`NP_ST_MODEM`, a
second or more), while it calls (`NP_ST_DIAL`, up to 40 s on a real line) and in the hall (`NP_ST_HALL`, where
`np_hall[0]` is the number of players waiting). Draw your waiting screen there: it may wait for the next frame
(`slSynch()`, `SRL::Core::Synchronize()`). Return nonzero to cancel, in any of the three.

**4. Each step of your game**, once per frame, where you used to read the pad:

```c
unsigned char rec[NP_REC_BYTES] = {0};
unsigned long now = nl_fields;
rec[0] = my_pad_bits();                         /* this console's input */
fields = np_step(rec, (int)(now - last_step));  /* with how long this console's last step took */
last_step = now;
if (!fields) {                                  /* the game is over: np_end says why */
    np_stop();
    ...
}
for (p = 0; p < np_players; p++)
    move_player(p, np_rec(p), fields);          /* every player, from the records only */
if (np_sums_due()) {
    unsigned long sum = checksum_of_my_state();
    np_sums(&sum);                              /* np_desync >= 0 if the consoles differ */
}
```

A game with a fixed step (every step is one frame of game time, whatever the console took) passes 1 and ignores what
`np_step` returns.

## The rules of lockstep

Every console runs the whole game, and only the pads travel. The consoles stay identical if they all do exactly the
same thing with the same inputs:

- **Change the game state only from `np_rec()`**, never from the local pad, and in the same order on every console.
- **Move by `fields`**, the step length `np_step` returns (the same everywhere), not by your own timer.
- **Start from the same state**: reset everything after `np_connect`, whatever was played before. Use the same random
  seed everywhere (see "Before the first step").
- **Keep machine-dependent things out of the state**: timers, the pad read directly, uninitialised memory, the order
  of loading.
- **Drawing may differ, the state may not.** Particles and other effects that never touch the game can do what they
  like.

The checksums tell you when a rule was broken: show `np_desync` while you develop.

## Before the first step

The track, the seed, the options: one console decides, the others follow.

- **`np_share(data, n)`**, right after `np_connect`, on every console: player 0 sends `n` bytes (254 at most), every other
  console waits for them and finds them in `data`. The example shares where the squares start.
- **Each player's own choice** (a character, a car) can travel in its first record. Steps 0 to `np_game_delay` all play
  the record of the first `np_step` call (nobody read an input that many steps before step 0), so read the choices at
  step 0 and ignore the pads until step `np_game_delay` has been played.
- **Choices that must match** (a version, a rule set) belong in the game id: consoles with different ids never meet.

## When a console leaves

The relay tells the others that a console left, and the last step it sent. So every console knows it, and they all react
at the same step:

- by default the game ends there: `np_step` returns 0 with `np_end = NP_END_LEFT`;
- with `np_play_on = 1` (set before `np_connect`) the game goes on: `np_present(p)` turns 0 for that player from the
  next step, on every console at once, and `np_rec(p)` gives zeros. Play it as you like, with a bot for example, as
  long as every console does the same.

While `np_step` or `np_share` waits for another console, `np_waiting(fields)` is called about once a field if you set
it: show "waiting for player 2" there, and return nonzero to give up (`np_end = NP_END_QUIT`).

## The line: delay and speed

An input is played some steps after it is read, the game's delay, so it has that long to reach the other consoles. Too
short for the line, every console waits for it at every step: a step cannot last less than (one-way latency) / delay.
Too long, the game answers the pad later than it could.

**By default the relay chooses it** (`np_delay = 0`). In the hall it times each console's round trip, and when the game
starts it takes the smallest delay that lets the two slowest consoles keep up, with a margin ([PROTOCOL.md](../PROTOCOL.md)),
up to `NP_DELAY_MAX`. `np_game_delay` gives it once `np_connect` returned 1. On the link cable, player 0 times the cable
and chooses the same way. For this the relay needs the length of your step: set `np_step_ms` before `np_connect`, 17
(the default) at 60 steps a second, 33 at 30.

| Round trip of the two slowest consoles | Delay at 60 steps a second | At 30 |
|---|---|---|
| 10 ms (Mednafen, a LAN) | 1 | 1 |
| 70 ms | 6 | 3 |
| 150 ms | 12 | 6 |
| 250 ms | 15 (`NP_DELAY_MAX`): the game slows down a little | 10 |

`np_delay = 1..NP_DELAY_MAX` sets a fixed delay instead: only consoles asking for the same one meet. `np_waited` counts
the fields `np_step` spent waiting: if it grows during a game, the line got slower than it was in the hall.

The NetLink's serial port carries 2880 bytes a second each way at 28800 baud, 1440 at 14400 (a Japanese NetLink). Each
step, with `R = NP_REC_BYTES` and `C` consoles, a console sends `5 + R` bytes and receives `4 + (C - 1) x (1 + R)`, the
others' records of the step grouped by the relay, plus the checksums (about 5 % more). With the default 4-byte record at
60 steps a second:

| Consoles | Received per second | 28800 baud | 14400 baud |
|---|---|---|---|
| 2 | 540 bytes | 19 % | 38 % |
| 3 | 840 bytes | 29 % | 58 % |
| 4 | 1140 bytes | 40 % | 79 % |

## Drawing ahead of the delay

The delay is in the state, it need not be on the screen. After `np_step`, the records this console sent for the next
`np_game_delay` steps are on their way, and every console will play exactly them: `np_ahead(k)` gives the one for `k`
steps later (`k` = 1..`np_game_delay`). Draw the local player from them (its camera, its turn, its square in the
example) and it answers the pad at once, while the state stays the same on every console. Nothing is guessed, so the view
never jumps back. The others are drawn from the state as usual. Aguzzino turns the view of the local player this way
(its `NET_LATE_VIEW 2`): measured in Mednafen with a line of 20 ms, the view stood 0.175 degree from where the game
would put it, against 5.74 degrees behind without it.

Guessing the local player's next steps from the pad as it is now (before it was sent) is not the same: on Aguzzino, 23
turns out of 55 ended with a jump back. Use only what `np_ahead` gives.

## The links

| Link | Compile | Set before `np_connect` | What the player needs | Players |
|---|---|---|---|---|
| The NetLink modem | `netlink.c` | nothing (`nl_use = 0`) | a NetLink, and a DreamPi or a PC with a modem | 2 to `NP_MAXP`, by a relay |
| antime's USB dev cartridge | `nlusb.c`, `nlpipe.c` | `nl_use = &nl_usbcart` | the cartridge, and a PC running the [bridge](../bridge/) | 2 to `NP_MAXP`, by a relay |
| The rear serial port, to a PC | `nlserial.c`, `nlpipe.c` | `nl_use = &nl_serial` | a USB serial adapter on the port, and the bridge | 2 to `NP_MAXP`, by a relay |
| The link cable | `nlserial.c`, `nlpipe.c` | `nl_use = &nl_taisen` | a second Saturn and the link cable | 2, no relay, no PC |

Everything else (`np_connect`, `np_step`, the rules) is the same on every link, and through a relay consoles on different
links play together: a USB cartridge against a NetLink. A game may offer several links: the example's title does.

### The link cable and the serial port

Both are the Saturn's rear "communications connector": the master SH-2's own serial port (its SCI).

- **The rate**: `f / (128 (NL_SCI_BRR + 1))` bit/s, `f` the CPU's clock, which the video mode sets: with `NL_SCI_BRR` 3,
  52489 bit/s in the 320 and 640 modes, 55930 in the 352 and 704 modes (NTSC). Two consoles on a cable must use the same
  mode, or their rates differ by 6.5 % and they cannot understand each other. `nl_baud` shows the rate for the 320 modes;
  a game in the 352 modes defines `NL_SCI_HZ=28636360` so that it shows the right one (the bridge's `--baud` needs it).
- **One byte of buffer**: the port holds a single received byte, so `nlserial.c` takes each one by interrupt, at priority
  `NL_SCI_LEVEL` (15, the highest). A game that keeps interrupts masked for more than two bytes' time (0.4 ms at 52489
  bit/s) loses bytes, and the game ends (`NP_END_LOST`). Not yet measured on a console.
- **On the cable** each console plays the relay's part: they find each other (`np_connect` waits up to 60 s for the
  other console, and the waiting screen can cancel), compare their hellos (the same game id and delay, two players
  allowed) and start. `np_hall` stays empty. Unlike hellos close the line: `NP_FAIL_RELAY`.
- **The pins**: the official cable is Sega's HSS-0107. Which pin of the rear connector carries what is not documented
  here; a home-made cable (a 3D-printed plug, 5 wires, photos only):
  [tzmwx/SegaSaturn-Taisen-Link-Cable](https://github.com/tzmwx/SegaSaturn-Taisen-Link-Cable). Measure before wiring an
  adapter to a PC. The Saturn's output reaches nearly 5 V.

### The USB cartridge

antime's USB dev cartridge ([its page](https://antime.kapsi.fi/sega/usbcart/usbcart.html)) is an FTDI FT245R on the A-bus.
Nothing to set: no modem, no rate. Nothing is lost either: while the chip's buffer towards the Saturn is full, the PC
waits. The PC's side is the [bridge](../bridge/), which also explains its drivers. Not known: whether a game boots from
its CD with the cartridge in the slot (the cartridge has its own flash).

## The number and the game id

- **The game id** (16 characters at most) keeps games apart. The relay only puts consoles with the same id, the same
  delay and the same number of seats in a game, so many games can share one relay. Change the id whenever your game's
  logic or its record changes: old and new discs will never meet.
- **The seats**: `np_connect(..., min, max, ...)`. A hall with `max` players starts at once; with fewer (but at least
  `min`), it starts when no one new has come for 10 s (the relay's `--start`).
- **The number** chooses the relay at the other end of the phone line. Make it a setting of your game (a `#define`, or
  an option), and give each relay its own number.
  - In Mednafen and with [`pc/`](pc/), every number reaches the relay named by `MDFN_NLMODEM`.
  - A DreamPi runs the NetLink tunnel of [eaudunord/Netlink](https://github.com/eaudunord/Netlink), which reads
    `[server:1994XX]` blocks from its `netlink_config.ini`: dialing `1994XX` connects to that block's relay. The DreamPi
    downloads that file from eaudunord/Netlink when it updates, so the codes are handed out there: in November 2026,
    `199401` to `199409` belong to other games. Ask there for a code for your relay (a pull request adding your block),
    and every DreamPi learns it at its next update. Until then, players add the block at the end of their
    `netlink_config.ini` (`/boot/netlink_config.ini` if it exists, else the one next to `netlink.py`), which updates
    keep, and restart the DreamPi:

    ```ini
    [server:1994XX]
    name = My game
    host = your.relay.address
    port = 4822
    shared_secret = the relay's secret
    ```

    Leave `shared_secret` out if the relay has none. Aguzzino dials `199410` and Sonic Z-Treme `199411`, neither
    registered there yet.

## Settings

Change them with `-D` for the whole build. Those marked "same" must be the same on every console of a game, so change
the game id with them.

| Setting | Default | Meaning |
|---|---|---|
| `NP_REC_BYTES` | 4 | Same. Bytes of one player's input per step, 1 to 251 |
| `NP_DELAY` | 0 | The default of `np_delay`: 0, the relay chooses |
| `NP_DELAY_MAX` | 15 | The largest delay. 7 halves the records kept, up to 31 doubles them |
| `NP_STEP_MS` | 17 | The default of `np_step_ms`, ms per step for the relay's choice |
| `NP_MAXP` | 4 | Players at most, 2 to 16. Above 6, raise `NL_RX_BYTES` too (the build says so) |
| `NP_SUMS` | 1 | Same. Checksums per check (bit `k` of `np_desync_which` tells which one differed) |
| `NP_SUM_EVERY` | 20 | Same. Steps between two checks |
| `NP_HELLO_WAIT` | 60 | The default of `np_hello_wait`: fields between the answer to the call and the hello. A DreamPi throws away what the console sends in about its first 0.25 s ([PROTOCOL.md](../PROTOCOL.md)); the relay closes a console without hello after 2 s. Every link waits, a game may set `np_hello_wait = 0` for the others |
| `NP_SILENT_SECONDS` | 30 | Time without news from a console before `np_step` ends the game |
| `NL_RX_BYTES` | 2048 | Bytes received and not yet read, a power of two. It must hold what the others send while your game does not call `np_step` (a level load): the build checks it |
| `NL_TX_BYTES` | 1024 | Bytes queued for the line, a power of two |
| `NL_SCI_BRR` | 3 | The serial port's rate divider (see the cable). Same on both ends of a cable |
| `NL_SCI_LEVEL` | 15 | The serial port's interrupt priority |
| `NL_SCI_HZ` | 26874100 | The CPU's clock, for `nl_baud` only: 28636360 in the 352 and 704 modes |

`NP_VERSION` is this kit's version (10100 for 1.1.0). It speaks protocol 3: it needs a relay of saturn-online 1.1.0 or
later, which still serves the discs of protocols 1 and 2.

## When it does not work

| What you see | Why, and what to do |
|---|---|
| `np_connect` returns 0 | `np_fail` says why: `NP_FAIL_NETLINK` (no NetLink in the slot), `NP_FAIL_MODEM` (it does not answer), `NP_FAIL_DIALTONE` (no line: a DreamPi gives one), `NP_FAIL_BUSY`, `NP_FAIL_ANSWER` (nobody answered: in Mednafen, no relay at `MDFN_NLMODEM`), `NP_FAIL_RELAY` (answered, then closed: the relay refused the console, a wrong secret, or the DreamPi could not reach the relay), `NP_FAIL_HALL` (nobody came), `NP_FAIL_LOST` |
| Stuck on "starting the modem" | The V-blank clock is not hooked (step 2) |
| The cable: `NP_FAIL_ANSWER` | No other Saturn called within 60 s: the other console is not calling, the cable is out, or the two games use different video modes (two rates) |
| The cable: `NP_FAIL_RELAY` | The other Saturn plays another game, or the same with another delay |
| The USB cartridge or the serial port: `NP_FAIL_ANSWER` | No bridge answered within 3 s: it is not running, or it does not see the cartridge (its window says why) |
| The same: `NP_FAIL_RELAY` | The bridge could not reach the relay, or the relay refused its secret |
| Two consoles never meet | Different game id, delay or seats; or two relays. The relay's log shows each console's group: `[v2 d2 2-2 MYGAME01]` |
| A 2-4 game never starts with 2 or 3 | The relay was started with `--start 0`: it then waits for a full hall |
| `np_desync >= 0` | A rule of lockstep was broken. Compare the two consoles' state at that step |
| `nl_lost > 0`, `np_end = NP_END_LOST` | Bytes were lost: the game cannot go on, the consoles would disagree. The serial port overflowed (interrupts masked for long), `NL_RX_BYTES` was too small, or two discs of different builds share a game id |
| `np_end = NP_END_SILENT` | A console stopped sending for `NP_SILENT_SECONDS`: a crash, or a load longer than that |
| `NP_FAIL_RELAY` at once, every time | The relay is older than 1.1.0 and does not know protocol 3: its log says "bad hello" |
| The game slows down (`np_waited` grows) | With a fixed `np_delay`: too short for the line, leave it 0. With 0: the line got slower than it was in the hall, or the delay hit `NP_DELAY_MAX` |

## Testing on a PC

[`pc/`](pc/) has `netlink_pc.c`, the same functions as `netlink.c` over a TCP socket, for Windows, Linux and macOS.
Compiled with `netplay.c` and your game's logic, it plays against the relay like a console (and against consoles):
`MDFN_NLMODEM` names the relay, its clock is a thread. `pc/run_tests.py` uses it to test the kit:

    python3 saturn/pc/run_tests.py          # Windows: py saturn\pc\run_tests.py

It builds `squares_pc` (the example's game without a screen) with `gcc` or `$CC` and plays games of two to four
consoles against the relay: lockstep, delays, `np_share`, a console that leaves, a lost byte, a desync, a console that
stalls, a DreamPi that throws the first bytes away (`NL_PC_DREAMPI=1`). `NL_PC_LINK` lets a PC console stand for the
other links too: `bridge` (behind the [bridge](../bridge/), as the USB cartridge or the serial port) and `cable` (two PC
consoles, no relay), both running `nlpipe.c` as a Saturn does.

## The example

[`example/`](example/) builds with [Jo Engine](https://github.com/johannes-fetz/joengine). Put the `joengine` folder next
to `saturn-online`, or set `JOENGINE` to its path, then run `compile.bat` (Windows) or `compile.sh`. `JOENGINE` must be
a relative path, as in Jo Engine's own samples: with an absolute one, the `mkisofs` of Jo Engine's Windows tools stops
with "Missing pathspec".

The result is `game.iso` and `game.cue`. To play it, see "Try it" in the [main README](../README.md). Its title offers
the four links: START the NetLink, X the link cable, Y the USB cartridge, Z the serial port. Built with
`EXAMPLE_DEFS=-DEXAMPLE_AUTO=1` (an environment variable, or on make's command line), the disc calls by itself and plays
a scripted pad: a second console to test against when you are alone. `-DEXAMPLE_LINK=2` (the cable), 3 (the USB
cartridge) or 4 (the serial port) chooses its link.

## Limits

- `np_step` waits inside your game loop while another console lags (`np_waiting` lets you draw meanwhile).
- 2 to 16 players (4 by default). No joining a game that has started, no reconnection, no rollback.
- Tested in Mednafen with [this kit's patch](../mednafen/) (the NetLink, the USB cartridge, the rear serial port and the
  link cable), with Jo Engine (this example) and SGL (Sonic Z-Treme carries an earlier version of this code), and on a PC
  with `pc/`. Not yet tried on a console: no NetLink, no cartridge, no cable. Nor with SRL or Yaul (their clock line is
  written from their headers).
- `AT&K3` asks the modem for RTS/CTS flow control, but the driver does not wait for CTS: a game sends a few hundred
  bytes a second, far below any line the modem connects at. What the real NetLink does with RTS is not verified.
