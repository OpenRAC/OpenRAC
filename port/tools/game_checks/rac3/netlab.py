#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Plays online matches on bad connections and slow computers, with nobody and no screen needed.

Two real clients and a real server run on this computer. Each client reaches the server through its
own bad connection (badlink.py). A script plays both. Every frame, each client writes down where it
shows every player. The check then compares that with where the player really was: how late, how far
off, how many jumps and stops, and whether the game's own ticks kept time.

    netlab.py list                                   every case, what it does and its limits
    netlab.py run CASE... --server-jar JAR --exe GAME --data DATA
    netlab.py run quick|all ...                      the short set, or everything
    netlab.py run my --host "delay=90 loss=4" --guest "hold=300/5000" --guest-pc "freeze=80/900" ...
    netlab.py read DIR                               the report of an old run again

A case fails when a number is over its limit. DIR/CASE holds each client's log, and DIR/report.json
all numbers. --env NAME=VALUE gives both clients a debug variable (docs/port/DEBUGGING.md), for
example OPENRAC_RAC3_MP_STOCK=1 to see the disc's own netcode. The words of a connection are in
badlink.py --help.

A computer's faults: freeze=MS/EVERY stops the game for MS, each EVERY ms (a slow or busy computer).
hang=MS@AT stops it once, AT ms into the match.
"""

from __future__ import annotations

import argparse
import json
import math
import os
import signal
import statistics
import sys
import threading
import time
from collections.abc import Callable
from concurrent.futures import ThreadPoolExecutor
from dataclasses import asdict, dataclass, field
from pathlib import Path

import badlink
import menus
import nettrace
import online

TICKS = 60                 # a second, on both discs online
MATCH_SECONDS = 45         # how long a case is played, after both are in
STARTS = 2900              # frames from the online menu to the match, about
WALK_FRAMES = 40           # one side of the square each player runs
GUNS = (1, 2, 3, 4, 5, 6, 7)  # by the game's numbers
MINES, MORPH, WRENCH = 6, 9, 10
WEAPON_SECONDS = 10        # how long each is fired
FLAG_SECONDS = 70          # a match with flags is played this long at least
FLAG_WRONG_MS = 200        # beyond the second the consoles may be apart
FLAG_EVENTS = {"taken": 3, "dropped": 2, "scored": 1, "returned": 1}  # what `flags` makes happen, at least
OBJECT_LOOKS = 5           # one a second: this long the consoles may disagree about an object


@dataclass
class Limits:
    """The most a case may show. Delays are on top of the connection's own."""
    delay: float = 150       # ms, median
    error: float = 1.0       # units, 95 % of the time
    jumps: float = 1         # a minute
    stopped: float = 300     # ms a minute
    rate: float = 57         # ticks a second, at least
    lost: float = 0          # movement packets never repaired, percent


@dataclass
class Case:
    name: str
    about: str
    host: str = ""           # the connection of each
    guest: str = ""
    host_pc: str = ""        # the computer of each
    guest_pc: str = ""
    limits: Limits = field(default_factory=Limits)
    quick: bool = False
    weapons: tuple = ()      # the host attacks the guest with each of them
    ride: bool = False       # the host drives a vehicle and fires from it
    units: bool = False      # both walk where one team's AI units patrol
    flags: bool = False      # Capture the Flag: the host takes the guest's flag, drops it and brings it home
    split: bool = False      # two players on each screen
    more: tuple = ()         # the connections of the third player and those after
    host_options: tuple = () # lines of each one's settings.ini
    guest_options: tuple = ()

    def lines(self) -> dict[str, str]:
        """The connection of each player."""
        return {"host": self.host, "guest": self.guest} | {f"guest{n}": faults for n, faults in enumerate(self.more, 2)}


def both(name: str, about: str, faults: str, quick: bool = False, **limits: float) -> Case:
    return Case(name, about, faults, faults, limits=Limits(**limits), quick=quick)


def fight(name: str, about: str, faults: str, weapons: tuple = GUNS) -> Case:
    # The host is put behind the guest every second, so its view of the way is not judged.
    return Case(name, about, faults, faults, weapons=weapons,
                limits=Limits(delay=math.inf, error=math.inf, jumps=math.inf, stopped=math.inf))


LATENCY = ("responsive_controls = 1", "low_latency_frames = 1", "frame_rate = display")
CASES = [
    both("clean", "a perfect line", "", quick=True, error=0.6, jumps=0, stopped=200),
    both("cable", "20 ms, a good home line", "delay=10 jitter=2", error=0.7, jumps=0, stopped=300),
    both("wifi", "40 ms with 1 % loss in runs", "delay=20 jitter=8 loss=1 burst=2", quick=True, delay=180),
    both("far", "200 ms, another continent", "delay=100 jitter=5"),
    both("very-far", "600 ms, over the old UDP limit", "delay=300 jitter=10", quick=True, stopped=450),
    both("bad", "100 ms with 5 % loss", "delay=50 jitter=20 loss=5 burst=2", quick=True, delay=200, stopped=600, jumps=2),
    both("awful", "160 ms with 15 % loss in runs of 4", "delay=80 jitter=40 loss=15 burst=4", delay=320, stopped=3000,
         jumps=6, error=2, lost=3),
    both("jitter", "every packet 0 to 120 ms late", "delay=20 jitter=120", delay=250, stopped=600),
    both("shuffle", "30 % of packets out of order, 20 % twice", "delay=30 reorder=30 dup=20"),
    both("hold", "Wi-Fi that stops for 250 ms every 3 s", "delay=20 hold=250/3000", delay=300, stopped=3000, jumps=2),
    both("outage", "all is lost for 700 ms every 8 s", "delay=20 drop=700/8000", delay=300, stopped=6000, jumps=8, error=3,
         lost=5),
    both("spikes", "the ping goes from 40 to 300 ms for a second, every 6 s", "delay=20 spike=260/6000", delay=350,
         stopped=3000, jumps=4),
    both("slow-line", "96 kbit/s each way", "delay=30 rate=96", delay=250, stopped=600),
    both("no-udp", "a network that blocks UDP", "delay=30 noudp=1", quick=True, delay=200),
    both("no-udp-loss", "no UDP and 3 % loss: TCP waits", "delay=40 noudp=1 loss=3", delay=400, stopped=6000, jumps=10,
         error=3),
    both("udp-dies", "UDP stops working 15 s into the match", "delay=30 udpoff=15000", stopped=3000, jumps=4, lost=3),
    Case("uneven", "one player is near, the other far with loss", "delay=8", "delay=120 jitter=30 loss=4 burst=2",
         limits=Limits(delay=220, stopped=600, jumps=2)),
    Case("bad-upload", "the guest's upload loses 8 %, the download is fine", "delay=15", "delay=25 up.loss=8 up.burst=3",
         limits=Limits(delay=220, stopped=900, jumps=2)),
    Case("bad-download", "the guest's download loses 8 %", "delay=15", "delay=25 down.loss=8 down.burst=3",
         limits=Limits(delay=220, stopped=900, jumps=2)),
    Case("new-address", "the guest's address changes in the match", "delay=20", "delay=30 rebind=15000",
         limits=Limits(stopped=4000, jumps=4, lost=5)),
    Case("reconnect", "the guest's connection breaks once", "delay=20", "delay=30 cut=15000",
         limits=Limits(delay=250, stopped=15000, jumps=8, error=3, lost=100)),
    Case("slow-pc", "the guest's computer manages about 40 frames a second", "delay=20", "delay=20", "", "freeze=12/25",
         limits=Limits(rate=50, delay=250, stopped=1500), quick=True),
    Case("very-slow-pc", "about 20 frames a second", "delay=20", "delay=20", "", "freeze=33/50",
         limits=Limits(rate=50, delay=300, stopped=3000, jumps=4)),
    Case("hitches", "the guest's game stops for 150 ms every 2 s", "delay=20", "delay=20", "", "freeze=150/2000",
         limits=Limits(rate=55, delay=300, stopped=6000, jumps=4)),
    Case("host-hitches", "the same, for the host", "delay=20", "delay=20", "freeze=150/2000", "",
         limits=Limits(rate=55, delay=300, stopped=6000, jumps=4)),
    Case("hang", "the guest's game stops for 4 s once", "delay=20", "delay=20", "", "hang=4000@12000",
         limits=Limits(rate=50, delay=300, stopped=9000, jumps=6, error=3, lost=100)),
    Case("phone", "a slow phone on weak Wi-Fi", "delay=15", "delay=35 jitter=30 loss=3 burst=3 hold=120/2500", "",
         "freeze=10/25", limits=Limits(rate=50, delay=300, stopped=3000, jumps=4)),
    Case("options", "both read the pad late and queue few frames (Graphics, Latency)", *2 * ("delay=10 jitter=2",),
         host_options=LATENCY, guest_options=LATENCY),
    Case("options-far", "the host with these options, on a far line", *2 * ("delay=50 jitter=10 loss=2",),
         host_options=LATENCY, limits=Limits(delay=200, stopped=600)),
    fight("weapons", "every gun on a perfect line", ""),
    fight("weapons-far", "every gun at 200 ms with 2 % loss", "delay=50 jitter=10 loss=2"),
    fight("weapons-no-udp", "every gun with UDP blocked", "delay=40 noudp=1"),
    fight("wrench", "the wrench at 200 ms with 2 % loss", "delay=50 jitter=10 loss=2", (WRENCH,)),
    fight("morph", "the Morph-o-Ray at 200 ms with 2 % loss", "delay=50 jitter=10 loss=2", (MORPH,)),
    Case("split", "two players on each screen, on good Wi-Fi", *2 * ("delay=20 jitter=8 loss=1 burst=2",),
         limits=Limits(delay=180), split=True),
    Case("vehicle", "the host drives, on a good home line", "delay=10 jitter=2", "delay=10 jitter=2",
         limits=Limits(error=2), ride=True),
    Case("vehicle-far", "the host drives, 200 ms with 2 % loss", *2 * ("delay=50 jitter=10 loss=2",),
         limits=Limits(error=4, jumps=4, stopped=1000), ride=True),
    fight("mines", "the mine launcher at 200 ms with 2 % loss", "delay=50 jitter=10 loss=2", (MINES,)),
    Case("units", "both players among the AI units, 100 ms with 2 % loss", *2 * ("delay=25 jitter=8 loss=2",), units=True,
         limits=Limits(stopped=600, jumps=4)),
    Case("flags", "Capture the Flag at 200 ms with 2 % loss", *2 * ("delay=50 jitter=10 loss=2",), flags=True,
         limits=Limits(delay=math.inf, error=math.inf, jumps=math.inf, stopped=math.inf)),
    Case("three", "three players on good home lines", *2 * ("delay=15 jitter=4",), more=("delay=20 jitter=4",)),
    Case("four", "four players: near, far, lossy and without UDP", "delay=10", "delay=80 jitter=10",
         more=("delay=25 jitter=10 loss=3 burst=2", "delay=20 noudp=1"),
         limits=Limits(delay=220, stopped=900, jumps=2)),
]


# The guest is brought back to a place out of every turret's reach (map 40), or the bases' turrets
# would hurt the players too.
MEETS = ["OPENRAC_RAC3_MP_PROBE_WARP=" + "+".join(f"*:354,539,201@{at}" for at in range(2, 125, 4))]
PATROL = ["OPENRAC_RAC3_MP_PROBE_WARP=*:584,295,201@2"]
RIDES = {"host": ["OPENRAC_RAC3_MP_PROBE_RIDE=1"], "guest": ["OPENRAC_RAC3_MP_PROBE_RIDE=2"]}

# The match runs for about 13 s when the first presses come (START_GAP), and these times count from its
# start. The host carries the flag to the guests' place of the duels, out of the turrets' reach. It dies
# there with the flag, takes the flag there again and brings it home. The second time it only dies, and
# the guest touches the flag.
START_GAP = 13
FLAG_STEPS = {
    "host": ["OPENRAC_RAC3_MP_PROBE_FLAGS=take@8+die@25+take@35+home@41+take@51+die@65",
             "OPENRAC_RAC3_MP_PROBE_WARP=*:354,539,201@14+*:354,539,201@57"],
    "guest": ["OPENRAC_RAC3_MP_PROBE_FLAGS=back@72"]}
FLAG_RUNS = ((16, 24), (59, 64))   # when the host runs with it


def armed(weapons: tuple) -> list[str]:
    return [f"OPENRAC_RAC3_MP_PROBE_ARM={','.join(map(str, weapons))}/{WEAPON_SECONDS}", "OPENRAC_RAC3_MP_PROBE_DUEL=4"]


class Computer(threading.Thread):
    """Makes one client's computer slow: stops and continues its process, by its own pid."""

    def __init__(self, spec: str, start: threading.Event):
        super().__init__(daemon=True)
        self.freeze, self.every, self.hang, self.hang_at = 0.0, 0.0, 0.0, 0.0
        for word in spec.split():
            name, _, value = word.partition("=")
            if name == "freeze":
                self.freeze, self.every = (float(v) / 1000 for v in value.split("/"))
            elif name == "hang":
                self.hang, self.hang_at = (float(v) / 1000 for v in value.split("@"))
            else:
                raise ValueError(f"not a computer's fault: {word}")
        if (self.freeze or self.hang) and not hasattr(signal, "SIGSTOP"):
            raise ValueError("a slow computer needs Linux or macOS")
        if self.freeze and self.freeze >= self.every:
            raise ValueError("freeze=MS/EVERY needs MS under EVERY")
        self.begin, self.over, self.process = start, threading.Event(), None

    def _stop_for(self, seconds: float) -> None:
        try:
            self.process.send_signal(signal.SIGSTOP)
            time.sleep(seconds)
        finally:
            self.process.send_signal(signal.SIGCONT)

    def run(self) -> None:
        if not self.freeze and not self.hang:
            return
        self.begin.wait()
        began = time.monotonic()
        turn = began
        while not self.over.is_set() and self.process.poll() is None:
            if self.hang and time.monotonic() - began >= self.hang_at:
                self._stop_for(self.hang)
                self.hang = 0
            if self.freeze:
                self._stop_for(self.freeze)
            # The turns keep their time, so the share of the computer does not depend on this one.
            turn = max(turn + (self.every or 0.05), time.monotonic())
            time.sleep(max(turn - time.monotonic(), 0))


def walk(start: int, frames: int, turn: int) -> str:
    """Runs squares, with a jump at some corners. TURN lets the two players do different things."""
    sticks = [(128, 0), (255, 128), (128, 255), (0, 128)]
    out = []
    for i in range(frames // WALK_FRAMES):
        x, y = sticks[(i * turn) % 4]
        at = start + i * WALK_FRAMES
        out.append(f"{at}:0:{WALK_FRAMES}:{x}:{y}")
        if i % 5 == 4:
            out.append(f"{at + 10}:{menus.BUTTONS['cross']:x}:6:{x}:{y}")
    return ",".join(out)


def attack(start: int, frames: int, weapon: int) -> str:
    """Attacks again and again, standing. The Morph-o-Ray has to hold on to its target."""
    button, hold, every = {WRENCH: ("square", 6, 40), MORPH: ("circle", 580, 600)}.get(weapon, ("circle", 10, 30))
    return ",".join(f"{at}:{menus.BUTTONS[button]:x}:{hold}" for at in range(start, start + frames, every))


def respawn(start: int, frames: int) -> str:
    """Stands, and comes back when it died."""
    return ",".join(f"{at}:{menus.BUTTONS['cross']:x}:6" for at in range(start, start + frames, 150))


def drive(start: int, frames: int) -> str:
    """Gets in, drives in curves with the gas held, fires, gets out, and that again."""
    gas, shot = menus.BUTTONS["cross"], menus.BUTTONS["r1"]
    out = [f"{at}:{menus.BUTTONS['triangle']:x}:6" for at in range(start, start + frames, 7 * TICKS)]
    for n, at in enumerate(range(start + 300, start + frames, 90)):
        side = (255, 128, 0, 128)[n % 4]
        out += [f"{at}:{gas:x}:80:{side}:0", f"{at + 80}:{gas | shot:x}:10:{side}:0"]
    return ",".join(out)


def carry(start: int, frames: int) -> str:
    """Runs with the flag for a while, twice. Else stands, and comes back when it died."""
    out, at = [], START_GAP
    for begin, end in (*FLAG_RUNS, (START_GAP + frames // TICKS, None)):
        out.append(respawn(start + (at - START_GAP) * TICKS, (begin - at) * TICKS))
        if end:
            out.append(walk(start + (begin - START_GAP) * TICKS, (end - begin) * TICKS, 1))
            at = end
    return ",".join(filter(None, out))


def part(case: Case, name: str, turn: int, frames: int) -> tuple[list[str], Callable[[int], str]]:
    """What the player NAME does in CASE: debug variables, and the presses from a start frame on."""
    if case.weapons and name == "host":
        return armed(case.weapons), lambda start: attack(start, frames, case.weapons[0])
    if case.weapons:
        return MEETS, lambda start: respawn(start, frames)
    if case.flags:
        return FLAG_STEPS[name], (lambda start: carry(start, frames)) if name == "host" else \
            (lambda start: respawn(start, frames))
    if case.ride and name == "host":
        return RIDES[name], lambda start: drive(start, frames)
    if case.units and name == "guest":
        return PATROL, lambda start: walk(start, frames, 1 + 2 * turn)
    return RIDES[name] if case.ride else [], lambda start: walk(start, frames, 1 + 2 * turn)


def in_match_soon(logs: list[Path], timeout: float) -> bool:
    """Waits until each client shows both players."""
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if all(log.is_file() and "probe see " in log.read_text(errors="replace")[-20000:] for log in logs):
            return True
        time.sleep(0.5)
    return False


def play(case: Case, a: argparse.Namespace) -> dict:
    """Plays one case and returns its numbers."""
    out = a.out / case.name
    out.mkdir(parents=True, exist_ok=True)
    begin, started = threading.Event(), time.monotonic()
    server = menus.LocalServer(a.server_jar, a.java, out / "server")
    server.start()
    links, computers = {}, {}
    result: dict = {"case": case.name, "about": case.about}
    seconds = WEAPON_SECONDS * max(len(case.weapons), 3) if case.weapons else a.seconds
    if case.flags:
        seconds = max(seconds, FLAG_SECONDS)
    frames = STARTS + seconds * TICKS
    settings = argparse.Namespace(**vars(a) | {
        "out": out, "frames": frames, "window_size": "320x180", "aspect": "16:9", "shots": False,
        "timeout": 120 + seconds * 4, "ask_rules": False,
        "env": ["OPENRAC_NO_RENDER=1", "OPENRAC_SOFTWARE_GL=1", "SDL_VIDEODRIVER=offscreen",
                "OPENRAC_RAC3_MP_PROBE=1,corr", *a.env]})
    try:
        slow = {"host": case.host_pc, "guest": case.guest_pc}
        for number, (name, faults) in enumerate(case.lines().items()):
            links[name] = link = badlink.BadLink(("127.0.0.1", server.port), faults, a.seed + 2 * number,
                                                  f"127.0.0.{2 + number}")
            link.wait()
            link.start()
            computers[name] = Computer(slow.get(name, ""), begin)
        with ThreadPoolExecutor(len(links)) as pool:
            runs = {}
            for turn, name in enumerate(links):
                def ready(process, name=name):
                    computers[name].process = process
                    computers[name].start()
                env, presses = part(case, name, turn, seconds * TICKS)
                options = {"host": case.host_options, "guest": case.guest_options}.get(name, ())
                own = argparse.Namespace(**vars(settings) | {"env": settings.env + env, "options": options})
                spec = online.GUEST if name != "host" else online.HOST_CTF if case.flags else online.HOST
                second = None
                if case.split:
                    spec = online.HOST_SPLIT if name == "host" else online.GUEST_SPLIT
                    second = lambda menu, turn=turn: walk(menu + STARTS, seconds * TICKS, 3 - 2 * turn)
                runs[name] = pool.submit(online.play, name, spec, own, links[name].port, started=ready,
                                         address=links[name].address, second=second,
                                         extra=lambda menu, presses=presses: presses(menu + STARTS))
            logs = [out / name / "run.log" for name in runs]
            result["met"] = in_match_soon(logs, 150)
            for link in links.values():
                link.begin()
            begin.set()
            result["exit"] = {name: run.result()["code"] for name, run in runs.items()}
    finally:
        begin.set()
        for computer in computers.values():
            computer.over.set()
        for link in links.values():
            link.stop()
        server.stop()
    result["links"] = {n: {"up": k.up.counts, "down": k.down.counts} for n, k in links.items()}
    result["seconds"] = round(time.monotonic() - started)
    return judge(case, result, out)


def way(case: Case, viewer: str, other: str) -> float:
    """The connection's own delay from the player OTHER to VIEWER, in ms: up there, down here."""
    specs = case.lines()
    up, down = badlink.parse(specs[other])[0], badlink.parse(specs[viewer])[1]
    return sum(f.delay + f.jitter / 2 for f in (up, down))


def judge(case: Case, result: dict, out: Path) -> dict:
    """Adds the numbers of the logs and what is over a limit."""
    problems = result["problems"] = []
    seen = {}
    for name in case.lines():
        log = out / name / "run.log"
        seen[name] = nettrace.read(log)
        result.setdefault("movement", {})[name] = nettrace.movement(log)
        if result["exit"][name] != 0:
            problems.append(f"{name}: exit {result['exit'][name]}")
    if not result["met"]:
        problems.append("the players never met in a match")
    limits = case.limits
    for viewer, (own, others) in seen.items():
        for track in own.values():
            t = nettrace.ticks(track)
            result.setdefault("ticks", {})[viewer] = asdict(t)
            if not t.rate >= limits.rate:
                problems.append(f"{viewer}: {t.rate:.1f} ticks a second, at least {limits.rate:g}")
        for other, slot, real in ((o, *own) for o in seen if o != viewer for own in seen[o][0].items()):
            view = nettrace.compare(real, others.get(slot, nettrace.Track()))
            numbers = asdict(view) | {"added": view.delay - way(case, viewer, other)}
            seen_as = f"{viewer}<{other}" if case.more else f"{viewer}<slot {slot}" if case.split else viewer
            result.setdefault("view", {})[seen_as] = numbers
            for what, value, most, unit in (
                    ("added delay", numbers["added"], limits.delay, "ms"), ("off by", view.error_p95, limits.error, "units"),
                    ("jumps", view.jumps, limits.jumps, "a minute"), ("stopped", view.stopped, limits.stopped, "ms a minute")):
                if value > most or (math.isnan(value) and most < math.inf):
                    problems.append(f"{viewer} sees {other}: {what} {value:.1f} {unit}, at most {most:g}")
        counts = result["movement"][viewer]
        if counts and counts["lost"] * 100 > limits.lost * max(counts["received"], 1):
            problems.append(f"{viewer}: {counts['lost']} of {counts['received']} movement packets lost for good")
    logs = {name: out / name / "run.log" for name in seen}
    result["world"] = {f"{name}<host": nettrace.world(logs["host"], log) for name, log in logs.items() if name != "host"}
    result["mines"] = {f"{viewer}<{thrower}": found for viewer in logs for thrower in logs if viewer != thrower
                       and (found := nettrace.mines(logs[thrower], logs[viewer]))["thrown"]}
    for pair, objects in result["world"].items():
        problems += [f"{pair}: {text} for {objects[what]} looks in a row" for what, text in
                     (("missing", "an object was on one console only"), ("health", "an object's health differed"),
                      ("two_masters", "an object was in the charge of both")) if objects[what] > OBJECT_LOOKS]
    if case.weapons:
        hits = result["weapons"] = nettrace.weapons(out / "host" / "run.log", out / "guest" / "run.log")
        problems += [f"weapon {w} never {'morphed' if w == MORPH else 'hurt'} the guest" for w in case.weapons
                     if not hits.get(w, {}).get("morphs" if w == MORPH else "damage")]
    if case.flags:
        found = result["flags"] = nettrace.flags(logs["host"], logs["guest"])
        if "mode=ctf" not in logs["host"].read_text(errors="replace"):
            problems.append("the match was not Capture the Flag")
        if found["flags"] != 2 or not found["looks"]:
            problems.append(f"{found['flags']} flags were compared, not 2")
        problems += [f"the consoles did not agree about a flag's {what} for {found[what]} ms (after {nettrace.FLAG_LATE_MS} ms)"
                     for what in ("state", "place", "score") if found[what] > FLAG_WRONG_MS]
        problems += [f"{name}: a flag was {what} {seen_by[what]} times, not {least}"
                     for name, seen_by in zip(logs, found["events"]) for what, least in FLAG_EVENTS.items()
                     if seen_by[what] < least]
        if found["events"][0] != found["events"][1]:
            problems.append(f"the consoles counted other flag events: {found['events'][0]}, {found['events'][1]}")
    if case.ride and not any(track.rode for track in seen["host"][0].values()):
        problems.append("the host never got in a vehicle")
    result["ok"] = not problems
    return result


def report(results: list[dict]) -> str:
    """The table that is printed."""
    head = f"{'case':16}{'':6}{'viewer':14}{'delay':>7}{'added':>7}{'p95':>7}{'off':>7}{'jumps':>7}{'stopped':>9}{'ticks':>7}{'gap':>6}"
    rows = [head]
    for r in results:
        for n, viewer in enumerate(r["view"]):
            # A duel's target stands and is warped about, so its movement says nothing.
            v, t = {} if "weapons" in r else r["view"].get(viewer, {}), r["ticks"].get(viewer.split("<")[0], {})
            get = lambda d, k: d.get(k, math.nan)
            rows.append(f"{r['case'] if not n else '':16}{('ok' if r['ok'] else 'FAIL') if not n else '':6}{viewer:14}"
                        f"{get(v, 'delay'):7.0f}{get(v, 'added'):7.0f}{get(v, 'delay_p95'):7.0f}{get(v, 'error_p95'):7.2f}"
                        f"{get(v, 'jumps'):7.1f}{get(v, 'stopped'):9.0f}{get(t, 'rate'):7.1f}{get(t, 'gap'):6.0f}")
        rows += [f"{'':16}{pair}: objects missing {w['missing']}, health wrong {w['health']}, two masters {w['two_masters']} looks, "
                 f"units off by {w['unit_off']:.2f}" for pair, w in r.get("world", {}).items()]
        rows += [f"{'':16}{pair}: {m['thrown']} mines thrown, {m['missing']} never seen, {m['gone_early']} gone early, "
                 f"{m['stayed']} stayed, off by {m['off']:.2f}" for pair, m in r.get("mines", {}).items()]
        if f := r.get("flags"):
            rows.append(f"{'':16}flags: " + ", ".join(f"{what} {n}" for what, n in f["events"][0].items())
                        + f"; wrong for more than a second: state {f['state']} ms, place {f['place']} ms, score {f['score']} ms")
        for weapon, w in r.get("weapons", {}).items():
            rows.append(f"{'':16}weapon {weapon}: {w['damage']:.1f} hit points lost in {w['hits']} hits, {w['kills']} kills, "
                        f"{w['morphs']} morphs, "
                        f"claims {', '.join(f'{n} {why}' for why, n in w['claims'].items()) or 'none'}")
        rows += [f"{'':16}! {p}" for p in r["problems"]]
    rows.append("delay, added, p95, stopped (a minute) and gap in ms; off in units; jumps a minute; ticks a second")
    return "\n".join(rows)


# What compare looks at: the words, and how much more is still the same (two runs never are).
SAME = {"added": ("delay", 10), "delay_p95": ("delay, the worst 5 %", 30), "error_p95": ("off", 0.05),
        "error_mean": ("off, the mean", 0.015), "jumps": ("jumps", 1.4), "stopped": ("stopped", 100),
        "hp_wrong": ("health wrong", 300)}


def read_reports(folders: str) -> dict[tuple[str, str], dict[str, float]]:
    """The middle value of each number over the reports in FOLDERS (OUT,OUT,...), by case and viewer."""
    values: dict[tuple[str, str], dict[str, list[float]]] = {}
    for folder in folders.split(","):
        for r in json.loads((Path(folder) / "report.json").read_text()):
            for viewer, view in ({} if "weapons" in r else r["view"]).items():
                for name in SAME:
                    values.setdefault((r["case"], viewer), {}).setdefault(name, []).append(view[name])
    return {key: {name: statistics.median(v) for name, v in numbers.items()} for key, numbers in values.items()}


def compare(old: str, new: str) -> int:
    """Prints both builds side by side. Returns how many numbers got worse."""
    before, after = read_reports(old), read_reports(new)
    worse = 0
    print(f"{'case':16}{'viewer':14}" + "".join(f"{name:>18}" for name in SAME))
    for key in (k for k in before if k in after):
        cells = []
        for name, (_, slack) in SAME.items():
            a, b = before[key][name], after[key][name]
            bad = b > a + slack or math.isnan(b)
            worse += bad
            cells.append(f"{a:.4g} > {b:.4g}{' !' if bad else ' +' if b < a - slack else '  '}".rjust(18))
        print(f"{key[0]:16}{key[1]:14}" + "".join(cells))
    print(f"old > new; + better, ! worse: {worse} worse")
    return worse


def chosen(names: list[str], a: argparse.Namespace) -> list[Case]:
    by_name = {c.name: c for c in CASES}
    out: list[Case] = []
    for name in names:
        if name == "all":
            out += CASES
        elif name == "quick":
            out += [c for c in CASES if c.quick]
        elif name == "my":
            out.append(Case("my", "from the command line", a.host, a.guest, a.host_pc, a.guest_pc))
        elif name in by_name:
            out.append(by_name[name])
        else:
            raise SystemExit(f"no case {name}; see netlab.py list")
    return list(dict((c.name, c) for c in out).values())


def main(argv: list[str]) -> int:
    top = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = top.add_subparsers(dest="command", required=True)
    commands.add_parser("list")
    p = commands.add_parser("read")
    p.add_argument("out", type=Path)
    p = commands.add_parser("compare", help="two builds' results, OUT or OUT,OUT,... of each")
    p.add_argument("old")
    p.add_argument("new")
    p = commands.add_parser("run")
    p.add_argument("cases", nargs="+")
    p.add_argument("--server-jar", type=Path, required=True)
    p.add_argument("--exe", type=Path, required=True)
    p.add_argument("--data", type=Path, required=True)
    p.add_argument("--java", default="java")
    p.add_argument("--out", type=Path, default=Path("build/rac3-netlab"))
    p.add_argument("--version", choices=tuple(menus.TICKS), default="pal")
    p.add_argument("--seconds", type=int, default=MATCH_SECONDS, help="how long each match is played")
    p.add_argument("--seed", type=int, default=1, help="another seed, other losses")
    p.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) // 4), help="matches at once")
    p.add_argument("--env", action="append", default=[], metavar="NAME=VALUE")
    for name in ("host", "guest", "host-pc", "guest-pc"):
        p.add_argument(f"--{name}", default="", metavar="FAULTS", help="for the case `my`")
    a = top.parse_args(argv)
    if a.command == "list":
        for c in CASES:
            print(f"{c.name:16}{c.about}{'  [quick]' if c.quick else ''}")
            print(f"{'':16}{', '.join(f'{k} {v:g}' for k, v in asdict(c.limits).items())}")
        return 0
    if a.command == "compare":
        return 1 if compare(a.old, a.new) else 0
    if a.command == "read":
        by_name = {c.name: c for c in CASES}
        results = [judge(by_name.get(r["case"], Case("my", "")), r | {"view": {}, "ticks": {}}, a.out / r["case"])
                   for r in json.loads((a.out / "report.json").read_text())]
    else:
        a.out = a.out.resolve()
        a.out.mkdir(parents=True, exist_ok=True)
        with ThreadPoolExecutor(a.jobs) as pool:
            results = list(pool.map(lambda c: play(c, a), chosen(a.cases, a)))
    (a.out / "report.json").write_text(json.dumps(results, indent=1))
    print(report(results))
    return 0 if all(r["ok"] for r in results) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
