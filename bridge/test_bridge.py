#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests for serial_bridge.py.  Run: python3 test_bridge.py   (needs pyserial)

Each test starts a relay (relay/relay.py) and the bridge as subprocesses. The "Saturn" is a TCP server the bridge reaches
as an emulator's port (--port socket://...), or through test_usb/usb, a stand-in for pyusb that plays the USB cartridge's
FT245R (--port usb). The test speaks the console's side of the call byte by byte. Nothing leaves 127.0.0.1.
"""
import os
import socket
import subprocess
import sys
import threading
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "relay"))
from test_relay import RelayProc, Console, free_port, v2      # noqa: E402

BRIDGE = os.path.join(HERE, "serial_bridge.py")


class Saturn:
    """The console's end of the bridge's "serial port"."""

    def __init__(self):
        self.srv = socket.socket()
        self.srv.bind(("127.0.0.1", 0))
        self.srv.listen(1)
        self.port = self.srv.getsockname()[1]
        self.s, self.buf = None, b""

    def wait(self, timeout=10):
        self.srv.settimeout(timeout)
        self.s, _ = self.srv.accept()
        self.s.settimeout(0.05)

    def send(self, d):
        self.s.sendall(d)

    def read_until(self, pred, timeout=5.0):
        end = time.time() + timeout
        while time.time() < end and not pred(self.buf):
            try:
                d = self.s.recv(4096)
                if not d:
                    break
                self.buf += d
            except socket.timeout:
                pass
        return pred(self.buf)

    def close(self):
        for s in (self.s, self.srv):
            if s:
                s.close()


class Case(unittest.TestCase):
    def setUp(self):
        self.procs, self.socks = [], []

    def tearDown(self):
        for s in self.socks:
            s.close()
        for p in self.procs:
            if isinstance(p, RelayProc):
                p.stop()
            elif p.poll() is None:
                p.terminate()
                p.wait(5)
        if getattr(self, "out", None):
            self.out.close()
            os.remove(self.out.name)

    def bridge(self, relay_port, secret=None, usb=False):
        sat = Saturn()
        self.socks.append(sat)
        env = {k: v for k, v in os.environ.items() if k != "RELAY_SECRET"}
        if secret is not None:
            env["RELAY_SECRET"] = secret
        port = "socket://127.0.0.1:%d" % sat.port
        if usb:
            port = "usb"
            env["PYTHONPATH"] = os.path.join(HERE, "test_usb")
            env["SHIM_SATURN_PORT"] = str(sat.port)
        self.out = open(os.path.join(HERE, "test_bridge.out"), "w+")
        p = subprocess.Popen([sys.executable, "-u", BRIDGE, "--port", port, "--relay", "127.0.0.1:%d" % relay_port],
                             stdout=self.out, stderr=subprocess.STDOUT, env=env)
        self.procs.append(p)
        sat.wait()
        return sat

    def said(self):
        self.out.flush()
        self.out.seek(0)
        return self.out.read()

    def relay(self, *args, **kw):
        r = RelayProc(*args, **kw)
        self.procs.append(r)
        return r

    def call(self, sat, answer=b"AGZo"):
        """As a console calls: "AGZCALL1" every second until "AGZw", then the answer (15 s at most)."""
        for _ in range(5):
            sat.send(b"AGZCALL1")
            if sat.read_until(lambda b: b"AGZw" in b, 1.0):
                break
        self.assertTrue(sat.read_until(lambda b: answer in b, 15), sat.buf)
        sat.buf = sat.buf[sat.buf.index(answer) + 4:]

    def game(self, r, sat, secret=None):
        """The bridged console and a console on the relay in one game."""
        self.call(sat)
        sat.send(b"B" + bytes([len(v2())]) + v2())
        other = Console(r.port, v2(), secret=secret)
        self.socks.append(other)
        self.assertTrue(other.until(lambda c: c.has("G")))
        self.assertTrue(sat.read_until(lambda b: b"G\x01\x02" in b), sat.buf)
        self.me = sat.buf[sat.buf.rindex(b"G\x01\x02") - 2]               # the number in the start's 'W'
        sat.buf = b""
        return other

    def test_call_and_frames_both_ways(self):
        r = self.relay()
        sat = self.bridge(r.port)
        other = self.game(r, sat)
        sat.send(b"I\x03abc")
        self.assertTrue(other.until(lambda c: c.has("I", bytes([self.me]) + b"abc")))
        other.send("I", b"xy")
        self.assertTrue(sat.read_until(lambda b: b"I\x03" + bytes([1 - self.me]) + b"xy" in b), sat.buf)

    def test_console_hangs_up(self):
        r = self.relay()
        sat = self.bridge(r.port)
        other = self.game(r, sat)
        sat.send(b"I\x01z\x00\x00")                                  # a last frame, then the line's end
        self.assertTrue(other.until(lambda c: c.has("Q", bytes([self.me]))))
        self.assertTrue(other.has("I", bytes([self.me]) + b"z"))     # sent before the line's end, so before the 'Q'

    def test_relay_closes(self):
        r = self.relay()
        sat = self.bridge(r.port)
        self.game(r, sat)
        r.stop()
        self.assertTrue(sat.read_until(lambda b: b.endswith(b"\x00\x00")), sat.buf)

    def test_relay_unreachable(self):
        sat = self.bridge(free_port())
        self.call(sat, b"AGZu")

    def test_wrong_secret(self):
        r = self.relay("--secret", "right")
        sat = self.bridge(r.port, secret="wrong")
        self.call(sat, b"AGZr")

    def test_right_secret(self):
        r = self.relay("--secret", "right")
        sat = self.bridge(r.port, secret="right")
        self.game(r, sat, secret=b"right")

    def test_new_call_ends_the_one_before(self):
        r = self.relay()
        sat = self.bridge(r.port)
        other = self.game(r, sat)
        sat.send(b"AGZCALL1")                                         # the console was reset and calls again
        self.assertTrue(other.until(lambda c: c.has("Q")))
        self.assertTrue(sat.read_until(lambda b: b"AGZo" in b), sat.buf)


    # ---- the USB cartridge through libusb (test_usb/usb plays the FT245R) ----

    def test_usb_call_and_frames(self):
        r = self.relay()
        sat = self.bridge(r.port, usb=True)
        other = self.game(r, sat)
        sat.send(b"Iabc")
        self.assertTrue(other.until(lambda c: c.has("I", bytes([self.me]) + b"abc")))
        other.send("I", b"xy")
        self.assertTrue(sat.read_until(lambda b: b"I" + bytes([1 - self.me]) + b"xy" in b), sat.buf)
        self.assertIn("SHIM ctrl 40 09 2 1", self.said())                   # the chip's latency timer, 2 ms

    def test_usb_refused_packets_sent_again(self):
        r = self.relay()
        sat = self.bridge(r.port, usb=True)
        other = self.game(r, sat)
        for i in range(40):                                                 # every third OUT packet is refused whole
            other.send("I", bytes([i]) * 20)
        want = b"".join(b"I" + bytes([1 - self.me]) + bytes([i]) * 20 for i in range(40))
        self.assertTrue(sat.read_until(lambda b: want in b, 10), len(sat.buf))

    def test_usb_unplugged_leaves_the_relay(self):
        r = self.relay()
        sat = self.bridge(r.port, usb=True)
        other = self.game(r, sat)
        sat.s.close()                                                       # the cartridge gone
        self.assertTrue(other.until(lambda c: c.has("Q", bytes([self.me])), 6))
        self.assertIn("lost", self.said())

    def test_auto_takes_ftdi_ports_only(self):
        sys.path.insert(0, HERE)
        import serial_bridge

        class P:
            def __init__(self, device, vid, product=""):
                self.device, self.vid, self.product, self.description = device, vid, product, device
        was = serial_bridge.comports
        serial_bridge.comports = lambda: [P("COM1", None), P("COM7", 0x0403, "FT232R"), P("COM9", 0x0403, "FT245R")]
        try:
            self.assertEqual([c.device for c in serial_bridge.ftdi_ports()], ["COM9", "COM7"])   # never COM1
        finally:
            serial_bridge.comports = was


if __name__ == "__main__":
    unittest.main(verbosity=2)
