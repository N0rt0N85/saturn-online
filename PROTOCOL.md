# Wire protocol, versions 1 and 2

Enough to write the console side of a game. The relay only uses single bytes; every multi-byte value of your game is yours.

## Transport and frames

One TCP connection per console, kept open for the whole session. A console reaches the relay through the NetLink modem (a
DreamPi or a PC bridge opens the TCP connection) or through Mednafen's NetLink-modem cartridge (`MDFN_NLMODEM=host:port`).

Everything, both ways, is a frame:

    [type: 1 byte][length: 1 byte][payload: length bytes]

`type` is an ASCII letter, `length` 0..255. TCP may split or glue frames: cut the stream with the length byte.

The relay sends `W`, `G`, `Q`, `L`. A console sends `B` (once, to say hello); any other type is opaque to the relay. Do not
send `W`, `G`, `Q` or `L` yourself, the other consoles could take them for relay frames.

## AUTH (only when the relay has a secret)

The first bytes sent must be `"AUTH"`, one length byte, the secret (DreamPi and the PC bridge send this for you). The relay
answers one raw byte, `0x01` (not a frame). A wrong secret, anything else, or no complete AUTH within 5 s: the connection is
closed without an answer. At most 16 connections authenticate at once. Bytes right behind the AUTH (your `B`) are kept. If
the relay has no secret, do not send AUTH.

## Hello 'B' and the hall

The console must send `B` within 2 s of connecting (within 2 s of the AUTH answer with a secret), or it is closed. Other
frames before the `B` are ignored. The relay sends nothing before the `B`: the first `W` is its answer.

Protocol 1, `B` of 3 to 11 bytes:

    [1][bot 0/1][NET_DELAY][NET_ID: 0..8 ASCII bytes]

The group key is (1, NET_DELAY, NET_ID); seats are the relay's `--players` (2..16). A non-zero `bot` byte marks a bot (a filler
console that redials by itself).

Protocol 2, `B` of 5 to 21 bytes:

    [2][flags][delay][min seats][max seats][game id: 0..16 ASCII bytes]

`flags` bit 0 = bot (same rules as protocol 1), the other bits are reserved: send 0, they are ignored. The game declares its
own seats: `max` is clamped to 2..16, `min` to 2..max. The group key is (2, delay, min, max, game id), after clamping; game id
bytes past 16 are ignored. `delay` is opaque to the relay: it keeps consoles with different lockstep delays apart.

Any other `B` (a protocol byte other than 1 or 2, a protocol 1 `B` under 3 bytes, a protocol 2 `B` under 5 bytes) closes the
connection. A second `B` is ignored. Consoles of different groups never share a hall or a game.

## Relay frames

`W` welcome, `[your number][seats]`. In the hall, `seats` is the group's seat count (protocol 1: `--players`; protocol 2:
`max`) and the number is only provisional: the lowest free number of the hall, or `seats - 1` when all are taken (waiting
bots), so it can repeat. At launch every console of the game gets its real `W` `[number][players in this game]` (numbers 0.. in
order of arrival), right before `G`. **Keep the last `W` received before `G`.** Consoles that stay in the hall get nothing new.

`G` go, `[players]`. The game starts now. Nobody joins a game that has started: a late console waits in the next hall.

`Q` a console left, `[its number]`, sent to the others of a game when one leaves, is cut, or stops reading for 2 s. The game
goes on, your game decides what a missing console means.

`L` hall info, `[humans waiting][bots waiting][games running in your group][consoles playing in them][seconds before start]`,
sent in the hall each time it changes. Seconds: 255 no start planned (no human, too few consoles, or waiting for the hall to
fill), 0 starting now, else the seconds left (rounded up) of the `--start` countdown. Counts stop at 255. Use it for a waiting
screen.

## In a game

Every frame a console sends, whatever its type, goes to all the other consoles of the game as

    [type][length + 1][sender number][payload]

The sender number is the one of its final `W`. The sender does not get its frame back, order is kept per sender. A payload is
254 bytes at most: a 255-byte payload is dropped (logged once per game). Frames sent in the hall are ignored, never forwarded.

## When a hall starts a game

1. It holds at least one human (bot flag clear), and
2. it is full (`seats` consoles; with `--start`, `seats` humans), or
3. with `--start S`: it would start with at least the minimum (2 for protocol 1, `min` for protocol 2) and no human arrived
   for S seconds. Bots arriving do not restart the countdown.

A game takes the humans in arrival order (at most `seats`), then the bots that have waited longest, up to the free seats and
`--bots-per-game` (default 1, 0 = no limit). The others stay in the hall. When the last human of a game leaves, its bots are
closed (they are expected to redial).

## Limits and timeouts

| What | Value |
|------|-------|
| `B` after connecting | 2 s, else closed |
| AUTH complete | 5 s, else closed |
| A send the console does not read | 2 s, then the console is dropped |
| Connections | `--max` 200, `--per-ip` 8, `--pending-per-ip` 4 (no AUTH or `B` yet) |
| Connections authenticating | 16 |

A refused connection is closed at once, with no answer. There is no keepalive: a lockstep game notices a dead line by itself.

## Typical sequence

1. Connect (AUTH, then read `0x01`, if the relay has a secret). Send `B`.
2. Read `W` (hall), then `L` frames: show the hall. Ignore the rest.
3. Read `W` then `G`: the game starts. Keep that `W`.
4. Play: send frames, read the others' frames with their sender number. On `Q`, handle the missing console.
5. Close the connection to leave.
