#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Check the Video page from Veldin's pause menu using a disposable profile.

Pass the PAL executable, a test data directory, and the exported levels. For
an installer build, pass the same --asm-part as the launcher's Play action.
"""

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys

from menus import read_log


def presses() -> str:
    """Ticks relative to gaining control. Navigate to Audio / Visual, then Video."""
    # Select Picture, change it with Right, undo with Left and change it
    # again with Cross. A wider picture adds the HUD row. Scroll to the end.
    buttons = {100: "8", 400: "4000", 650: "4000", 960: "4000",
               1150: "20", 1230: "80", 1310: "4000", 1870: "1000", 1950: "1000", 2070: "8"}
    for first, count in ((220, 5), (540, 3), (790, 4), (1080, 1), (1400, 10)):
        for step in range(count):
            buttons[first + step * 30] = "40"
    return ",".join(f"c{tick}:{button}:4" for tick, button in sorted(buttons.items()))


def check(frames: dict, start: int) -> list[str]:
    """Check the pages, not just whether the application survived the presses."""
    problems = []
    for tick, expected in (
        (730, ("AUDIO / VISUAL", "VIDEO", "MUSIC VOLUME")),
        (1040, ("DISPLAY MODE", "PICTURE")),
        (1200, ("HUD", "16:10")),
        (1290, ("PICTURE", "4:3")),
        (1380, ("HUD", "16:10")),
        (1810, ("HDR", "FRAME COUNTER")),
        (1920, ("AUDIO / VISUAL", "VIDEO", "EFFECTS VOLUME")),
        (2020, ("OPTIONS", "AUDIO / VISUAL")),
    ):
        texts = {text for frame in range(start + tick - 7, start + tick + 1)
                 for _, text in frames.get(frame, {}).get("texts", [])}
        for word in expected:
            if not any(word in text for text in texts):
                problems.append(f"tick {tick}: missing {word}")
    return problems


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("exe", "data", "levels", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--asm-part", type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    env = {k: v for k, v in os.environ.items() if not k.startswith("OPENRAC_")}
    for var in ("LOCALAPPDATA", "APPDATA", "HOME", "USERPROFILE", "XDG_DATA_HOME", "XDG_CONFIG_HOME"):
        (out / var).mkdir()
        env[var] = str(out / var)
    env.update(OPENRAC_HIDDEN="1", SDL_AUDIO_DRIVER="dummy", SDL_AUDIODRIVER="dummy",
               OPENRAC_DIRECT="1", OPENRAC_SKIP_SCENES="1", OPENRAC_PRESS=presses(),
               OPENRAC_RAC3_MENU_LOG=str(out / "menu.log"), OPENRAC_SHOT=f"90:{out / 'shot'}")
    (out / "card").mkdir()
    (out / "controls").mkdir()
    (out / "settings.ini").write_text("window_size = 640x480\nvolume = 0\n", encoding="ascii")
    cmd = [args.exe.resolve(), "--data", args.data.resolve(), "--levels", args.levels.resolve(),
           "--window", "--level", "1", "--no-mods", "--skip-movies", "--frames", "2350",
           "--cards", out / "card", "--controls", out / "controls", "--settings", out / "settings.ini"]
    if args.asm_part:
        cmd.extend(["--asm-part", args.asm_part.resolve()])
    with (out / "run.log").open("wb") as log:
        run = subprocess.run(cmd, cwd=out, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=180)
    if run.returncode:
        raise SystemExit(f"The game exited with code {run.returncode}. See {out / 'run.log'}")
    control = re.search(r"control at frame (\d+)", (out / "run.log").read_text(errors="replace"))
    if not control:
        raise SystemExit("Veldin did not give control to the player")
    problems = check(read_log(out / "menu.log"), int(control[1]))
    print("\n".join(problems) if problems else "Pause Video route passed")
    return int(bool(problems))


if __name__ == "__main__":
    sys.exit(main())
