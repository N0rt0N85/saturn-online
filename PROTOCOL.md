# Wire protocol, versions 1 to 3

Enough to write the console side of a game. The relay only uses single bytes; every multi-byte value of your game is yours.

## Transport and frames

One TCP connection per console, kept open for the whole session. A console reaches the relay through the NetLink modem (a
DreamPi or a PC bridge opens the TCP connection), through a PC bridge on a wire without a modem ("Through a PC bridge",
below), or through Mednafen's NetLink-modem cartridge (`MDFN_NLMODEM=host:port`). Two consoles on the link cable need no
relay ("The link cable").

Everything, both ways, is a frame:

    [type: 1 byte][length: 1 byte][payload: length bytes]

`type` is an ASCII letter, `length` 0..255. TCP may split or glue frames: cut the stream with the length byte.

The relay sends `W`, `G`, `Q`, `L`, and in protocol 3 `P` and `J`. A console sends `B` (once, to say hello); in protocol 3
it also answers `P`, and the relay reads its `I` (below). Any other type is opaque to the relay. Do not send `W`, `G`, `Q`,
`L` or `J` yourself, the other consoles could take them for relay frames.

## AUTH (only when the relay has a secret)

The first bytes sent must be `"AUTH"`, one length byte, the secret (DreamPi and the PC bridge send this for you). The relay
answers one raw byte, `0x01` (not a frame). A wrong secret, anything else, or no complete AUTH within 5 s: the connection is
closed without an answer. At most 16 connections authenticate at once. Bytes right behind the AUTH (your `B`) are kept. If
the relay has no secret, do not send AUTH.

## Hello 'B' and the hall

The console must send `B` within 2 s of connecting (within 2 s of the AUTH answer with a secret), or it is closed. Other
frames before the `B` are ignored. The relay sends nothing before the `B`: the first `W` is its answer.

Through a DreamPi, send nothing during the first second after `CONNECT`. Its tunnel (eaudunord/Netlink, `netlink.py`,
`netlink_standard_server`) sleeps 0.2 s after answering, then reads its serial input and throws it away every 50 ms until
it finds it empty, and only then connects to the relay: what the console sent until then is lost. What it sends after
waits in the DreamPi, and reaches the relay right behind the AUTH. `netplay.c` waits `np_hello_wait` (1 s) for this.

Protocol 1, `B` of 3 to 11 bytes:

    [1][bot 0/1][NET_DELAY][NET_ID: 0..8 ASCII bytes]

The group key is (1, NET_DELAY, NET_ID); seats are the relay's `--players` (2..16). A non-zero `bot` byte marks a bot (a filler
console that redials by itself).

Protocol 2, `B` of 5 to 21 bytes:

    [2][flags][delay][min seats][max seats][game id: 0..16 ASCII bytes]

`flags` bit 0 = bot (same rules as protocol 1), the other bits are reserved: send 0, they are ignored. The game declares its
own seats: `max` is clamped to 2..16, `min` to 2..max. The group key is (2, delay, min, max, game id), after clamping; game id
bytes past 16 are ignored. `delay` is opaque to the relay: it keeps consoles with different lockstep delays apart.

Protocol 3, `B` of 7 to 23 bytes:

    [3][flags][delay][min seats][max seats][delay max][ms per step][game id: 0..16 ASCII bytes]

As protocol 2, plus: `delay` 0 asks the relay to choose the input delay ("Protocol 3: the delay", below), 1..31 is a fixed
delay as before. `delay max` is the largest delay the console takes (its buffers), `ms per step` the length of one step of
the game (17 at 60 steps a second, 33 at 30). The group key is (3, delay, min, max, game id): consoles that let the relay
choose only meet each other. Of a game's consoles the relay takes the smallest `delay max` and `ms per step`.

Any other `B` (a protocol byte other than 1 to 3, a protocol 1 `B` under 3 bytes, a protocol 2 `B` under 5 bytes, a
protocol 3 `B` under 7 bytes) closes the connection. A second `B` is ignored. Consoles of different groups never share a
hall or a game.

## Protocol 3: the delay

An input read at step `s` is played at step `s + delay`: it has `delay` steps to reach every other console, through the
relay. Too short, every console waits for it at every step and the game slows down; too long, the game answers the pad
later than it could. With `delay` 0 in their `B`, the relay times each console's line in the hall and chooses:

1. Every 250 ms it sends a console in the hall `P` `[n]`. The console sends the same `P` `[n]` back at once (within a
   field: `netplay.c` reads the line once a field). The relay keeps each console's last 8 round trips.
2. A game starts when its hall would start it ("When a hall starts a game") and each of its consoles has 3 round trips,
   or 3 s after that console's `B`.
3. Its delay: `t` is each console's longest round trip. The longest path, from one console to another through the relay,
   is half the round trip of each of the two slowest: `one way = (t1 + t2) / 2`. With a quarter more and 4 ms for the
   jitter the samples missed, `delay = floor((one way x 1.25 + 4 ms) / ms per step) + 1`, between 1 and the smallest
   `delay max`. A console with no round trip at all gets that largest delay.
4. `G` carries it: `[players][delay]`.

For example two consoles at 100 ms of round trip each, 60 steps a second: one way 100 ms, 129 ms with the margin, delay 8.
The relay logs the choice: `game 1 started in [...], delay 8 (round trips 101, 98 ms)`.

## Relay frames

`W` welcome, `[your number][seats]`. In the hall, `seats` is the group's seat count (protocol 1: `--players`; protocol 2:
`max`) and the number is only provisional: the lowest free number of the hall, or `seats - 1` when all are taken (waiting
bots), so it can repeat. At launch every console of the game gets its real `W` `[number][players in this game]` (numbers 0.. in
order of arrival), right before `G`. **Keep the last `W` received before `G`.** Consoles that stay in the hall get nothing new.

`G` go, `[players]`, in protocol 3 `[players][delay]` (the relay's choice, or the fixed delay of the `B`). The game starts
now. Nobody joins a game that has started: a late console waits in the next hall.

`Q` a console left, `[its number]`, sent to the others of a game when one leaves, is cut, or does not read what the relay
sends (see the limits). Every frame that console sent before reaches the others before its `Q`, so they all know its last
frame. In protocol 3, `[its number][last step lo][last step hi]`: the last step of its `I` frames (only `[its number]` if
it sent none). Its records up to that step may still come after the `Q`, in `J` frames that waited for another console.
The game goes on, your game decides what a missing console means (`saturn/netplay.c` ends the game at the first step the
leaver did not send, or with `np_play_on` goes on without it).

`L` hall info, `[humans waiting][bots waiting][games running in your group][consoles playing in them][seconds before start]`,
sent in the hall each time it changes. Seconds: 255 no start planned (no human, too few consoles, or waiting for the hall to
fill), 0 starting now, else the seconds left (rounded up) of the `--start` countdown (10 s by default). Counts stop at 255. Use it for a waiting
screen.

## In a game

Every frame a console sends, whatever its type, goes to all the other consoles of the game as

    [type][length + 1][sender number][payload]

The sender number is the one of its final `W`. The sender does not get its frame back, order is kept per sender. A payload is
254 bytes at most: a 255-byte payload is dropped (logged once per game). Frames sent in the hall are ignored, never forwarded.

**Protocol 3 groups the inputs by step.** A console's `I` `[step lo][step hi][fields][record]` is not forwarded as it is. A
console gets step `s` once every other console still in the game sent its `I` for `s` (one that left sent all of its own
before), in one frame:

    'J' [step lo][step hi], then for each other player, by number: [number << 4 | fields][record]

`fields` is cut to 1..15. The relay does not know a record's length: it copies what follows `fields` in the `I`. Records
of one size (`netplay.c`'s `NP_REC_BYTES`) are cut by that size; a game whose records vary in size must tell each one's
length from its own first bytes. When they do not fit in 254 bytes, more `J` of the same step follow (a `J` never splits
a record). Steps start at 0 and follow
each other: the relay hands step `s` to a console after step `s - 1`. Waiting for the last record costs nothing: a console
cannot play a step before it has all of them. What it saves: a console receives `4 + (C - 1) x (1 + R)` bytes per step
instead of `(C - 1) x (6 + R)`, for `C` consoles and records of `R` bytes: 19 instead of 30 at four players with 4 bytes.
A console more than 256 steps ahead of what the relay could hand on is dropped. `P` frames in a game are ignored; every
other type is forwarded as above.

## When a hall starts a game

1. It holds at least one human (bot flag clear), and
2. it is full (`seats` consoles; with `--start`, `seats` humans), or
3. with `--start S` (10 by default; 0 waits for a full hall): it would start with at least the minimum (2 for protocol 1,
   `min` for protocol 2) and no human arrived for S seconds. Bots arriving do not restart the countdown.

A game takes the humans in arrival order (at most `seats`), then the bots that have waited longest, up to the free seats and
`--bots-per-game` (default 1, 0 = no limit). The others stay in the hall. When the last human of a game leaves, its bots are
closed (they are expected to redial).

## Limits and timeouts

| What | Value |
|------|-------|
| `B` after connecting | 2 s, else closed |
| Protocol 3, timing the line | a `P` every 250 ms in the hall; a game waits for 3 round trips per console, 3 s at most |
| AUTH complete | 5 s, else closed |
| A console that does not read | dropped when what the relay queued for it has not moved for 2 s, or passes 64 KB. Nobody else waits for it |
| A line that vanished without closing | TCP keepalive: dropped after about 90 s (60 s idle, then 3 probes 10 s apart) |
| Connections | `--max` 200, `--per-ip` 8, `--pending-per-ip` 4 (no AUTH or `B` yet) |
| Connections authenticating | 16 |

A refused connection is closed at once, with no answer. The protocol has no keepalive of its own: a lockstep game notices a
dead line by itself.

## Typical sequence

1. Connect (AUTH, then read `0x01`, if the relay has a secret). Send `B`.
2. Read `W` (hall), then `L` frames: show the hall. Protocol 3: answer each `P` with the same `P`. Ignore the rest.
3. Read `W` then `G`: the game starts, with the delay of `G` in protocol 3. Keep that `W`.
4. Play: send frames, read the others' frames with their sender number (protocol 3: the records in `J`). On `Q`, handle
   the missing console.
5. Close the connection to leave. Read what is left first, or half-close and read to the end: a TCP connection closed with
   unread bytes is reset, and the relay may lose the frames you sent last.

## Through a PC bridge

A console without a modem (antime's USB dev cartridge, or the rear serial port through a USB serial adapter) reaches the
relay through [bridge/serial_bridge.py](bridge/) on a PC. Over that wire, before the relay's frames:

1. The console sends `AGZCALL1`, again every second, until the bridge answers `AGZw` (it is there and joins the relay). No
   `AGZw` within 3 s: no bridge.
2. The bridge connects to the relay (with AUTH when it has a secret), then answers `AGZo`: from the next byte on, the wire
   carries the relay's frames both ways, untouched, as after a modem's CONNECT. Or `AGZu` (the relay cannot be reached),
   `AGZr` (it refused the secret). The console waits 15 s at most.
3. The line's end, either way, is a frame of type 0 and length 0, a type no frame has. The bridge sends it when the relay
   closes; the console sends it when it hangs up, and the bridge then leaves the relay, which sends the others `Q`. A new
   `AGZCALL1` also ends the call before it (the console was reset).

There is no carrier on such a wire: a dead console is noticed by the others' silence (`NP_SILENT_SECONDS`).

## The link cable

Two consoles on Sega's link cable (the rear serial port of each) play without relay and without PC: each plays the
relay's part for the other ([saturn/nlpipe.c](saturn/nlpipe.c)).

1. Each console sends `AGZ1` and a number of 4 bytes, big-endian, every 100 ms, until it has the other's; then `AGZ2` and
   its number, once. Every byte after the other's `AGZ2` is a frame. The lower of the two `AGZ2` numbers is player 0. A
   console that receives its own number (two consoles that drew alike) draws another.
2. Each console sends its `B` as to a relay. When both are known and alike (protocol 2 or 3 on both, the same delay and
   game id, a minimum of 2 seats at most and a maximum of 2 at least), each console makes the relay's `W` `[its number][2]`
   and `G` `[2]` (protocol 3: `[2][delay]`) itself. Unlike: the line closes.
3. Protocol 3 with delay 0: player 0 times the cable. It sends `P` `[n]` every 100 ms, player 1 sends the same back at once,
   and after 4 answers (3 s at most) player 0 sends `D` `[delay]` and both start. The delay follows the relay's rule with
   the cable's one way, half the longest round trip less a field (each side answers once a field). Neither frame reaches
   the game.
4. Then each console's frames go to the other as they are, `[type][length][payload]`, and the receiver hands them on in
   the relay's form, `[type][length + 1][sender][payload]`: on the cable, records stay `I` frames, never `J`. The line's
   end (type 0, length 0) becomes the relay's `Q`, with no step: the cable keeps the order.
