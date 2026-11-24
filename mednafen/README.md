# NetLink modem for Mednafen

Mednafen 1.32.1 reserves the Saturn's NetLink cartridge (`CART_NLMODEM`) without emulating it. `nlmodem.cpp` fills that slot: a
16550 UART on the A-bus, a few Hayes commands, and a bridge to TCP. Whatever number the game dials, the call reaches the host
in `MDFN_NLMODEM`, normally the [relay](../relay/). The UART's speed, FIFOs, overruns and interrupt are modelled, so a game
whose driver would lose bytes on a console loses them here too.

## Build

Unpack the Mednafen 1.32.1 source, patch it, and build it as usual:

    tar -xJf mednafen-1.32.1.tar.xz
    python3 apply_patch.py mednafen
    cd mednafen && ./configure --enable-ss && make -j4

`apply_patch.py` copies `nlmodem.cpp` and `nlmodem.h` and enables the lines Mednafen already has for this cartridge. It
refuses a source that is already patched or of another version.

**Windows**, with MSYS2's MINGW64 shell and its packages SDL2, pkgconf, flac, libsndfile, zlib and zstd:

    python3 apply_patch.py mednafen --msys2
    cd mednafen && ./configure --enable-ss LDFLAGS="-static-libgcc -static-libstdc++" && make -j4

- `--msys2` works around two incompatibilities with that toolchain: its C runtime lacks `mingw_app_type`, and Mednafen refuses
  to start on Windows NT when built without UNICODE.
- Without the static libstdc++, `mednafen.exe` dies at start with "32 bit pseudo relocation ... out of range".
- `mednafen.exe` needs `C:\msys64\mingw64\bin` in its PATH.
- Unpack the source with `tar` rather than copying it: a copy loses the file dates, and `make` then asks for `aclocal`.

## Run

    MDFN_NLMODEM=127.0.0.1:4822 mednafen -ss.cart nlmodem game.cue

Each emulated console needs its own `MEDNAFEN_HOME` (Mednafen locks its folder).

| Variable | Meaning |
|---|---|
| `MDFN_NLMODEM` | `host:port` every dial reaches (default `127.0.0.1:4822`). A number holding Yabause's `*a,b,c,d*port` dials that address instead. |
| `MDFN_NLMODEM_SECRET` | sends the relay's AUTH handshake after dialing, as a DreamPi does |
| `MDFN_NLMODEM_DELAY_MS` | delay of what the line brings, one way, in ms |
| `MDFN_NLMODEM_LINE` | the line's rate in bits per second (default: the UART's speed) |
| `MDFN_NLMODEM_DTE` | the fastest the modem takes from the UART (default 28800; 14400 for a Japanese NetLink) |

Every 10 s of emulation and at each hang-up, stderr gets the bytes in and out, the bytes lost to overruns, and the deepest
fill of the receive FIFO and of the modem's buffer. After a hang-up the modem answers NO CARRIER (14 bytes) to a UART that the
game usually no longer reads: that depth is not a loss.

## Limits

- Dialing blocks the emulator until the TCP connection is up (instant on a LAN; an unreachable host stalls it until TCP gives up).
- Mednafen's own netplay and movies cannot reproduce a game that uses this cartridge: it reads the network.
- Save states keep the UART's registers, not the connection or the buffers.
- No `+++` escape, no line jitter. What the real NetLink's modem does with RTS is not verified.

## Licence

GPL-2.0-or-later, as Mednafen ([COPYING](COPYING)).
