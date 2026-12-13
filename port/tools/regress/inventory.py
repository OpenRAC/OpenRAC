# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""What a game has to show, from its own data, and routes that show each of it (docs/port/RENDER_ORACLE.md).

    inventory.py build --levels-dir build/ntsc-levels [--game rac2] [--out inventory.json]
    inventory.py routes INVENTORY [--levels 5,11] [--out routes-inventory.json]
    inventory.py report INVENTORY RUN [RUN ...] [--json]

build lists, for each level, every moby class placed there (its name, how many, a few places),
the tie and shrub classes, the liquid and death-floor surfaces, and the game's items. routes
writes a route set ("inventory"): per level, LL-mobys, where the camera looks at one instance of
each moby class from three distances in turn (a "camera" step a view) with the hero beside it,
and LL-surfaces, where it goes into each liquid. report reads runs made with that set and
--oracle and lists each item with its shots and whether they passed; an item with no shot is a
hole, to be given a route.

Going Commando has no outside camera yet: there the hero stands at each distance from the moby,
turned to it, and the game's camera looks past him.
"""

from __future__ import annotations

import argparse
import colorsys
import json
import math
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
CLASS_NAMES = ROOT / "extractor" / "moby_classes.tsv"
ROUTES = HERE / "routes.json"
# Each game's routes file and the set whose defaults (boot, presses, env) an inventory run takes.
GAMES = {"rac1": (ROUTES, "wide"), "rac2": (HERE / "routes_rac2.json", "rac2-tour")}

# The camera's distances from what it looks at, in game units: close, middle, near the far end of
# what the game draws.
DISTANCES = {"near": 4.0, "middle": 15.0, "far": 45.0}
# Ticks each view is held; the shots of its last ticks count.
SLOT = 30
SETTLE = 10
# A shot passes when the two pictures cover the same pixels this well and few colours differ.
PASS_OVERLAP = 0.95
PASS_COLOUR = 0.02
# Fewer pixels than this drawn on both sides together: too little to judge (a far speck).
LEAST_PIXELS = 400
# Spots where the hero standing opens a menu that holds the game (Maktar's arena list, at the arena), by game
# and level: an item whose views stand this near one goes last, so the rest of the route runs.
MENU_SPOTS = {"rac2": {2: [(443.14, 570.73, 499.0)]}}
MENU_REACH = 60.0


# Collision surfaces worth a look (the ground kind, type & 0x1F): liquids the camera can go into,
# and death floors (src/rac1/world/ground.cpp in RAC-Board names the same ids).
SURFACES = {0: "water", 1: "death floor", 3: "sinking liquid 3", 11: "sinking liquid 11", 13: "sinking liquid 13",
            14: "shallow water"}
LIQUIDS = (0, 3, 11, 13, 14)
# Death floors (lava, a drop) are looked at from above only.
LOOKED_AT = (*LIQUIDS, 1)
# A liquid's views: the camera's height over the surface and its pitch (forward z): above it looking
# down, skimming it, right under it, and deep under it looking up.
LIQUID_VIEWS = {"above": (3.0, -0.6), "skim": (0.05, 0.0), "right under": (-0.3, 0.1), "under": (-2.5, 0.3)}


def surface_colour(kind: int) -> tuple[float, ...]:
    """collision.glb's linear vertex colour of a surface (extractor/collision.py colour())."""
    if kind == 0x1F:
        rgb = (0.55, 0.55, 0.55)
    elif kind == 0:
        rgb = (0.2, 0.45, 1.0)
    else:
        rgb = colorsys.hsv_to_rgb((kind * 0.381966) % 1, 0.8, 0.95)
    return tuple(c ** 2.2 for c in rgb)


def surfaces(glb: Path) -> dict[int, list[list[float]]]:
    """The centres of each wanted surface's upward triangles, from collision.glb's colours."""
    data = glb.read_bytes()
    size = struct.unpack_from("<I", data, 12)[0]
    doc = json.loads(data[20:20 + size])
    blob = data[20 + size + 8:]

    def read(i: int) -> list:
        a = doc["accessors"][i]
        view = doc["bufferViews"][a["bufferView"]]
        width = {"SCALAR": 1, "VEC3": 3, "VEC4": 4}[a["type"]]
        code = {5126: "f", 5125: "I", 5123: "H"}[a["componentType"]]
        start = view.get("byteOffset", 0) + a.get("byteOffset", 0)
        flat = struct.unpack_from(f"<{a['count'] * width}{code}", blob, start)
        return [flat[k:k + width] for k in range(0, len(flat), width)] if width > 1 else list(flat)

    colours = {k: surface_colour(k) for k in SURFACES}
    out: dict[int, list] = {}
    for mesh in doc["meshes"]:
        for prim in mesh["primitives"]:
            if "COLOR_0" not in prim["attributes"]:
                continue
            pos = read(prim["attributes"]["POSITION"])
            col = read(prim["attributes"]["COLOR_0"])
            for k in range(0, len(pos) - 2, 3):
                kind = next((n for n, c in colours.items()
                             if all(abs(col[k][i] - c[i]) < 0.01 for i in range(3))), None)
                if kind is None:
                    continue
                a, b, c = pos[k], pos[k + 1], pos[k + 2]
                u = [b[i] - a[i] for i in range(3)]
                v = [c[i] - a[i] for i in range(3)]
                n = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
                length = math.sqrt(sum(x * x for x in n))
                if length > 0 and abs(n[2]) / length > 0.9:
                    out.setdefault(kind, []).append([round((a[i] + b[i] + c[i]) / 3, 2) for i in range(3)])
    return out


def class_names(path: Path = CLASS_NAMES) -> dict[int, str]:
    """The moby class names of the names file, by class number."""
    names = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if line and not line.startswith("#"):
            cols = line.split("\t")
            if len(cols) >= 2 and cols[0].isdigit():
                names[int(cols[0])] = cols[1]
    return names


def position(placement: dict) -> list[float]:
    """A placement's position, from its matrix, rounded to two places."""
    m = placement["matrix"]
    return [round(m[12], 2), round(m[13], 2), round(m[14], 2)]


def spread(points: list[list[float]], count: int = 3) -> list[list[float]]:
    """Up to count of the points, each the farthest from those picked (different places of one class)."""
    if not points:
        return []
    picked = [points[0]]
    while len(picked) < min(count, len(points)):
        best = max(points, key=lambda p: min(math.dist(p, q) for q in picked))
        if best in picked:
            break
        picked.append(best)
    return picked


def level_inventory(level_dir: Path, names: dict[int, str]) -> dict:
    """One extracted level's moby classes (count, model, places) and its other counts."""
    data = json.loads((level_dir / "placements.json").read_text(encoding="utf-8"))
    mobys: dict[int, list] = {}
    for m in data.get("mobys", []):
        mobys.setdefault(int(m["class"]), []).append(position(m))
    models = {p.stem.removeprefix("moby_") for p in (level_dir / "mobys").glob("moby_*.glb")}
    classes = []
    for c in sorted(mobys):
        classes.append({
            "class": c,
            "name": names.get(c, f"class {c}"),
            "count": len(mobys[c]),
            "model": str(c) in models,
            "places": spread(mobys[c]),
        })
    count = {}
    for kind in ("ties", "shrubs"):
        count[kind] = len({int(t["class"]) for t in data.get(kind, [])})
    found = surfaces(level_dir / "collision.glb") if (level_dir / "collision.glb").exists() else {}
    grounds = [{"kind": k, "name": SURFACES[k], "triangles": len(v), "places": spread(v)} for k, v in sorted(found.items())]
    return {"mobys": classes, "tie_classes": count["ties"], "shrub_classes": count["shrubs"], "surfaces": grounds}


def level_names(game: str) -> dict[str, str]:
    """The levels a route can start in, by number, with their names."""
    path, route_set = GAMES[game]
    data = json.loads(path.read_text(encoding="utf-8"))
    if "levels" in data:
        return {n: v.get("name", f"level {n}") for n, v in data["levels"].items()}
    return {str(r["level"]): r.get("name", f"level {r['level']}")
            for r in data["sets"][route_set]["routes"].values()}


def build(levels_dir: Path, game: str = "rac1") -> dict:
    """The inventory of every extracted level in LEVELS_DIR, with the game's items."""
    # The class names are Ratchet & Clank's; other games' classes go by number.
    names = class_names() if game == "rac1" else {}
    data = json.loads(GAMES[game][0].read_text(encoding="utf-8"))
    known = level_names(game)
    levels = {}
    for d in sorted(levels_dir.glob("level_*")):
        if (d / "placements.json").exists():
            n = int(d.name.removeprefix("level_"))
            levels[str(n)] = {"name": known.get(str(n), f"level {n}"), **level_inventory(d, names)}
    return {"format": 1, "game": game, "levels": levels, "items": data.get("items", {}).get("all", [])}


def look_at(target: list[float], distance: float, heading: float = math.radians(35)) -> list[float]:
    """An eye `distance` from the target, a little above it, looking at it: x y z fx fy fz."""
    fwd = [math.cos(heading), math.sin(heading), -0.45]
    n = math.sqrt(sum(v * v for v in fwd))
    fwd = [v / n for v in fwd]
    aim = [target[0], target[1], target[2] + 1.0]
    eye = [aim[i] - fwd[i] * distance for i in range(3)]
    return [round(v, 3) for v in eye + fwd]


def items_of(level: dict) -> list[dict]:
    """The level's moby classes with a model, each at its first place: what a route visits."""
    return [m for m in level["mobys"] if m["model"] and m["places"]]


def skim(place: list[float], height: float, pitch: float, heading: float = math.radians(35)) -> list[float]:
    """An eye `height` over a surface point, 6 units back, looking along it with forward z `pitch`."""
    fwd = [math.cos(heading), math.sin(heading), pitch]
    n = math.sqrt(sum(v * v for v in fwd))
    fwd = [v / n for v in fwd]
    eye = [place[0] - fwd[0] * 6.0, place[1] - fwd[1] * 6.0, place[2] + height]
    return [round(v, 3) for v in eye + fwd]


def surface_route(number: str, level: dict) -> dict | None:
    """Edge cases: the camera going into each liquid at each of its places, over each death floor."""
    steps, views = [], []
    at = 60
    for ground in level.get("surfaces", []):
        if ground["kind"] not in LOOKED_AT:
            continue
        for p, place in enumerate(ground["places"]):
            for name, (height, pitch) in LIQUID_VIEWS.items():
                if height < 0 and ground["kind"] not in LIQUIDS:
                    continue
                steps.append({"at": at, "camera": skim(place, height, pitch)})
                views.append({"at": at, "item": f"surface {ground['name']}", "view": f"{name} {p}"})
                at += SLOT
    if not views:
        return None
    return {"level": int(number), "name": f"{level['name']}: the camera into each liquid",
            "length": at + SLOT, "steps": steps, "views": views}


def stand_at(target: list[float], distance: float, heading: float = math.radians(35)) -> list[float]:
    """Where the hero stands `distance` from the target, turned to it: x y z yaw."""
    x = target[0] - math.cos(heading) * distance
    y = target[1] - math.sin(heading) * distance
    return [round(x, 2), round(y, 2), round(target[2] + 1.0, 2), round(heading, 4)]


def opens_menu(place: list[float], menus: list[tuple[float, float, float]]) -> bool:
    """Whether a view of the item at `place` stands the hero near a menu spot."""
    stands = [stand_at(place, d)[:3] for d in DISTANCES.values()]
    return any(math.dist(s, spot) < MENU_REACH for s in stands for spot in menus)


def route_of(number: str, level: dict, camera: bool = True, menus: list | None = None) -> dict:
    """A route that views each moby class of LEVEL at each distance."""
    steps, views = [], []
    at = 60
    # sorted() keeps the order of the rest.
    for m in sorted(items_of(level), key=lambda m: opens_menu(m["places"][0], menus or [])):
        place = m["places"][0]
        if camera:
            steps.append({"at": at, "teleport": [place[0] + 2.0, place[1] + 2.0, place[2] + 1.0], "hold_place": 5})
        for name, distance in DISTANCES.items():
            if camera:
                steps.append({"at": at, "camera": look_at(place, distance)})
            else:
                steps.append({"at": at, "teleport": stand_at(place, distance), "hold_place": SLOT})
            views.append({"at": at, "item": f"moby {m['class']} {m['name']}", "view": name})
            at += SLOT
    return {"level": int(number), "name": f"{level['name']}: every moby class, three distances",
            "length": at + SLOT, "steps": steps, "views": views}


def routes(inventory: dict, levels: list[int] | None) -> dict:
    """The inventory routes of each level (optionally only LEVELS), by route key."""
    game = inventory.get("game", "rac1")
    path, route_set = GAMES[game]
    camera = game == "rac1"
    out = {}
    # routes.json (the sequences, rac1's addresses) with the game's own addresses beside them, as
    # routes.py load() puts them together.
    base = json.loads(ROUTES.read_text(encoding="utf-8"))
    own = json.loads(path.read_text(encoding="utf-8"))
    base["addresses"].update({k: v for k, v in own.get("addresses", {}).items() if k != "comment"})
    known = level_names(game)
    for number, level in inventory["levels"].items():
        # Only the levels a route can start in (not the boot program's own views).
        if number in known and (levels is None or int(number) in levels):
            menus = MENU_SPOTS.get(game, {}).get(int(number), [])
            out[f"{int(number):02d}-mobys"] = route_of(number, level, camera, menus)
            if camera and (surface := surface_route(number, level)) is not None:
                out[f"{int(number):02d}-surfaces"] = surface
    # The game's routes file with this one set: regress.py run --routes FILE --set inventory.
    given = own["sets"][route_set]["defaults"]
    defaults = {k: v for k, v in given.items() if k in ("skip", "boot", "env")}
    defaults.update({"length": 2400, "max_frames": 40000, "timeout": 1800})
    base["sets"] = {"inventory": {"comment": "Made by inventory.py routes: each moby class of a level from three distances.",
                                  "defaults": defaults, "routes": out}}
    return base


def judged(shot: dict) -> bool:
    """Whether a shot drew enough to judge (not a far speck)."""
    # No model picture: the tick's list was empty (a load), nothing to judge.
    if shot.get("model") is None:
        return False
    return (shot.get("port") or 0) + shot["model"] >= LEAST_PIXELS


def verdict(shot: dict) -> bool:
    """Whether a shot passes: True when it cannot be judged, else enough overlap and few colours
    off."""
    if not judged(shot):
        return True
    both = max(1, shot.get("both", 0))
    return shot.get("overlap", 0.0) >= PASS_OVERLAP and shot.get("colour_off", 0) / both <= PASS_COLOUR


def report(inventory: dict, runs: list[Path], route_file: dict) -> list[dict]:
    """Each item with the shots that showed it: (route, tick, view, passed)."""
    rows: dict[str, dict] = {}
    for number, level in inventory["levels"].items():
        names = [f"moby {m['class']} {m['name']}" for m in items_of(level)]
        names += [f"surface {g['name']}" for g in level.get("surfaces", []) if g["kind"] in LOOKED_AT]
        for item in names:
            rows[f"{number}:{item}"] = {"level": int(number), "item": item, "shots": []}
    defined = route_file.get("sets", {}).get("inventory", {}).get("routes", {})
    for run in runs:
        info = json.loads((run / "run.json").read_text(encoding="utf-8"))
        for key, meta in info.get("levels", {}).items():
            route = defined.get(key)
            results = run / meta.get("dir", key) / "oracle.json"
            if route is None or not results.exists() or meta.get("control_frame") is None:
                continue
            control = int(meta["control_frame"])
            views = route["views"]
            for shot in json.loads(results.read_text(encoding="utf-8")):
                since = int(shot["tick"]) - control
                for i, v in enumerate(views):
                    end = views[i + 1]["at"] if i + 1 < len(views) else route["length"]
                    if v["at"] + SETTLE <= since < end:
                        row = rows.setdefault(f"{route['level']}:{v['item']}", {"level": route["level"], "item": v["item"], "shots": []})
                        colour = shot.get("colour_off", 0) / max(1, shot.get("both", 0))
                        row["shots"].append({"route": f"{run.name}/{key}", "tick": shot["tick"], "view": v["view"],
                                             "overlap": shot.get("overlap"), "colour_off": round(colour, 4),
                                             "passed": verdict(shot), "judged": judged(shot)})
    out = []
    for row in rows.values():
        shots = row["shots"]
        # "speck": every shot of it drew too little to judge, so it needs a closer view.
        if not shots:
            row["status"] = "hole"
        elif not any(s.get("judged", True) for s in shots):
            row["status"] = "speck"
        else:
            row["status"] = "pass" if all(s["passed"] for s in shots) else "differs"
        out.append(row)
    return sorted(out, key=lambda r: (r["level"], r["item"]))


def main(argv: list[str] | None = None) -> int:
    """Run the build, routes or report command and return the exit code."""
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = p.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build")
    b.add_argument("--levels-dir", type=Path, required=True)
    b.add_argument("--game", choices=sorted(GAMES), default="rac1")
    b.add_argument("--out", type=Path, default=Path("inventory.json"))
    r = sub.add_parser("routes")
    r.add_argument("inventory", type=Path)
    r.add_argument("--levels", help="comma-separated level numbers (default all)")
    r.add_argument("--out", type=Path, default=Path("routes-inventory.json"))
    c = sub.add_parser("report")
    c.add_argument("inventory", type=Path)
    c.add_argument("runs", type=Path, nargs="+")
    c.add_argument("--routes", type=Path, default=Path("routes-inventory.json"))
    c.add_argument("--json", action="store_true")
    a = p.parse_args(argv)
    if a.cmd == "build":
        inv = build(a.levels_dir, a.game)
        a.out.write_text(json.dumps(inv, indent=1) + "\n", encoding="utf-8", newline="\n")
        total = sum(len(lv["mobys"]) for lv in inv["levels"].values())
        print(f"{len(inv['levels'])} levels, {total} moby classes placed, {len(inv['items'])} items: {a.out}")
        return 0
    inv = json.loads(a.inventory.read_text(encoding="utf-8"))
    if a.cmd == "routes":
        levels = [int(x) for x in a.levels.split(",")] if a.levels else None
        out = routes(inv, levels)
        a.out.write_text(json.dumps(out, indent=1) + "\n", encoding="utf-8", newline="\n")
        n = len(out["sets"]["inventory"]["routes"])
        print(f"{n} routes: {a.out}")
        return 0
    rows = report(inv, a.runs, json.loads(a.routes.read_text(encoding="utf-8")))
    if a.json:
        print(json.dumps(rows, indent=1))
        return 0
    counts = {s: sum(1 for r in rows if r["status"] == s) for s in ("pass", "differs", "speck", "hole")}
    for r in rows:
        # The worst of the shots that drew enough to judge.
        shown = [s for s in r["shots"] if s.get("judged", True)]
        worst = min((s["overlap"] or 0.0 for s in shown), default=None)
        colour = max((s.get("colour_off", 0.0) for s in shown), default=0.0)
        worst_text = "" if worst is None else f"  worst overlap {worst:.3f}, colour off {colour:.1%}"
        print(f"{r['level']:>3} {r['status']:<8} {len(r['shots']):>3} shots  {r['item']}{worst_text}")
    print(f"{counts['pass']} pass, {counts['differs']} differ, {counts['speck']} specks, "
          f"{counts['hole']} holes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
