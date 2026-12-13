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

Not run on its own: `regress.py oracle RUN [RUN ...]` and `regress.py native NATIVE_RUN
REPLAY_RUN` use it.
"""

from __future__ import annotations

import json
import subprocess
from pathlib import Path

# The passes the port draws from game data, not from the lists: hidden in an oracle run.
NATIVE_PASSES = "sky,terrain,ties,shrubs,mobys,animated props"
# The picture an oracle run draws: the PS2's shape, one sample, no scaling, the game's own
# textures and filtering, the game's draw distance.
SETTINGS = {"aspect": "4:3", "msaa": "1", "render_scale": "100", "window_size": "640x448",
            "texture_pack": "0", "own_texture_pack": "0", "enhanced_graphics": "0",
            "texture_filter": "normal", "anisotropy": "1", "draw_distance": "100"}
STREAM = "lists.orls"
SHOT_PREFIX = "port_"
# A pixel is drawn when a channel is above this (both pictures start black).
DRAWN = 24
# Colours further apart than this, in any channel, count as different where both drew. A port
# pixel is compared with the model's 3 x 3 pixels around it (its picture is scaled to the port's).
COLOUR = 12
# Blur radius (pixels) of both pictures when a HUD Edges part is looked for (compare_edges).
EDGE_BLUR = 1
# The list walked at tick N + 1 was built during tick N, with tick N's camera. The port draws
# the list's 3D strips with tick N's camera, and the 2D layer of the list walked at N. So the
# port's shot N is compared with the model's ticks N and N + 1, and the closer one counts.
LAGS = (0, 1)


def parse_every(text: str) -> tuple[int, int]:
    """EVERY[:FROM] as --oracle takes it."""
    every, _, start = text.partition(":")
    return int(every), int(start or 0)


# The versions whose effect quads the model draws: the port records each call of the game's quad
# routine and the model runs it from the retail program (gsref --elf).
QUAD_CALLS = {"rac1-ntsc"}


def run_env(every: int, start: int, native_2d: bool = False, game: str = "") -> dict[str, str]:
    """The switches of a route's run in an oracle run. The game sends its own 2D packets
    (OPENRAC_UI_REPLAY), so the model has the HUD and menus too. native_2d: shots only, with the
    port's own 2D layer, for `compare_native` against an oracle run of the same routes. The
    effect quads are left out of the port's picture where the model cannot draw them."""
    env = {"OPENRAC_SHOT": f"{every}:{SHOT_PREFIX}", "OPENRAC_SHOT_FROM": str(start),
           "OPENRAC_HIDE_PASSES": NATIVE_PASSES, "OPENRAC_BLACK_CLEAR": "1"}
    if game not in QUAD_CALLS:
        env["OPENRAC_EFFECT_QUADS_OFF"] = "1"
    if not native_2d:
        env.update(OPENRAC_LIST_STREAM=STREAM, OPENRAC_UI_REPLAY="1")
    return env


def shots(route_dir: Path) -> dict[int, Path]:
    """The route's port shots by tick."""
    out = {}
    for p in route_dir.glob(f"{SHOT_PREFIX}*.png"):
        tick = p.stem[len(SHOT_PREFIX):]
        if tick.isdigit():
            out[int(tick)] = p
    return out


def program(route_dir: Path) -> Path | None:
    """The game's retail program of a run (its data folder, run.json), for gsref --elf."""
    meta = route_dir.parent / "run.json"
    if not meta.exists():
        return None
    data = Path(json.loads(meta.read_text()).get("data", ""))
    for cnf in sorted(data.glob("iso_data/*/SYSTEM.CNF")):
        for line in cnf.read_text(errors="replace").splitlines():
            if line.replace(" ", "").startswith("BOOT2="):
                name = line.split("\\")[-1].split(";")[0].strip()
                if (cnf.parent / name).exists():
                    return cnf.parent / name
    return None


def run_gsref(gsref: Path, route_dir: Path, ticks: list[int], threads: int = 4) -> Path:
    """The model's pictures of those ticks, in ROUTE/gs."""
    out = route_dir / "gs"
    out.mkdir(exist_ok=True)
    elf = program(route_dir)
    subprocess.run([str(gsref), str(route_dir / STREAM), str(out), "--at", ",".join(map(str, ticks)),
                    "--threads", str(threads)] + (["--elf", str(elf)] if elf else []),
                   check=True, capture_output=True, text=True)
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


def _grow(mask):
    """The mask grown by one pixel each way."""
    from PIL import ImageFilter

    return mask.convert("L").filter(ImageFilter.MaxFilter(3)).convert("1")


def compare(port_png: Path, gs_picture: Path, sheet_row: bool = False) -> tuple[dict, object | None]:
    """How a port shot and the model's picture of the same tick differ. Returns the numbers and,
    with sheet_row, a picture of port, model and overlap side by side (grey both, red port only,
    green model only)."""
    from PIL import Image, ImageChops, ImageFilter

    port = Image.open(port_png).convert("RGB")
    # A wider picture (16:9, 21:9) holds the game's 4:3 one in its middle, where the 2D layer
    # with HUD Original stays: that part is compared.
    if port.width * 3 > port.height * 4 + 6:
        w = round(port.height * 4 / 3)
        x = (port.width - w) // 2
        port = port.crop((x, 0, x + w, port.height))
    model = Image.open(gs_picture).convert("RGB")
    gs = model.resize(port.size, Image.BILINEAR)
    port_mask = _drawn(port, (0, 0, 0), DRAWN)
    # Both start from black: the port clears to it (OPENRAC_BLACK_CLEAR), the model each tick.
    gs_mask = _drawn(gs, (0, 0, 0), DRAWN)
    # A pixel over DRAWN on one side and under it on the other (dark water, fog) is
    # drawn by both: the other side only has to be within COLOUR of the line.
    port_faint = _drawn(port, (0, 0, 0), DRAWN - COLOUR)
    gs_faint = _drawn(gs, (0, 0, 0), DRAWN - COLOUR)
    both = ImageChops.logical_or(ImageChops.logical_and(port_mask, gs_faint),
                                 ImageChops.logical_and(gs_mask, port_faint))
    either = ImageChops.logical_or(port_mask, gs_mask)
    n_both, n_either = _count(both), _count(either)
    n_port, n_gs = _count(port_mask), _count(gs_mask)
    # Only drawn on one side: nothing on the other within a pixel. Scaling the model's
    # picture moves its edges by up to one.
    near_gs, near_port = _grow(gs_faint), _grow(port_faint)
    n_port_only = n_port - _count(ImageChops.logical_and(port_mask, near_gs))
    n_gs_only = n_gs - _count(ImageChops.logical_and(gs_mask, near_port))
    # Colours are compared inside the drawings only: a pixel on an edge mixes the two backgrounds
    # when the model's picture is scaled.
    inner = both.convert("L").filter(ImageFilter.MinFilter(3)).convert("1")
    low, high = gs.filter(ImageFilter.MinFilter(3)), gs.filter(ImageFilter.MaxFilter(3))
    # Scaling blurs thin lines (HUD frames, text) below their colour: the nearest-pixel scale
    # keeps it.
    nearest = model.resize(port.size, Image.NEAREST)
    low = ImageChops.darker(low, nearest.filter(ImageFilter.MinFilter(3)))
    high = ImageChops.lighter(high, nearest.filter(ImageFilter.MaxFilter(3)))
    outside = ImageChops.lighter(ImageChops.subtract(low, port), ImageChops.subtract(port, high))
    colour_off = _count(ImageChops.logical_and(inner, _drawn(outside, (0, 0, 0), COLOUR)))
    # Where the model's colour is flat (its 3 x 3 pixels within 2), how far the port is from it on
    # average: small steady errors (rounding, a factor) show here first.
    flat = ImageChops.logical_and(inner, _drawn(ImageChops.difference(high, low), (0, 0, 0), 2).point(lambda v: 0 if v else 255).convert("1"))
    n_flat = _count(flat)
    diff = ImageChops.difference(port, gs)
    flat_diff = 0.0
    if n_flat:
        total = 0
        for band in diff.split():
            hist = Image.composite(band, Image.new("L", band.size), flat.convert("L")).histogram()
            total += sum(v * n for v, n in enumerate(hist))
        flat_diff = round(total / (3 * n_flat), 2)
    result = {"width": port.width, "height": port.height, "port": n_port, "model": n_gs,
              "both": n_both, "port_only": n_port_only, "model_only": n_gs_only,
              "overlap": round(1 - (n_port_only + n_gs_only) / n_either, 4) if n_either else 1.0,
              "colour_off": colour_off, "flat": n_flat, "flat_diff": flat_diff}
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


def _blobs(mask, step: int = 4) -> list[tuple[int, int, int, int]]:
    """Boxes (x0, y0, x1, y1) of the drawn parts of a '1' mask, found on a grid of `step` pixels."""
    w, h = (mask.width + step - 1) // step, (mask.height + step - 1) // step
    small = mask.convert("L").resize((w, h), resample=0).load()
    seen, boxes = set(), []
    for y in range(h):
        for x in range(w):
            if not small[x, y] or (x, y) in seen:
                continue
            stack, box = [(x, y)], [x, y, x, y]
            seen.add((x, y))
            while stack:
                cx, cy = stack.pop()
                box = [min(box[0], cx), min(box[1], cy), max(box[2], cx), max(box[3], cy)]
                for nx, ny in ((cx + 1, cy), (cx - 1, cy), (cx, cy + 1), (cx, cy - 1)):
                    if 0 <= nx < w and 0 <= ny < h and small[nx, ny] and (nx, ny) not in seen:
                        seen.add((nx, ny))
                        stack.append((nx, ny))
            boxes.append((box[0] * step, box[1] * step, min(mask.width, (box[2] + 1) * step),
                          min(mask.height, (box[3] + 1) * step)))
    return boxes


def compare_edges(port_png: Path, gs_picture: Path, most_error: float = 16.0) -> list[dict]:
    """A wide shot with HUD Edges against the model's 4:3 picture: each part the model drew is
    looked for in the port's picture on the same rows, anywhere across it (the HUD moves out to
    the sides). A part found nowhere close (mean channel error above most_error) is a finding."""
    from PIL import Image, ImageChops, ImageFilter, ImageStat

    port = Image.open(port_png).convert("RGB")
    middle = round(port.height * 4 / 3)
    left = (port.width - middle) // 2
    gs = Image.open(gs_picture).convert("RGB").resize((middle, port.height), Image.BILINEAR)
    # Both blurred a little: the model's picture is scaled to the port's, and thin strokes (text)
    # land on other pixels, which alone is no finding.
    port_soft = port.filter(ImageFilter.GaussianBlur(EDGE_BLUR))
    gs_soft = gs.filter(ImageFilter.GaussianBlur(EDGE_BLUR))
    out = []
    for x0, y0, x1, y1 in _blobs(_drawn(gs, (0, 0, 0), DRAWN)):
        if (x1 - x0) * (y1 - y0) < 256:
            continue
        patch = gs_soft.crop((x0, y0, x1, y1))
        # Its inside only: a scaled edge mixes with what is around it.
        weight = _drawn(gs.crop((x0, y0, x1, y1)), (0, 0, 0), DRAWN).convert("L").filter(ImageFilter.MinFilter(3))
        if not weight.getbbox():
            continue
        # HUD Edges moves a part by the side band's width or leaves it: those places first (a
        # pixel either way), then every fourth place across the shot.
        def error_at(px: int, top=y0, bottom=y1, wide=x1 - x0, patch=patch, weight=weight) -> float:
            diff = ImageChops.difference(port_soft.crop((px, top, px + wide, bottom)), patch)
            return sum(ImageStat.Stat(diff, weight).mean) / 3

        last = port.width - (x1 - x0)
        near = [left + x0 + shift + d for shift in (0, -left, left) for d in (-1, 0, 1)]
        best = min((error_at(px), px) for px in near if 0 <= px <= last)
        if best[0] > most_error:
            best = min([best] + [(error_at(px), px) for px in range(0, last + 1, 4)])
        # Then each place close to the best one (the blur makes a near miss look close).
        best = min([best] + [(error_at(px), px) for px in range(best[1] - 3, best[1] + 4)
                             if 0 <= px <= last])
        out.append({"box": [x0, y0, x1, y1], "moved": best[1] - (left + x0),
                    "error": round(best[0], 1), "found": best[0] <= most_error})
    return out


def _worse(a: dict, b: dict) -> bool:
    """Whether result a is a worse match than b: more pixels that disagree, then fewer drawn by
    both. A fading picture draws fewer pixels on the tick that matches."""
    def bad(r: dict) -> int:
        return r["colour_off"] + r["port_only"] + r["model_only"]
    return (bad(a), -a["both"]) > (bad(b), -b["both"])


def compare_route(route_dir: Path, gsref: Path | None, threads: int = 4) -> list[dict]:
    """Every shot of a route against the model: ROUTE/oracle.json and ROUTE/oracle.png."""
    from PIL import Image

    taken = shots(route_dir)
    if not taken or not (route_dir / STREAM).exists():
        return []
    gs_dir = route_dir / "gs"
    if gsref is not None:
        gs_dir = run_gsref(gsref, route_dir, sorted({t + lag for t in taken for lag in LAGS}), threads)
    ticks = {}
    for line in (gs_dir / "ticks.jsonl").read_text().splitlines():
        t = json.loads(line)
        ticks[int(t["tick"])] = t
    rows, results = [], []
    for tick, png in sorted(taken.items()):
        best = None
        for lag in LAGS:
            t = ticks.get(tick + lag)
            if not t:
                continue
            picture = gs_dir / t["picture"] if t.get("picture") else None
            # A tick whose list drew nothing (a camera cut) leaves the model's picture black.
            if picture is None and t.get("primitives") == 0:
                picture = gs_dir / "black.png"
                if not picture.exists():
                    Image.new("RGB", (512, 416)).save(picture)
            if picture is None:
                continue
            r, row = compare(png, picture, sheet_row=True)
            r.update(tick=tick, lag=lag, level=t["level"], primitives=t["primitives"], model_ms=t["ms"])
            # The model ran something that is not the game's list there: the picture is not one.
            broken = t.get("unknown_codes", 0) + t.get("unloaded_starts", 0) + t.get("bad_registers", 0)
            if broken:
                r["list_broken"] = broken
            if best is None or _worse(best[0], r):
                best = (r, row)
        if best is None:
            results.append({"tick": tick, "model": None})
            continue
        # A wide shot: also each part of the model's picture looked for across it (HUD Edges).
        if best[0]["width"] < Image.open(png).width and not best[0].get("list_broken"):
            picture = ticks[tick + best[0]["lag"]]["picture"] or "black.png"
            parts = compare_edges(png, gs_dir / picture)
            best[0]["parts"] = len(parts)
            best[0]["parts_missing"] = [p for p in parts if not p["found"]]
        results.append(best[0])
        rows.append(best[1])
    (route_dir / "oracle.json").write_text(json.dumps(results, indent=1) + "\n")
    if rows:
        sheet = Image.new("RGB", (rows[0].width, sum(r.height for r in rows)))
        y = 0
        for r in rows:
            sheet.paste(r, (0, y))
            y += r.height
        sheet.resize((sheet.width // 2, sheet.height // 2)).save(route_dir / "oracle.png")
    return results


# compare_native: colours further apart than this, after both shots are blurred (the port's own
# text is sharper than the game's font: its edges alone differ), count as different.
NATIVE_COLOUR = 40
# Parts smaller than this many pixels are left out (a glyph's edge, a blinking cursor's corner).
NATIVE_AREA = 64


def compare_native(native_route: Path, replay_route: Path) -> list[dict]:
    """The port's own 2D layer (a run with --native-2d) against the game's packets (an oracle run
    of the same route): the boxes where the shots of the same tick differ."""
    from PIL import Image, ImageChops, ImageFilter

    replay = shots(replay_route)
    results = []
    for tick, png in sorted(shots(native_route).items()):
        if tick not in replay:
            continue
        a = Image.open(png).convert("RGB").filter(ImageFilter.GaussianBlur(1.5))
        b = Image.open(replay[tick]).convert("RGB").filter(ImageFilter.GaussianBlur(1.5))
        if a.size != b.size:
            continue
        off = _drawn(ImageChops.difference(a, b), (0, 0, 0), NATIVE_COLOUR)
        parts = []
        for box in _blobs(off, step=2):
            area = _count(off.crop(box))
            if area >= NATIVE_AREA:
                parts.append({"box": list(box), "pixels": area})
        results.append({"tick": tick, "pixels": _count(off), "parts": parts})
    (native_route / "native.json").write_text(json.dumps(results, indent=1) + "\n")
    return results


def native_table(name: str, results: list[dict]) -> str:
    """The ticks where the port's 2D layer differs from the game's packets."""
    off = [r for r in results if r["parts"]]
    lines = [f"{name}: {len(off)} of {len(results)} shots differ from the game's 2D packets"]
    for r in off:
        boxes = ", ".join(f"{p['box']} {p['pixels']} px" for p in r["parts"][:4])
        more = f" (+{len(r['parts']) - 4})" if len(r["parts"]) > 4 else ""
        lines.append(f"  {r['tick']:6d}  {boxes}{more}")
    return "\n".join(lines)


def table(name: str, results: list[dict]) -> str:
    """One line a tick."""
    lines = [f"{name}: {len(results)} ticks against the PS2 model",
             "    tick  lag  overlap  port only  model only  colour off  flat diff  primitives"]
    for r in results:
        if r.get("model") is None:
            lines.append(f"  {r['tick']:6d}  (no model picture)")
            continue
        if r.get("list_broken"):
            lines.append(f"  {r['tick']:6d}  (the list there is not the game's: {r['list_broken']} bad VIF codes or GS writes)")
            continue
        lines.append(f"  {r['tick']:6d}  {r.get('lag', 0):3d}  {r['overlap']:7.3f}  {r['port_only']:9d}  {r['model_only']:10d}"
                     f"  {r['colour_off']:10d}  {r.get('flat_diff', 0):9.2f}  {r['primitives']:10d}"
                     + (f"  parts missing {len(r['parts_missing'])}/{r['parts']}" if "parts" in r else ""))
    return "\n".join(lines)
