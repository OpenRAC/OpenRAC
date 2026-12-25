#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
The renderer's scorecard: two builds played on the same fixed routes, row by row against the rule
"not worse in any category" (port/tools/scorecard/README.md).

  scorecard.py run --build NAME=DIR [--build NAME=DIR] --out DIR [--game G] [--route KEY]
                   [--mode classic|enhanced] [--runs N] [--visible]
  scorecard.py compare BASE.json NEW.json     the rows; exits 1 when one is worse
  scorecard.py code BASE_REV NEW_REV          renderer lines and is_vulkan() branches

`run` plays each route of the games' scorecard sets (regress/routes.json) once to warm the
system's file cache (not counted), then once cold (empty
pipeline and driver caches), then --runs times warm, then twice for pictures, for each build in
turn (A B, then B A), so a slow drift of the machine falls on both. It writes OUT/NAME.json per
build and keeps each run's folder. Each build gets its own cache and data folders, so the
builds and the player's own install never share a cache.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "regress"))
sys.path.insert(0, str(HERE.parent))

import routes as routes_mod  # noqa: E402
import runner  # noqa: E402

# Each game's route set in regress/routes.json (rac1's) and routes_rac2.json.
SETS = {"rac1": "scorecard", "rac2": "rac2-scorecard"}
# Frames after control left out of the timings: the view settling and the first uploads.
WARM_FRAMES = 300
# Shots of a picture run: from this many frames after control, one every SHOT_EVERY.
SHOT_EVERY = 300
# Timings within this share of the base count as the same (the scorecard's noise band).
NOISE = 0.02
# A level load reads the disc's files and varies more, about 5% run to run.
LOAD_NOISE = 0.05
# Effects with random parts vary the triangles a little from run to run.
TRIANGLE_NOISE = 0.001
# A cold row is one run per build: a worst frame or a load this many ms longer is noise.
COLD_FLOOR = {"worst_ms": 2.0, "level_worst_ms": 50.0, "load_ms": 50.0}
# A frame of a played level draws more than this; a loading screen draws less.
LEVEL_DRAWS = 100
# A frame longer than this is a freeze the player sees.
FREEZE_MS = 100.0
# The noise band of a cold row; a row not named here must not grow at all.
COLD_BAND = {"worst_ms": NOISE, "level_worst_ms": LOAD_NOISE, "load_ms": LOAD_NOISE}
# A shot may differ from the base by this much more than two runs of one build differ.
PICTURE_NOISE = 1.5
# Frame counters that must match exactly between builds that draw the same.
COUNTERS = ("draw_calls", "triangles")
# Gauges summed for the pipelines a run made while it drew (Vulkan).
PIPELINE_GAUGES = ("vk_pipelines_created", "vk_pipelines_linked")
# Gauges shown per frame (median), lower is better.
FRAME_GAUGES = ("vk_cmds_draw", "vk_descriptor_writes", "vk_ring_bytes", "vk_texture_upload_bytes")
LOAD_LINE = re.compile(r"level (\d+): loaded in (\d+) ms")
UPLOAD_LINE = re.compile(r"level (\d+): uploaded in (\d+) ms")


def read_frames(path: Path) -> list[dict]:
    """The frames of a frame dump (OPENRAC_DEBUG_DUMP); a line cut short at the end is left out."""
    frames = []
    if path.exists():
        for line in path.read_text(errors="replace").splitlines():
            try:
                frames.append(json.loads(line))
            except json.JSONDecodeError:
                break
    return frames


def section_ms(frame: dict, name: str) -> float:
    """The CPU time of the frame's sections called `name`."""
    return sum(s.get("cpu_ms", 0.0) for s in frame.get("sections", []) if s.get("name") == name)


def median(values: list[float]) -> float | None:
    """The median, or None for no values."""
    return statistics.median(values) if values else None


def frame_stats(frames: list[dict], length: int) -> dict:
    """A run's numbers from its frames: the route's last `length` frames are the ones after
    control; the first WARM_FRAMES of them are left out of the timings."""
    after = frames[-length:] if len(frames) >= length else frames
    timed = after[WARM_FRAMES:]
    gauges = [f.get("gauges", {}) for f in after]
    # Only frames that carry the gauges: a frame without them would read as zero made.
    made = [sum(g[k] for k in PIPELINE_GAUGES) for g in gauges if all(k in g for k in PIPELINE_GAUGES)]
    out = {
        "frames": len(timed),
        "frame_ms": median([f["frame_ms"] for f in timed if "frame_ms" in f]),
        "gpu_ms": median([f["gpu_ms"] for f in timed if f.get("gpu_ms") is not None]),
        "render_ms": median([section_ms(f, "render") for f in timed]),
        "game_ms": median([f["game_ms"] for f in timed if "game_ms" in f]),
        # Not the first frame (the level's first draw) nor the last (the game closing).
        "worst_ms": max((f.get("frame_ms", 0.0) for f in after[1:-1]), default=None),
        "pipelines_after_first_frame": made[-1] - made[0] if made else None,
    }
    for name in COUNTERS:
        out[name] = median([f.get(name, 0) for f in timed])
    for name in FRAME_GAUGES:
        out[name] = median([g.get(name, 0) for g in gauges[WARM_FRAMES:]])
    device = [g["vk device local allocation bytes"] for g in gauges if "vk device local allocation bytes" in g]
    out["device_bytes"] = max(device) if device else None
    return out


def level_freezes(frames: list[dict], level: int) -> dict:
    """The longest frame of the route's `level` and how many are freezes, from the level's first drawn
    frame: a first start stops there, before control, while pipelines are made."""
    # Not the last frame (the game closing).
    drawn = [f.get("frame_ms", 0.0) for f in frames[:-1]
             if f.get("gauges", {}).get("level") == level and f.get("draw_calls", 0) > LEVEL_DRAWS]
    return {"level_worst_ms": max(drawn, default=None), "level_freezes": sum(ms > FREEZE_MS for ms in drawn)}


def load_ms(log: str, level: int, line: re.Pattern = LOAD_LINE) -> float | None:
    """The route's level load time from the run's log (polaris/features/scene/level.cpp's line), its last load; with
    UPLOAD_LINE, the time its scene took to go to the GPU (frontend/world.cpp's line)."""
    times = [int(m.group(2)) for m in line.finditer(log) if int(m.group(1)) == level]
    return float(times[-1]) if times else None


def wait_with_peak(proc: subprocess.Popen, timeout: float) -> tuple[int, int | None]:
    """Waits for our own process and returns its exit code and the most memory it held resident
    (bytes), where the system says. A process past `timeout` is stopped."""
    try:
        if hasattr(os, "wait4"):
            # POSIX: the child's own resource use; ru_maxrss is kilobytes on Linux, bytes on macOS.
            import signal
            import threading
            timer = threading.Timer(timeout, lambda: os.kill(proc.pid, signal.SIGKILL))
            timer.start()
            _, status, usage = os.wait4(proc.pid, 0)
            timer.cancel()
            proc.returncode = os.waitstatus_to_exitcode(status)
            scale = 1 if sys.platform == "darwin" else 1024
            return proc.returncode, usage.ru_maxrss * scale
        rc = proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        proc.kill()  # our own process
        rc = proc.wait()
    return rc, windows_peak(proc)


def windows_peak(proc: subprocess.Popen) -> int | None:
    """Windows: the finished process's peak working set, read before its handle closes."""
    if os.name != "nt":
        return None
    import ctypes
    from ctypes import wintypes

    class Counters(ctypes.Structure):
        _fields_ = [("cb", wintypes.DWORD), ("PageFaultCount", wintypes.DWORD)] + [
            (n, ctypes.c_size_t) for n in ("PeakWorkingSetSize", "WorkingSetSize", "QuotaPeakPagedPoolUsage",
                                           "QuotaPagedPoolUsage", "QuotaPeakNonPagedPoolUsage",
                                           "QuotaNonPagedPoolUsage", "PagefileUsage", "PeakPagefileUsage")]
    counters = Counters()
    counters.cb = ctypes.sizeof(Counters)
    handle = wintypes.HANDLE(int(proc._handle))  # the only way to the handle
    if ctypes.windll.psapi.GetProcessMemoryInfo(handle, ctypes.byref(counters), counters.cb):
        return int(counters.PeakWorkingSetSize)
    return None


def build_size(build: Path, game: str) -> int:
    """The bytes the build installs for a game: its program and the shader package."""
    files = [runner.game_exe(build, game)]
    files += [p for p in build.glob("*openrac-shaders*") if p.is_file()]
    files += [p for p in build.glob("shaders*.bin") if p.is_file()]
    return sum(p.stat().st_size for p in files)


class Case:
    """One route in one mode: where its runs go and what they start with."""

    def __init__(self, game: str, route: routes_mod.Route, mode: str):
        self.game, self.route, self.mode = game, route, mode
        self.name = f"{game}/{route.key}/{mode}"

    def settings(self, extra: dict) -> dict:
        """The settings file of each run: the mode, no frame cap, a fixed window, then the caller's."""
        return {"enhanced_rendering": int(self.mode == "enhanced"), "vsync": "off", "frame_rate": "unlimited",
                "display_mode": "windowed", "window_size": "1920x1080", **extra}


# A picture run draws without FSR 3: its output differs a little from run to run on one build,
# while everything before it is the same to the pixel in uncapped runs.
PICTURE_SETTINGS = {"temporal_quality": "off"}


def play(case: Case, build: Path, out: Path, caches: Path, settings: dict, visible: bool,
         shots: int | None = None) -> dict:
    """One run of a case in OUT on the build, with its pipeline and driver caches in CACHES."""
    exe = runner.game_exe(build, case.game)
    data, levels = runner.default_inputs(case.game)
    out.mkdir(parents=True, exist_ok=True)
    env = runner.run_env(case.route, out, {
        # Builds before Polaris could still pick OpenGL.
        "OPENRAC_GL_API": "vulkan",
        "OPENRAC_DEBUG_DUMP": str(out / "frames.jsonl"),
        "OPENRAC_VULKAN_PIPELINE_CACHE": str(caches / "pipelines.bin"),
        # The drivers' own shader caches, so a cold run is cold for the driver too.
        "__GL_SHADER_DISK_CACHE_PATH": str(caches / "driver"),
        "MESA_SHADER_CACHE_DIR": str(caches / "driver"),
        # The game's own cache and data folders, per build.
        "XDG_CACHE_HOME": str(caches / "home" / "cache"),
        "XDG_DATA_HOME": str(caches / "home" / "data"),
        "LOCALAPPDATA": str(caches / "home" / "local"),
        "OPENRAC_VK_SURFACE_SCRATCH_STATS": "1",  # the device local gauge
        "OPENRAC_FOCUSED_PACING": "1",  # a hidden window is paced at 60 otherwise
    })
    for name in ("OPENRAC_REACH", "OPENRAC_DRAW_COVERAGE", "OPENRAC_STATE_DUMP"):
        env.pop(name, None)  # their writing would be timed too
    if visible:
        env.pop("OPENRAC_HIDDEN", None)
    if shots is not None:
        (out / "shots").mkdir(exist_ok=True)
        env.update({"OPENRAC_SHOT": f"{SHOT_EVERY}:{out / 'shots' / 's'}", "OPENRAC_SHOT_FROM": str(shots)})
    for folder in ("driver", "home/cache", "home/data", "home/local"):
        (caches / folder).mkdir(parents=True, exist_ok=True)
    (out / "frames.jsonl").unlink(missing_ok=True)
    cmd = runner.run_command(case.game, case.route, exe, data, levels, out, settings)
    with (out / "run.log").open("w") as log:
        proc = subprocess.Popen(cmd, env=env, stdout=log, stderr=subprocess.STDOUT, cwd=out)
        rc, peak = wait_with_peak(proc, case.route.timeout)
    trace = runner.read_trace(out / "trace.jsonl")
    control = next((t["f"] - t["c"] for t in trace if t.get("c") is not None), None)
    frames = read_frames(out / "frames.jsonl")
    result = {**frame_stats(frames, case.route.length), **level_freezes(frames, case.route.level)}
    log = (out / "run.log").read_text(errors="replace")
    result.update({"rc": rc, "peak_bytes": peak, "control_frame": control,
                   "load_ms": load_ms(log, case.route.level),
                   "upload_ms": load_ms(log, case.route.level, UPLOAD_LINE)})
    return result


def summary(runs: list[dict]) -> dict:
    """The warm runs' medians, key by key. The first warm run holds more memory than the others
    on both builds (the driver writes its caches), so it is left out when there are more."""
    runs = runs[1:] if len(runs) > 1 else runs
    keys = {k for r in runs for k, v in r.items() if isinstance(v, (int, float)) and k != "rc"}
    return {k: median([r[k] for r in runs if isinstance(r.get(k), (int, float))]) for k in sorted(keys)}


def run_cases(cases: list[Case], builds: list[tuple[str, Path]], out: Path, runs: int, settings: dict,
              visible: bool) -> dict[str, dict]:
    """Plays every case on every build, in turn; returns each build's results."""
    results: dict[str, dict] = {name: {"build": str(path), "cases": {}, "size": {}} for name, path in builds}
    for case in cases:
        folder = Path(*case.name.split("/"))
        per_build: dict[str, dict] = {name: {"warm": [], "pictures": [], "picture_runs": []} for name, _ in builds}
        # One run that counts for nothing first: it reads the level's files into the system's
        # file cache, so the first cold run does not pay for the disk alone.
        prime = out / "prime" / folder
        play(case, builds[0][1], prime / "run", prime / "caches", case.settings(settings), visible)
        for rep in range(runs + 3):
            # A B, then B A: whatever drifts lands on both.
            order = builds if rep % 2 == 0 else list(reversed(builds))
            for name, path in order:
                caches = out / name / "caches" / folder
                if rep == 0:
                    shutil.rmtree(caches, ignore_errors=True)
                picture = rep > runs
                at = out / name / "runs" / folder / ("cold" if rep == 0 else f"pictures{rep - runs}" if picture else f"warm{rep}")
                control = per_build[name].get("cold", {}).get("control_frame")
                shots = control + WARM_FRAMES if picture and control is not None else None
                if picture and shots is None:
                    continue  # no control in the cold run: no pictures to take
                chosen = {**settings, **PICTURE_SETTINGS} if picture else settings
                result = play(case, path, at, caches, case.settings(chosen), visible, shots)
                print(f"{name} {case.name} {at.name}: rc {result['rc']}, frame {result['frame_ms']} ms", flush=True)
                if rep == 0:
                    per_build[name]["cold"] = result
                elif picture:
                    per_build[name]["pictures"].append(str(at / "shots"))
                    per_build[name]["picture_runs"].append(result)
                else:
                    per_build[name]["warm"].append(result)
        for name, path in builds:
            entry = per_build[name]
            entry["summary"] = summary(entry["warm"])
            entry["failed"] = failed_runs(entry, case.route.length)
            results[name]["cases"][case.name] = entry
            results[name]["size"][case.game] = build_size(path, case.game)
    return results


def worse(base: float | None, new: float | None, band: float, floor: float = 0.0) -> bool | None:
    """Whether `new` is higher than `base` past the band and by more than `floor` (None when
    either is missing)."""
    if base is None or new is None:
        return None
    return new > base * (1 + band) + 1e-9 and new - base > floor


def failed_runs(case: dict, length: int) -> int:
    """How many of a case's runs did not play the route to its end: an exit code other than 0, or
    fewer frames than the route has."""
    runs = [case.get("cold", {}), *case.get("warm", []), *case.get("picture_runs", [])]
    return sum(r.get("rc") != 0 or r.get("frames", 0) < length - WARM_FRAMES for r in runs)


# The rows compared per case: (name, the number, the band). Lower is better in each.
ROWS = (
    ("CPU: render thread ms", "render_ms", NOISE),
    ("CPU: game tick ms", "game_ms", NOISE),
    ("GPU ms", "gpu_ms", NOISE),
    ("frame ms", "frame_ms", NOISE),
    ("load ms", "load_ms", LOAD_NOISE),
    ("upload ms", "upload_ms", LOAD_NOISE),
    ("memory: peak resident", "peak_bytes", 0.01),
    ("memory: device local", "device_bytes", 0.0),
    ("draw calls", "draw_calls", 0.0),
    ("triangles", "triangles", TRIANGLE_NOISE),
    ("Vulkan draws", "vk_cmds_draw", 0.0),
    ("descriptor writes", "vk_descriptor_writes", 0.0),
)


def shot_diffs(a: Path, b: Path) -> dict[str, int | None]:
    """Pixels that differ per shot of folder A against folder B (None: B lacks it)."""
    import shot_diff  # Pillow, needed only with shots
    return {shot.name: shot_diff.diff(shot, b / shot.name)[0] if (b / shot.name).exists() else None
            for shot in sorted(a.glob("*.png"))}


def picture_row(base: dict, new: dict) -> tuple[str, bool | None]:
    """The picture row of a case. Each build's two picture runs show the noise: pixels that differ
    between two runs of the same build. A shot passes when the builds differ by no more than
    PICTURE_NOISE times that."""
    a, b = [Path(p) for p in base.get("pictures", [])], [Path(p) for p in new.get("pictures", [])]
    if not a or not b or not any(a[0].glob("*.png")):
        return "no shots", None
    cross = shot_diffs(a[0], b[0])
    noise = [shot_diffs(x[0], x[1]) for x in (a, b) if len(x) > 1]
    differ = sum(n or 0 for n in cross.values())
    missing = sum(n is None for n in cross.values())
    worse_shots = 0
    for shot, n in cross.items():
        allowed = PICTURE_NOISE * max((d.get(shot) or 0 for d in noise), default=0)
        worse_shots += n is None or n > allowed
    most_noise = sum(max((d.get(shot) or 0 for d in noise), default=0) for shot in cross)
    text = (f"{differ} px differ in {len(cross)} shots (same build: {most_noise} px), "
            f"{missing} missing, {worse_shots} past the noise")
    return text, worse_shots == 0


def compare(base: dict, new: dict) -> tuple[list[tuple[str, str, str, str]], bool]:
    """The rows of two results: (case and row, base, new, verdict) and whether every row passed."""
    rows, passed = [], True

    def add(name: str, a, b, bad: bool | None) -> None:
        nonlocal passed
        # A number the base has and the new build lacks is not a pass.
        if a is not None and b is None:
            bad = True
        verdict = "?" if bad is None else ("WORSE" if bad else "ok")
        passed = passed and bad is not True
        rows.append((name, "-" if a is None else f"{a:g}", "-" if b is None else f"{b:g}", verdict))

    for case, a in base["cases"].items():
        b = new["cases"].get(case)
        if b is None:
            add(f"{case}: played", 1, 0, True)
            continue
        add(f"{case}: runs that failed", 0, b.get("failed"), bool(b.get("failed")))
        for label, key, band in ROWS:
            add(f"{case}: {label}", a["summary"].get(key), b["summary"].get(key),
                worse(a["summary"].get(key), b["summary"].get(key), band))
        for label, key in (("cold: pipelines made after the first frame", "pipelines_after_first_frame"),
                           ("cold: worst frame ms after control", "worst_ms"),
                           ("cold: worst frame ms of the level", "level_worst_ms"),
                           ("cold: frames over 100 ms", "level_freezes"), ("cold: load ms", "load_ms")):
            a_cold, b_cold = a.get("cold", {}).get(key), b.get("cold", {}).get(key)
            band = COLD_BAND.get(key, 0.0)
            add(f"{case}: {label}", a_cold, b_cold, worse(a_cold, b_cold, band, COLD_FLOOR.get(key, 0.0)))
        text, same = picture_row(a, b)
        # Shots only the base has are a failure too.
        if same is None and a.get("pictures"):
            same = False
        rows.append((f"{case}: picture", "", text, "?" if same is None else ("ok" if same else "WORSE")))
        passed = passed and same is not False
    for game, size in base.get("size", {}).items():
        add(f"{game}: install bytes", size, new.get("size", {}).get(game), worse(size, new.get("size", {}).get(game), 0.0))
    return rows, passed


# The renderer's folders, today and in older revisions, and the backends, whose own is_vulkan() calls
# do not count.
RENDERER_PATHS = ("port/polaris", "port/renderer", "port/scene", "port/enhanced", "port/viewer/shaders")
BACKEND_PATHS = ("port/polaris/backends/vulkan", "port/renderer/vulkan")


def git_count(rev: str, pattern: str, paths: list[str]) -> int:
    """Lines matching `pattern` (a fixed string; empty: every line) in `paths` at `rev`."""
    cmd = ["git", "grep", "-c", "-F", "-e", pattern or "", rev, "--", *paths]
    out = subprocess.run(cmd, capture_output=True, text=True, check=False, cwd=HERE.parents[2]).stdout
    return sum(int(line.rsplit(":", 1)[1]) for line in out.splitlines() if line.rsplit(":", 1)[-1].isdigit())


def code_rows(base: str, new: str) -> list[tuple[str, int, int]]:
    """The code row: the renderer's lines and the is_vulkan() calls outside the backend."""
    backends = [f":!{path}" for path in BACKEND_PATHS]
    shared = ["port", *backends, ":!port/tools/scorecard"]  # the tool names is_vulkan() too
    return [("renderer lines", git_count(base, "", list(RENDERER_PATHS)), git_count(new, "", list(RENDERER_PATHS))),
            ("is_vulkan() outside the backend", git_count(base, "is_vulkan()", shared),
             git_count(new, "is_vulkan()", shared))]


def print_table(rows: list[tuple]) -> None:
    """Rows as a Markdown table."""
    print("| row | base | new | result |\n|---|---|---|---|")
    for row in rows:
        print("| " + " | ".join(str(c) for c in row) + " |")


def key_value(text: str) -> tuple[str, str]:
    """NAME=VALUE as --build and --setting take it."""
    name, sep, value = text.partition("=")
    if not sep or not name:
        raise argparse.ArgumentTypeError(f"expected NAME=VALUE, got {text!r}")
    return name, value


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    r = commands.add_parser("run", help="play the routes on one or two builds")
    r.add_argument("--build", type=key_value, action="append", required=True, metavar="NAME=DIR")
    r.add_argument("--out", type=Path, required=True)
    r.add_argument("--game", action="append", help="rac1-ntsc, rac2-ntsc (default: both)")
    r.add_argument("--route", action="append", help="only these route keys")
    r.add_argument("--mode", action="append", choices=("classic", "enhanced"))
    r.add_argument("--runs", type=int, default=3, help="warm runs per build (default 3)")
    r.add_argument("--setting", type=key_value, action="append", default=[], metavar="KEY=VALUE")
    r.add_argument("--visible", action="store_true", help="show the window (a hidden one may present less)")
    c = commands.add_parser("compare", help="two results row by row")
    c.add_argument("base", type=Path)
    c.add_argument("new", type=Path)
    k = commands.add_parser("code", help="the code row of two revisions")
    k.add_argument("base")
    k.add_argument("new")
    args = parser.parse_args(argv)

    if args.command == "code":
        rows = code_rows(args.base, args.new)
        print_table([(name, a, b, "ok" if b <= a else "WORSE") for name, a, b in rows])
        return 0 if all(b <= a for _, a, b in rows) else 1
    if args.command == "compare":
        try:
            rows, passed = compare(json.loads(args.base.read_text()), json.loads(args.new.read_text()))
        except (OSError, json.JSONDecodeError, KeyError) as error:
            print(f"scorecard: {error}", file=sys.stderr)
            return 2
        print_table(rows)
        print("\nall rows pass" if passed else "\na row is worse")
        return 0 if passed else 1

    if args.runs < 1:
        parser.error("--runs must be 1 or more")
    builds = [(name, Path(path).resolve()) for name, path in args.build]
    cases = []
    for game in args.game or ["rac1-ntsc", "rac2-ntsc"]:
        for route in routes_mod.set_routes(SETS[game.split("-")[0]], game):
            if args.route and route.key not in args.route:
                continue
            for mode in args.mode or ["classic", "enhanced"]:
                cases.append(Case(game, route, mode))
    out = args.out.resolve()
    results = run_cases(cases, builds, out, args.runs, dict(args.setting), args.visible)
    for name, result in results.items():
        (out / f"{name}.json").write_text(json.dumps(result, indent=1))
        print(f"{name}: {out / (name + '.json')}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
