# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Compares what two consoles showed of one player, from the `probe see` lines of their logs.

Both clients run on one computer and share its clock, so the owner's lines say where the player
really was at each moment, and the other console's lines say how late and how wrong it showed that.
"""

from __future__ import annotations

import bisect
import math
import re
from dataclasses import dataclass, field
from pathlib import Path

SEE = re.compile(r"probe see ms=(\d+) nt=(-?\d+) me=(-?\d+) ev=1 slot=(\d+) own=(\d) x=(\S+) y=(\S+) z=(\S+) "
                 r"hp=(\S+) item=(-?\d+) veh=(\d)(?:.* morph=(\d+))?")
MOVEMENT = re.compile(r"rac3: movement gen=\d+ session=\d+ received=(\d+) repaired=(\d+) lost=(\d+) doubles=(\d+)")

LOOK_BACK_MS = 3000   # nothing is judged this long after a warp or the start
LOOK_AHEAD_MS = 200   # a place sent with the player's speed added may be shown before they are there
LAP_MS = 1500         # the longest delay that is looked for: after more a player who runs in a square is back there
STEP_MS = 10          # how finely
MOVING = 0.5          # units a second: slower than this is standing
WARP = 40.0           # units a second: faster than this is a respawn or a teleport, not a run
THERE = 0.15          # units: this near is the same place
LOST = 1.0            # units: this far from the path near the last delay, the player is searched again
JUMP = 1.0            # units: more than the player's own way in that time by this much is a jump
SETTLE_MS = 1500      # around a warp nothing is judged


@dataclass
class Track:
    """One player as one console showed them: times in ms, positions, hit points."""
    ms: list[int] = field(default_factory=list)
    pos: list[tuple[float, float, float]] = field(default_factory=list)
    hp: list[float] = field(default_factory=list)
    item: list[int] = field(default_factory=list)
    rode: int = 0         # samples in a vehicle

    def at(self, ms: float) -> tuple[float, float, float]:
        """The position at MS, on the line between the two samples around it."""
        i = bisect.bisect_right(self.ms, ms)
        if i == 0:
            return self.pos[0]
        if i == len(self.ms):
            return self.pos[-1]
        t0, t1 = self.ms[i - 1], self.ms[i]
        k = (ms - t0) / (t1 - t0) if t1 > t0 else 1.0
        return tuple(a + (b - a) * k for a, b in zip(self.pos[i - 1], self.pos[i]))

    def between(self, begin: float, end: float) -> "Track":
        a, b = bisect.bisect_left(self.ms, begin), bisect.bisect_right(self.ms, end)
        return Track(self.ms[a:b], self.pos[a:b], self.hp[a:b], self.item[a:b])


@dataclass
class View:
    """How well one console showed another's player."""
    delay: float = math.nan       # ms, median
    delay_p95: float = math.nan
    error_p95: float = math.nan   # units off the player's real path
    error_mean: float = math.nan  # the same, all moments: steadier from run to run
    jumps: float = math.nan       # a minute
    biggest: float = 0            # units, the biggest jump
    stopped: float = math.nan     # ms a minute shown standing while the player moved
    seconds: float = 0            # how long the player moved and was compared
    hp_wrong: float = 0           # ms, the longest time the hit points differed beyond the delay


@dataclass
class Ticks:
    """How evenly a console's own game ran."""
    rate: float = math.nan        # ticks a second
    gap: float = 0                # ms, the longest time without one


def read(log: Path) -> tuple[dict[int, Track], dict[int, Track]]:
    """The tracks of a log by slot: this console's own players, and the others as it showed them."""
    own: dict[int, Track] = {}
    others: dict[int, Track] = {}
    with log.open(errors="replace") as lines:
        for line in lines:
            m = SEE.search(line)
            if not m:
                continue
            track = (own if m[5] == "1" else others).setdefault(int(m[4]), Track())
            track.ms.append(int(m[1]))
            track.pos.append((float(m[6]), float(m[7]), float(m[8])))
            track.hp.append(float(m[9]))
            track.item.append(int(m[10]))
            track.rode += m[11] == "1"
    return own, others


def percentile(values: list[float], share: float) -> float:
    if not values:
        return math.nan
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, int(share * len(ordered)))]


def ticks(track: Track) -> Ticks:
    if len(track.ms) < 2:
        return Ticks()
    seconds = (track.ms[-1] - track.ms[0]) / 1000
    return Ticks((len(track.ms) - 1) / seconds if seconds else math.nan,
                 max(b - a for a, b in zip(track.ms, track.ms[1:])))


def warps(track: Track) -> list[int]:
    """When the player was put somewhere else: respawns, teleporters."""
    out = []
    for i in range(1, len(track.ms)):
        # Ticks after a stall come at once, so the time between two of them is never under one tick.
        seconds = max(track.ms[i] - track.ms[i - 1], 16) / 1000
        if math.dist(track.pos[i], track.pos[i - 1]) > max(WARP * seconds, JUMP):
            out.append(track.ms[i])
    return out


def compare(real: Track, shown: Track) -> View:
    """How SHOWN, another console's track of a player, follows REAL, their own."""
    view = View()
    if len(real.ms) < 60 or len(shown.ms) < 60:
        return view
    bad = warps(real)

    def judged(ms: float) -> bool:
        i = bisect.bisect_left(bad, ms - LOOK_BACK_MS - SETTLE_MS)
        return i == len(bad) or bad[i] > ms

    def going(ms: float) -> bool:
        return all(math.dist(real.at(ms - s), real.at(ms - s - 50)) > MOVING * 0.05 for s in (100, 200, 300))

    # The delay: how far back on the real path the shown place is nearest. The search starts at the
    # last answer, so a player who runs in circles is not matched to another lap.
    delays, errors = [], []
    last = None
    stopped = jumps = moved = 0.0
    for i in range(1, len(shown.ms)):
        now, before = shown.ms[i], shown.ms[i - 1]
        if now - LOOK_BACK_MS < real.ms[0] or now > real.ms[-1] + 200 or not judged(now):
            last = None
            continue
        if last is None or i % 3 == 0:
            span = range(-LOOK_AHEAD_MS, LAP_MS, STEP_MS) if last is None else \
                range(max(-LOOK_AHEAD_MS, int(last) - 300), min(int(last) + 300, LAP_MS), STEP_MS)
            place = shown.pos[i]
            error, late = min((math.dist(place, real.at(now - d)), d) for d in span)
            # Lost after a jump of the delay: look again, but not as far as the player's last lap.
            if error > LOST and last is not None:
                span = range(-LOOK_AHEAD_MS, LAP_MS, STEP_MS)
                other = min((math.dist(place, real.at(now - d)), d) for d in span)
                error, late = other if other[0] < error / 2 else (error, late)
            speed = math.dist(real.at(now - late + 50), real.at(now - late - 50)) * 10
            if speed > MOVING:
                delays.append(late)
                errors.append(error)
                last = late
            elif last is None:
                last = 0
        gap = now - before
        way = math.dist(shown.pos[i], shown.pos[i - 1])
        # The most the player really moved in any such time around the shown moment.
        real_way = max(math.dist(real.at(now - last + s), real.at(now - last + s - max(gap, 17)))
                       for s in (-100, 0, 100))
        if real_way > MOVING * max(gap, 17) / 1000:
            moved += gap
            # Nobody can show the first step at once, so a player who sets off is not judged. A player who is
            # already shown where they are now cannot be late.
            if way < 0.1 * real_way and going(now - last) and math.dist(shown.pos[i], real.at(now)) > THERE:
                stopped += gap
        if way > real_way + JUMP:
            jumps += 1
            view.biggest = max(view.biggest, way)
    if not delays or not moved:
        return view
    minutes = moved / 60000
    view.delay, view.delay_p95 = percentile(delays, 0.5), percentile(delays, 0.95)
    view.error_p95, view.error_mean = percentile(errors, 0.95), sum(errors) / len(errors)
    view.jumps, view.stopped, view.seconds = jumps / minutes, stopped / minutes, moved / 1000
    view.hp_wrong = hp_wrong(real, shown)
    return view


def hp_wrong(real: Track, shown: Track) -> float:
    """The longest time SHOWN had hit points that REAL had not had for a second."""
    longest, since = 0.0, None
    for i in range(0, len(shown.ms), 6):
        ms = shown.ms[i]
        recent = real.between(ms - 1000, ms).hp
        if not recent or any(abs(shown.hp[i] - hp) < 0.6 for hp in recent):
            since = None
            continue
        since = ms if since is None else since
        longest = max(longest, ms - since)
    return longest


def movement(log: Path) -> dict[str, int]:
    """The client's own count of movement packets at the end of the match."""
    found = MOVEMENT.findall(log.read_text(errors="replace"))
    return dict(zip(("received", "repaired", "lost", "doubles"), map(int, found[-1]))) if found else {}


ARM = re.compile(r"probe arm nt=-?\d+ ms=(\d+) gadget=(\d+)")
CLAIM = re.compile(r"rac3: claim from=\d+ to=\d+ weapon=\d+ damage=\S+ ago=-?\d+ (.+)")


def weapons(shooter: Path, target: Path) -> dict[int, dict]:
    """What each weapon SHOOTER was given did to TARGET's player, by both logs."""
    turns = [(int(ms), int(gadget)) for ms, gadget in ARM.findall(shooter.read_text(errors="replace"))]
    out: dict[int, dict] = {gadget: {"damage": 0.0, "hits": 0, "kills": 0, "morphs": 0, "claims": {}} for _, gadget in turns}
    now, hp, creature = 0, {}, {}
    with target.open(errors="replace") as lines:
        for line in lines:
            if (m := SEE.search(line)) and m[5] == "1":
                now, slot, points = int(m[1]), int(m[4]), float(m[9])
                lost = hp.get(slot, points) - points
                hp[slot] = points
                morphed = (m[12] or "0") != "0"
                turn = bisect.bisect_right(turns, (now, math.inf)) - 1
                if morphed and not creature.get(slot) and turn >= 0:
                    out[turns[turn][1]]["morphs"] += 1
                creature[slot] = morphed
                if lost > 0.05 and turn >= 0:
                    mine = out[turns[turn][1]]
                    mine["damage"] += lost
                    mine["hits"] += 1
                    mine["kills"] += points <= 0
            elif m := CLAIM.search(line):
                turn = bisect.bisect_right(turns, (now, math.inf)) - 1
                if turn >= 0:
                    claims = out[turns[turn][1]]["claims"]
                    claims[m[1]] = claims.get(m[1], 0) + 1
    return out


MINE = re.compile(r"probe mine ms=(\d+) slot=(\d+) shot=(\d+) own=(\d) st=(\d+) x=(\S+) y=(\S+) z=(\S+)")
MINE_AT_REST = 4      # a bit of the mine's state
NEAR = 60.0           # units: an AI unit this near to a player moves on their console
MINE_LATE_MS = 1000   # a copy that goes this much before or after the thrower's is wrong


def read_mines(log: Path) -> dict[tuple[int, int], dict]:
    """The thrown mines of a log by thrower and shot: when it was here, and where it lay last."""
    out: dict[tuple[int, int], dict] = {}
    with log.open(errors="replace") as lines:
        for line in lines:
            if not (m := MINE.search(line)) or m[5] == "0":
                continue
            ms, key = int(m[1]), (int(m[2]), int(m[3]))
            mine = out.get(key)
            # The shot's number starts again after a while.
            if mine is None or ms - mine["gone"] > 5000:
                mine = out[key] = {"own": m[4] == "1", "since": ms, "rest": None, "place": None}
            mine["gone"] = ms
            if int(m[5]) & MINE_AT_REST:
                mine["rest"] = mine["rest"] or ms
                mine["place"] = tuple(map(float, m.group(6, 7, 8)))
    return out


def mines(thrower: Path, other: Path) -> dict[str, float]:
    """How OTHER's console showed the mines thrown on THROWER's."""
    real = {key: mine for key, mine in read_mines(thrower).items() if mine["own"]}
    shown = read_mines(other)
    end = max((mine["gone"] for mine in shown.values()), default=0)
    out = {"thrown": 0, "missing": 0, "gone_early": 0, "stayed": 0, "off": 0.0}
    for key, mine in real.items():
        # The last ones may still be on their way when the match ends.
        if mine["since"] > end - 2000:
            continue
        out["thrown"] += 1
        copy = shown.get(key)
        if copy is None:
            out["missing"] += 1
            continue
        late = copy["gone"] - mine["gone"]
        out["gone_early"] += late < -MINE_LATE_MS
        out["stayed"] += late > MINE_LATE_MS
        if mine["place"] and copy["place"]:
            out["off"] = max(out["off"], math.dist(mine["place"], copy["place"]))
    return out


FLAG = re.compile(r"probe flag ms=(\d+) .*? team=(-?\d+) st=(\d+) by=(-?\d+) x=(\S+) y=(\S+) z=(\S+) home=(\d) "
                  r"blue=(-?\d+) red=(-?\d+)")
FLAG_CARRIED = 2
FLAG_LATE_MS = 1000   # the consoles may show a flag's state this much apart
FLAG_NEAR = 2.0       # units: this near is the same place


@dataclass
class Flag:
    """One look of one console at a flag."""
    ms: int
    state: tuple[int, int]   # what it is, and who carries it
    pos: tuple[float, float, float]
    home: bool
    score: tuple[int, int]   # blue's and red's captures


def read_flags(log: Path) -> dict[int, list[Flag]]:
    """The looks at each team's flag."""
    out: dict[int, list[Flag]] = {}
    with log.open(errors="replace") as lines:
        for line in lines:
            if m := FLAG.search(line):
                out.setdefault(int(m[2]), []).append(
                    Flag(int(m[1]), (int(m[3]), int(m[4])), (float(m[5]), float(m[6]), float(m[7])),
                         m[8] == "1", (int(m[9]), int(m[10]))))
    return out


def flag_events(looks: list[Flag]) -> dict[str, int]:
    """What one console saw happen to a flag."""
    out = {"taken": 0, "dropped": 0, "scored": 0, "returned": 0}
    for a, b in zip(looks, looks[1:]):
        was, now = a.state[0] == FLAG_CARRIED, b.state[0] == FLAG_CARRIED
        if now:
            out["taken"] += not was
        elif not b.home:
            out["dropped"] += was
        elif was or not a.home:
            out["scored" if sum(b.score) > sum(a.score) else "returned"] += 1
    return out


def flags(one: Path, two: Path) -> dict:
    """How long two consoles did not agree about a flag: the longest time in ms in which one showed a
    state, place or score that the other did not have within a second before or after."""
    first, second = read_flags(one), read_flags(two)
    out: dict = {"flags": min(len(first), len(second)), "looks": 0, "state": 0, "place": 0, "score": 0, "events": []}
    for looks_of in (first, second):
        seen = [flag_events(looks) for looks in looks_of.values()]
        out["events"].append({what: sum(e[what] for e in seen) for what in ("taken", "dropped", "scored", "returned")})
    for team in first.keys() & second.keys():
        for shown, other in ((first[team], second[team]), (second[team], first[team])):
            times = [look.ms for look in other]
            since: dict[str, int] = {}
            for look in shown:
                if look.ms - FLAG_LATE_MS < times[0] or look.ms + FLAG_LATE_MS > times[-1]:
                    continue
                out["looks"] += 1
                near = other[bisect.bisect_left(times, look.ms - FLAG_LATE_MS):bisect.bisect_right(times, look.ms + FLAG_LATE_MS)]
                same = [o for o in near if o.state == look.state]
                for what, wrong in (("state", not same),
                                    ("place", bool(same) and all(math.dist(o.pos, look.pos) > FLAG_NEAR for o in same)),
                                    ("score", all(o.score != look.score for o in near))):
                    if not wrong:
                        since.pop(what, None)
                    else:
                        out[what] = max(out[what], look.ms - since.setdefault(what, look.ms) + 1)
    return out


OBJECT = re.compile(r"probe (unit|guber|veh) ms=(\d+) .*? ev=0 .*?(?:uid|id)=(\S+) (.*)")
WORD = re.compile(r"(\w+)=(\S+)")


def objects(log: Path) -> dict[int, dict[str, dict[str, str]]]:
    """The AI units, turrets, nodes and vehicles of a log: by the time of each look, then by id."""
    out: dict[int, dict[str, dict[str, str]]] = {}
    with log.open(errors="replace") as lines:
        for line in lines:
            if m := OBJECT.search(line):
                out.setdefault(int(m[2]), {})[m[3]] = {"kind": m[1]} | dict(WORD.findall(m[4]))
    return out


def world(one: Path, two: Path, near_ms: int = 600) -> dict[str, float]:
    """How long, in looks a second apart, two consoles did not agree about an object: the longest run
    in which it was on one only, had other hit points, or was in the charge of both."""
    first, second = objects(one), objects(two)
    times = sorted(second)
    runs: dict[tuple[str, str], int] = {}
    out = {"looks": 0, "missing": 0, "health": 0, "two_masters": 0, "unit_off": 0.0}
    players = [track for log in (one, two) for track in read(log)[0].values()]
    off: list[float] = []
    for ms in sorted(first):
        i = bisect.bisect_left(times, ms)
        near = min(times[max(i - 1, 0):i + 1], key=lambda t: abs(t - ms), default=None)
        if near is None or abs(near - ms) > near_ms:
            continue
        out["looks"] += 1
        a, b = first[ms], second[near]
        for uid in a.keys() | b.keys():
            x, y = a.get(uid), b.get(uid)
            faults = {"missing": x is None or y is None}
            if x and y:
                # Every console counts an AI unit's hits itself, and only its owner's count ends it.
                # Things without hit points have other data there, which can be no number.
                health = [str(o.get("hp")) for o in (x, y)]
                faults["health"] = x["kind"] != "unit" and health[0] != health[1] and "nan" not in "".join(health)
                faults["two_masters"] = x["kind"] == "guber" and min(int(x.get("own", -1)), int(y.get("own", -1))) >= 0
                if x["kind"] == "unit" and "x" in x and "x" in y:
                    here, there = (tuple(float(o[axis]) for axis in "xyz") for o in (x, y))
                    # On a console whose player is far away a unit only stands at the ends of its way.
                    if all(math.dist(here, track.at(ms)) < NEAR for track in players):
                        off.append(math.dist(here, there))
            for what, wrong in faults.items():
                runs[uid, what] = runs.get((uid, what), 0) + 1 if wrong else 0
                out[what] = max(out[what], runs[uid, what])
    out["unit_off"] = percentile(off, 0.95) if off else 0.0
    return out
