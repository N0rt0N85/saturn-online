#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests of the console side (netplay.c) against the real relay, on a PC: netlink_pc.c stands for the NetLink.

    python3 run_tests.py            (Windows: py run_tests.py)

Builds squares_pc with $CC (default: gcc, else cc), starts relay.py on 127.0.0.1 and a free port for each test, and
plays games of two to four consoles: lockstep, delays, sharing, leaving, a lost byte, a desync, a console that stalls,
a DreamPi that throws the first bytes away.
"""
import json
import os
import shutil
import socket
import subprocess
import sys
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
RELAY = os.path.join(HERE, "..", "..", "relay", "relay.py")
BRIDGE = os.path.join(HERE, "..", "..", "bridge", "serial_bridge.py")

BUILD = os.path.join(HERE, "build")
EXE = os.path.join(BUILD, "squares_pc" + (".exe" if os.name == "nt" else ""))


def build():
    cc = os.environ.get("CC") or shutil.which("gcc") or shutil.which("cc")
    if not cc:
        sys.exit("run_tests: no C compiler (set CC)")
    os.makedirs(BUILD, exist_ok=True)
    cmd = [cc, "-std=c99", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra", "-Werror", "-O1", "-o", EXE,
           os.path.join(HERE, "squares_pc.c"), os.path.join(HERE, "netlink_pc.c"), os.path.join(HERE, "..", "nlpipe.c"),
           os.path.join(HERE, "..", "netplay.c")]
    cmd += ["-lws2_32"] if os.name == "nt" else ["-lpthread"]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode:
        sys.exit("run_tests: build failed\n" + " ".join(cmd) + "\n" + r.stdout.decode(errors="replace"))


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


class Relay:
    def __init__(self, *args):
        self.port = free_port()
        self.p = subprocess.Popen([sys.executable, "-u", RELAY, "--host", "127.0.0.1", "--port", str(self.port)] + list(args),
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        line = self.p.stdout.readline().decode()
        if "listening" not in line:
            raise RuntimeError("relay did not start: " + line)

    def stop(self):
        self.p.terminate()
        try:
            self.p.wait(5)
        except subprocess.TimeoutExpired:
            self.p.kill()
        self.p.stdout.close()


class Case(unittest.TestCase):
    def setUp(self):
        self.relay, self.bridges = None, []

    def tearDown(self):
        if self.relay:
            self.relay.stop()
        for b in self.bridges:
            b.terminate()
            b.wait(5)

    def play(self, consoles, relay_args=(), env=None, timeout=60, bridge=None):
        """consoles: one argument list per console, all started at once. Returns their JSON results. bridge: a pipe
        port, for a PC bridge started after the consoles (one of them listens there, NL_PC_LINK=bridge)."""
        if self.relay:
            self.relay.stop()
        self.relay = Relay(*relay_args)
        base = dict(os.environ, MDFN_NLMODEM="127.0.0.1:%d" % self.relay.port)
        procs = []
        for k, args in enumerate(consoles):
            e = dict(base)
            e.update((env or {}).get(k, {}))
            procs.append(subprocess.Popen([EXE] + list(args), stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=e))
        if bridge:
            self.bridges.append(subprocess.Popen(
                [sys.executable, "-u", BRIDGE, "--port", "socket://127.0.0.1:%d" % bridge[0],
                 "--relay", "127.0.0.1:%d" % (bridge[1] or self.relay.port)], stdout=subprocess.DEVNULL))
        out = []
        for p in procs:
            o, err = p.communicate(timeout=timeout)
            self.assertEqual(p.returncode, 0, err)
            out.append(json.loads(o.decode().strip().splitlines()[-1]))
        return out

    def same_game(self, rs, players):
        self.assertEqual(sorted(r["player"] for r in rs), list(range(players)), rs)
        self.assertTrue(all(r["players"] == players for r in rs), rs)
        self.assertEqual(len({r["sum"] for r in rs}), 1, rs)                # every console ends in the same state
        self.assertTrue(all(r["desync"] == -1 for r in rs), rs)

    def test_two_consoles(self):
        rs = self.play([[], []])
        self.same_game(rs, 2)
        self.assertTrue(all(r["end"] == 0 and r["played"] == 600 and r["checks"] >= 29 for r in rs), rs)

    def test_delay_6(self):
        self.same_game(self.play([["--delay", "6"]] * 2), 2)

    def test_three_of_two_to_four(self):
        rs = self.play([["--min", "2", "--max", "4"]] * 3, relay_args=["--start", "2"])
        self.same_game(rs, 3)

    def test_four_players(self):
        self.same_game(self.play([["--max", "4", "--min", "4"]] * 4), 4)

    def test_share(self):
        rs = self.play([["--share", "123456789", "--min", "3", "--max", "3"]] * 3)
        self.same_game(rs, 3)
        self.assertTrue(all(r["share"] == 123456789 for r in rs), rs)

    def test_leaving_ends_the_game(self):
        rs = self.play([["--min", "3", "--max", "3", "--quit", "1", "200"]] * 3)
        rest = [r for r in rs if r["player"] != 1]
        self.assertTrue(all(r["end"] == 2 for r in rest), rs)               # NP_END_LEFT
        self.assertTrue(all(195 <= r["played"] <= 205 for r in rest), rs)

    def test_play_on_without_the_leaver(self):
        for gone in (1, 0):                                                 # player 0 too: the length comes from player 1
            rs = self.play([["--min", "3", "--max", "3", "--play-on", "--quit", str(gone), "200"]] * 3)
            rest = [r for r in rs if r["player"] != gone]
            self.assertEqual(len({r["sum"] for r in rest}), 1, rs)          # the two that stay agree to the end
            self.assertTrue(all(r["end"] == 0 and r["played"] == 600 and r["desync"] == -1 for r in rest), rs)
            want = "".join("0" if p == gone else "1" for p in range(3))
            self.assertTrue(all(r["present"] == want for r in rest), rs)

    def test_lost_byte_ends_at_once(self):
        t0 = time.time()
        rs = self.play([[], []], env={0: {"NL_PC_LOSE": "300"}})
        self.assertLess(time.time() - t0, 10)                               # not NP_SILENT_SECONDS
        lossy = [r for r in rs if r["lost"]]
        self.assertEqual(len(lossy), 1, rs)
        self.assertEqual(lossy[0]["end"], 4, rs)                            # NP_END_LOST
        self.assertTrue(all(r["end"] in (2, 4) for r in rs), rs)            # the other: the lossy one left

    def test_desync_is_seen(self):
        rs = self.play([[], ["--cheat"]])
        self.assertTrue(all(r["desync"] >= 0 for r in rs), rs)
        self.assertEqual(len({r["desync"] for r in rs}), 1, rs)

    def test_waiting_hook_quits(self):
        rs = self.play([["--stall", "1", "100", "--give-up", "60"]] * 2)
        waiter = [r for r in rs if r["player"] == 0][0]
        self.assertEqual(waiter["end"], 5, rs)                              # NP_END_QUIT after 60 fields
        self.assertTrue(99 <= waiter["played"] <= 102, rs)

    def test_no_relay(self):
        port = free_port()                                                  # nothing listens there
        p = subprocess.run([EXE], stdout=subprocess.PIPE, env=dict(os.environ, MDFN_NLMODEM="127.0.0.1:%d" % port),
                           timeout=20)
        r = json.loads(p.stdout.decode().strip())
        self.assertEqual((r["connect"], r["fail"]), (0, 5))                 # NP_FAIL_ANSWER

    def test_dreampi_throws_the_first_bytes_away(self):
        """A DreamPi empties its serial input for 0.2 s after CONNECT: np_hello_wait (1 s) lets the hello through."""
        dp = {"NL_PC_DREAMPI": "1"}
        self.same_game(self.play([[], []], env={0: dp, 1: dp}), 2)
        rs = self.play([["--hello-wait", "0"]], env={0: dp}, timeout=20)  # the hello at once is lost: closed in 2 s
        self.assertEqual((rs[0]["connect"], rs[0]["fail"]), (0, 7))         # NP_FAIL_RELAY

    def test_relay_closes_before_a_game(self):
        rs = self.play([[]], relay_args=["--secret", "s"], timeout=20)      # no AUTH sent: the relay closes the line
        self.assertEqual((rs[0]["connect"], rs[0]["fail"]), (0, 7))         # NP_FAIL_RELAY


    # ---- the link cable: two consoles, no relay (nlpipe.c) ----

    def cable(self, *args, env=None):
        port = free_port()
        e = {0: {"NL_PC_LINK": "cable", "NL_PC_PIPE": "listen:%d" % port},
             1: {"NL_PC_LINK": "cable", "NL_PC_PIPE": "127.0.0.1:%d" % port}}
        for k, v in (env or {}).items():
            e[k].update(v)
        return self.play([list(a) for a in args], env=e)

    def test_cable(self):
        self.same_game(self.cable([], []), 2)

    def test_cable_same_draw(self):
        """Two consoles that draw the same number (two emulators started alike, a little apart): they draw again, and
        pair. The second starts later, as a second console always does."""
        self.same_game(self.cable([], ["--wait", "300"], env={0: {"NL_PC_SEED": "12345"}, 1: {"NL_PC_SEED": "12345"}}), 2)

    def test_cable_other_game(self):
        rs = self.cable([], ["--id", "OTHERGAME"])
        self.assertEqual([(r["connect"], r["fail"]) for r in rs], [(0, 7), (0, 7)])  # NP_FAIL_RELAY on both

    def test_cable_other_delay(self):
        rs = self.cable(["--delay", "3"], [])
        self.assertEqual([(r["connect"], r["fail"]) for r in rs], [(0, 7), (0, 7)])

    def test_cable_leave_and_play_on(self):
        rs = self.cable(["--quit", "1", "200"], ["--quit", "1", "200"])
        rest = [r for r in rs if r["player"] == 0][0]
        self.assertEqual(rest["end"], 2, rs)                                # NP_END_LEFT, at the first step not sent:
        self.assertEqual(rest["played"], 202, rs)                           # the leaver had sent 2 steps ahead
        rs = self.cable(["--quit", "1", "200", "--play-on"], ["--quit", "1", "200", "--play-on"])
        rest = [r for r in rs if r["player"] == 0][0]
        self.assertEqual((rest["end"], rest["played"], rest["present"]), (0, 600, "10"), rs)

    def test_cable_desync_is_seen(self):
        rs = self.cable([], ["--cheat"])
        self.assertTrue(all(r["desync"] >= 0 for r in rs), rs)

    # ---- a PC bridge (bridge/serial_bridge.py), as for the serial port and the USB cartridge (nlpipe.c) ----

    def test_bridge(self):
        port = free_port()
        rs = self.play([[], []], env={0: {"NL_PC_LINK": "bridge", "NL_PC_PIPE": "listen:%d" % port}}, bridge=(port, 0))
        self.same_game(rs, 2)

    def test_bridge_relay_unreachable(self):
        port = free_port()
        rs = self.play([[]], env={0: {"NL_PC_LINK": "bridge", "NL_PC_PIPE": "listen:%d" % port}},
                       bridge=(port, free_port()), timeout=30)
        self.assertEqual((rs[0]["connect"], rs[0]["fail"]), (0, 7))         # "AGZu": NP_FAIL_RELAY

    def test_bridge_absent(self):
        rs = self.play([[]], env={0: {"NL_PC_LINK": "bridge", "NL_PC_PIPE": "listen:%d" % free_port()}}, timeout=30)
        self.assertEqual((rs[0]["connect"], rs[0]["fail"]), (0, 5))         # nobody answered: NP_FAIL_ANSWER


if __name__ == "__main__":
    build()
    unittest.main(verbosity=2)
