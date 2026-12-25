# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Plays the routes: one hidden port process per level, several at once.

Each level's run goes in RUN/LL/ (trace.jsonl, reach.json, coverage.json, run.log, the settings it started from)
and its outcome in RUN/run.json: ok (the route played to its end), no-control (the run ended
before the player had control), crash (the process stopped on a fault or an error code), hang (no
end before the timeout: the process is stopped) or exit (it ended on its own before the route's
end).

Not run on its own: regress.py and the other tools that play the game import it.
"""

from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime
from pathlib import Path

sys.path.insert(1, str(next(p for p in Path(__file__).resolve().parents if (p / "tools/openrac_common").is_dir()) / "tools"))
from openrac_common import paths  # noqa: E402

import routes as routes_mod  # noqa: E402

REPO = paths.repo_root(__file__)

# Where each version's data and extracted levels are, relative to a checkout (the main checkout's,
# for a worktree, since game data is outside git).
DATA = {
    "rac1-pal": ("build/data/pal", "assets/port/rac1/pal"),
    "rac1-ntsc": ("build/ntsc-data", "build/ntsc-levels"),
    "rac1-pal1": ("build/pal1-data", "build/pal1-levels"),
    "rac1-jp": ("build/jp-data", "build/jp-levels"),
    "rac2-ntsc": ("build/rac2-data", "build/rac2-levels"),
    "rac3-pal": ("build/rac3-data", "assets/port/rac3/pal"),
}


def main_checkout() -> Path:
    """The checkout whose .git a worktree shares (the repository itself otherwise)."""
    try:
        common = subprocess.run(["git", "-C", str(REPO), "rev-parse", "--path-format=absolute", "--git-common-dir"],
                                capture_output=True, text=True, check=True).stdout.strip()
        return Path(common).parent
    except (OSError, subprocess.CalledProcessError):
        return REPO


def default_inputs(game: str) -> tuple[Path, Path]:
    """The game's data and levels folders: this checkout's when both are there, else the main
    checkout's."""
    data, levels = DATA[game]
    for root in (REPO, main_checkout()):
        if (root / data).is_dir() and (root / levels).is_dir():
            return root / data, root / levels
    return main_checkout() / data, main_checkout() / levels


def runs_dir() -> Path:
    """Where runs are written: build/regress/runs."""
    return REPO / "build" / "regress" / "runs"


def cards_dir() -> Path:
    """The prepared memory cards (regress.py card), one folder per version."""
    return REPO / "build" / "regress" / "cards"


def read_trace(path: Path) -> list[dict]:
    """The ticks of a trace; a line cut short by a crash is left out."""
    out = []
    if not path.exists():
        return out
    with path.open() as f:
        for line in f:
            try:
                out.append(json.loads(line))
            except json.JSONDecodeError:
                break
    return out


def classify(rc: int | None, timed_out: bool, ticks: list[dict], length: int, frames: int | None = None) -> str:
    """frames: a route without control (the title's) is ok once it played that many window frames."""
    last_c = next((t["c"] for t in reversed(ticks) if t.get("c") is not None), None)
    if timed_out:
        return "hang"
    if rc is not None and rc != 0:
        return "crash"
    if frames is not None:
        return "ok" if ticks and ticks[-1].get("f", 0) >= frames - 2 else "exit"
    if last_c is None:
        return "no-control"
    if last_c < length:
        return "exit"
    return "ok"


def run_env(route: routes_mod.Route, out: Path, extra_env: dict | None = None) -> dict[str, str]:
    """The environment a route's run starts with: the caller's own OPENRAC_* switches left out, a
    hidden window, no sound, one tick a frame, the run's records in OUT, then the route's and
    extra_env's switches."""
    env = dict(os.environ)
    for k in list(env):
        if k.startswith("OPENRAC_"):
            del env[k]  # the caller's own switches would change the run
    # No sound out of a hidden run: SDL 3's name (SDL 2's SDL_AUDIODRIVER is not read).
    env.update({"OPENRAC_HIDDEN": "1", "SDL_AUDIO_DRIVER": "dummy", "OPENRAC_UNCAPPED": "1", "OPENRAC_AUDIO_TICKED": "1",
                "OPENRAC_TRACE": str(out / "trace.jsonl"), "OPENRAC_REACH": str(out / "reach.json"),
                "OPENRAC_DRAW_COVERAGE": str(out / "coverage.json"), "OPENRAC_STATE_DUMP": str(out / "state.json")})
    env.update(route.env())
    env.update(extra_env or {})
    return env


def run_command(game: str, route: routes_mod.Route, exe: Path, data: Path, levels: Path, out: Path,
                settings: dict | None = None, extra_args: list[str] | None = None,
                cards: Path | None = None) -> list[str]:
    """The command line of a route's run in OUT, with OUT's card and settings file made ready."""
    for name in ("trace.jsonl", "reach.json", "coverage.json", "state.json"):
        (out / name).unlink(missing_ok=True)
    cmd = [str(exe), "--data", str(data), "--levels", str(levels), "--window", "--skip-movies",
           "--settings", str(out / "settings.ini"), "--frames", str(route.max_frames)]
    if route.start == "direct":
        cmd += ["--level", str(route.level)]
    if route.card == "empty":
        if (out / "card").exists():
            shutil.rmtree(out / "card")
        (out / "card").mkdir()
        cmd += ["--cards", str(out / "card")]
    elif route.card:
        # A fresh copy of the prepared card each run (the game writes to it); never the player's.
        source = cards or cards_dir() / game
        if not (source / "card").is_dir():
            raise SystemExit(f"{route.key}: no prepared card in {source} (regress.py card --game {game})")
        if (out / "card").exists():
            shutil.rmtree(out / "card")  # this run's own copy, made below by an earlier run
        shutil.copytree(source / "card", out / "card")
        cmd += ["--cards", str(out / "card")]
    else:
        cmd.append("--no-card")
    cmd += extra_args or []
    (out / "settings.ini").unlink(missing_ok=True)  # the defaults, whatever the player chose
    if settings:
        # Settings every run starts from (render_scale = 25 for a quick survey), the rest default.
        (out / "settings.ini").write_text("".join(f"{k} = {v}\n" for k, v in settings.items()))
    return cmd


def run_level(game: str, route: routes_mod.Route, exe: Path, data: Path, levels: Path, out: Path,
              extra_env: dict | None = None, settings: dict | None = None, extra_args: list[str] | None = None,
              cards: Path | None = None) -> dict:
    """extra_args: more of the program's options (an interface run's --interface-run FILE). cards: the
    folder holding the prepared card (`card`), if not cards_dir()'s. A route whose card is "empty"
    plays on an empty card, left in OUT/card for what the game saved on it."""
    out.mkdir(parents=True, exist_ok=True)
    env = run_env(route, out, extra_env)
    cmd = run_command(game, route, exe, data, levels, out, settings, extra_args, cards)
    started = time.monotonic()
    timed_out = False
    with (out / "run.log").open("w") as log:
        proc = subprocess.Popen(cmd, env=env, stdout=log, stderr=subprocess.STDOUT, cwd=out)
        try:
            rc = proc.wait(timeout=route.timeout)
        except subprocess.TimeoutExpired:
            timed_out = True
            proc.kill()  # our own process
            rc = proc.wait()
    seconds = time.monotonic() - started
    ticks = read_trace(out / "trace.jsonl")
    status = classify(rc, timed_out, ticks, route.length, route.max_frames if route.until_frames else None)
    control = next((t["f"] - t["c"] for t in ticks if t.get("c") is not None), None)
    levels_seen = []
    for t in ticks:
        if t.get("lv", -1) >= 0 and (not levels_seen or levels_seen[-1] != t["lv"]):
            levels_seen.append(t["lv"])
    result = {"level": route.level, "key": route.key, "dir": out.name, "name": route.name, "status": status, "rc": rc,
              "seconds": round(seconds, 1), "control_frame": control, "ticks": len(ticks),
              "last_frame": ticks[-1]["f"] if ticks else None,
              "last_mode": ticks[-1].get("m") if ticks else None,
              "last_level": ticks[-1].get("lv") if ticks else None, "levels_seen": levels_seen}
    if status != "ok":
        result["notes"] = notes((out / "run.log").read_text(errors="replace").splitlines())
    return result


def _demangle(name: str) -> str:
    """A C++ symbol as c++filt reads it (its name only, without the arguments), else as it is."""
    try:
        out = subprocess.run(["c++filt", name], capture_output=True, text=True, check=True).stdout.strip()
        return out.split("(", 1)[0] or name
    except (OSError, subprocess.CalledProcessError):
        return name


def notes(lines: list[str]) -> list[str]:
    """What a failed run's log says: the crash report's reason and the game functions on top of
    its backtrace, else its last errors, else its last lines."""
    reason = [l.split(":", 1)[1].strip() for l in lines if l.startswith("Reason:")]
    frames = []
    at = next((i for i, l in enumerate(lines) if l.startswith("Backtrace")), len(lines))
    for l in lines[at:]:
        if l.startswith("(the program is loaded"):
            break
        for word in l.split():
            if word.startswith(("game_", "func_")) and word not in frames:
                frames.append(word)
            elif (word.startswith("_ZN7openrac") and not frames
                  and not any(k in word for k in ("crash", "on_signal", "6report"))):
                frames.append(_demangle(word))  # the port's own code, above the game's
    if reason:
        return reason[:1] + [f"in {' < '.join(frames[:4])}"] if frames else reason[:1]
    errors = [l for l in lines if "[error]" in l]
    return (errors or lines)[-3:]


def game_exe(build: Path, game: str) -> Path:
    """The game's program in a build folder; SystemExit when it is not built."""
    exe = build / f"openrac-{game}{'.exe' if os.name == 'nt' else ''}"
    if not exe.exists():
        # macOS builds the program inside an app bundle.
        exe = next(iter(sorted((build / "apps" / f"openrac-{game}").glob("*.app/Contents/MacOS/*"))), exe)
    if not exe.exists():
        raise SystemExit(f"no {exe}: build the port first (cd port && cmake --build --preset release)")
    return exe


def run(game: str, levels: list[int] | None, build: Path, out: Path | None = None, jobs: int = 6,
        data: Path | None = None, level_dir: Path | None = None, routes_file: Path | None = None,
        progress=print, route_set: str | None = None, only: list[str] | None = None,
        env: dict | None = None, settings: dict | None = None) -> Path:
    """Plays a set's routes (the standard level routes by default) whose level is in levels and,
    with only, whose key is listed; env: switches every run gets (OPENRAC_SOFTWARE_GL=1 on a
    machine without a graphics card); settings: settings.ini lines every run starts from."""
    if game.startswith("rac3"):
        # Its presses count window frames: frames between ticks would land them on other game ticks each run.
        settings = {"frame_rate": "original", **(settings or {})}
    exe = game_exe(build, game)
    d, lv = default_inputs(game)
    data = data or d
    level_dir = level_dir or lv
    for p in (data, level_dir):
        if not p.is_dir():
            raise SystemExit(f"no {p}: pass --data and --levels")
    spec = routes_mod.load(routes_file) if routes_file else routes_mod.load()
    standard = route_set in (None, "", "standard")
    chosen = [r for r in routes_mod.set_routes(route_set, game, spec)
              if (levels is None or r.level in levels) and (not only or r.key in only)]
    mark_latest = out is None
    if out is None:
        tag = "" if standard else f"-{route_set}"
        out = runs_dir() / f"{game}{tag}-{datetime.now().strftime('%Y%m%d-%H%M%S')}"
    out = out.resolve()  # each run's process works in its own folder
    out.mkdir(parents=True, exist_ok=True)
    started = time.monotonic()
    meta = {"game": game, "build": str(build), "exe": str(exe.resolve()), "data": str(data),
            "levels_dir": str(level_dir), "started": datetime.now().isoformat(timespec="seconds"),
            "commit": _commit(build), "set": "standard" if standard else route_set, "levels": {}}

    def one(r: routes_mod.Route) -> dict:
        res = run_level(game, r, exe, data, level_dir, out / r.key, env, settings)
        head = f"level {r.level:2d} {r.name:<15}" if standard else f"{r.key:<18} {r.name[:28]:<28}"
        progress(f"  {game} {head} {res['status']:<10} {res['seconds']:6.1f} s"
                 + (f"  control at {res['control_frame']}" if res["control_frame"] is not None else ""))
        return res

    with ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        for r, res in zip(chosen, pool.map(one, chosen)):
            meta["levels"][str(r.level) if standard else r.key] = res
    meta["seconds"] = round(time.monotonic() - started, 1)
    (out / "run.json").write_text(json.dumps(meta, indent=1) + "\n")
    if mark_latest:
        # latest:<game> (latest:<game>@<set>) for compare, baseline save and check; a run with its
        # own --out is kept apart (another build's, for a comparison).
        pointer = runs_dir() / (f"latest-{game}" if standard else f"latest-{game}@{route_set}")
        pointer.parent.mkdir(parents=True, exist_ok=True)
        pointer.write_text(str(out) + "\n")
    return out


def _commit(build: Path) -> str | None:
    """The commit of the checkout the build belongs to."""
    root = build.resolve()
    while root != root.parent and not (root / ".git").exists():
        root = root.parent
    try:
        return subprocess.run(["git", "-C", str(root), "rev-parse", "--short=10", "HEAD"], capture_output=True,
                              text=True, check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return None


def latest(game: str, route_set: str | None = None) -> Path | None:
    """The last run of a version (game, or game@set) for a set (the standard one by default)."""
    if "@" in game:
        game, route_set = game.split("@", 1)
    standard = route_set in (None, "", "standard")
    p = runs_dir() / (f"latest-{game}" if standard else f"latest-{game}@{route_set}")
    return Path(p.read_text().strip()) if p.exists() else None


def run_routes(run: Path) -> dict:
    """A run's routes: key (the level number for the standard set, else the route's name) ->
    (name, level, folder), from run.json, else the level folders."""
    out = {}
    meta = run / "run.json"
    entries = json.loads(meta.read_text()).get("levels", {}) if meta.exists() else {}
    for k, v in entries.items():
        folder = run / v.get("dir", f"{int(k):02d}" if k.isdigit() else k)
        key = int(k) if k.isdigit() else k
        out[key] = (v.get("name", ""), int(v.get("level", key if isinstance(key, int) else -1)), folder)
    if not entries and run.is_dir():
        for d in sorted(run.iterdir()):
            if d.is_dir() and d.name.isdigit():
                out[int(d.name)] = ("", int(d.name), d)
    return out


def run_files(run: Path, name: str) -> list[tuple[str, int | str, dict]]:
    """Each route's NAME file of a run (reach.json, coverage.json): (game, the level, or the route's
    name in a set other than the standard one, the file's JSON). A file missing or cut short is
    left out."""
    meta = run / "run.json"
    game = json.loads(meta.read_text()).get("game", "?") if meta.exists() else "?"
    out = []
    for key, (_, _, folder) in sorted(run_routes(run).items(), key=lambda kv: str(kv[0])):
        f = folder / name
        if f.exists():
            try:
                out.append((game, key, json.loads(f.read_text())))
            except json.JSONDecodeError:
                continue
    return out


def run_set(run: Path) -> str:
    """The route set a run played ("standard" when its run.json does not say)."""
    meta = run / "run.json"
    return (json.loads(meta.read_text()).get("set") if meta.exists() else None) or "standard"
