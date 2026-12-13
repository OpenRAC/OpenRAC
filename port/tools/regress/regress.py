#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Gameplay regression runs of the native port (docs/port/REGRESSION.md).

    regress.py run --game rac1-pal|rac1-ntsc|rac1-pal1|rac1-jp|rac2-ntsc|rac3-pal [--set wide|rac2-tour|rac3-tour]
                   [--levels 0-18] [--only KEY,...] [--build DIR] [--jobs N] [--oracle EVERY[:FROM]]
    regress.py compare A B [--fields cam,fw] [--tol position=0.1]
    regress.py baseline save NAME [RUN ...] [--set wide]   (the latest run of each version by default)
    regress.py check NAME [RUN ...] [--set wide]           (the latest runs against the baseline)
    regress.py reach RUN [RUN ...] [--top N] [--json FILE]
    regress.py coverage RUN [RUN ...] [--top N] [--json FILE]  (what the game drew and the port did not)
    regress.py oracle RUN [RUN ...] [--gsref BIN]            (shots of a run --oracle against the PS2 model)
    regress.py native NATIVE_RUN REPLAY_RUN                  (the port's own 2D layer against the game's packets)
    regress.py card --game rac1-pal|rac1-ntsc|rac1-pal1|rac1-jp [--from DIR]  (the prepared memory card, a copy)
    regress.py sets                                          (the route sets and their routes)

A run is a folder (build/regress/runs/<game>[-<set>]-<time>/), latest:<game> (the last run of
that version's standard routes), latest:<game>@<set> (of a set) or baseline:NAME/<game>.
Everything is kept under build/, never committed.
"""

from __future__ import annotations

import argparse
import json
import shutil
import sys
import time
from pathlib import Path

import card as card_mod
import compare as compare_mod
import coverage as coverage_mod
import oracle as oracle_mod
import reach as reach_mod
import routes as routes_mod
import runner


def baselines_dir() -> Path:
    """Where baselines are kept: build/regress/baselines."""
    return runner.REPO / "build" / "regress" / "baselines"


def parse_levels(text: str | None, game: str = "rac1-pal") -> list[int]:
    """The level numbers of a list like "0-3,5" (every level of the game when TEXT is empty)."""
    if not text:
        return list(routes_mod.levels_of(game))
    out = []
    for part in text.split(","):
        if "-" in part:
            a, b = part.split("-", 1)
            out += range(int(a), int(b) + 1)
        elif part.strip():
            out.append(int(part))
    return out


def resolve(spec: str) -> Path:
    """The run folder a spec names: latest:GAME, baseline:NAME or a path (exits when there is
    none)."""
    if spec.startswith("latest:"):
        p = runner.latest(spec.split(":", 1)[1])
        if p is None:
            raise SystemExit(f"{spec}: no run of that version yet")
        return p
    if spec.startswith("baseline:"):
        return baselines_dir() / spec.split(":", 1)[1]
    p = Path(spec)
    if not p.is_dir():
        raise SystemExit(f"{spec}: not a run folder")
    return p


def run_game(meta_path: Path) -> str | None:
    """The game a run played, from its run.json, or None."""
    meta = meta_path / "run.json"
    return json.loads(meta.read_text()).get("game") if meta.exists() else None


def cmd_run(args) -> int:
    """The "run" command: play the routes and write a run folder."""
    build = Path(args.build) if args.build else runner.REPO / "port" / "build" / "release"
    levels = parse_levels(args.levels, args.game) if args.levels or args.set in (None, "standard") else None
    only = [k.strip() for k in args.only.split(",")] if args.only else None
    started = time.monotonic()
    what = f"{len(levels)} levels" if levels is not None else "all routes"
    print(f"{args.game}: {args.set or 'standard'} set, {what}{' ' + args.only if only else ''} from {build}, "
          f"{args.jobs} at once")
    env, settings = dict(args.env or []), dict(args.setting or [])
    if args.oracle:
        # The lists and the shots `regress.py oracle` compares (oracle.py): the PS2's picture shape.
        env = {**oracle_mod.run_env(*oracle_mod.parse_every(args.oracle), native_2d=args.native_2d,
                                     game=args.game), **env}
        settings = {**oracle_mod.SETTINGS, **settings}
    out = runner.run(args.game, levels, build, Path(args.out) if args.out else None, args.jobs,
                     Path(args.data) if args.data else None, Path(args.level_data) if args.level_data else None,
                     Path(args.routes) if args.routes else None, route_set=args.set, only=only,
                     env=env, settings=settings)
    meta = json.loads((out / "run.json").read_text())
    counts = {}
    for r in meta["levels"].values():
        counts[r["status"]] = counts.get(r["status"], 0) + 1
    print(f"{out}: {', '.join(f'{n} {s}' for s, n in sorted(counts.items()))} in {time.monotonic() - started:.0f} s")
    return 0 if set(counts) <= {"ok"} else 1


def print_compare(a: Path, b: Path, fields, tol, levels, noise: dict | None = None, strict: bool = False) -> bool:
    """Prints the comparison; True when nothing diverges. A level in noise (a baseline whose own
    runs already part there) is shown but does not count."""
    results = compare_mod.compare_runs(a, b, fields, tol, levels, strict=strict)
    noisy = 0
    bad = []
    for r in results:
        line = r.line()
        n = (noise or {}).get(str(r.level))
        if r.state == "diverges" and n is not None:
            noisy += 1
            line += f"  [noise: the baseline's own runs part at c={n['c']} on {n['field']}]"
        elif r.state != "same":
            bad.append(r)
        print(line)
    div = sum(1 for r in bad if r.state == "diverges")
    same = len(results) - len(bad) - noisy
    print(f"{same} same, {div} diverge, {noisy} noisy, {len(bad) - div} not compared ({a.name} vs {b.name})")
    return not bad


def noise_of(reference: Path, twins: list[Path]) -> dict:
    """The levels where a baseline's own runs of one build part (the port is not fully
    deterministic: sound and streams follow the real clock): the first tick and field."""
    out = {}
    for twin in twins:
        for r in compare_mod.compare_runs(reference, twin):
            if r.state == "diverges":
                key = str(r.level)
                if key not in out or r.first.c < out[key]["c"]:
                    out[key] = {"c": r.first.c, "field": r.first.field, "twin": twin.name}
    return out


def parse_tol(items: list[str] | None) -> dict:
    """The --tol NAME=VALUE items as a dict (exits on an unknown name)."""
    out = {}
    for item in items or []:
        k, v = item.split("=", 1)
        if k not in compare_mod.DEFAULT_TOLERANCE:
            raise SystemExit(f"--tol {k}: one of {', '.join(compare_mod.DEFAULT_TOLERANCE)}")
        out[k] = float(v)
    return out


def cmd_compare(args) -> int:
    """The "compare" command: compare two runs; 1 when they differ."""
    fields = args.fields.split(",") if args.fields else None
    ok = print_compare(resolve(args.a), resolve(args.b), fields, parse_tol(args.tol),
                       parse_levels(args.levels) if args.levels else None, strict=args.strict)
    return 0 if ok else 1


def latest_runs(route_set: str | None) -> list[Path]:
    """The latest run of each game in ROUTE_SET."""
    return [p for p in (runner.latest(g, route_set) for g in routes_mod.GAMES) if p]


def cmd_baseline_save(args) -> int:
    """The "baseline save" command: keep runs (the latest by default) as a named baseline."""
    runs = [resolve(r) for r in args.runs] if args.runs else latest_runs(args.set)
    if not runs:
        raise SystemExit("no runs to save: regress.py run first")
    dest = baselines_dir() / args.name
    by_game: dict[str, list[Path]] = {}
    for run in runs:
        by_game.setdefault(run_game(run) or run.name, []).append(run)
    for game, game_runs in by_game.items():
        # The first run of a version is the reference; more runs of it (the same build again) are
        # its twins, kept as <game>~2, ~3, ... and read for the noise check compares within.
        stale = [dest / game] + sorted(dest.glob(f"{game}~*"))
        for old in stale:
            if old.exists():
                shutil.rmtree(old)  # the baseline's own copies, made by this command
        targets = []
        for i, run in enumerate(game_runs):
            target = dest / (game if i == 0 else f"{game}~{i + 1}")
            shutil.copytree(run, target)
            targets.append(target)
            print(f"baseline {args.name}/{target.name} <- {run}")
        noise = noise_of(targets[0], targets[1:])
        (targets[0] / "noise.json").write_text(json.dumps(noise, indent=1) + "\n")
        if len(targets) > 1:
            print(f"  {len(noise)} levels part between its own runs: "
                  + (", ".join(f"{k} (c={v['c']} {v['field']})" for k, v in sorted(noise.items(), key=lambda kv: key_order(kv[0])))
                     or "none"))
    return 0


def cmd_check(args) -> int:
    """The "check" command: compare runs with a baseline; 1 when one differs."""
    base = baselines_dir() / args.name
    if not base.is_dir():
        raise SystemExit(f"no baseline {args.name} (regress.py baseline save {args.name})")
    runs = [resolve(r) for r in args.runs] if args.runs else latest_runs(args.set)
    fields = args.fields.split(",") if args.fields else None
    ok = True
    for run in runs:
        game = run_game(run)
        if game is None or not (base / game).is_dir():
            print(f"{run}: no baseline for {game}")
            continue
        print(f"{game}: {run.name} against baseline {args.name}")
        noise_file = base / game / "noise.json"
        noise = json.loads(noise_file.read_text()) if noise_file.exists() else {}
        ok &= check_status(base / game, run)
        ok &= print_compare(base / game, run, fields, parse_tol(args.tol), None, noise)
    return 0 if ok else 1


def cmd_card(args) -> int:
    """The "card" command: prepare the memory card the routes use and print its folder."""
    out = card_mod.prepare(args.game, Path(args.source) if args.source else None)
    print(out)
    return 0


def cmd_sets(args) -> int:
    """The "sets" command: print each route set and its routes."""
    data = routes_mod.load(Path(args.routes)) if args.routes else routes_mod.load()
    for name in routes_mod.sets(data):
        rs = routes_mod.set_routes(name, routes_mod.GAMES[0], data)
        print(f"{name}: {len(rs)} routes")
        for r in rs:
            extra = ", ".join(x for x in (r.start if r.start != "direct" else "", "card" if r.card else "") if x)
            print(f"  {r.key:<18} level {r.level:2d}  {r.name}" + (f"  ({extra})" if extra else ""))
    return 0


def key_order(key: str) -> tuple:
    """Levels in number order, then a set's routes by name."""
    return (0, int(key), "") if key.isdigit() else (1, 0, key)


def check_status(base: Path, run: Path) -> bool:
    """Levels whose outcome changed (ok to crash, no-control to ok)."""
    a = json.loads((base / "run.json").read_text())["levels"]
    b = json.loads((run / "run.json").read_text())["levels"]
    same = True
    for level in sorted(set(a) & set(b), key=key_order):
        if a[level]["status"] != b[level]["status"]:
            same = False
            head = f"level {int(level):2d} {a[level].get('name', ''):<15}" if level.isdigit() else f"{level:<18}"
            print(f"{head} was {a[level]['status']}, now {b[level]['status']}")
    return same


def cmd_reach(args) -> int:
    """The "reach" command: print what the runs reached without right C."""
    files = []
    for r in args.runs:
        files += reach_mod.load_run(resolve(r))
    merged = reach_mod.merge(files)
    for game, rows in sorted(merged.items()):
        print(reach_mod.table(game, rows, args.top))
    if args.json:
        Path(args.json).write_text(json.dumps({g: [r.as_dict() for r in rows] for g, rows in merged.items()}, indent=1))
    return 0


def cmd_report(args) -> int:
    """What stops the game, for the backfill: the runs' crashes and stops, then what they reached."""
    rows: dict[tuple[str, str], dict] = {}

    def row(game: str, name: str, kind: str) -> dict:
        return rows.setdefault((name, kind), {"game": game, "name": name, "kind": kind, "routes": set(), "hits": 0,
                                              "details": set()})

    files = []
    for spec in args.runs:
        run = resolve(spec)
        files += reach_mod.load_run(run)
        meta = json.loads((run / "run.json").read_text())
        game = meta.get("game", "?")
        for r in meta.get("levels", {}).values():
            if r.get("status") in ("ok", None):
                continue
            lines = r.get("notes", [])
            reason = lines[0] if lines else r["status"]
            kind = "stuck" if "stuck" in reason or r["status"] == "hang" else r["status"]
            name = next((w for l in lines[1:] for w in l.replace(",", " ").split() if w.startswith(("func_", "FUN_"))),
                        "(no game function)")
            e = row(game, name, kind)
            e["routes"].add(str(r.get("key") or r.get("level")))
            e["hits"] += 1
            e["details"].add(reason)
    for game, reached in reach_mod.merge(files).items():
        for r in reached:
            e = row(game, r.name, r.kind)
            e["routes"] |= {str(k) for k in r.levels}
            e["hits"] += r.calls
            e["details"] |= r.details
    # What stops a run first; then by how many routes reached it, then by its hits.
    weight = {"crash": 0, "hang": 0, "stuck": 0, "exit": 1, "no-control": 1}
    ranked = sorted(rows.values(), key=lambda e: (weight.get(e["kind"], 2), -len(e["routes"]), -e["hits"], e["name"]))
    print("  routes        hits  kind          function")
    for e in ranked[:args.top]:
        extra = f"  {sorted(e['details'])[0]}" if e["details"] else ""
        print(f"  {len(e['routes']):6d}  {e['hits']:10d}  {e['kind']:<12}  {e['name']}{extra}")
    if args.tsv:
        with Path(args.tsv).open("w") as f:
            f.write("kind\tfunction\troutes\thits\tsample_routes\tdetail\n")
            for e in ranked:
                routes = ",".join(sorted(e["routes"])[:8])
                detail = "; ".join(sorted(e["details"])[:3]).replace("\t", " ")
                f.write(f"{e['kind']}\t{e['name']}\t{len(e['routes'])}\t{e['hits']}\t{routes}\t{detail}\n")
    return 0


def cmd_coverage(args) -> int:
    """The "coverage" command: print the VU1 programs and particles the runs left undrawn."""
    files = []
    for r in args.runs:
        files += coverage_mod.load_run(resolve(r))
    merged = coverage_mod.merge(files)
    for game, (programs, particles) in merged.items():
        print(coverage_mod.table(game, programs, particles, args.top))
    for game, n in coverage_mod.states(files).items():
        print(f"{game}: {n['states']} GS states on {n['levels']} levels, {n['never_drawn']} never drawn by the port")
    if args.json:
        Path(args.json).write_text(json.dumps(
            {g: {"programs": [r.as_dict() for r in ps], "particles": [r.as_dict() for r in qs]}
             for g, (ps, qs) in merged.items()}, indent=1))
    return 0


def cmd_oracle(args) -> int:
    """The "oracle" command: compare the runs' pictures with the reference GS (openrac-gsref)."""
    gsref = Path(args.gsref) if args.gsref else runner.REPO / "build" / "interpreter" / "openrac-gsref"
    if not gsref.exists():
        raise SystemExit(f"no {gsref}: build tools/interpreter (docs/port/RENDER_ORACLE.md) or pass --gsref")
    every = {}
    for r in args.runs:
        run = resolve(r)
        for route_dir in sorted(p for p in run.iterdir() if (p / oracle_mod.STREAM).exists()):
            results = oracle_mod.compare_route(route_dir, gsref, args.threads)
            print(oracle_mod.table(f"{run.name}/{route_dir.name}", results))
            every[f"{run.name}/{route_dir.name}"] = results
    if args.json:
        Path(args.json).write_text(json.dumps(every, indent=1))
    return 0


def cmd_native(args) -> int:
    """The "native" command: compare a native run with its replay, route by route."""
    native, replay = resolve(args.native), resolve(args.replay)
    every = {}
    for route_dir in sorted(p for p in native.iterdir() if (replay / p.name).is_dir()):
        results = oracle_mod.compare_native(route_dir, replay / route_dir.name)
        if results:
            print(oracle_mod.native_table(route_dir.name, results))
            every[route_dir.name] = results
    if args.json:
        Path(args.json).write_text(json.dumps(every, indent=1))
    return 0


def key_value(text: str) -> tuple[str, str]:
    """KEY=VALUE as --env and --setting take it."""
    key, eq, value = text.partition("=")
    if not key or not eq:
        raise argparse.ArgumentTypeError(f"{text!r} is not KEY=VALUE")
    return key, value


def main(argv: list[str] | None = None) -> int:
    """Parse the command line, run its command and return the exit code."""
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="command", required=True)

    r = sub.add_parser("run", help="play the routes, one hidden run per level")
    r.add_argument("--game", required=True, choices=routes_mod.GAMES)
    r.add_argument("--levels", help="which levels: 0-18 (default), 1,3,5-7")
    r.add_argument("--build", help="the port's build folder (default port/build/release)")
    r.add_argument("--jobs", type=int, default=6, help="runs at once (default 6)")
    r.add_argument("--out", help="the run's folder (default build/regress/runs/<game>-<time>)")
    r.add_argument("--data", help="the game's data folder (default: the checkout's)")
    r.add_argument("--level-data", help="the extracted levels (default: the checkout's)")
    r.add_argument("--routes", help="another routes file")
    r.add_argument("--set", help="a route set of routes.json (default: standard, the level routes)")
    r.add_argument("--only", help="a set's routes by name: 11-drown,05-long")
    r.add_argument("--env", action="append", type=key_value, metavar="KEY=VALUE",
                   help="a switch every run gets, after the run's own (OPENRAC_SOFTWARE_GL=1 without a graphics card)")
    r.add_argument("--setting", action="append", type=key_value, metavar="KEY=VALUE",
                   help="a settings.ini line every run starts from (render_scale=25: a quicker picture)")
    r.add_argument("--oracle", metavar="EVERY[:FROM]",
                   help="write each tick's display list and a shot every EVERY frames from FROM, "
                        "for `regress.py oracle` (docs/port/RENDER_ORACLE.md)")
    r.add_argument("--native-2d", action="store_true",
                   help="with --oracle: shots only, with the port's own 2D layer, for `regress.py native`")
    r.set_defaults(fn=cmd_run)

    c = sub.add_parser("compare", help="two runs, aligned on control")
    c.add_argument("a")
    c.add_argument("b")
    c.add_argument("--fields", help=f"which: {','.join(compare_mod.FIELDS)} (default all)")
    c.add_argument("--tol", action="append", help="KIND=VALUE: position, direction, angle")
    c.add_argument("--levels")
    c.add_argument("--strict", action="store_true",
                   help="between PAL and US, also compare what routes.json lists as version differences")
    c.set_defaults(fn=cmd_compare)

    b = sub.add_parser("baseline", help="keep runs as a baseline, or check against one")
    bs = b.add_subparsers(dest="action", required=True)
    s = bs.add_parser("save")
    s.add_argument("name")
    s.add_argument("runs", nargs="*")
    s.add_argument("--set", help="the latest runs of this route set (default: standard)")
    s.set_defaults(fn=cmd_baseline_save)
    for parent in (bs, sub):
        k = parent.add_parser("check", help="the latest runs against a baseline")
        k.add_argument("name")
        k.add_argument("runs", nargs="*")
        k.add_argument("--fields")
        k.add_argument("--tol", action="append")
        k.add_argument("--set", help="the latest runs of this route set (default: standard)")
        k.set_defaults(fn=cmd_check)

    m = sub.add_parser("reach", help="what the runs reached without right C, ranked per version")
    m.add_argument("runs", nargs="+")
    m.add_argument("--top", type=int, default=25)
    m.add_argument("--json")
    m.set_defaults(fn=cmd_reach)
    o = sub.add_parser("report", help="what stops the game and what it needs next, ranked, for the backfill")
    o.add_argument("runs", nargs="+")
    o.add_argument("--top", type=int, default=40)
    o.add_argument("--tsv", help="every row, to this file")
    o.set_defaults(fn=cmd_report)
    v = sub.add_parser("coverage", help="what the game asked to draw that the port left undrawn, per version")
    v.add_argument("runs", nargs="+")
    v.add_argument("--top", type=int, default=25)
    v.add_argument("--json")
    v.set_defaults(fn=cmd_coverage)

    d = sub.add_parser("card", help="the prepared memory card: a copy of a card, every item, five slots")
    d.add_argument("--game", required=True, choices=routes_mod.GAMES)
    d.add_argument("--from", dest="source", help="the card to copy (default: the player's, read only)")
    d.set_defaults(fn=cmd_card)
    q = sub.add_parser("oracle", help="the shots of runs made with --oracle against the PS2 model")
    q.add_argument("runs", nargs="+")
    q.add_argument("--gsref", help="openrac-gsref (default build/interpreter/openrac-gsref)")
    q.add_argument("--threads", type=int, default=4, help="the model's drawing threads (default 4)")
    q.add_argument("--json", help="every tick's numbers, to this file")
    q.set_defaults(fn=cmd_oracle)
    n = sub.add_parser("native", help="the port's own 2D layer (run --oracle --native-2d) against the game's packets (run --oracle)")
    n.add_argument("native")
    n.add_argument("replay")
    n.add_argument("--json", help="every tick's boxes, to this file")
    n.set_defaults(fn=cmd_native)

    t = sub.add_parser("sets", help="the route sets and their routes")
    t.add_argument("--routes", help="another routes file")
    t.set_defaults(fn=cmd_sets)

    args = p.parse_args(argv)
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())
