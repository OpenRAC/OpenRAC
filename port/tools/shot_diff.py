#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""How far two runs' shots (OPENRAC_SHOT) differ, shot by shot, with Pillow.

    shot_diff.py A B

Each PNG in folder A is compared with the one of the same name in B: the pixels whose largest
channel difference is over 0, and over 8, and the largest difference. A shot missing from B is
counted as missing, so a run that stopped early shows.
"""

import sys
from pathlib import Path

from PIL import Image, ImageChops


def diff(a: Path, b: Path) -> tuple[int, int, int]:
    """Two shots' pixels whose largest channel difference is over 0, and over 8, and the largest
    difference. Shots of other sizes differ in every pixel of the larger."""
    first, second = Image.open(a).convert("RGB"), Image.open(b).convert("RGB")
    if first.size != second.size:
        pixels = max(first.size[0] * first.size[1], second.size[0] * second.size[1])
        return pixels, pixels, 255
    bands = ImageChops.difference(first, second).split()
    largest = ImageChops.lighter(ImageChops.lighter(bands[0], bands[1]), bands[2])
    h = largest.histogram()
    return sum(h[1:]), sum(h[9:]), max((i for i, n in enumerate(h) if n), default=0)


def main() -> int:
    """Compare the shots of folders A and B (argv) and print the differences per shot and in
    total."""
    a, b = Path(sys.argv[1]), Path(sys.argv[2])
    total = big = worst = missing = 0
    for shot in sorted(a.glob("*.png")):
        other = b / shot.name
        if not other.exists():
            missing += 1
            continue
        differ, over, top = diff(shot, other)
        print(f"{shot.name}: {differ} pixels differ, {over} by more than 8, by up to {top}")
        total, big, worst = total + differ, big + over, max(worst, top)
    print(f"{a} against {b}: {total} pixels differ, {big} by more than 8, by up to {worst}; {missing} shots missing")
    return 0


if __name__ == "__main__":
    sys.exit(main())
