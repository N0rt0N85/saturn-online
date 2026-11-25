# PC bridge

`serial_bridge.py` joins one Saturn to the [relay](../relay/) when the Saturn has no modem but a wire to a PC:

| The Saturn's link | On the PC | `--port` |
|---|---|---|
| antime's USB dev cartridge (`nl_usbcart`) | the cartridge, through libusb or FTDI's driver | `auto` (the default) |
| the rear serial port (`nl_serial`) | a USB serial adapter | the adapter's port, with `--baud` |
| an emulator (Mednafen with [this kit's patch](../mednafen/)) | the emulator's TCP port | `socket://127.0.0.1:PORT` |

One file, Python 3.8 or later. MIT licence. The console side is [saturn/nlpipe.c](../saturn/nlpipe.c), the protocol
[PROTOCOL.md](../PROTOCOL.md#through-a-pc-bridge). Aguzzino's discs speak the same protocol.

## Run it

    python3 serial_bridge.py --relay HOST:PORT                                # the USB cartridge
    python3 serial_bridge.py --relay HOST:PORT --port COM5 --baud 52489       # the serial port, through an adapter
    python3 serial_bridge.py --relay 127.0.0.1:4822 --port socket://127.0.0.1:4831   # Mednafen's USB cartridge

Windows: `py` instead of `python3`. The relay's secret, if it has one, goes in the environment variable `RELAY_SECRET`. The
bridge waits for the Saturn, serves its calls one after the other, and waits again if the cartridge or the port goes
away: start it once and leave it.

## The USB cartridge

`--port auto` finds the cartridge (an FTDI FT245R, `0403:6001`) whichever driver Windows gives it:

- **libusb**, as SatLink does: the libusb-win32 driver that [Zadig](https://zadig.akeo.ie/) installs for the chip. There is
  no COM port then. The bridge needs pyusb (`pip install pyusb`) and sets the chip itself.
- **FTDI's own driver**: the cartridge is a COM port (`/dev/ttyUSB0` on Linux, `/dev/cu.usbserial-*` on macOS). The bridge
  needs pyserial (`pip install pyserial`). Set the port's latency timer to 1 ms, or every frame from the Saturn waits up to
  16 ms: Windows, Device Manager, the port, Properties, Port Settings, Advanced, Latency Timer. On Linux the bridge sets it
  when it may.

A PC's own serial port ("Communications Port (COM1)") is never the cartridge: `auto` only takes FTDI chips. Close SatLink,
or any tool that holds the cartridge, first. `--port usb` tries libusb only.

## The serial port

The Saturn's rear port runs at `nl_baud`: 52489 bit/s in the 320 and 640 modes, 55930 in the 352 and 704 modes (with
`NL_SCI_BRR` 3). These are not standard rates: the adapter must take any rate (a CP2102N or an FTDI does). A PC's own serial
port takes 115200 / n only, and Windows refuses the rest. The Saturn's output reaches nearly 5 V: a 3.3 V adapter's RX must
take it. Which pins of the rear connector carry what is in [saturn/README.md](../saturn/README.md#the-link-cable-and-the-serial-port).

## Tests

    python3 test_bridge.py

They play the console's side of the call against the real relay, through `socket://`, and through `test_usb/usb`, a
stand-in for pyusb that behaves as the cartridge's chip (status bytes, refused packets, the cartridge pulled out).
