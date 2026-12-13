#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Checks Up Your Arsenal's full-screen weapon flashes in the window's pictures (needs the disc).

The Nitro blast's flash (func_L01_00360A00) draws a grey box over the screen that the console
adds to the picture: the frame gets brighter. Drawn as a plain box it hid the picture under flat
grey for two frames. This run fires the Nitro Launcher on Veldin and keeps a picture
of every frame around the blasts (OPENRAC_SHOT). It fails when a picture is one flat colour, or
when no picture near a blast is brighter than the frames before it.

    python3 port/tools/game_checks/rac3/flashes.py --exe <openrac-rac3-ntsc> --data <data> --levels <levels>
        [--out build/rac3-flashes]

NTSC-U only: the item write is NTSC-U's hand_item_request (0x001A71D8). Exit status 0 when every
check passes. Needs Pillow.
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
from pathlib import Path

from PIL import Image, ImageStat

# The run: level 1, every item, the Nitro Launcher (0x77) put in his hand, three shots.
LEVEL = 1
ENV = {
    "OPENRAC_DIRECT": "1",
    "OPENRAC_GIVE": "all",
    "OPENRAC_INVINCIBLE": "1",
    "OPENRAC_SKIP_SCENES": "1",
    "OPENRAC_UNCAPPED": "1",
    "OPENRAC_AUDIO_TICKED": "1",
    "OPENRAC_WRITE": "400:1A71D8:00000077:6",
    "OPENRAC_PRESS": "300:4000:10,470:0:78:128:0,590:2000:6,650:2000:6,710:2000:6",
}
# The frames the pictures cover, and each full-screen flash (two frames each): an enemy's
# explosion at 599, then the two Nitro blasts (shots at 590 and 710; the press at 650 fires nothing).
FIRST, LAST = 560, 830
FLASHES = [(599, 600), (671, 672), (791, 792)]

# A picture is flat when this share of its pixels has its most common colour (the HUD stays on
# top, so a flat frame is not quite one colour).
FLAT_SHARE = 0.85
# A flash frame must be this much brighter than the frames just before its blast.
BRIGHTER = 1.15


def flat_share(image: Image.Image) -> float:
    """The share of the picture's pixels that have its most common colour. White does not count:
    the added grey takes bright pixels to white, as on the console."""
    small = image.convert("RGB").resize((160, 120), Image.NEAREST)
    colours = [(n, c) for n, c in small.getcolors(160 * 120) or [] if c != (255, 255, 255)]
    return max(n for n, _ in colours) / (160 * 120) if colours else 0.0


def brightness(image: Image.Image) -> float:
    """The mean of a picture's red, green and blue, 0 to 255."""
    return sum(ImageStat.Stat(image.convert("RGB")).mean) / 3.0


def check(shots: dict[int, Path]) -> list[str]:
    """The problems found in the pictures, by window frame."""
    problems = []
    for frame, path in sorted(shots.items()):
        share = flat_share(Image.open(path))
        if share >= FLAT_SHARE:
            problems.append(f"frame {frame}: flat ({share:.0%} of the picture one colour)")
    for first, last in FLASHES:
        before = [brightness(Image.open(shots[f])) for f in range(first - 8, first - 3) if f in shots]
        flash = [brightness(Image.open(shots[f])) for f in range(first - 2, last + 3) if f in shots]
        if not before or not flash:
            problems.append(f"flash at {first}: no pictures")
        elif max(flash) < BRIGHTER * (sum(before) / len(before)):
            problems.append(f"flash at {first}: not brighter ({max(flash):.0f} after {sum(before) / len(before):.0f})")
    return problems


def run(exe: Path, data: Path, levels: Path, out: Path, timeout: float) -> dict[int, Path]:
    """Play the level hidden with a shot every frame and return the shots taken in the window, by
    frame."""
    shots = out / "shots"
    shots.mkdir(parents=True, exist_ok=True)
    for old in shots.glob("*.png"):
        old.unlink()
    env = {k: v for k, v in os.environ.items() if not k.startswith("OPENRAC_")}
    env.update(ENV)
    env.update({
        "OPENRAC_HIDDEN": "1", "SDL_AUDIO_DRIVER": "dummy", "SDL_AUDIODRIVER": "dummy",
        "OPENRAC_SHOT": f"1:{shots / 'f'}", "OPENRAC_SHOT_FROM": str(FIRST),
    })
    (out / "settings.ini").write_text("window_size = 640x480\nframe_rate = original\n")
    cmd = [str(exe), "--data", str(data), "--levels", str(levels), "--window", "--skip-movies",
           "--no-card", "--settings", str(out / "settings.ini"), "--level", str(LEVEL),
           "--frames", str(LAST + 1)]
    with (out / "run.log").open("w") as log:
        subprocess.run(cmd, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=timeout, check=False)
    found = {}
    for path in shots.glob("f*.png"):
        digits = "".join(c for c in path.stem if c.isdigit())
        if digits and FIRST <= int(digits) <= LAST:
            found[int(digits)] = path
    return found


def main() -> int:
    """Play, check the pictures, print each problem and return 1 when there is one."""
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--exe", type=Path, required=True)
    p.add_argument("--data", type=Path, required=True)
    p.add_argument("--levels", type=Path, required=True)
    p.add_argument("--out", type=Path, default=Path("build/rac3-flashes"))
    p.add_argument("--timeout", type=float, default=900.0)
    a = p.parse_args()
    shots = run(a.exe, a.data, a.levels, a.out, a.timeout)
    if not shots:
        print(f"no pictures: see {a.out / 'run.log'}")
        return 1
    problems = check(shots)
    for problem in problems:
        print(problem)
    print(f"{len(shots)} pictures, {len(problems)} problems (pictures in {a.out / 'shots'})")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
