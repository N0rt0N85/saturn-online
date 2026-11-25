#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 the Aguzzino team.
"""serial_bridge.py: a PC's bridge between one Saturn and the relay, for the links that reach a PC without a modem.

  - antime's USB dev cartridge (saturn/nlusb.c, nl_usbcart): --port auto, the default, finds it and waits for it:
      * through libusb, as SatLink does: the libusb-win32 driver that Zadig installs for the chip (0403:6001), and no
        COM port then. Needs pyusb (pip install pyusb). The bridge sets the chip's latency timer itself (2 ms);
      * or as a serial port, under FTDI's own driver (Windows COMn, Linux /dev/ttyUSBn, macOS /dev/cu.usbserial-*).
    A PC's own serial port ("Communications Port (COM1)") is never the cartridge: auto takes FTDI chips only. Close
    SatLink, or any tool that holds the cartridge, first. --port usb: libusb only.
  - the Saturn's rear serial port (saturn/nlserial.c, nl_serial) through a USB serial adapter: --port COM5 --baud N,
    N the console's nl_baud (52489 in the 320 modes, 55930 in the 352 ones, with NL_SCI_BRR 3). Not standard rates: the
    adapter must take any (a CP2102N or an FTDI does); a PC's own port takes 115200 / n only.
  - an emulator: Mednafen with this kit's patch waits for the bridge, --port socket://127.0.0.1:PORT.

The call (saturn/nlpipe.c; PROTOCOL.md, "Through a PC bridge"): the console sends "AGZCALL1"; the bridge answers "AGZw" at
once, joins the relay (b"AUTH", a length byte and the secret, then the relay's 0x01, when RELAY_SECRET is set) and answers
"AGZo": from the next byte on, the line carries the relay's frames both ways, untouched. Or "AGZu" (the relay cannot be
reached), "AGZr" (it refused the secret). The line's end, either way: a frame of type 0 and length 0. The bridge sends it
when the relay closes; the console sends it when it hangs up, and the bridge then leaves the relay, which tells the others
('Q'). A new "AGZCALL1" also ends the call before it (the console was reset). A silent console is never hung up on (a
game's load can be silent for many seconds). The cartridge or the port gone (unplugged, the Saturn off) also leaves the
relay; the bridge then waits for it again.

Usage:  python3 serial_bridge.py --relay HOST:PORT [--port auto|usb|COM5|socket://HOST:PORT] [--baud 52489]
(Windows: py serial_bridge.py ...). The relay's secret, if it has one: the environment variable RELAY_SECRET.
Needs pyserial for a serial port (pip install pyserial), pyusb for the cartridge through libusb; nothing for socket://.
"""
import argparse
import os
import queue
import select
import socket
import sys
import threading
import time

try:
    import serial
    from serial.tools.list_ports import comports
except ImportError:
    serial = None

    def comports():
        return []

CALL = b"AGZCALL1"
END = b"\x00\x00"
FTDI_VID, FT245R_PID = 0x0403, 0x6001   # the FT245R's own ids, which the cartridge keeps


def say(m):
    print(time.strftime("%H:%M:%S") + " serial_bridge: " + m, flush=True)


class Lost(Exception):
    """The line to the Saturn went away: the port, the cartridge, or the emulator."""


# ---- the lines to a Saturn: read() gives what came (b"" after a short wait), write() sends it all, close() ----------

class SerialLine:
    """A serial port: a USB serial adapter on the rear port, or the cartridge under FTDI's driver."""

    def __init__(self, port, baud):
        self.name = port
        self.p = serial.Serial(port, baud, bytesize=8, parity="N", stopbits=1, timeout=0.05)
        latency(port)

    def read(self):
        """At once what came; 50 ms only when nothing did (a read of n waits for n bytes, or for the timeout)."""
        try:
            d = self.p.read(1)
            n = self.p.in_waiting if d else 0
            return d + self.p.read(n) if n else d
        except (serial.SerialException, OSError) as e:
            raise Lost(e)

    def write(self, d):
        try:
            self.p.write(d)
        except (serial.SerialException, OSError) as e:
            raise Lost(e)

    def close(self):
        try:
            self.p.close()
        except Exception:
            pass


class SocketLine:
    """An emulator's port over TCP (socket://HOST:PORT): the emulator listens, the bridge connects. (Not pyserial's
    socket://, whose in_waiting says 0 or 1, and whose read drops what it had when the other end closes.)"""

    def __init__(self, url):
        self.name = url
        host, port = url[len("socket://"):].rsplit(":", 1)
        self.s = socket.create_connection((host.strip("[]"), int(port)), timeout=5)
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.s.settimeout(None)

    def read(self):
        try:
            if not select.select([self.s], [], [], 0.05)[0]:
                return b""
            d = self.s.recv(4096)
        except OSError as e:
            raise Lost(e)
        if not d:
            raise Lost("the emulator closed the connection")
        return d

    def write(self, d):
        try:
            self.s.sendall(d)
        except OSError as e:
            raise Lost(e)

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


class UsbCart:
    """The FT245R through libusb, by FTDI's protocol as libftdi speaks it: vendor requests set the chip; endpoint 0x02
    out, 0x81 in, where every packet of up to 64 bytes starts with 2 status bytes. One packet a transfer both ways, so a
    timeout never cuts one: an OUT packet the chip has no room for (its buffer full: the Saturn is not reading) is
    refused whole and sent again. One transfer at a time (a lock): the chip answers an IN within its latency timer, even
    with nothing to say. A packet waiting to go out goes before the next IN: Python's locks are not fair, and the reading
    loop, which takes the lock again as soon as it lets it go, kept the writer out (bytes to the Saturn trickled).
    (XL2's ztlink_pc.py drives it the same way.)"""

    def __init__(self, usb, dev):
        self.usb, self.dev, self.lock, self.waiting = usb, dev, threading.Lock(), False
        self.name = "the USB cartridge (libusb)"
        try:
            if dev.is_kernel_driver_active(0):
                dev.detach_kernel_driver(0)     # Linux: ftdi_sio holds it
        except (NotImplementedError, usb.core.USBError):
            pass
        dev.set_configuration()
        c = dev.ctrl_transfer
        c(0x40, 0x00, 0, 1)                     # reset
        c(0x40, 0x00, 1, 1)                     # purge what the chip holds from the Saturn
        c(0x40, 0x00, 2, 1)                     # and for it
        c(0x40, 0x09, 2, 1)                     # latency timer 2 ms
        c(0x40, 0x0B, 0, 1)                     # bit mode off: the FIFO (a tool may have left another mode)
        say("latency timer 2 ms")

    def timeout(self, e):
        return isinstance(e, getattr(self.usb.core, "USBTimeoutError", ())) or "timeout" in str(e).lower() \
            or getattr(e, "errno", None) in (110, 116, 10060)

    def read(self):
        while self.waiting:                     # a packet waits for the lock: it goes first
            time.sleep(0.0005)
        with self.lock:
            try:
                p = bytes(self.dev.read(0x81, 64, timeout=50))
            except self.usb.core.USBError as e:
                if self.timeout(e):
                    return b""
                raise Lost(e)
        return p[2:]

    def write(self, d):
        i = 0
        while i < len(d):
            self.waiting = True
            with self.lock:
                self.waiting = False
                try:
                    i += self.dev.write(0x02, d[i:i + 64], timeout=20)
                    continue
                except self.usb.core.USBError as e:
                    if not self.timeout(e):
                        raise Lost(e)
            time.sleep(0.002)                   # the chip is full: reads go on meanwhile

    def close(self):
        try:
            self.usb.util.dispose_resources(self.dev)
        except Exception:
            pass


def usb_cart():
    """The cartridge through libusb, or None and why."""
    try:
        import usb.core
        import usb.util
        import usb.backend.libusb0
        import usb.backend.libusb1
    except ImportError:
        return None, "pyusb is missing (pip install pyusb): libusb not tried"
    backends = [usb.backend.libusb1.get_backend(), usb.backend.libusb0.get_backend()]
    if os.name == "nt":                         # Zadig's libusb-win32 puts libusb0.dll in System32
        dll = os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "libusb0.dll")
        if os.path.exists(dll):
            backends.append(usb.backend.libusb0.get_backend(find_library=lambda x: dll))
    why = "no libusb (Windows: the libusb-win32 driver, installed with Zadig, brings it)"
    for be in [b for b in backends if b]:
        try:
            dev = usb.core.find(idVendor=FTDI_VID, idProduct=FT245R_PID, backend=be)
        except usb.core.USBError as e:
            why = "libusb: %s" % e
            continue
        if dev is None:
            why = "libusb sees no FT245R (0403:6001)"
            continue
        try:
            return UsbCart(usb, dev), ""
        except Exception as e:                  # whatever it is, the next way is tried
            why = "libusb sees the chip but cannot open it (%s): another program holds it, or its driver is FTDI's" % e
    return None, why


def ftdi_ports():
    """Serial ports on an FTDI chip, an FT245R's first."""
    ps = [c for c in comports() if c.vid == FTDI_VID]
    return sorted(ps, key=lambda c: "245" not in ("%s %s" % (c.product or "", c.description or "")))


def latency(port):
    """An FTDI chip holds what the console sends for up to its latency timer, 16 ms by default: 1 ms where we may."""
    p = "/sys/bus/usb-serial/devices/%s/latency_timer" % os.path.basename(os.path.realpath(port))
    if os.path.exists(p):
        try:
            if open(p).read().strip() != "1":
                with open(p, "w") as f:
                    f.write("1")
            say("latency timer %s ms" % open(p).read().strip())
        except OSError:
            say("latency timer NOT set: echo 1 | sudo tee %s" % p)
        return
    if any(c.device == port and c.vid == FTDI_VID for c in comports()):
        say("an FTDI chip: set its latency timer to 1 ms (bridge/README.md)")


def open_line(a):
    """The line to the Saturn. Waits for the cartridge (auto, usb), the port, or the emulator to be there."""
    told = None
    while True:
        why = []
        if a.port.startswith("socket://"):
            try:
                return SocketLine(a.port)
            except (OSError, ValueError) as e:
                note = "%s: %s; waiting..." % (a.port, e)
        elif a.port in ("auto", "usb"):
            if a.port == "auto" and serial:
                for c in ftdi_ports():
                    try:
                        return SerialLine(c.device, 115200)          # a FIFO: the rate means nothing to it
                    except (serial.SerialException, OSError) as e:
                        why.append("%s: %s" % (c.device, e))
            line, w = usb_cart()
            if line:
                return line
            why.append(w)
            other = ["%s (%s)" % (c.device, c.description) for c in comports() if c.vid != FTDI_VID]
            if other:
                why.append("not the cartridge, no FTDI chip on them: " + ", ".join(other))
            note = "no cartridge yet: " + "; ".join(why) + ". In the Saturn, the Saturn on, its USB cable in? Waiting..."
        else:
            if not serial:
                sys.exit("serial_bridge: pyserial is missing (pip install pyserial)")
            try:
                return SerialLine(a.port, a.baud)
            except (serial.SerialException, OSError) as e:
                if a.port not in [c.device for c in comports()]:
                    note = "%s is not there (%s); waiting..." % (a.port, e)
                else:
                    sys.exit("serial_bridge: %s refuses %d bit/s or its settings (%s). A PC's own serial port takes "
                             "115200 / n only; the Saturn's serial port needs an adapter that takes any rate (a CP2102N, "
                             "an FTDI). The USB cartridge needs no --port." % (a.port, a.baud, e))
        if note != told:
            say(note)
            told = note
        time.sleep(2)


# ---- the relay ------------------------------------------------------------------------------------------------------

def join(relay, secret):
    """The relay's socket and b"o"; or None and b"u" (unreachable) or b"r" (refused)."""
    host, port = relay.rsplit(":", 1)
    try:
        s = socket.create_connection((host.strip("[]"), int(port)), timeout=10)
    except (OSError, ValueError) as e:
        say("relay unreachable (%s)" % e)
        return None, b"u"
    s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    if secret:
        try:
            s.sendall(b"AUTH" + bytes([len(secret)]) + secret)
            s.settimeout(5)
            ok = s.recv(1) == b"\x01"
        except OSError:
            ok = False
        if not ok:
            s.close()
            say("the relay refused the secret")
            return None, b"r"
    s.settimeout(None)
    return s, b"o"


class Console:
    """The one writer to the line, in order: the bridge's answers and the relay's bytes. A call's bytes are dropped once it
    ended, so a console that hung up never reads a late byte of the relay before its next answer. Writes wait while the
    console does not read (USB's flow control): nothing is lost. The line gone: lost is set and the writer stops."""

    def __init__(self, line):
        self.line, self.q, self.call, self.lost, self.done = line, queue.Queue(), 0, None, False
        threading.Thread(target=self.run, daemon=True).start()

    def send(self, d, call):
        self.q.put((call, d))

    def run(self):
        while not self.done:
            try:
                call, d = self.q.get(timeout=0.5)
            except queue.Empty:
                continue
            if call == self.call and not self.lost:
                try:
                    self.line.write(d)
                except Lost as e:
                    self.lost = e

    def read(self):
        if self.lost:
            raise Lost(self.lost)
        return self.line.read()


class Frames:
    """The console's frames, [type][length][payload]: its line's end (type 0, length 0) is kept from the relay."""

    def __init__(self):
        self.at, self.type, self.left, self.last = 0, 0, 0, time.time()

    def feed(self, d):
        out = bytearray()
        self.last = time.time()
        for b in d:
            if self.at == 0:
                self.type, self.at = b, 1
                if b:
                    out.append(b)
            elif self.at == 1:
                self.left = b
                self.at = 2 if b else 0
                if self.type:
                    out.append(b)
                elif not b:
                    return bytes(out), True
            else:
                self.left -= 1
                if not self.left:
                    self.at = 0
                if self.type:
                    out.append(b)
        return bytes(out), False

    def idle(self):
        if self.at and time.time() - self.last > 2:
            self.at = 0                 # a frame cut for 2 s: the console was reset in its middle


def relay_reader(s, con, call, ended):
    try:
        while True:
            d = s.recv(4096)
            if not d:
                break
            con.send(d, call)
    except OSError:
        pass
    if not ended.is_set():
        ended.set()
        con.send(END, call)
        say("the relay closed the line")


def carry(con, s, call):
    """One call's bytes both ways, until the console hangs up or calls again, the relay closes, or the line is lost. The
    relay's socket is always closed here, gently, whatever happens. Returns what the console sent last (a new call)."""
    ended = threading.Event()
    reader = threading.Thread(target=relay_reader, args=(s, con, call, ended), daemon=True)
    reader.start()
    fr, n, lost, w = Frames(), 0, False, b""
    try:
        while not ended.is_set():
            d = con.read()
            if not d:
                fr.idle()
                continue
            w = (w + d)[-16:]
            if CALL in w:
                say("the Saturn calls again: the call before ends")
                return CALL                 # served at the next turn
            out, hung = fr.feed(d)
            if out:
                try:
                    s.sendall(out)
                    n += len(out)
                except OSError:
                    say("relay lost while sending")
                    lost = True
                    break
            if hung:
                say("the Saturn hung up")
                break
        return b""
    finally:
        if not ended.is_set():
            ended.set()
            if lost:
                con.send(END, call)         # the console learns the line is gone
        try:
            # half-close, then let the reader see the relay's end: closing with unread bytes would send a reset, and
            # the relay could lose what the console sent last. The others then read 'Q'
            s.shutdown(socket.SHUT_WR)
            reader.join(2)
            s.close()
        except OSError:
            pass
        say("%d bytes from the Saturn to the relay" % n)


def serve(line, a, secret):
    """The calls of one Saturn, until its line is lost."""
    con = Console(line)
    say("%s, relay %s: waiting for the Saturn's call (Ctrl+C to stop)" % (line.name, a.relay))
    w = b""
    try:
        while True:
            while CALL not in w:
                w = (w + con.read())[-16:]
            w = b""
            con.call += 1
            call = con.call
            con.send(b"AGZw", call)
            say("the Saturn calls")
            s, r = join(a.relay, secret)
            if not s:
                con.send(b"AGZ" + r, call)
                continue
            t = time.time()
            while time.time() - t < 0.1:    # what the console sent before it heard "AGZw" (its calls again): not the relay's
                if con.read():
                    t = time.time()
            con.send(b"AGZo", call)
            say("relay joined: the game's bytes pass")
            w = carry(con, s, call)
    finally:
        con.done = True


def main(argv=None):
    ap = argparse.ArgumentParser(description="A PC's bridge between a Saturn (USB dev cartridge, serial port, emulator) "
                                             "and a saturn-online relay.")
    ap.add_argument("--port", default="auto",
                    help="auto (the default: the USB cartridge, found and waited for), usb (libusb only), a serial port "
                         "(COM5, /dev/ttyUSB0: the rear serial port's adapter), or socket://HOST:PORT (an emulator)")
    ap.add_argument("--relay", required=True, help="the relay, HOST:PORT")
    ap.add_argument("--baud", type=int, default=52489, help="a serial port's rate: the console's nl_baud")
    a = ap.parse_args(argv)
    secret = os.environ.get("RELAY_SECRET", "").encode("utf-8")
    if len(secret) > 255:
        sys.exit("serial_bridge: the secret is 255 bytes at most")
    while True:
        line = open_line(a)
        try:
            serve(line, a, secret)
        except Lost as e:
            say("%s lost (%s): waiting for it again" % (line.name, e))
        line.close()
        time.sleep(1)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
