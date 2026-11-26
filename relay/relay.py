#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 the Aguzzino team.
"""Saturn online relay: a game-agnostic TCP relay for Sega Saturn games played over the NetLink modem.

Each console (a Saturn through a DreamPi or a PC bridge, or Mednafen with the NetLink-modem cartridge) keeps one TCP
connection. The relay gathers consoles of the same game in a hall, starts games, and inside a game forwards every frame of a
console to the others. It has no game state. Protocol 3 games also get their input delay from the relay, which times
each console's round trip in the hall, and each step's inputs grouped in one frame. Sockets never block: a console that
stops reading only hurts its own game. Wire format: PROTOCOL.md. Usage: README.md.
"""
import argparse
import hashlib
import hmac
import math
import os
import select
import socket
import sys
import time

HELLO_WINDOW = 2.0      # seconds a console has to say hello ('B')
AUTH_WINDOW = 5.0       # seconds a connection has to authenticate, when the relay has a secret
MAX_AUTH_WAITING = 16   # connections authenticating at once
SEND_TIMEOUT = 2.0      # a console whose queue has not moved for this long is dropped
OUT_MAX = 64 * 1024     # bytes queued for one console at most (a game sends a few hundred a second)
KEEPALIVE = (60, 10, 3) # TCP keepalive: idle seconds, seconds between probes, probes: a vanished line goes in ~90 s
QUIET_LOG = 10.0        # seconds between two refusal log lines
PROGRESS_LOG = 60.0     # seconds between two progress lines of a game
HIDE_KEY = None         # --hide-addresses: the key of the hash logged instead of an address (new at each run)
PING_EVERY = 0.25       # protocol 3, automatic delay: seconds between two 'P' to a console in the hall
PING_KEEP = 8           # round trips kept per console: the delay takes the longest
PING_NEED = 3           # round trips a console needs before its game starts
PING_WAIT = 3.0         # seconds after its hello that a game waits for them at most (then it takes the largest delay)
AHEAD_MAX = 256         # protocol 3: steps a console may be ahead of the others' delivery before it is dropped


def frame(t, payload):
    return bytes([ord(t), len(payload)]) + bytes(payload)


def log(msg):
    print("relay: " + msg, flush=True)


def plain_ip(ip):
    """An IPv4 client of a dual-stack socket arrives as ::ffff:a.b.c.d."""
    return ip[7:] if ip.startswith("::ffff:") and "." in ip else ip


def addr_str(a):
    ip = plain_ip(a[0])
    if HIDE_KEY:
        return "#" + hmac.new(HIDE_KEY, ip.encode(), hashlib.sha256).hexdigest()[:8]
    return ("[%s]:%d" if ":" in ip else "%s:%d") % (ip, a[1])


def keepalive(c):
    """So that a console whose line vanished (no FIN: power cut, NAT timeout) does not stay in a hall for hours."""
    idle, every, count = KEEPALIVE
    try:
        c.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
        if hasattr(socket, "SIO_KEEPALIVE_VALS"):                           # Windows
            c.ioctl(socket.SIO_KEEPALIVE_VALS, (1, idle * 1000, every * 1000))
            return
        for name, v in (("TCP_KEEPIDLE", idle), ("TCP_KEEPALIVE", idle), ("TCP_KEEPINTVL", every), ("TCP_KEEPCNT", count)):
            if hasattr(socket, name):                                         # TCP_KEEPALIVE: macOS's name for the idle time
                c.setsockopt(socket.IPPROTO_TCP, getattr(socket, name), v)
    except OSError:
        pass


def printable(raw):
    return "".join(chr(b) if 32 <= b < 127 else "?" for b in raw)


def parse_hello(c, players):
    """A 'B' payload -> (group key, bot, seats, minimum, v3), or an error string. v3: None before protocol 3, else
    {"delay": 0 (automatic) or 1..31, "dmax": largest delay the console takes, "step": ms per step}."""
    if len(c) >= 7 and c[0] == 3:       # [3][flags][delay][min][max][delay max][ms per step][game id]
        seats = max(2, min(16, c[4]))
        low = max(2, min(seats, c[3]))
        v3 = {"delay": min(31, c[2]), "dmax": max(1, min(31, c[5])), "step": max(1, c[6])}
        d = "dA" if not v3["delay"] else "d%d" % v3["delay"]
        return "v3 %s %d-%d %s" % (d, low, seats, printable(c[7:23])), c[1] & 1, seats, low, v3
    if len(c) >= 5 and c[0] == 2:       # [2][flags][delay][min][max][game id]
        seats = max(2, min(16, c[4]))
        low = max(2, min(seats, c[3]))
        return "v2 d%d %d-%d %s" % (c[2], low, seats, printable(c[5:21])), c[1] & 1, seats, low, None
    if len(c) >= 3 and c[0] == 1:       # [1][bot][delay][game id]: seats set by --players
        return "v1 d%d %s" % (c[2], printable(c[3:11])), 1 if c[1] else 0, players, 2, None
    return "bad hello (%d bytes, protocol %d)" % (len(c), c[0] if c else -1)


def auto_delay(trips, step_ms, dmax):
    """The input delay of a protocol 3 game, in steps: an input must reach every other console within delay x step.
    trips: each console's longest round trip to the relay in seconds (None: not timed). The two slowest consoles are the
    longest path, one way through the relay: half of each round trip. A quarter more and 4 ms, for the jitter the
    samples missed."""
    if len(trips) < 2 or None in trips:
        return dmax
    a, b = sorted(trips, reverse=True)[:2]
    need_ms = (a + b) / 2 * 1000 * 1.25 + 4
    return max(1, min(dmax, int(need_ms // step_ms) + 1))


def step_frames(s16, chunks):
    """Protocol 3: one step's records for one console, [step lo][step hi] then [sender << 4 | fields][record] each, in as
    few 'J' frames as 254 bytes allow, never splitting a record. Records may differ in size (a chunk is 252 bytes at
    most: an 'I' payload is 254)."""
    head, out, cur = bytes([s16 & 255, s16 >> 8]), b"", b""
    for c in chunks:
        if cur and 2 + len(cur) + len(c) > 254:
            out += frame("J", head + cur)
            cur = b""
        cur += c
    return out + frame("J", head + cur) if cur else out


class Relay:
    def __init__(self, a, secret):
        self.a, self.secret = a, secret
        self.pending = {}       # socket -> [time, bytes, address]: authenticating
        self.new = {}           # socket -> [time, address]: no hello yet
        self.halls = {}         # group key -> {"m": {socket: member}, "last": time, "seats": n, "min": n}
        self.where = {}         # socket -> group key of its hall
        self.games = {}         # socket -> its game
        self.inbuf = {}         # socket -> bytes not yet cut into frames
        self.out = {}           # socket -> bytes queued for it: sockets never block, nobody waits for a slow reader
        self.moved = {}         # socket -> when its queue last moved (or started)
        self.ip = {}            # socket -> IP address
        self.quiet = [0, -1e9]  # refusals not logged, time of the last one logged
        self.seq = self.ngames = 0

    # ---- rules -------------------------------------------------------------------------------------------------------------

    def take(self, h):
        """The members a game would take: humans first, then the bots that waited longest (--bots-per-game at most)."""
        ms = sorted(h["m"].items(), key=lambda x: x[1]["seq"])
        humans = [x for x in ms if not x[1]["bot"]][:h["seats"]]
        room = h["seats"] - len(humans)
        if self.a.bots_per_game:
            room = min(room, self.a.bots_per_game)
        bots = [x for x in ms if x[1]["bot"]][:room]
        return sorted(humans + bots, key=lambda x: x[1]["seq"])

    def full(self, h):
        """With --start only humans fill a hall (bots complete it at the end of the countdown); without, everyone counts."""
        n = sum(1 for m in h["m"].values() if not m["bot"]) if self.a.start else len(h["m"])
        return n >= h["seats"]

    def countdown(self, h, now):
        """Seconds before the hall starts a game (0: now), or None: no human, too few players, or waiting to be full."""
        if not any(not m["bot"] for m in h["m"].values()) or len(self.take(h)) < h["min"]:
            return None
        if self.full(h):
            return 0
        if self.a.start:
            return max(0.0, self.a.start - (now - h["last"]))
        return None

    # ---- consoles ----------------------------------------------------------------------------------------------------------

    def send(self, s, data):
        """Queues data for s and sends what its socket takes now. False: drop s (closed, or OUT_MAX behind)."""
        q = self.out.get(s)
        if q is None:
            return False
        if not q:
            self.moved[s] = time.monotonic()
        q += data
        if len(q) > OUT_MAX:
            log("%s does not read, dropped (%d bytes waiting)" % (addr_str(self.addr(s)), len(q)))
            return False
        return self.flush(s)

    def flush(self, s):
        q = self.out[s]
        try:
            while q:
                del q[:s.send(q)]
                self.moved[s] = time.monotonic()
        except (BlockingIOError, InterruptedError):
            pass                        # its socket buffer is full: select() tells when to go on
        except OSError:
            return False
        return True

    def close(self, s):
        for d in (self.pending, self.new, self.inbuf, self.out, self.moved, self.ip):
            d.pop(s, None)
        try:
            s.close()
        except OSError:
            pass

    def drop(self, s):
        """Remove a console wherever it is; its game gets a 'Q'. A game left without humans closes its bots (they redial)."""
        if s in self.where:
            h = self.halls[self.where.pop(s)]
            log("%s left the hall" % addr_str(h["m"].pop(s)["addr"]))
        elif s in self.games:
            g = self.games.pop(s)
            k = g["c"].pop(s)
            g["next"].pop(s, None)
            log("game %d, console %d left after %d frames, %.0f s" % (g["n"], k, g["frames"], time.monotonic() - g["t"]))
            last = g["last"].get(k)                 # protocol 3: its last step, as its records may still wait for others
            q = frame("Q", [k] + ([last & 255, last >> 8] if last is not None else []) if g["v3"] else [k])
            for c in list(g["c"]):
                if c in g["c"] and not self.send(c, q):     # not dropped by a nested drop meanwhile
                    self.drop(c)
            if g["v3"] and g["c"]:
                self.deliver(g)                     # steps that waited only for it
            if not g["c"]:
                if not g["over"]:                   # consoles leaving together: the nested drops get here too
                    g["over"] = True
                    log("game %d over" % g["n"])
            elif not g["closing"] and all(g["bot"][c] for c in g["c"]):
                g["closing"] = True             # the nested drops below must not do it again
                log("game %d, no human left: its bots are closed" % g["n"])
                for c in list(g["c"]):
                    if c in self.games:
                        self.drop(c)
        self.close(s)

    def refusal(self, ip):
        """Why a new connection from ip is refused, or None."""
        a = self.a
        if a.max and len(self.ip) >= a.max:
            return "%d connections to the relay" % len(self.ip)
        if a.per_ip and sum(1 for x in self.ip.values() if x == ip) >= a.per_ip:
            return "%d connections from this address" % a.per_ip
        unconfirmed = sum(1 for v in self.pending.values() if plain_ip(v[2][0]) == ip) + \
            sum(1 for v in self.new.values() if plain_ip(v[1][0]) == ip)
        if a.pending_per_ip and unconfirmed >= a.pending_per_ip:
            return "%d unconfirmed connections from this address" % unconfirmed
        if len(self.pending) >= MAX_AUTH_WAITING:
            return "%d connections authenticating" % MAX_AUTH_WAITING
        return None

    def accept(self, srv):
        try:
            c, addr = srv.accept()
        except OSError:
            return
        why = self.refusal(plain_ip(addr[0]))
        if why:
            now = time.monotonic()
            if now - self.quiet[1] >= QUIET_LOG:
                more = ", %d more not logged" % self.quiet[0] if self.quiet[0] else ""
                log("%s refused (%s)%s" % (addr_str(addr), why, more))
                self.quiet = [0, now]
            else:
                self.quiet[0] += 1
            c.close()
            return
        c.setblocking(False)
        c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        keepalive(c)
        self.ip[c] = plain_ip(addr[0])
        self.out[c] = bytearray()
        if self.secret:
            self.pending[c] = [time.monotonic(), b"", addr]
        else:
            self.arrive(c, addr, b"")

    def authenticate(self, s, d):
        """b"AUTH" + length byte + secret (what a DreamPi or the PC bridge send) -> 0x01."""
        v = self.pending[s]
        v[1] += d
        b = v[1]
        if not b"AUTH".startswith(b[:4]):
            log("%s refused (no AUTH)" % addr_str(v[2]))
            self.close(s)
        elif len(b) >= 5 and len(b) >= 5 + b[4]:
            del self.pending[s]
            if not hmac.compare_digest(b[5:5 + b[4]], self.secret):
                log("%s refused (wrong secret)" % addr_str(v[2]))
                self.close(s)
            elif self.send(s, b"\x01"):
                self.arrive(s, v[2], b[5 + b[4]:])
            else:
                self.close(s)

    def arrive(self, s, addr, rest):
        self.new[s] = [time.monotonic(), addr]
        self.inbuf[s] = rest
        self.read_hello(s)

    def read_hello(self, s):
        """Before its hello, a console's frames are ignored."""
        while s in self.new:
            buf = self.inbuf[s]
            if len(buf) < 2 or len(buf) < 2 + buf[1]:
                return
            t, payload = buf[0], buf[2:2 + buf[1]]
            self.inbuf[s] = buf[2 + buf[1]:]
            if t == ord("B"):
                self.hello(s, payload)

    def hello(self, s, payload):
        addr = self.new.pop(s)[1]
        r = parse_hello(payload, self.a.players)
        if isinstance(r, str):
            log("%s closed (%s)" % (addr_str(addr), r))
            self.close(s)
            return
        key, bot, seats, low, v3 = r
        h = self.halls.setdefault(key, {"m": {}, "last": 0.0, "seats": seats, "min": low})
        taken = {m["num"] for m in h["m"].values()}
        num = next((n for n in range(seats) if n not in taken), seats - 1)   # the start's 'W' gives the real number
        self.seq += 1
        h["m"][s] = {"addr": addr, "seq": self.seq, "bot": bot, "num": num, "L": None, "v3": v3, "t": time.monotonic(),
                     "trips": [], "pings": {}, "pinged": 0.0, "pn": 0}
        self.where[s] = key
        self.inbuf[s] = b""                     # frames sent in the hall are ignored, but protocol 3's answers to 'P'
        if not (bot and self.a.start):
            h["last"] = time.monotonic()        # an arriving bot does not restart the humans' countdown
        log("%s in [%s], %s, number %d (%d in the hall)" % (addr_str(addr), key, "bot" if bot else "human", num, len(h["m"])))
        if not self.send(s, frame("W", [num, seats])):
            self.drop(s)

    # ---- games -------------------------------------------------------------------------------------------------------------

    def timed(self, h, now):
        """A protocol 3 hall with an automatic delay starts once each player has PING_NEED round trips, or PING_WAIT
        after its hello."""
        return all(not m["v3"] or m["v3"]["delay"] or len(m["trips"]) >= PING_NEED or now - m["t"] >= PING_WAIT
                   for _, m in self.take(h))

    def start(self, key, h):
        players = self.take(h)
        self.ngames += 1
        g = {"n": self.ngames, "key": key, "c": {}, "bot": {}, "addr": {}, "t": time.monotonic(), "frames": 0,
             "oversize": False, "closing": False, "over": False, "v3": players[0][1]["v3"] is not None,
             "pend": {}, "next": {}, "last": {}}
        g["told"] = g["t"]
        for k, (s, m) in enumerate(players):
            g["c"][s], g["bot"][s], g["addr"][s] = k, m["bot"], m["addr"]
            g["next"][s] = 0
            self.games[s] = g
            del h["m"][s]
            del self.where[s]
        n = len(players)
        note, go = "", [n]
        if g["v3"]:
            v = [m["v3"] for _, m in players]
            delay = v[0]["delay"]
            if not delay:
                trips = [max(m["trips"]) if m["trips"] else None for _, m in players]
                delay = auto_delay(trips, min(x["step"] for x in v), min(x["dmax"] for x in v))
                note = ", delay %d (round trips %s ms)" % (delay, ", ".join("?" if t is None else "%.0f" % (t * 1000)
                                                                            for t in trips))
            go = [n, delay]
        for s, k in list(g["c"].items()):
            if not (self.send(s, frame("W", [k, n])) and self.send(s, frame("G", go))):
                self.drop(s)
        nb = sum(g["bot"].values())
        log("game %d started in [%s]: %d humans, %d bots (%d stay in the hall)%s" % (g["n"], key, n - nb, nb, len(h["m"]),
                                                                                    note))

    def forward(self, s):
        """Every frame of a console goes to the other consoles of its game, its number inserted after the length. In
        protocol 3, its 'I' frames are grouped by step instead (deliver), and late 'P' answers are dropped."""
        g = self.games[s]
        k = g["c"][s]
        while s in self.games:
            buf = self.inbuf[s]
            if len(buf) < 2 or len(buf) < 2 + buf[1]:
                return
            t, n = buf[0], buf[1]
            payload = buf[2:2 + n]
            self.inbuf[s] = buf[2 + n:]
            if n > 254:                         # the prefixed length would not fit in a byte
                if not g["oversize"]:
                    g["oversize"] = True
                    log("game %d, console %d sent a frame of %d bytes (254 at most): dropped" % (g["n"], k, n))
                continue
            if g["v3"] and t == ord("P"):
                continue                        # a round trip answered late
            if g["v3"] and t == ord("I"):       # [step lo][step hi][fields][record]: grouped by step ('J')
                if n < 3:
                    continue
                s16 = payload[0] | payload[1] << 8
                g["pend"].setdefault(s16, {})[k] = bytes([k << 4 | max(1, min(15, payload[2]))]) + payload[3:]
                g["last"][k] = s16
                g["frames"] += 1
                if len(g["pend"]) > AHEAD_MAX:
                    log("game %d, console %d is %d steps ahead of the others: dropped" % (g["n"], k, AHEAD_MAX))
                    self.drop(s)
                    return
                self.deliver(g)
            else:
                out = bytes([t, n + 1, k]) + payload
                for c in list(g["c"]):
                    if c is not s and not self.send(c, out):
                        self.drop(c)
                g["frames"] += 1
            now = time.monotonic()
            if now - g["told"] >= PROGRESS_LOG:
                g["told"] = now
                log("game %d, %d frames, %.0f s" % (g["n"], g["frames"], now - g["t"]))

    def deliver(self, g):
        """Protocol 3: each console gets a step once every other console still in the game sent its record for it (one
        that left sent all of its records before). Waiting costs nothing: a console cannot play a step before it has
        every record of it."""
        for c in list(g["next"]):
            if c not in g["c"]:
                continue                        # dropped by an earlier send of this loop
            me = g["c"][c]
            while True:
                s16 = g["next"][c]
                e = g["pend"].get(s16)
                if e is None or any(k not in e for k in g["c"].values() if k != me):
                    break
                chunks = [e[k] for k in sorted(e) if k != me]
                g["next"][c] = (s16 + 1) & 0xffff
                if chunks and not self.send(c, step_frames(s16, chunks)):
                    self.drop(c)
                    break
        for s16 in list(g["pend"]):            # delivered to everyone still there
            if all(0 < (g["next"][c] - s16) & 0xffff < 32768 for c in g["c"]):
                del g["pend"][s16]

    def hall_frames(self, s, m, now):
        """Protocol 3 in a hall: the answers to 'P'. Anything else is ignored."""
        while True:
            buf = self.inbuf[s]
            if len(buf) < 2 or len(buf) < 2 + buf[1]:
                return
            t, payload = buf[0], buf[2:2 + buf[1]]
            self.inbuf[s] = buf[2 + buf[1]:]
            if t == ord("P") and len(payload) == 1 and payload[0] in m["pings"]:
                m["trips"] = (m["trips"] + [now - m["pings"].pop(payload[0])])[-PING_KEEP:]

    def ping(self, h, now):
        for s, m in list(h["m"].items()):
            if m["v3"] and not m["v3"]["delay"] and now - m["pinged"] >= PING_EVERY:
                m["pinged"], m["pn"] = now, (m["pn"] + 1) & 255
                m["pings"] = {k: v for k, v in m["pings"].items() if now - v < 10}
                m["pings"][m["pn"]] = now
                if not self.send(s, frame("P", [m["pn"]])):
                    self.drop(s)

    def hall_info(self, key, h, now):
        """'L' [humans][bots][games playing][consoles playing][seconds to start, 255: none] to its hall, when it changes."""
        nh = sum(1 for m in h["m"].values() if not m["bot"])
        games = list({id(g): g for g in self.games.values() if g["key"] == key}.values())
        left = self.countdown(h, now)
        sec = 255 if left is None else min(254, int(math.ceil(left)))
        info = bytes([min(nh, 255), min(len(h["m"]) - nh, 255), min(len(games), 255),
                      min(sum(len(g["c"]) for g in games), 255), sec])
        for s, m in list(h["m"].items()):
            if m["L"] != info:
                m["L"] = info
                if not self.send(s, frame("L", info)):
                    self.drop(s)

    # ---- main loop ---------------------------------------------------------------------------------------------------------

    def addr(self, s):
        """The address a console connected from, wherever it is."""
        if s in self.pending:
            return self.pending[s][2]
        if s in self.new:
            return self.new[s][1]
        if s in self.where:
            return self.halls[self.where[s]]["m"][s]["addr"]
        if s in self.games:
            return self.games[s]["addr"][s]
        return (self.ip.get(s, "?"), 0)

    def tick(self, now):
        for s in [s for s, q in self.out.items() if q and now - self.moved[s] > SEND_TIMEOUT]:
            if s in self.out:           # not dropped by an earlier one
                log("%s does not read, dropped (%d bytes waiting)" % (addr_str(self.addr(s)), len(self.out[s])))
                self.drop(s)
        for s in [s for s, v in self.pending.items() if now - v[0] > AUTH_WINDOW]:
            log("%s no AUTH within %g s, closed" % (addr_str(self.pending[s][2]), AUTH_WINDOW))
            self.close(s)
        for s in [s for s, v in self.new.items() if now - v[0] > HELLO_WINDOW]:
            log("%s no hello within %g s, closed" % (addr_str(self.new[s][1]), HELLO_WINDOW))
            self.close(s)
        for key, h in list(self.halls.items()):
            if not h["m"]:
                del self.halls[key]
            elif self.countdown(h, now) == 0 and self.timed(h, now):
                self.start(key, h)
        for key, h in list(self.halls.items()):
            self.ping(h, now)
            self.hall_info(key, h, now)

    def serve(self, srv):
        while True:
            self.tick(time.monotonic())
            socks = [srv] + list(self.pending) + list(self.new) + list(self.where) + list(self.games)
            readable, writable, _ = select.select(socks, [s for s, q in self.out.items() if q], [], 0.05)
            for s in writable:
                if s in self.out and not self.flush(s):
                    self.drop(s)
            for s in readable:
                if s is srv:
                    self.accept(srv)
                    continue
                if s not in self.ip:
                    continue                    # closed earlier in this round
                try:
                    d = s.recv(4096)
                except (BlockingIOError, InterruptedError):
                    continue
                except OSError:
                    d = b""
                if not d:
                    self.drop(s)
                elif s in self.pending:
                    self.authenticate(s, d)
                elif s in self.new:
                    self.inbuf[s] += d
                    self.read_hello(s)
                elif s in self.games:
                    self.inbuf[s] += d
                    self.forward(s)
                elif s in self.where:
                    m = self.halls[self.where[s]]["m"][s]
                    if m["v3"]:                 # its answers to 'P'; before protocol 3, what it sends is ignored
                        self.inbuf[s] += d
                        self.hall_frames(s, m, time.monotonic())


def where(host, port):
    return ("[%s]:%d" if ":" in host else "%s:%d") % (host, port)


def listen(host, port):
    """IPv4, or IPv6 when host holds a ':' ("::" takes IPv4 clients too where the system allows it)."""
    v6 = ":" in host
    srv = socket.socket(socket.AF_INET6 if v6 else socket.AF_INET, socket.SOCK_STREAM)
    if os.name == "nt":                         # on Windows SO_REUSEADDR would let two relays share the port
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
    else:
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    if v6 and host == "::":
        try:
            srv.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 0)
        except (OSError, AttributeError):
            pass
    try:
        srv.bind((host, port))
    except OSError as e:
        sys.exit("relay: cannot listen on %s (%s)" % (where(host, port), e))
    srv.listen(16)
    srv.setblocking(False)
    return srv


def main(argv=None):
    ap = argparse.ArgumentParser(description="Saturn online relay: a game-agnostic TCP relay for NetLink games.")
    ap.add_argument("--host", default="127.0.0.1", help="address to listen on (0.0.0.0: every IPv4 interface; ::, IPv6 too)")
    ap.add_argument("--port", type=int, default=4822)
    ap.add_argument("--players", type=int, default=2, help="seats of a protocol 1 game, 2..16 (later protocols declare theirs)")
    ap.add_argument("--start", type=float, default=10.0,
                    help="seconds without a new human after which a hall with enough players starts (0: only when full)")
    ap.add_argument("--bots-per-game", type=int, default=1, help="bots in one game at most (0: no limit)")
    ap.add_argument("--max", type=int, default=200, help="connections at most (0: no limit)")
    ap.add_argument("--per-ip", type=int, default=8, help="connections from one IP address at most (0: no limit)")
    ap.add_argument("--pending-per-ip", type=int, default=4,
                    help="connections from one IP address not yet authenticated or greeted, at most (0: no limit)")
    ap.add_argument("--secret", default="", help="AUTH secret; prefer the environment variable RELAY_SECRET")
    ap.add_argument("--hide-addresses", action="store_true",
                    help="log a short hash instead of each console's address, the same for one address during a run")
    a = ap.parse_args(argv)
    if not 2 <= a.players <= 16:
        sys.exit("relay: --players must be 2..16")
    if min(a.start, a.bots_per_game, a.max, a.per_ip, a.pending_per_ip) < 0:
        sys.exit("relay: options must not be negative")
    secret = (a.secret or os.environ.get("RELAY_SECRET", "")).encode("utf-8")
    if len(secret) > 255:
        sys.exit("relay: the secret is 255 bytes at most")
    global HIDE_KEY
    if a.hide_addresses:
        HIDE_KEY = os.urandom(16)
    srv = listen(a.host, a.port)
    log("listening on %s, protocol 1 games of %d, start %s, %s" % (
        where(a.host, a.port), a.players, "after %g s" % a.start if a.start else "when full", "secret required" if secret else "no secret"))
    try:
        Relay(a, secret).serve(srv)
    except KeyboardInterrupt:
        log("stopped")
    finally:
        srv.close()


if __name__ == "__main__":
    main()
