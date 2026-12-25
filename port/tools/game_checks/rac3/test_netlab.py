# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""netlab.py's connections, comparison and verdict (no game needed).

    python3 -m unittest discover -s port/tools/game_checks/rac3 -p test_netlab.py
"""
import contextlib
import io
import json
import math
import random
import socket
import tempfile
import threading
import time
import unittest
from pathlib import Path

import badlink
import netlab
import nettrace


def way(spec: str, seed: int = 1) -> badlink.Way:
    return badlink.Way(badlink.parse(spec)[0], random.Random(seed))


class FaultsTest(unittest.TestCase):
    def test_words_count_for_both_directions_or_one(self):
        up, down = badlink.parse("delay=80 up.loss=3 hold=200/3000")
        self.assertEqual((up.delay, up.loss, up.hold), (80, 3, (200, 3000)))
        self.assertEqual((down.delay, down.loss), (80, 0))
        for wrong in ("lag=3", "delay", "delay=-1", "hold=3", "left.loss=3", "delay=1/2"):
            with self.assertRaises(ValueError, msg=wrong):
                badlink.parse(wrong)

    def test_every_case_is_well_formed(self):
        for case in netlab.CASES:
            for faults in case.lines().values():
                badlink.parse(faults)
            for computer in (case.host_pc, case.guest_pc):
                netlab.Computer(computer, threading.Event())
        self.assertEqual(len({c.name for c in netlab.CASES}), len(netlab.CASES))
        with self.assertRaises(ValueError):
            netlab.Computer("freeze=50/50", threading.Event())

    def test_losses_have_their_share_and_come_in_runs(self):
        for burst in (1, 4):
            w = way(f"loss=10 burst={burst}")
            lost = [not w.datagram(t * 10.0, t * 10.0, 100) for t in range(40000)]
            runs = sum(1 for a, b in zip([False] + lost, lost) if b and not a)
            self.assertAlmostEqual(sum(lost) / len(lost), 0.1, delta=0.02)
            self.assertAlmostEqual(sum(lost) / runs, burst if burst > 1 else 1, delta=0.3)

    def test_only_the_plain_delay_counts_before_the_faults_begin(self):
        w = way("delay=50 loss=100 noudp=1")
        self.assertEqual(w.datagram(5, -1, 100), [55])
        self.assertEqual(w.stream(5, -1, 100), 55)
        self.assertEqual(w.datagram(5, 1, 100), [])

    def test_a_hold_lets_all_go_at_once(self):
        w = way("hold=200/1000")
        self.assertEqual({w.datagram(t, t, 100)[0] for t in (800.0, 900.0, 999.0)}, {1000.0})
        self.assertEqual(w.datagram(500, 500, 100), [500])

    def test_a_slow_line_queues_and_then_drops(self):
        w = way("rate=80")  # 10 bytes a ms
        self.assertEqual([w.datagram(0, 0, 1000)[0] for _ in range(3)], [100, 200, 300])
        self.assertIn([], [w.datagram(0, 0, 1000) for _ in range(4)])

    def test_tcp_keeps_its_order_and_loses_nothing(self):
        w = way("delay=20 jitter=100 loss=20 drop=300/2000 rate=500")
        at = [w.stream(t * 5.0, t * 5.0, 200) for t in range(4000)]
        self.assertEqual(at, sorted(set(at)))
        self.assertTrue(all(a >= t * 5.0 + 20 for t, a in enumerate(at)))


class LinkTest(unittest.TestCase):
    """The relay between real sockets."""

    def setUp(self):
        self.tcp = socket.create_server(("127.0.0.1", 0))
        self.port = self.tcp.getsockname()[1]
        self.udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.udp.bind(("127.0.0.1", self.port))
        self.udp.settimeout(2)
        self.tcp.settimeout(2)
        self.links = []

    def tearDown(self):
        for link in self.links:
            link.stop()
        self.tcp.close()
        self.udp.close()

    def link(self, spec: str) -> badlink.BadLink:
        self.links.append(badlink.BadLink(("127.0.0.1", self.port), spec).start())
        return self.links[-1]

    def client(self, link: badlink.BadLink) -> socket.socket:
        out = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        out.connect((link.address, link.port))
        out.settimeout(2)
        self.addCleanup(out.close)
        return out

    def test_udp_goes_there_and_back_with_the_delay(self):
        client = self.client(self.link("delay=60"))
        began = time.monotonic()
        client.send(b"one")
        data, addr = self.udp.recvfrom(99)
        self.udp.sendto(data + b"!", addr)
        self.assertEqual(client.recv(99), b"one!")
        self.assertGreaterEqual(time.monotonic() - began, 0.12)

    def test_a_new_address_still_works_both_ways(self):
        link = self.link("rebind=100")
        client = self.client(link)
        client.send(b"a")
        _, first = self.udp.recvfrom(99)
        time.sleep(0.2)
        client.send(b"b")
        _, second = self.udp.recvfrom(99)
        self.assertNotEqual(first, second)
        self.udp.sendto(b"c", second)
        self.assertEqual(client.recv(99), b"c")

    def test_a_cut_breaks_tcp_and_a_new_connection_is_let_in(self):
        link = self.link("cut=150")
        client = socket.create_connection((link.address, link.port), 2)
        self.addCleanup(client.close)
        far = self.tcp.accept()[0]
        self.addCleanup(far.close)
        client.sendall(b"hello")
        self.assertEqual(far.recv(99), b"hello")
        with self.assertRaises((ConnectionResetError, EOFError)):
            if not client.recv(99):
                raise EOFError
        again = socket.create_connection((link.address, link.port), 2)
        self.addCleanup(again.close)
        newer = self.tcp.accept()[0]
        self.addCleanup(newer.close)
        again.sendall(b"back")
        self.assertEqual(newer.recv(99), b"back")


def run(seconds: float = 30, late: float = 0, warp_at: float = math.inf) -> nettrace.Track:
    """A player who runs squares of 5 units a side at 7.5 units a second, seen LATE ms later."""
    track = nettrace.Track()
    for tick in range(int(seconds * 60)):
        ms = tick * 1000 / 60
        way_done = max(ms - late, 0) / 1000 * 7.5
        side, along = divmod(way_done % 20, 5)
        x, y = [(along, 0), (5, along), (5 - along, 5), (0, 5 - along)][int(side)]
        track.ms.append(int(ms))
        track.pos.append((x + (500 if ms - late >= warp_at else 0), y, 0.0))
        track.hp.append(50.0)
        track.item.append(1)
    return track


class CompareTest(unittest.TestCase):
    def test_a_late_view_is_only_late(self):
        view = nettrace.compare(run(), run(late=180))
        self.assertAlmostEqual(view.delay, 180, delta=15)
        self.assertLess(view.error_p95, 0.1)
        self.assertEqual((view.jumps, view.hp_wrong), (0, 0))
        self.assertLess(view.stopped, 60)

    def test_stops_and_jumps_are_found(self):
        shown = run(late=100)
        for begin in range(300, 1500, 300):          # every 5 s the picture stands for 0.4 s, then jumps
            for i in range(begin, begin + 24):
                shown.pos[i] = shown.pos[begin]
        view = nettrace.compare(run(), shown)
        self.assertGreater(view.jumps, 4)
        self.assertGreater(view.biggest, 1)
        self.assertGreater(view.stopped, 2000)

    def test_a_respawn_is_not_a_jump(self):
        view = nettrace.compare(run(warp_at=15000), run(late=150, warp_at=15000))
        self.assertEqual(view.jumps, 0)
        self.assertGreater(view.seconds, 15)

    def test_wrong_hit_points_are_found(self):
        shown = run(late=100)
        for i in range(600, 900):
            shown.hp[i] = 20.0
        self.assertGreater(nettrace.compare(run(), shown).hp_wrong, 4000)

    def test_hits_are_given_to_the_weapon_of_that_time(self):
        def see(ms, hp, morph=0):
            return (f"probe see ms={ms} nt=0 me=1 ev=1 slot=1 own=1 x=0 y=0 z=0 hp={hp} item=1 veh=0 "
                    f"state=2 morph={morph}\n")
        with tempfile.TemporaryDirectory() as folder:
            host, guest = Path(folder, "host"), Path(folder, "guest")
            host.write_text("probe arm nt=1 ms=1000 gadget=5\nprobe arm nt=2 ms=2000 gadget=7\nprobe arm nt=3 ms=3000 gadget=9\n")
            guest.write_text(see(900, 15) + see(1100, 12) + see(1200, 12)
                             + "[info] rac3: claim from=0 to=1 weapon=1 damage=3.00 ago=2 counts\n"
                             + see(2100, 0) + see(2200, 15)
                             + see(3100, 15, 9) + see(3200, 15, 9) + see(3300, 15))
            hits = nettrace.weapons(host, guest)
        self.assertEqual(hits[5], {"damage": 3, "hits": 1, "kills": 0, "morphs": 0, "claims": {"counts": 1}})
        self.assertEqual(hits[7], {"damage": 12, "hits": 1, "kills": 1, "morphs": 0, "claims": {}})
        self.assertEqual(hits[9]["morphs"], 1)

    def test_ticks_and_their_gap(self):
        track = run(10)
        track.ms = [ms + (500 if ms > 5000 else 0) for ms in track.ms]
        t = nettrace.ticks(track)
        self.assertAlmostEqual(t.rate, 57, delta=1)
        self.assertGreater(t.gap, 500)

    def test_mines_are_compared_by_thrower_and_shot(self):
        def mine(shot, times, own, place, rest=5):
            return "".join(f"probe mine ms={ms} slot=0 shot={shot} own={own} st={rest} x={place} y=0 z=0\n" for ms in times)
        with tempfile.TemporaryDirectory() as folder:
            thrower, other = Path(folder, "host"), Path(folder, "guest")
            thrower.write_text(mine(1, (1000, 9000), 1, 5) + mine(2, (2000, 4000), 1, 8) + mine(3, (3000, 9000), 1, 9))
            other.write_text(mine(1, (1100, 9100), 0, 5.5) + mine(3, (3100, 4000), 0, 9) + mine(9, (20000,), 0, 0))
            self.assertEqual(nettrace.mines(thrower, other),
                             {"thrown": 3, "missing": 1, "gone_early": 1, "stayed": 0, "off": 0.5})

    def test_flags_may_be_a_second_apart(self):
        def flag(ms, state, by, x, home, red=0):
            return (f"probe flag ms={ms} nt=0 me=0 ev=1 team=1 st={state} by={by} x={x} y=0 z=0 home={home} "
                    f"blue=0 red={red}\n")
        def story(late, drop=9, score=1):
            # Taken at 5 s, dropped at 10 s, taken at 15 s, home at 20 s with a point.
            out = ""
            for ms in range(0, 30000, 100):
                t = ms - late
                state, by, x, home, red = (1, -1, 0, 1, 0) if t < 5000 else (2, 0, 5, 0, 0) if t < 10000 else \
                    (1, -1, drop, 0, 0) if t < 15000 else (2, 0, 5, 0, 0) if t < 20000 else (1, -1, 0, 1, score)
                out += flag(ms, state, by, x, home, red)
            return out
        with tempfile.TemporaryDirectory() as folder:
            one, two = Path(folder, "host"), Path(folder, "guest")
            one.write_text(story(0))
            two.write_text(story(600))
            good = nettrace.flags(one, two)
            two.write_text(story(3000))
            late = nettrace.flags(one, two)
            two.write_text(story(300, drop=14, score=0))
            wrong = nettrace.flags(one, two)
        self.assertEqual((good["state"], good["place"], good["score"]), (0, 0, 0))
        self.assertEqual(good["events"][0], {"taken": 2, "dropped": 1, "scored": 1, "returned": 0})
        self.assertEqual(good["events"][0], good["events"][1])
        self.assertAlmostEqual(late["state"], 2000, delta=200)
        self.assertGreater(wrong["place"], 3000)
        self.assertGreater(wrong["score"], 5000)
        self.assertEqual(wrong["events"][1]["returned"], 1)

    def test_the_host_runs_only_with_the_flag(self):
        presses = [list(map(int, (p.split(":")[0], *p.split(":")[2:3]))) for p in
                   netlab.carry(1000, netlab.FLAG_SECONDS * 60).split(",")]
        self.assertTrue(all(1000 <= at < 1000 + netlab.FLAG_SECONDS * 60 for at, _ in presses))
        runs = [at for at, hold in presses if hold == netlab.WALK_FRAMES]
        self.assertTrue(runs)
        for at in runs:
            second = (at - 1000) / 60 + netlab.START_GAP
            self.assertTrue(any(begin <= second < end for begin, end in netlab.FLAG_RUNS))

    def test_the_longest_disagreement_about_an_object_counts(self):
        def turret(ms, hp, own):
            return f"probe guber ms={ms} nt=0 me=0 ev=0 uid=7 own={own} hp={hp}\n"
        def unit(ms):
            return f"probe unit ms={ms} nt=0 me=0 ev=0 uid=9 hp=1\n"
        def light(ms, hp):
            return f"probe guber ms={ms} nt=0 me=0 ev=0 uid=8 own=-1 hp={hp}\n"
        with tempfile.TemporaryDirectory() as folder:
            host, guest = Path(folder, "host"), Path(folder, "guest")
            host.write_text("".join(turret(ms, 5, 0) + unit(ms) + light(ms, "-nan") for ms in range(1000, 9000, 1000)))
            guest.write_text("".join(turret(ms, 5 if ms < 5000 else 4, 1 if ms == 2000 else -1) + light(ms, "0.0")
                                     + (unit(ms) if ms > 3000 else "") for ms in range(1000, 9000, 1000)))
            found = nettrace.world(host, guest)
        self.assertEqual((found["looks"], found["missing"], found["health"], found["two_masters"]), (8, 3, 4, 1))

    def test_two_builds_are_compared_by_their_middle_run(self):
        def report(folder, *delays):
            for n, delay in enumerate(delays):
                view = {"added": delay, "delay_p95": 200, "error_p95": 0.1, "error_mean": 0.05, "jumps": 0, "stopped": 0, "hp_wrong": 0}
                Path(folder, str(n)).mkdir(parents=True)
                Path(folder, str(n), "report.json").write_text(json.dumps([{"case": "far", "view": {"host": view}}]))
            return ",".join(str(Path(folder, str(n))) for n in range(len(delays)))
        with tempfile.TemporaryDirectory() as folder, contextlib.redirect_stdout(io.StringIO()):
            old, same, slow = (report(Path(folder, name), *d) for name, d in
                               (("old", (90, 100, 400)), ("same", (105, 60, 300)), ("slow", (150, 160, 80))))
            self.assertEqual((netlab.compare(old, same), netlab.compare(old, slow)), (0, 1))


if __name__ == "__main__":
    unittest.main()
