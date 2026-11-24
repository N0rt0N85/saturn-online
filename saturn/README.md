# Console side

Two small C files to put in your Saturn game:

- **`netlink.c`** drives the NetLink modem: power it on, dial, send and receive bytes. Received bytes are taken by
  interrupt, so nothing is lost while your game draws or loads.
- **`netplay.c`** plays an online game through the [relay](../relay/): it says hello, waits in the hall, then runs the
  game in lockstep. Every step, each console sends its player's pad and plays everyone's pads.

Plain C, with no SDK and no C library. MIT licence. [`example/`](example/) is a whole game in about 250 lines: each
console moves a square.

## Add it to your game

**1. Compile the four files with your game.** C++ games include the headers as they are.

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
/* 1: the game starts, np_players and np_local are set. 0: no game. -1: the player cancelled */
```

`my_waiting_screen(state)` is called about once a field while the kit waits: draw your waiting screen there and return
nonzero to cancel. `state` is `NP_ST_MODEM`, `NP_ST_DIAL` or `NP_ST_HALL`; in the hall, `np_hall[0]` is the number of
players waiting.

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

## The rules of lockstep

Every console runs the whole game, and only the pads travel. The consoles stay identical if they all do exactly the
same thing with the same inputs:

- **Change the game state only from `np_rec()`**, never from the local pad, and in the same order on every console.
- **Move by `fields`**, the step length `np_step` returns (player 0's, the same everywhere), not by your own timer.
- **Start from the same state**: reset everything after `np_connect`, whatever was played before. Use the same random
  seed everywhere (a constant, or one that player 0 sends in its first record).
- **Keep machine-dependent things out of the state**: timers, the pad read directly, uninitialised memory, the order
  of loading.
- **Drawing may differ, the state may not.** Particles and other effects that never touch the game can do what they
  like.

The checksums tell you when a rule was broken: show `np_desync` while you develop.

## The number and the game id

- **The game id** (16 characters at most) keeps games apart. The relay only puts consoles with the same id, the same
  `NP_DELAY` and the same number of seats in a game, so many games can share one relay. Change the id whenever your
  game's logic or its record changes: old and new discs will never meet.
- **The number** chooses the relay at the other end of the phone line. Make it a setting of your game (a `#define`, or
  an option), and give each relay its own number.
  - In Mednafen, every number reaches the relay named by `MDFN_NLMODEM`.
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

Change them with `-D` for the whole build. They must be the same on every console of a game, so change the game id
with them.

| Setting | Default | Meaning |
|---|---|---|
| `NP_REC_BYTES` | 4 | Bytes of one player's input per step, 1 to 251 |
| `NP_DELAY` | 2 | Steps between reading an input and playing it. It hides the line's latency: 2 steps at 60 steps a second is 33 ms |
| `NP_SUMS` | 1 | Checksums per check (bit `k` of `np_desync_which` tells which one differed) |
| `NP_SUM_EVERY` | 20 | Steps between two checks |
| `NP_HALL_SECONDS` | 180 | Time in the hall before `np_connect` gives up |

`NP_MAXP` is 4 players at most.

## The example

[`example/`](example/) builds with [Jo Engine](https://github.com/johannes-fetz/joengine). Put the `joengine` folder next
to `saturn-online`, or set `JOENGINE` to its path, then run `compile.bat` (Windows) or `compile.sh`. `JOENGINE` must be
a relative path, as in Jo Engine's own samples: with an absolute one, the `mkisofs` of Jo Engine's Windows tools stops
with "Missing pathspec".

The result is `game.iso` and `game.cue`. To play it, see "Try it" in the [main README](../README.md). Built with
`EXAMPLE_DEFS=-DEXAMPLE_AUTO=1` (an environment variable, or on make's command line), the disc calls by itself and plays
a scripted pad: a second console to test against when you are alone.

## Limits

- `np_connect` and `np_step` wait inside your game loop. `np_connect` calls your waiting screen once a field, but not
  while the modem starts (a second or more) or dials (up to 40 s on a real line). `np_step` waits as long as another console
  lags, and ends the game after 30 s without news.
- 2 to 4 players. No joining a game that has started, no reconnection, no rollback.
- Tested in Mednafen with the [NetLink cartridge](../mednafen/), with Jo Engine (this example) and SGL (Sonic Z-Treme
  carries the same code). Not yet tried on a real NetLink, nor with SRL or Yaul.
