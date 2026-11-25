# Mednafen: the NetLink, the USB cartridge, the serial port

A patch to Mednafen 1.32.1 that gives its Saturn the links of [saturn/](../saturn/), each bridged to TCP:

- **The NetLink modem** (`-ss.cart nlmodem`). Mednafen reserves the cartridge (`CART_NLMODEM`) without emulating it.
  `nlmodem.cpp` fills that slot: a 16550 UART on the A-bus, a few Hayes commands, and a bridge to TCP. Whatever number the
  game dials, the call reaches the host in `MDFN_NLMODEM`, normally the [relay](../relay/).
- **antime's USB dev cartridge** (`-ss.cart usbcart`, `usbcart.cpp`): an FT245R on the A-bus, whose PC side is a TCP port
  that the [bridge](../bridge/) opens.
- **The rear serial port** (`MDFN_SCILINK`, `scilink.cpp`): the master SH-2's SCI. Mednafen has its registers and its
  interrupt code, compiled out; the patch turns them on and times the bytes. Two Mednafens, one waiting and one
  connecting, are two Saturns and a link cable; with the bridge, a Saturn and a PC.

The speeds, buffers, overruns and interrupts are modelled, so a game whose driver would lose bytes on a console loses them
here too.

## Build

The source: [mednafen-1.32.1.tar.xz](https://mednafen.github.io/releases/files/mednafen-1.32.1.tar.xz), SHA256
`de7eb94ab66212ae7758376524368a8ab208234b33796625ca630547dbc83832`. Unpack it, patch it, and build only the Saturn:

    tar -xJf mednafen-1.32.1.tar.xz
    python3 apply_patch.py mednafen
    cd mednafen && ./configure --enable-ss $NOT_SATURN && make -j4

with `NOT_SATURN` the other systems, which take most of the build time and size:

    NOT_SATURN="--disable-apple2 --disable-gb --disable-gba --disable-lynx --disable-md --disable-nes --disable-ngp
      --disable-pce --disable-pcfx --disable-psx --disable-sasplay --disable-sms --disable-snes --disable-ssfplay
      --disable-vb --disable-wswan"

`apply_patch.py` copies the files in and makes the changes its docstring lists. It checks every change before it writes
anything, and refuses a source that is already patched or of another version. With many jobs (`-j8`) the compiler can run out of
memory: keep `-j4` or fewer. `strip src/mednafen` (or `src/mednafen.exe`) takes the executable from about 90 MB to 14.

**Windows**, in MSYS2's MINGW64 shell:

    pacman -S make python mingw-w64-x86_64-gcc mingw-w64-x86_64-SDL2 mingw-w64-x86_64-pkgconf mingw-w64-x86_64-flac \
        mingw-w64-x86_64-libsndfile mingw-w64-x86_64-zlib mingw-w64-x86_64-zstd
    python3 apply_patch.py mednafen --msys2
    cd mednafen && ./configure --enable-ss $NOT_SATURN --disable-nls --disable-alsa --disable-jack \
        LDFLAGS="-static-libgcc -static-libstdc++" && make -j4

- `--msys2` works around two incompatibilities with that toolchain: its C runtime lacks `mingw_app_type`, and Mednafen refuses
  to start on Windows NT when built without UNICODE.
- Without the static libstdc++, `mednafen.exe` dies at start with "32 bit pseudo relocation ... out of range".
- `mednafen.exe` needs `C:\msys64\mingw64\bin` in its PATH.
- Unpack the source with `tar` rather than copying it: a copy loses the file dates, and `make` then asks for `aclocal`.

**macOS** (Apple Silicon), with Homebrew's `sdl2 flac libogg`:

    python3 apply_patch.py mednafen
    cd mednafen && ./configure --enable-ss $NOT_SATURN --disable-pce-fast --disable-snes-faust --disable-nls \
        CPPFLAGS=-I/opt/homebrew/include LDFLAGS=-L/opt/homebrew/lib FLAC_CFLAGS=" " FLAC_LIBS=-lFLAC && make -j4
    sh ../package/bundle_macos.sh src/mednafen OUT

- The flags let `configure` do without pkg-config. `bundle_macos.sh` puts the Homebrew libraries next to the program and
  signs them ad hoc, which Apple Silicon requires.
- Leave `--prefix` at its default: `configure` writes it into the program, so a prefix under your home folder publishes
  your user name.

## Run

    MDFN_NLMODEM=127.0.0.1:4822 mednafen -ss.cart nlmodem game.cue                  # the NetLink, to the relay

    MDFN_USBCART=listen:4831 mednafen -ss.cart usbcart game.cue                      # the USB cartridge, then:
    python3 bridge/serial_bridge.py --relay 127.0.0.1:4822 --port socket://127.0.0.1:4831

    MDFN_SCILINK=listen:4832 mednafen -ss.cart none game.cue                         # the link cable: one console,
    MDFN_SCILINK=127.0.0.1:4832 mednafen -ss.cart none game.cue                      # and the other

    MDFN_SCILINK=listen:4832 mednafen -ss.cart none game.cue                         # the serial port, then:
    python3 bridge/serial_bridge.py --relay 127.0.0.1:4822 --port socket://127.0.0.1:4832

Each emulated console needs its own `MEDNAFEN_HOME` (Mednafen locks its folder). Waiting ends (`listen:PORT`) listen on
127.0.0.1 only: this computer.

| Variable | Meaning |
|---|---|
| `MDFN_NLMODEM` | `host:port` every dial reaches (default `127.0.0.1:4822`). A number holding Yabause's `*a,b,c,d*port` dials that address instead. |
| `MDFN_NLMODEM_SECRET` | sends the relay's AUTH handshake after dialing, as a DreamPi does |
| `MDFN_NLMODEM_DELAY_MS` | delay of what the line brings, one way, in ms |
| `MDFN_NLMODEM_LINE` | the line's rate in bits per second (default: the UART's speed) |
| `MDFN_NLMODEM_DTE` | the fastest the modem takes from the UART (default 28800; 14400 for a Japanese NetLink) |
| `MDFN_USBCART` | the USB cartridge's PC side: `listen:PORT` (the default, `listen:4831`) or `HOST:PORT` |
| `MDFN_SCILINK` | the rear serial port: unset, nothing plugged in (as in Mednafen); `listen:PORT` waits for one connection; `HOST:PORT` connects to it, again every second until it answers |

Every 10 s of emulation and at each hang-up, stderr gets the bytes in and out, the bytes lost to overruns, and the deepest
fill of the receive FIFO and of the modem's buffer. After a hang-up the modem answers NO CARRIER (14 bytes) to a UART that the
game usually no longer reads: that depth is not a loss.

## How the two new ones are built

- **The USB cartridge**: the FIFO at `0x22100001` (0x02100001 on the A-bus), the flags at `0x22200001` (bit 0 set: nothing
  to read; bit 1 set: no room to write), 128 bytes towards the Saturn and 256 towards the PC, the TCP side read and
  written every millisecond of emulation. The SCU reads the A-bus 32 bits at a time, as two 16-bit reads: the cartridge
  answers the first one only, so a byte read takes one byte from the FIFO (antime's page: reads work where the
  address's two low bits are 01). Not modelled: its flash, and the chip's latency timer.
- **The serial port**: a byte lasts its bits times 128 x 4^n x (BRR + 1) CPU cycles (SH7604 manual, table 13.6); the
  transmitter moves TDR to its shift register and sets TDRE (TXI), then TEND; the receiver takes a byte at most every byte
  time and sets RDRF (RXI), ORER when the game had not read the one before (ERI). A flag of SSR clears when written 0
  after it was read 1 (Mednafen's own code cleared it whatever was written). The bytes are timed in the free-running
  timer's update, which Mednafen otherwise runs only at its next compare or overflow, often once a frame: the patch brings
  it to every 1000 cycles at most while the SCI runs. The clocked synchronous mode is timed as the asynchronous one.

## Limits

- Dialing blocks the emulator until the TCP connection is up (instant on a LAN; an unreachable host stalls it until TCP gives up).
- Mednafen's own netplay and movies cannot reproduce a game that uses this cartridge: it reads the network.
- Save states keep the registers (the UART's, the SCI's), not the connections or the buffers.
- No `+++` escape, no line jitter. What the real NetLink's modem does with RTS is not verified.

## Licence

GPL-2.0-or-later, as Mednafen ([COPYING](COPYING)).
