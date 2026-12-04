#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""The port's picture against the PS2 model's, tick by tick (docs/port/RENDER_ORACLE.md).

A run with `regress.py run --oracle EVERY[:FROM]` writes, for each route, the display list of every
tick (OPENRAC_LIST_STREAM) and a port shot every EVERY frames with the passes the port draws from
game data hidden (they are not in the lists). `regress.py oracle RUN` then has openrac-gsref
(tools/interpreter) draw the same lists and compares each shot with the model's picture: where only
the port drew, where only the model drew, and how far the colours differ where both drew.

The model draws on a 512-wide PS2 grid (NTSC rac1: 512 x 416). Its picture is scaled to the port's
4:3 shot: a one-pixel edge can differ from that alone.
"""

from __future__ import annotations

import json
import subprocess
from pathlib import Path

# The passes the port draws from game data, not from the lists: hidden in an oracle run.
NATIVE_PASSES = "sky,terrain,ties,shrubs,mobys"
# The picture an oracle run draws: the PS2's shape, one sample, no scaling.
SETTINGS = {"aspect": "4:3", "msaa": "1", "render_scale": "100", "window_size": "640x448"}
STREAM = "lists.orls"
SHOT_PREFIX = "port_"
# A pixel is drawn when a channel differs from the background by more than this.
DRAWN = 24
# Colours further apart than this, in any channel, count as different where both drew.
COLOUR = 16


def parse_every(text: str) -> tuple[int, int]:
    """EVERY[:FROM] as --oracle takes it."""
    every, _, start = text.partition(":")
    return int(every), int(start or 0)


def run_env(every: int, start: int) -> dict[str, str]:
    """The switches of a route's run in an oracle run."""
    return {"OPENRAC_LIST_STREAM": STREAM, "OPENRAC_SHOT": f"{every}:{SHOT_PREFIX}",
            "OPENRAC_SHOT_FROM": str(start), "OPENRAC_HIDE_PASSES": NATIVE_PASSES}


def shots(route_dir: Path) -> dict[int, Path]:
    """The route's port shots by tick."""
    out = {}
    for p in route_dir.glob(f"{SHOT_PREFIX}*.png"):
        tick = p.stem[len(SHOT_PREFIX):]
        if tick.isdigit():
            out[int(tick)] = p
    return out


def run_gsref(gsref: Path, route_dir: Path, ticks: list[int], threads: int = 4) -> Path:
    """The model's pictures of those ticks, in ROUTE/gs."""
    out = route_dir / "gs"
    out.mkdir(exist_ok=True)
    subprocess.run([str(gsref), str(route_dir / STREAM), str(out), "--at", ",".join(map(str, ticks)),
                    "--threads", str(threads)], check=True, capture_output=True, text=True)
    return out


def _drawn(image, background: tuple[int, int, int], threshold: int):
    """A '1' mask of the pixels further than threshold from background in some channel."""
    from PIL import Image, ImageChops

    diff = ImageChops.difference(image, Image.new("RGB", image.size, background))
    r, g, b = diff.split()
    most = ImageChops.lighter(ImageChops.lighter(r, g), b)
    return most.point(lambda v: 255 if v > threshold else 0).convert("1")


def _count(mask) -> int:
    return mask.histogram()[-1]


def background(image) -> tuple[int, int, int]:
    """The colour most of the picture is: what nothing was drawn over."""
    small = image.resize((64, 48))
    return max(small.getcolors(64 * 48), key=lambda c: c[0])[1]


def compare(port_png: Path, gs_picture: Path, sheet_row: bool = False) -> tuple[dict, object | None]:
    """How a port shot and the model's picture of the same tick differ. Returns the numbers and,
    with sheet_row, a picture of port, model and overlap side by side (grey both, red port only,
    green model only)."""
    from PIL import Image, ImageChops, ImageFilter

    port = Image.open(port_png).convert("RGB")
    gs = Image.open(gs_picture).convert("RGB").resize(port.size, Image.BILINEAR)
    port_mask = _drawn(port, background(port), DRAWN)
    gs_mask = _drawn(gs, (0, 0, 0), DRAWN)
    both = ImageChops.logical_and(port_mask, gs_mask)
    either = ImageChops.logical_or(port_mask, gs_mask)
    n_both, n_either = _count(both), _count(either)
    n_port, n_gs = _count(port_mask), _count(gs_mask)
    # Colours are compared inside the drawings only: a pixel on an edge mixes the two backgrounds
    # when the model's picture is scaled.
    inner = both.convert("L").filter(ImageFilter.MinFilter(3)).convert("1")
    colour_off = _count(ImageChops.logical_and(inner, _drawn(ImageChops.difference(port, gs), (0, 0, 0), COLOUR)))
    result = {"width": port.width, "height": port.height, "port": n_port, "model": n_gs,
              "both": n_both, "port_only": n_port - n_both, "model_only": n_gs - n_both,
              "overlap": round(n_both / n_either, 4) if n_either else 1.0,
              "colour_off": colour_off}
    if not sheet_row:
        return result, None
    overlay = Image.new("RGB", port.size)
    overlay.paste((255, 60, 60), mask=port_mask)
    overlay.paste((60, 255, 60), mask=gs_mask)
    overlay.paste((200, 200, 200), mask=both)
    row = Image.new("RGB", (port.width * 3, port.height))
    for i, im in enumerate((port, gs, overlay)):
        row.paste(im, (port.width * i, 0))
    return result, row


def compare_route(route_dir: Path, gsref: Path | None, threads: int = 4) -> list[dict]:
    """Every shot of a route against the model: ROUTE/oracle.json and ROUTE/oracle.png."""
    from PIL import Image

    taken = shots(route_dir)
    if not taken or not (route_dir / STREAM).exists():
        return []
    gs_dir = route_dir / "gs"
    if gsref is not None:
        gs_dir = run_gsref(gsref, route_dir, sorted(taken), threads)
    ticks = {}
    for line in (gs_dir / "ticks.jsonl").read_text().splitlines():
        t = json.loads(line)
        ticks[int(t["tick"])] = t
    rows, results = [], []
    for tick, png in sorted(taken.items()):
        t = ticks.get(tick)
        if not t or not t.get("picture"):
            results.append({"tick": tick, "model": None})
            continue
        r, row = compare(png, gs_dir / t["picture"], sheet_row=True)
        r.update(tick=tick, level=t["level"], primitives=t["primitives"], model_ms=t["ms"])
        results.append(r)
        rows.append(row)
    (route_dir / "oracle.json").write_text(json.dumps(results, indent=1) + "\n")
    if rows:
        sheet = Image.new("RGB", (rows[0].width, sum(r.height for r in rows)))
        y = 0
        for r in rows:
            sheet.paste(r, (0, y))
            y += r.height
        sheet.resize((sheet.width // 2, sheet.height // 2)).save(route_dir / "oracle.png")
    return results


def table(name: str, results: list[dict]) -> str:
    """One line a tick."""
    lines = [f"{name}: {len(results)} ticks against the PS2 model",
             "    tick  overlap  port only  model only  colour off  primitives"]
    for r in results:
        if r.get("model") is None:
            lines.append(f"  {r['tick']:6d}  (no model picture)")
            continue
        lines.append(f"  {r['tick']:6d}  {r['overlap']:7.3f}  {r['port_only']:9d}  {r['model_only']:10d}"
                     f"  {r['colour_off']:10d}  {r['primitives']:10d}")
    return "\n".join(lines)
