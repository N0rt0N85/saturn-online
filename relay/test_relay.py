#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 the Aguzzino team.
"""Tests for relay.py.  Run: python3 test_relay.py   (or: python3 -m unittest -v test_relay)

Each test starts its own relay as a subprocess on 127.0.0.1 and a free port, talks to it with fake consoles, and stops it.
Nothing is bound to 0.0.0.0 and nothing leaves the machine.
"""
import os
import select
import socket
import subprocess
import sys
import threading
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
RELAY = os.path.join(HERE, "relay.py")
HOST = "127.0.0.1"


def free_port():
    s = socket.socket()
    s.bind((HOST, 0))
    port = s.getsockname()[1]
    s.close()
    return port


class RelayProc:
    """A relay subprocess; a thread collects its log lines."""

    def __init__(self, *args, env=None):
        self.port = free_port()
        e = {k: v for k, v in os.environ.items() if k != "RELAY_SECRET"}
        e.update(env or {})
        self.p = subprocess.Popen([sys.executable, "-u", RELAY, "--host", HOST, "--port", str(self.port)] + list(args),
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=e)
        self.lines = []
        self.up = threading.Event()
        self.t = threading.Thread(target=self._read, daemon=True)
        self.t.start()
        if not self.up.wait(10):
            self.stop()
            raise RuntimeError("relay did not start: %r" % self.lines)

    def _read(self):
        for raw in self.p.stdout:
            self.lines.append(raw.decode("utf-8", "replace").rstrip())
            if "listening" in self.lines[-1]:
                self.up.set()

    def log(self):
        return "\n".join(self.lines)

    def count(self, text, at_least, timeout=2.0):
        """Log lines holding text, once there are at_least of them or after timeout: the log comes in by a thread."""
        end = time.time() + timeout
        while sum(text in l for l in self.lines) < at_least and time.time() < end:
            time.sleep(0.02)
        return sum(text in l for l in self.lines)

    def stop(self):
        if self.p.poll() is None:
            self.p.terminate()
            try:
                self.p.wait(5)
            except subprocess.TimeoutExpired:
                self.p.kill()
                self.p.wait(5)
        self.t.join(2)
        self.p.stdout.close()


class Console:
    """A fake console. `seen` lists every frame received, then ("CLOSED", b"") when the relay closed the connection."""

    def __init__(self, port, hello=None, secret=None, raw=b"", host=HOST, rcvbuf=0):
        if rcvbuf:                                                        # a small buffer fills fast (a console that stops reading)
            self.s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            self.s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, rcvbuf)
            self.s.settimeout(5)
            self.s.connect((host, port))
        else:
            self.s = socket.create_connection((host, port), timeout=5)
        self.buf, self.seen, self.accepted = b"", [], None
        if raw:
            self.s.sendall(raw)
        if secret is not None:
            self.s.sendall(b"AUTH" + bytes([len(secret)]) + secret)
            try:
                self.accepted = self.s.recv(1) == b"\x01"
            except OSError:
                self.accepted = False
        if hello is not None:
            self.send("B", hello)

    def pump(self, duration=0.3):
        end, closed = time.time() + duration, False
        self.s.settimeout(0.05)
        while time.time() < end and not closed:
            try:
                d = self.s.recv(4096)
                closed = not d
                self.buf += d
            except socket.timeout:
                pass
            except OSError:
                closed = True
        while len(self.buf) >= 2 and len(self.buf) >= 2 + self.buf[1]:
            self.seen.append((chr(self.buf[0]), self.buf[2:2 + self.buf[1]]))
            self.buf = self.buf[2 + self.buf[1]:]
        if closed:
            self.seen.append(("CLOSED", b""))

    def until(self, pred, timeout=4.0):
        end = time.time() + timeout
        while time.time() < end:
            self.pump(0.1)
            if pred(self):
                return True
        return pred(self)

    def last(self, t):
        x = [c for k, c in self.seen if k == t]
        return x[-1] if x else None

    def has(self, t, payload=None):
        return any(k == t and (payload is None or c == payload) for k, c in self.seen)

    def closed(self):
        return self.has("CLOSED")

    def send(self, t, payload):
        self.s.sendall(bytes([ord(t), len(payload)]) + payload)

    def close(self):
        self.s.close()


def v1(bot=0, delay=2, nid=b"E1"):
    return bytes([1, bot, delay]) + nid


def v2(flags=0, delay=2, mn=2, mx=2, gid=b"G1"):
    return bytes([2, flags, delay, mn, mx]) + gid


def v3(flags=0, delay=0, mn=2, mx=2, dmax=15, step=17, gid=b"G3"):
    return bytes([3, flags, delay, mn, mx, dmax, step]) + gid


class Base(unittest.TestCase):
    def setUp(self):
        self.relays, self.consoles = [], []

    def tearDown(self):
        for c in self.consoles:
            c.close()
        for r in self.relays:
            r.stop()

    def relay(self, *args, **kw):
        self.relays.append(RelayProc(*args, **kw))
        return self.relays[-1]

    def con(self, r, hello=None, **kw):
        self.consoles.append(Console(r.port, hello, **kw))
        return self.consoles[-1]

    def cons(self, r, *hellos, gap=0.0):
        out = []
        for h in hellos:
            out.append(self.con(r, h))
            time.sleep(gap)
        return out

    def started(self, *cs, n=None, timeout=5.0):
        """Every console got its 'G' (with n players, when given)."""
        for c in cs:
            self.assertTrue(c.until(lambda x: x.has("G"), timeout), c.seen)
            if n is not None:
                self.assertEqual(c.last("G"), bytes([n]))

    def not_started(self, *cs, t=1.0):
        """Listen to the consoles for t seconds in all: none gets a 'G'."""
        for c in cs:
            c.pump(t / len(cs))
            self.assertFalse(c.has("G"), c.seen)


class Protocol1(Base):
    def test_start_forward_and_leave(self):
        r = self.relay("--players", "3")
        cs = self.cons(r, v1(), v1(), v1())
        self.started(*cs, n=3)
        self.assertEqual([c.last("W") for c in cs], [bytes([k, 3]) for k in range(3)])   # the start's W: number, players
        cs[0].send("I", b"\x00\x05abc")
        self.assertTrue(cs[1].until(lambda c: c.has("I")) and cs[2].until(lambda c: c.has("I")))
        self.assertEqual(cs[1].last("I"), b"\x00\x00\x05abc")            # the sender number goes before the payload
        self.assertFalse(cs[0].has("I"))                                  # never echoed
        cs[1].close()
        for c in (cs[0], cs[2]):
            self.assertTrue(c.until(lambda x: x.has("Q")))
            self.assertEqual(c.last("Q"), bytes([1]))
        cs[0].send("I", b"x")                                             # the game goes on with the others
        self.assertTrue(cs[2].until(lambda c: c.has("I", b"\x00x")))
        cs[2].close()
        self.assertTrue(cs[0].until(lambda c: c.has("Q", bytes([2]))))

    def test_hall_frames_never_forwarded_and_late_comer_waits(self):
        r = self.relay()
        a = self.con(r, v1())
        self.assertTrue(a.until(lambda c: c.has("W")))
        a.send("I", b"hall")                                              # sent in the hall: ignored
        time.sleep(0.3)
        b = self.con(r, v1())
        self.started(a, b)
        late = self.con(r, v1())
        self.assertTrue(late.until(lambda c: c.has("W")))
        a.send("I", b"zz")
        self.assertTrue(b.until(lambda c: c.has("I", b"\x00zz")))
        self.assertFalse(b.has("I", b"\x00hall"))
        self.not_started(late)
        self.assertFalse(late.has("I"))                                   # nothing of the running game reaches the hall

    def test_255_byte_payload_dropped_relay_keeps_serving(self):
        r = self.relay()
        a, b = self.cons(r, v1(), v1())
        self.started(a, b)
        a.send("I", b"x" * 255)                                           # 254 is the most the relay can forward
        a.send("I", b"x" * 255)
        a.send("I", b"y" * 254)
        a.send("I", b"ok")
        self.assertTrue(b.until(lambda c: c.has("I", b"\x00ok")))
        self.assertTrue(b.has("I", b"\x00" + b"y" * 254))
        self.assertFalse(any(k == "I" and c[1:2] == b"x" for k, c in b.seen))
        self.assertEqual(r.count("254 at most", 1), 1)                   # one log line per game
        self.assertIsNone(r.p.poll())
        c = self.con(r, v1())
        self.assertTrue(c.until(lambda x: x.has("W")))

    def test_provisional_number_when_taken(self):
        r = self.relay("--start", "30")
        b0, b1, h = self.cons(r, v1(bot=1), v1(bot=1), v1())             # bots fill the numbers without starting
        self.assertTrue(all(c.until(lambda x: x.has("W")) for c in (b0, b1, h)))
        self.assertEqual([b0.last("W"), b1.last("W"), h.last("W")], [bytes([0, 2]), bytes([1, 2]), bytes([1, 2])])


class Protocol2(Base):
    def test_min2_max2_third_waits(self):
        r = self.relay()
        a, b, c = self.cons(r, v2(), v2(), v2())
        self.started(a, b, n=2)
        self.assertEqual((a.last("W"), b.last("W")), (bytes([0, 2]), bytes([1, 2])))
        self.assertTrue(c.until(lambda x: x.has("W")))
        self.not_started(c)
        d = self.con(r, v2())
        self.started(c, d, n=2)                                           # the third waited in the hall for the next one

    def test_min2_max4_start_after_countdown(self):
        r = self.relay("--start", "2")
        a, b = self.cons(r, v2(mn=2, mx=4), v2(mn=2, mx=4))
        self.assertTrue(a.until(lambda c: c.has("W", bytes([0, 4]))))     # in the hall W carries max
        self.not_started(a, b, t=1.0)
        t0 = time.time()
        self.started(a, b, n=2)
        self.assertLess(time.time() - t0, 3.5)
        self.assertEqual((a.last("W"), b.last("W")), (bytes([0, 2]), bytes([1, 2])))   # the start's W: players in this game

    def test_full_hall_starts_at_once_one_human_never(self):
        r = self.relay("--start", "30")
        self.started(*self.cons(r, *[v2(mn=2, mx=4)] * 4), n=4)
        lone = self.con(r, v2(mn=2, mx=3, gid=b"X"))
        self.not_started(lone, t=1.5)
        self.assertEqual(lone.last("L"), bytes([1, 0, 0, 0, 255]))        # below the minimum: no countdown

    def test_min3_waits_for_three(self):
        r = self.relay("--start", "1")
        a, b = self.cons(r, v2(mn=3, mx=5), v2(mn=3, mx=5))
        self.not_started(a, b, t=2.0)
        c = self.con(r, v2(mn=3, mx=5))
        self.started(a, b, c, n=3)

    def test_clamps_flags_and_game_id(self):
        r = self.relay("--per-ip", "0")
        a = self.con(r, v2(mn=0, mx=40))
        b = self.con(r, v2(mn=9, mx=1, gid=b"o"))
        self.assertTrue(a.until(lambda c: c.has("W")) and b.until(lambda c: c.has("W")))
        self.assertEqual((a.last("W"), b.last("W")), (bytes([0, 16]), bytes([0, 2])))   # max 2..16, min 2..max
        gid = b"ABCDEFGHIJKLMNOP"
        c, d = self.cons(r, v2(flags=0xFE, gid=gid + b"QRS"), v2(flags=0x80, gid=gid))   # bits 1..7 ignored, id cut at 16
        self.started(c, d)

    def test_sonic_z_treme_layout(self):
        r = self.relay()
        hello = bytes([2, 0, 2, 2, 2]) + b"SONICZT1"
        a, b = self.cons(r, hello, hello)
        self.started(a, b)
        rec, sums = bytes([1, 2, 3, 4, 5, 6]), bytes([0xDE, 0xAD, 0xBE, 0xEF, 1, 2, 3, 4])
        a.send("I", bytes([10, 0, 3]) + rec)
        a.send("H", bytes([10, 0]) + sums)
        self.assertTrue(b.until(lambda c: c.has("H")))
        self.assertEqual(b.last("I"), bytes([0, 10, 0, 3]) + rec)
        self.assertEqual(b.last("H"), bytes([0, 10, 0]) + sums)


class Protocol3(Base):
    def answer(self, cs, hold=0.0, timeout=6.0):
        """The consoles answer each 'P' hold seconds after it came (within a ms or two), until each has its 'G'."""
        end, due = time.time() + timeout, []
        for c in cs:
            c.s.settimeout(0)
        while time.time() < end and not all(c.has("G") or c.closed() for c in cs):
            ready, _, _ = select.select([c.s for c in cs], [], [], 0.001)
            now = time.time()
            for c in cs:
                if c.s in ready:
                    try:
                        d = c.s.recv(4096)
                    except OSError:
                        d = b""
                    if not d:
                        c.seen.append(("CLOSED", b""))
                        continue
                    c.buf += d
                    while len(c.buf) >= 2 and len(c.buf) >= 2 + c.buf[1]:
                        t, x = chr(c.buf[0]), c.buf[2:2 + c.buf[1]]
                        c.buf = c.buf[2 + c.buf[1]:]
                        c.seen.append((t, x))
                        if t == "P":
                            due.append((now + hold, c, x))
            for x in [x for x in due if x[0] <= now]:
                due.remove(x)
                x[1].send("P", x[2])
        return all(c.has("G") for c in cs)

    def game_of_3(self, r):
        """Three consoles in a game, by player number."""
        cs = self.cons(r, *[v3(delay=2, mn=3, mx=3)] * 3)
        self.started(*cs)
        return sorted(cs, key=lambda c: c.last("W")[0])

    def test_delay_rule(self):
        sys.path.insert(0, HERE)
        import relay
        self.assertEqual(relay.auto_delay([0.04, 0.05], 17, 15), 4)          # 45 ms one way x 1.25 + 4 = 60: 3 steps + 1
        self.assertEqual(relay.auto_delay([0.005, 0.004], 17, 15), 1)
        self.assertEqual(relay.auto_delay([0.3, 0.25], 17, 15), 15)          # capped by the consoles' largest
        self.assertEqual(relay.auto_delay([0.2, 0.01, 0.15], 33, 31), 7)     # the two slowest: 175 ms, 222 / 33 + 1
        self.assertEqual(relay.auto_delay([0.1, None], 17, 12), 12)          # a console not timed: the largest

    def test_step_frames_fit_records_of_any_size(self):
        sys.path.insert(0, HERE)
        import relay
        chunks = [bytes([k << 4 | 1]) + bytes([k]) * n for k, n in enumerate((12, 20, 200, 251, 3, 17))]
        out, frames = relay.step_frames(0x1234, chunks), []
        while out:
            self.assertEqual(out[0], ord("J"))
            frames.append(out[2:2 + out[1]])
            out = out[2 + out[1]:]
        self.assertTrue(all(f[:2] == b"\x34\x12" and len(f) <= 254 for f in frames), [len(f) for f in frames])
        self.assertEqual(b"".join(f[2:] for f in frames), b"".join(chunks))   # in order, none split
        self.assertEqual([len(f) - 2 for f in frames], [13 + 21 + 201, 252, 4 + 18])   # filled as they come

    def test_the_relay_chooses_the_delay(self):
        r = self.relay()
        a, b = self.cons(r, v3(), v3())
        self.assertTrue(self.answer([a, b], hold=0.1))
        # round trips of 100 ms and what this machine adds: 100 x 1.25 + 4 = 129 ms, 8 steps of 17 ms at least
        self.assertEqual(a.last("G"), b.last("G"))
        self.assertEqual(a.last("G")[0], 2)
        self.assertTrue(r.count("round trips", 1), r.log())
        line = [x for x in r.lines if "round trips" in x][0]
        trips = [int(t) / 1000 for t in line.split("(round trips ")[1].rstrip(" ms)").split(", ")]
        self.assertTrue(all(t >= 0.1 for t in trips), line)
        sys.path.insert(0, HERE)
        import relay
        want = relay.auto_delay(trips, 17, 15)                               # the log rounds to the ms: one step either way
        self.assertTrue(8 <= a.last("G")[1] and abs(a.last("G")[1] - want) <= 1, (a.last("G"), line))
        self.assertTrue(r.count("delay %d (round trips" % a.last("G")[1], 1), r.log())
        self.assertTrue(r.count("in [v3 dA 2-2 G3]", 2), r.log())

    def test_consoles_that_do_not_answer_get_the_largest_delay(self):
        r = self.relay()
        a, b = self.cons(r, v3(dmax=12), v3(dmax=9))
        t0 = time.time()
        self.started(a, b)
        self.assertGreater(time.time() - t0, 2.5)                            # PING_WAIT after the hellos
        self.assertEqual(a.last("G"), bytes([2, 9]))                         # the smaller of the two largest

    def test_fixed_delay(self):
        r = self.relay("--per-ip", "0")
        a, b = self.cons(r, v3(delay=3), v3(delay=3))
        self.started(a, b)
        self.assertEqual((a.last("G"), b.last("G")), (bytes([2, 3]), bytes([2, 3])))
        self.assertFalse(a.has("P") or b.has("P"))                           # nothing to time
        c, d, e = self.cons(r, v3(delay=4), v3(), v2(gid=b"G3"))           # other delays and protocols never meet
        self.not_started(c, d, e, t=1.0)

    def test_records_grouped_by_step(self):
        r = self.relay()
        p0, p1, p2 = self.game_of_3(r)
        p0.send("I", bytes([0, 0, 1]) + b"AAAA")
        p1.send("I", bytes([0, 0, 2]) + b"BBBB")
        self.assertTrue(p2.until(lambda c: c.has("J")))                      # it has every other record of step 0
        self.assertEqual(p2.last("J"), bytes([0, 0, 0x01]) + b"AAAA" + bytes([0x12]) + b"BBBB")
        p0.pump(0.3)
        self.assertFalse(p0.has("J") or p0.has("I"))                         # player 2's is missing
        p2.send("I", bytes([0, 0, 3]) + b"CCCC")
        self.assertTrue(p0.until(lambda c: c.has("J")) and p1.until(lambda c: c.has("J")))
        self.assertEqual(p0.last("J"), bytes([0, 0, 0x12]) + b"BBBB" + bytes([0x23]) + b"CCCC")
        self.assertEqual(p1.last("J"), bytes([0, 0, 0x01]) + b"AAAA" + bytes([0x23]) + b"CCCC")
        p0.send("H", bytes([0, 0, 1, 2, 3, 4]))                              # other frames go at once, one by one
        self.assertTrue(p1.until(lambda c: c.has("H")))
        self.assertEqual(p1.last("H"), bytes([0, 0, 0, 1, 2, 3, 4]))

    def test_quit_carries_the_last_step(self):
        r = self.relay()
        p0, p1, p2 = self.game_of_3(r)
        for c, x in ((p0, b"A"), (p1, b"B"), (p2, b"C")):
            c.send("I", bytes([0, 0, 1]) + x)
        p0.send("I", bytes([1, 0, 1]) + b"a")
        p2.send("I", bytes([1, 0, 1]) + b"c")
        self.assertTrue(p0.until(lambda c: c.has("J")))
        p2.close()                                                           # gone after its step 1
        self.assertTrue(p0.until(lambda c: c.has("Q")))
        self.assertEqual(p0.last("Q"), bytes([2, 1, 0]))                     # its last step, 1
        self.assertEqual(len([1 for k, _ in p0.seen if k == "J"]), 1)        # step 1 still waits for player 1
        p1.send("I", bytes([1, 0, 1]) + b"b")
        self.assertTrue(p0.until(lambda c: len([1 for k, _ in c.seen if k == "J"]) == 2))
        self.assertEqual(p0.last("J"), bytes([1, 0, 0x11]) + b"b" + bytes([0x21]) + b"c")   # player 2's record too
        p1.send("I", bytes([2, 0, 1]) + b"b")
        self.assertTrue(p0.until(lambda c: len([1 for k, _ in c.seen if k == "J"]) == 3))
        self.assertEqual(p0.last("J"), bytes([2, 0, 0x11]) + b"b")          # from step 2 on, without it

    def test_consoles_leaving_together_end_the_game_once(self):
        r = self.relay("--per-ip", "0")
        cs = self.cons(r, *[v3(delay=2, mn=4, mx=4)] * 4)
        self.started(*cs)
        for c in cs:
            c.close()
        self.assertEqual(r.count("game 1 over", 1), 1, r.log())
        time.sleep(0.5)
        self.assertEqual(r.count("game 1 over", 2, timeout=0.1), 1, r.log())   # once, not once per console

    def test_large_records_take_several_frames(self):
        r = self.relay()
        p0, p1, p2 = self.game_of_3(r)
        for c, x in ((p0, b"A"), (p1, b"B"), (p2, b"C")):
            c.send("I", bytes([0, 0, 1]) + x * 200)
        self.assertTrue(p0.until(lambda c: len([1 for k, _ in c.seen if k == "J"]) == 2))
        js = [x for k, x in p0.seen if k == "J"]
        self.assertEqual(js, [bytes([0, 0, 0x11]) + b"B" * 200, bytes([0, 0, 0x21]) + b"C" * 200])


class Hello(Base):
    def test_groups_never_mix(self):
        r = self.relay("--per-ip", "0", "--pending-per-ip", "0")
        cs = self.cons(r, v1(), v2(gid=b"E1"), v1(nid=b"E2"), v1(delay=4), v2(gid=b"X"), v2(gid=b"Y"),
                       v2(mn=2, mx=3, gid=b"X"), v2(gid=b"X", delay=5))
        self.not_started(*cs, t=1.5)
        for c in cs:
            self.assertEqual(c.last("L"), bytes([1, 0, 0, 0, 255]))      # each alone in its hall

    def test_bad_hellos_closed(self):
        r = self.relay("--per-ip", "0")
        for h in (bytes([3, 0, 2]) + b"E1", bytes([2, 0, 2]), bytes([1, 0]), b""):
            c = self.con(r, h)
            self.assertTrue(c.until(lambda x: x.closed()), h)
            self.assertFalse(c.has("W"))
        self.assertEqual(r.count("bad hello", 4), 4)
        self.assertTrue(self.con(r, v1()).until(lambda x: x.has("W")))

    def test_no_hello_within_2s_closes(self):
        r = self.relay()
        c = self.con(r)
        d = self.con(r, raw=bytes([ord("I"), 1, 7]))                      # other frames before the hello do not count
        t0 = time.time()
        self.assertTrue(c.until(lambda x: x.closed(), 4))
        self.assertTrue(d.until(lambda x: x.closed(), 2))
        self.assertTrue(1.8 <= time.time() - t0 <= 3.5)
        self.assertFalse(c.has("W"))                                      # no 'W' before the hello
        self.assertTrue(r.count("no hello within 2 s, closed", 1), r.log())

    def test_first_w_answers_the_hello(self):
        r = self.relay()
        c = self.con(r)
        c.pump(0.5)
        self.assertEqual(c.seen, [])
        c.send("B", v1())
        self.assertTrue(c.until(lambda x: x.has("W")))
        self.assertEqual(c.seen[0], ("W", bytes([0, 2])))


class Bots(Base):
    def test_bots_alone_never_start(self):
        r = self.relay("--players", "3", "--start", "1", "--per-ip", "0")
        bots1 = self.cons(r, v1(bot=1), v1(bot=1), v1(bot=1))
        bots2 = self.cons(r, *[v2(flags=1)] * 3)
        self.not_started(*bots1, *bots2, t=2.0)
        self.assertEqual(bots1[0].last("L"), bytes([0, 3, 0, 0, 255]))

    def test_bots_complete_after_countdown_not_before(self):
        r = self.relay("--players", "4", "--start", "3", "--bots-per-game", "0", "--per-ip", "0")
        cs = self.cons(r, v1(bot=1), v1(bot=1), v1(), v1(), gap=0.1)
        self.not_started(*cs, t=0.8)                                      # two bots and two humans do not fill 4 seats
        self.started(*cs, n=4, timeout=6)                                 # the end of the countdown completes them

    def test_four_humans_start_at_once_without_bots(self):
        r = self.relay("--players", "4", "--start", "30", "--per-ip", "0")
        b, *hs = self.cons(r, v1(bot=1), v1(), v1(), v1(), v1(), gap=0.05)
        self.started(*hs, n=4, timeout=3)
        self.not_started(b, t=0.3)

    def test_one_bot_per_game_by_default_oldest_first(self):
        r = self.relay("--players", "4", "--start", "1", "--per-ip", "0")
        b0, b1, h = self.cons(r, v1(bot=1), v1(bot=1), v1(), gap=0.1)
        self.started(h, b0, n=2)                                          # the human and the oldest bot only
        self.not_started(b1, t=0.5)
        h2 = self.con(r, v1())
        self.started(h2, b1, n=2)                                         # the other bot goes with the next human

    def test_bots_closed_when_last_human_leaves(self):
        r = self.relay("--players", "4", "--start", "1", "--bots-per-game", "0", "--per-ip", "0")
        b0, b1, h0, h1 = self.cons(r, v1(bot=1), v1(bot=1), v1(), v1(), gap=0.1)
        self.started(b0, b1, h0, h1, n=4, timeout=6)
        h0.close()
        b0.pump(0.6)
        self.assertFalse(b0.closed())                                     # a human is left: the game goes on
        h1.close()
        for b in (b0, b1):
            self.assertTrue(b.until(lambda c: c.closed()))
        self.assertTrue(r.count("no human left", 1), r.log())

    def test_v2_bot_flag(self):
        r = self.relay("--start", "1", "--per-ip", "0")
        b, h = self.cons(r, v2(flags=1, mx=4), v2(mx=4), gap=0.1)
        self.started(b, h, n=2, timeout=6)
        h.close()
        self.assertTrue(b.until(lambda c: c.closed()))


class HallInfo(Base):
    def test_l_counts_and_countdown(self):
        r = self.relay("--players", "4", "--start", "20", "--per-ip", "0")
        h = self.con(r, v1())
        self.assertTrue(h.until(lambda c: c.has("L")))
        self.assertEqual(h.last("L"), bytes([1, 0, 0, 0, 255]))           # one console: no countdown
        self.con(r, v1(bot=1))
        self.assertTrue(h.until(lambda c: c.last("L")[:4] == bytes([1, 1, 0, 0]) and 18 <= c.last("L")[4] <= 20), h.seen)

    def test_l_counts_games_of_the_group_only(self):
        r = self.relay("--per-ip", "0")
        a, b = self.cons(r, v1(), v1())
        self.started(a, b)
        c = self.con(r, v1())
        self.assertTrue(c.until(lambda x: x.last("L") == bytes([1, 0, 1, 2, 255])), c.seen)
        other = self.con(r, v1(nid=b"E9"))
        self.assertTrue(other.until(lambda x: x.has("L")))
        self.assertEqual(other.last("L"), bytes([1, 0, 0, 0, 255]))

    def test_number_freed_by_a_console_that_leaves(self):
        r = self.relay("--players", "4", "--start", "20")
        a = self.con(r, v1())
        self.assertTrue(a.until(lambda c: c.has("W")))
        a.close()
        time.sleep(0.4)
        b = self.con(r, v1())
        self.assertTrue(b.until(lambda c: c.has("W", bytes([0, 4]))))


class Auth(Base):
    def test_accepted_hello_in_same_packet_and_split(self):
        r = self.relay("--secret", "abc")
        c = self.con(r, v1(), secret=b"abc")
        self.assertTrue(c.accepted)
        self.assertTrue(c.until(lambda x: x.has("W", bytes([0, 2]))))
        d = self.con(r)                                                   # AUTH in pieces, the hello right behind it
        for piece in (b"AU", b"TH\x03a", b"bc" + bytes([ord("B"), len(v1(nid=b"E7"))]) + v1(nid=b"E7")):
            d.s.sendall(piece)
            time.sleep(0.1)
        d.s.settimeout(3)
        self.assertEqual(d.s.recv(1), b"")
        self.assertTrue(d.until(lambda x: x.has("W")))

    def test_secret_from_environment_only_never_logged(self):
        r = self.relay(env={"RELAY_SECRET": "envsecret"})
        self.assertTrue(self.con(r, secret=b"envsecret").accepted)
        self.assertFalse(self.con(r, secret=b"nope").accepted)
        self.assertNotIn("envsecret", r.log())

    def test_wrong_secret_no_auth_and_timeout_refused(self):
        r = self.relay("--secret", "right")
        bad = self.con(r, secret=b"wrong")
        junk = self.con(r, raw=b"GET / HTTP/1.0\r\n\r\n")
        silent = self.con(r)
        self.assertFalse(bad.accepted)
        self.assertTrue(bad.until(lambda c: c.closed()) and junk.until(lambda c: c.closed()))
        t0 = time.time()
        self.assertTrue(silent.until(lambda c: c.closed(), 8))
        self.assertTrue(4.0 <= time.time() - t0 <= 7.5)
        for text in ("wrong secret", "no AUTH)", "no AUTH within 5 s"):
            self.assertTrue(r.count(text, 1), r.log())
        self.assertFalse(any(c.has("W") for c in (bad, junk, silent)))


class Limits(Base):
    def test_max_and_refusal_log_rate(self):
        r = self.relay("--max", "2", "--per-ip", "0", "--pending-per-ip", "0")
        a, b = self.cons(r, v1(), v1(nid=b"E2"))
        self.not_started(a, b, t=0.3)
        for _ in range(4):
            self.assertTrue(self.con(r).until(lambda x: x.closed()))
        self.assertEqual(r.count("refused", 1), 1)                       # one log line per 10 s
        a.close()
        time.sleep(0.4)
        self.assertTrue(self.con(r, v1()).until(lambda x: x.has("W")))

    def test_per_ip(self):
        r = self.relay("--per-ip", "3", "--players", "4")
        cs = self.cons(r, *[v1(nid=bytes([65 + i])) for i in range(3)])
        self.not_started(*cs, t=0.3)
        self.assertTrue(self.con(r).until(lambda x: x.closed()))
        cs[0].close()
        time.sleep(0.4)
        self.assertTrue(self.con(r, v1()).until(lambda c: c.has("W")))

    def test_pending_per_ip_counts_consoles_without_hello(self):
        r = self.relay("--pending-per-ip", "2", "--per-ip", "0")
        p0, p1 = self.cons(r, None, None)
        self.not_started(p0, p1, t=0.2)
        self.assertTrue(self.con(r).until(lambda c: c.closed()))          # a third one with no hello yet: refused
        self.assertTrue(p0.until(lambda c: c.closed(), 3))                # the silent ones time out (2 s)
        self.assertTrue(self.con(r, v1()).until(lambda c: c.has("W")))

    def test_pending_per_ip_counts_consoles_without_auth(self):
        r = self.relay("--secret", "s", "--pending-per-ip", "2", "--per-ip", "0")
        a, b = self.cons(r, None, None)
        self.not_started(a, b, t=0.2)
        self.assertTrue(self.con(r).until(lambda c: c.closed()))
        self.assertFalse(a.closed())

    def test_empty_halls_forgotten(self):
        r = self.relay("--players", "4", "--start", "30", "--per-ip", "0", "--pending-per-ip", "0")
        for i in range(20):
            c = self.con(r, v1(nid=("n%d" % i).encode()))
            c.until(lambda x: x.has("W"), 2)
            c.close()
        time.sleep(0.8)
        d = self.con(r, v1(nid=b"n0"))
        self.assertTrue(d.until(lambda x: x.has("W", bytes([0, 4]))))
        self.assertIsNone(r.p.poll())


class Slow(Base):
    def test_a_console_that_stops_reading_never_stalls_other_games(self):
        r = self.relay("--per-ip", "0", "--pending-per-ip", "0")
        a1, a2 = self.cons(r, v2(gid=b"A"), v2(gid=b"A"))
        b1 = self.con(r, v2(gid=b"B"))
        b2 = self.con(r, v2(gid=b"B"), rcvbuf=4096)                       # it will never read
        self.started(a1, a2)
        self.assertTrue(b1.until(lambda c: c.has("G")))
        stop = threading.Event()

        def flood():                                                      # b1 sends much more than b2 reads
            try:
                while not stop.is_set():
                    b1.s.sendall(bytes([ord("I"), 254]) + b"z" * 254)
            except OSError:
                pass
        t = threading.Thread(target=flood, daemon=True)
        t.start()
        worst = 0.0
        try:
            for i in range(30):                                           # meanwhile, the round trip in game A
                t0 = time.time()
                a1.send("I", bytes([i]))
                self.assertTrue(a2.until(lambda c: c.has("I", bytes([0, i])), 3))
                worst = max(worst, time.time() - t0)
                time.sleep(0.05)
            self.assertTrue(b1.until(lambda c: c.has("Q", bytes([1])), 6), "b2 never dropped")
        finally:
            stop.set()
            t.join(5)
        self.assertLess(worst, 0.3, "game A waited for game B's slow console")
        self.assertTrue(r.count("does not read", 1), r.log())

    def test_frames_of_a_console_that_leaves_come_before_its_q(self):
        r = self.relay()
        a, b = self.cons(r, v2(), v2())
        self.started(a, b)
        for i in range(50):
            a.send("I", bytes([i]))
        a.close()
        self.assertTrue(b.until(lambda c: c.has("Q")))
        got = [c for k, c in b.seen if k in ("I", "Q")]
        self.assertEqual(got, [bytes([0, i]) for i in range(50)] + [bytes([0])])   # every frame, then the 'Q'

    def test_keepalive_on_every_console(self):
        sys.path.insert(0, HERE)
        import relay
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            relay.keepalive(s)
            self.assertNotEqual(s.getsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE), 0)
        finally:
            s.close()


class Startup(Base):
    def test_second_relay_on_busy_port_exits(self):
        r = self.relay()
        p = subprocess.run([sys.executable, "-u", RELAY, "--host", HOST, "--port", str(r.port)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=15)
        self.assertNotEqual(p.returncode, 0)
        self.assertIn(b"cannot listen", p.stdout)
        self.assertTrue(self.con(r, v1()).until(lambda x: x.has("W")))    # the first relay still serves

    def test_bad_options(self):
        for bad in ("1", "17"):
            p = subprocess.run([sys.executable, RELAY, "--port", str(free_port()), "--players", bad],
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=10)
            self.assertNotEqual(p.returncode, 0)
        out = subprocess.run([sys.executable, RELAY, "--help"], stdout=subprocess.PIPE, timeout=10).stdout.decode()
        self.assertNotIn("--bots-count", out)
        self.assertNotIn("--bots-stay", out)

    def test_default_countdown_10_s(self):
        r = self.relay()
        a, b = self.cons(r, v2(mn=2, mx=4), v2(mn=2, mx=4))
        self.assertTrue(a.until(lambda c: c.last("L") is not None and c.last("L")[4] != 255), a.seen)
        self.assertIn(a.last("L")[4], (9, 10))                            # a 2-4 game starts with 2 after 10 s
        self.not_started(a, b, t=0.5)

    def test_ipv6(self):
        if not socket.has_ipv6:
            self.skipTest("no IPv6")
        try:
            socket.create_server(("::1", 0), family=socket.AF_INET6).close()
        except OSError:
            self.skipTest("no IPv6 loopback")
        r = self.relay("--host", "::1")
        c = self.con(r, v2(), host="::1")
        self.assertTrue(c.until(lambda x: x.has("W")))
        self.assertTrue(r.count("[::1]:", 1), r.log())

    def test_hide_addresses(self):
        r = self.relay("--hide-addresses")
        a, b = self.cons(r, v2(), v2())
        self.started(a, b)
        a.close()
        self.assertTrue(b.until(lambda c: c.has("Q")))
        self.assertGreater(r.count("#", 1), 0, r.log())
        lines = [l for l in r.lines if "listening" not in l]
        self.assertFalse(any(HOST in l for l in lines), r.log())

    def test_16_players(self):
        r = self.relay("--players", "16", "--per-ip", "0", "--pending-per-ip", "0")
        self.started(*self.cons(r, *[v1()] * 16), n=16)


if __name__ == "__main__":
    unittest.main(verbosity=2)
