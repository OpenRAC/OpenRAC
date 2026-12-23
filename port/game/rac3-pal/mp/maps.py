#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""The multiplayer maps (levels 40 to 53 in PAL's current catalogue) in the multiplayer port: what
hostgen translates and which of each map's functions the port's host C stands for.

Each map's program is translated from its own instructions at its own addresses, as level 39's (the
menus) is: its functions are named func_L<map>_<address>. Every map carries a copy of the engine
that level 39 carries too (rac3-decomp's catalogue, config/levels/functions.tsv, gives each copy's
place in each level), so the port's host C for a map's copy is level 39's, its globals relocated
to the map's (OPENRAC_LDATA(39, ...): the runtime pairs level 39's program with the map's through
the catalogue's places, hostgen.json "level_copies").

This writes, from the catalogue and the level programs' entries:
- mp/hostgen.json: the maps as "asm" "retail" "levels" and "discover_levels", each map's entry and
  the second entry 0x484 past it as roots (the second an "inner_entries" one), and the maps for
  "level_copies";
- the rows between the markers in mp/libraries.tsv, one per map and function of CARRIED;
- host/mp_maps.h, one MP_MAP(map, ...) line per map with each CARRIED function's place there, in
  CARRIED's order (host/mp_maps.c expands it), and the MP_MAP_UI, MP_MAP_HUD and MP_MAP_VU0 lines of
  CARRIED_UI, CARRIED_HUD and CARRIED_VU0 (host/ui2d.c, host/hud.c and host/textures.c, and
  host/trig.c expand them), the MP_MAP_CLASSES lines of CARRIED_CLASSES (host/mp_maps.c), the
  MP_MAP_DRAW and MP_MAP_LISTS lines of CARRIED_DRAW (host/render.c and host/textures.c) and
  CARRIED_LISTS (host/wide_view.c) and, for the maps with open water, the MP_MAP_WATER lines of
  CARRIED_WATER (host/mp_maps.c).

    python3 port/game/rac3-pal/mp/maps.py [--source games/rac3/decomp] [--check]

--references-only refreshes native calls and their signatures without reading level ELFs;
the configured map entry points and the other generated tables are kept.

The level programs' entries are read from rac3-decomp's baserom/levels/<NN>_*.elf.
"""
from __future__ import annotations

import argparse
from collections import Counter
import json
import re
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))  # fixes.py sits beside this file; tests import it from elsewhere

from fixes import FIXED, add_network_references  # noqa: E402

ROOT = HERE.parents[3]
# func_L39_006C4448 also selects 54 and 55. Their PAL WAD headers lie beyond the
# decompilation's TOC read. They need their own catalogue places (rac3-ntsc/README.md).
MAPS = range(40, 54)
SECOND_ENTRY = 0x484  # main (0x001932A0) also calls the routine this far past a map's entry

# Level 39's function (its place), the library, the row's name (the map's number follows), the
# port value, what it is, the host C's signature. host/mp_maps.c gives the host C in this order.
CARRIED = [
    ("005FCB98", "dma", "rac3KickVif0ChainMap", "host",
     "KickVif0Chain (the catalogue's frontbin row func_003A8F90): it polled VIF0's CHCR for ever",
     "void (unsigned int)"),
    ("005A9AA0", "wad", "rac3WadDecompressMap", "host", "the WAD decompressor (func_003A0760)",
     "int (int, int)"),
    ("0060DFC8", "render", "rac3ScreenGlowCopyMap", "host",
     "the screen glow (func_L01_004DE670), drawn natively", "int (void)"),
    ("0060E048", "render", "rac3ScreenGlowAddMap", "host",
     "the screen glow's second half (func_L01_004DE6F0), the glow word cleared", "int (void)"),
    ("0060EC68", "render", "rac3ScreenEffect2Map", "host",
     "the second screen effect (func_L01_004DF310), drawn natively", "int (void)"),
    ("005F4690", "render", "rac3DrawTfragMap", "host", "DrawTfrag (func_L39_005F4690)", "int (void)"),
    ("005F61A0", "render", "rac3DrawTiesMap", "host", "the tie pass (func_L39_005F61A0)", "int (void)"),
    ("005EDE28", "render", "rac3DrawShrubsMap", "host", "the shrub pass (func_L39_005EDE28)",
     "int (void)"),
    ("005B25C8", "render", "rac3MobyProcMap", "host", "MobyProc (func_L39_005B25C8)",
     "int (int, int, int, int)"),
    ("005B24E8", "render", "rac3MobyDrawSideMap", "host",
     "MobyAnimProc's draw side (func_L01_00441A98): replaced", "int (int, int)"),
    ("005B2238", "render", "rac3MobyTexturesMap", "host",
     "the moby textures' DMA (func_L01_004417E8): nothing to send", "int (int)"),
    ("005B0AE0", "render", "rac3MobyChainMap", "host",
     "moby_anim_eval_chain (func_L01_00440090): the port's evaluator", "int (int, int)"),
    ("005F5720", "render", "rac3TfragLightingMap", "host",
     "the terrain's vertex lighting (func_L01_004B27B8): the extracted level carries it", "int (int)"),
    ("005F45F0", "render", "rac3TfragGifsMap", "host",
     "the terrain's texture packets (func_L01_004B1688): none to patch", "int (void)"),
    ("005F9F80", "render", "rac3TieColoursMap", "host",
     "the ties' colours (func_L01_004B6ED0): the extracted level carries them", "int (void)"),
    ("005F60E0", "render", "rac3TieGifsMap", "host",
     "the ties' texture packets (func_L01_004B3178): none to patch", "int (void)"),
    ("005EFA10", "render", "rac3ShrubLightingMap", "host",
     "the shrubs' lighting (func_L01_004A75E0): the extracted level carries it", "int (void)"),
    ("005EDD20", "render", "rac3ShrubGifsMap", "host",
     "the shrubs' texture packets (func_L01_004A58F0): none to patch", "int (void)"),
    ("005AB950", "render", "rac3MobyGifsMap", "host",
     "the mobys' texture packets (func_L01_0043AAC0): none to patch", "int (void)"),
    ("005F0588", "render", "rac3SkyDrawShellMap", "host",
     "SkyDrawShell (func_L01_004A8158): the shell drawn natively", "int (int)"),
    ("005C4768", "render", "rac3PartProcMap", "host",
     "PartProc (func_L01_00461CB8): each live particle to the window", "int (void)"),
    ("0058D140", "render", "rac3DrawWorldQuadMap", "host",
     "DrawWorldQuad (func_L01_00407E28): drawn natively", "int (int, int)"),
    ("00588A08", "render", "rac3ViewLayoutMap", "wrap",
     "the view layout (func_L01_00403168): a split-screen view's rectangle to the frame recorder",
     "void (int, int, int, int)"),
    ("00580220", "collision", "rac3CollLineMap", "wrap",
     "coll_line (func_L01_003FA5F0): its gather bounded to the scratchpad (host/coll_line.c)",
     "int (int, int, int, int, int)"),
    ("005BA0F8", "timing", "rac3MpLevelSixtyHzMap", "wrap",
     "the level load's speed scales at 60 Hz, as in the menu", "void (int)"),
    ("005FCD30", "draw", "rac3ListInitMap", "wrap",
     "the display list's initialization (the catalogue's frontbin row func_003A9108): the real "
     "reset, then recorder ownership of the buffer it selected (host/mp_maps.c)", "void (void)"),
    ("005FCD78", "draw", "rac3ListSwapMap", "wrap",
     "swap_frame_lists (the catalogue's frontbin row func_003A9150): the real swap, then recorder "
     "ownership of the buffer it selected (host/mp_maps.c)", "void (void)"),
]

# Level 39's 2D layer (the wrap rows ui2d.c's MP_MAP_UI stands for; "ref" ones it only calls). A
# row may carry the host C's signature, when level 39's has none in "asm" "signatures" for
# map_signatures to give the maps' copies: a build without the disc declares them from it.
CARRIED_UI = [
    ("0057C4D8", "draw", "DrawReticlesMap", "wrap",
     "the local view's reticle pass, followed by team markers", "void (int)"),
    ("0057BF40", "", "", "ref", "draw one reticle marker"),
    ("00591BA0", "", "", "ref", "select the player label font"),
    ("00591F98", "", "", "ref", "measure player labels in the current font"),
    ("0059A970", "", "", "ref", "read localised HUD text"),
    ("0066C788", "", "", "ref", "player name colour by team"),
    ("00592238", "draw", "FontPrintMap", "wrap", "FontPrint (the boot program's func_0038EBC8)"),
    ("00592AC8", "draw", "FontPrintShadedMap", "wrap", "FontPrintShaded (func_0038F458)"),
    ("0058BBB0", "draw", "DrawGlyphMap", "wrap", "DrawGlyph (func_0038BA50)"),
    ("0058BD90", "draw", "DrawGlyphShadedMap", "wrap", "DrawGlyphShaded (func_0038BC30)"),
    ("0058BF70", "draw", "DrawGlyphShadowedMap", "wrap", "DrawGlyphShadowed (func_0038BE10)"),
    ("0058B868", "draw", "DrawGlyphQuadMap", "wrap", "the glyph quad (func_0038B8B0)"),
    ("0058B4B8", "draw", "DrawTurnedGlyphQuadMap", "wrap", "the turned glyph quad (func_0038B500)"),
    ("0058C678", "draw", "DrawShadedBoxMap", "wrap", "the shaded box (func_0038C628)"),
    ("0058B1B8", "draw", "DarkenPictureMap", "wrap", "the picture's darkening (func_0038B200)"),
    ("0058B2C8", "draw", "DrawFlatBoxMap", "wrap", "the flat box (func_0038B310)"),
    ("0059CFD0", "draw", "DrawHudSpriteShadedMap", "wrap", "the turned HUD sprite (func_00397680)"),
    ("00590A80", "", "", "ref", "the sine"),
    ("00590A68", "", "", "ref", "the cosine"),
    ("0059C910", "", "", "ref", "a HUD texture's TEX0"),
    ("0058C218", "draw", "DrawRotatedSpriteMap", "wrap", "the turned sprite (func_0038C0B8)"),
    ("0059D368", "draw", "DrawHudQuadTurnedMap", "wrap", "the turned HUD quad (func_00397A18)"),
    ("0058B9F8", "draw", "DrawGlyphQuadFloatMap", "wrap", "the glyph quad placed in floats"),
    ("005FD128", "draw", "SetScissorMap", "wrap",
     "SetScissor (the catalogue's frontbin row func_003A9500), which the view layout calls with each "
     "split-screen view: the native quads are cut to it too", "int (int, int, int, int)"),
    ("006005E8", "draw", "DrawWidgetSpriteMap", "wrap",
     "the Widget3D sprite (func_003AA780): the frames of a match's HUD",
     "void (void *, float, float, int, float, void *)"),
]

# Level 39's HUD sprites (hud.c's MP_MAP_HUD: the sprite, the gradient, then the TEX0 getter they
# call), the SendImage its HUD bank's group upload calls (textures.c's MP_MAP_HUD), and what a match
# draws of its HUD (hud.c: the screens of widgets, the kill lines and the lines of who left), with a
# signature and a host file as CARRIED_UI's may have.
CARRIED_HUD = [
    ("0059CB38", "hud", "DrawHudSpriteMap", "wrap", "DrawHudSprite (func_L01_004202A8)"),
    ("0059CD28", "hud", "DrawHudGradientMap", "wrap", "DrawHudGradient (func_L01_00420498)"),
    ("0059C910", "", "", "ref", "a HUD texture's TEX0"),
    ("0059D6B0", "draw", "SendImageMap", "wrap",
     "SendImage (func_L01_004215C0): the image its HUD bank's group upload hands over kept as it was "
     "given", "int (int, int, int, int, int, int)", "host/textures.c"),
    ("005D69C0", "hud", "DrawHudScreensMap", "wrap",
     "the draw of every HUD screen (func_003B3158), whose widgets go out to a wide picture's sides",
     "int (int)"),
    ("0066FC08", "hud", "DrawKillLinesMap", "wrap",
     "the kill lines, moved out with the HUD's left side", "int (void)"),
    ("006702A0", "hud", "DrawLeaveLinesMap", "wrap",
     "the lines of who left, moved out with the HUD's left side", "int (void)"),
]

# Level 39's copies of the routines that started VU0's microprogram (trig.c's MP_MAP_VU0, in its
# order: the grid's relink last, which the moby routines end in and the port does not replace).
CARRIED_VU0 = [
    ("00590A68", "rac3CosineMap", "the cosine (the boot program's func_0038D478)", "float (float)"),
    ("00590A80", "rac3SineMap", "the sine (func_0038D490)", "float (float)"),
    ("00590CD8", "rac3EulerRowsMap", "the Euler rows (func_0038D6E8)", "void (unsigned int, unsigned int)"),
    ("00590CF8", "rac3EulerRows2Map", "the Euler rows (func_0038D708)", "void (unsigned int, unsigned int)"),
    ("00591220", "rac3QuaternionRowsMap", "the quaternion rows (func_0038DBF0)",
     "void (unsigned int, unsigned int)"),
    ("00591240", "rac3QuaternionMatrixMap", "the quaternion matrix (func_0038DC10)",
     "void (unsigned int, unsigned int)"),
    ("005912A0", "rac3TurnAboutAxisMap", "the turn about an axis (func_0038DC70)",
     "void (unsigned int, unsigned int, unsigned int, float)"),
    ("005AD2B0", "rac3MobyMatrixMap", "the moby matrix (func_003C7FF0)", "void (unsigned int)"),
    ("005AD450", "rac3MobyMatrixKeptMap", "the moby matrix on its own rows (func_003C8190)",
     "void (unsigned int)"),
    ("005ECB30", "rac3RingPointsMap", "the ring of points (func_003D1DD8)", "void (unsigned int)"),
    ("005ECC78", "rac3ArcOutlineMap", "the outline about two circles (func_003D1F20)", "void (unsigned int)"),
    ("005ACFD0", "", "the moby grid's relink (func_003C7D10)", ""),
]

# The core load's report of its classes' sizes (host/mp_maps.c's MP_MAP_CLASSES). It runs once the
# map's own moby classes are registered and before its mobys are made: the classes the map imports
# from other maps follow there (host/mp_foreign_class.c).
CARRIED_CLASSES = [
    ("005A1138", "moby", "rac3ClassSizesMap", "wrap",
     "the class sizes (func_L01_00427F18): then the moby classes the map imports from other maps",
     "int (int, int, int)", "host/mp_maps.c"),
]

# The frame's draw and the strips its callbacks build by hand (render.c's MP_MAP_DRAW, textures.c's for
# the texture getter): the draw state is followed through the frame and a strip whose state it proves
# is drawn natively, as the single-player levels' are. The sewers' water, the second water of Bakisi
# Isles and the shield's sphere draw with these.
CARRIED_DRAW = [
    ("00588CE0", "render", "rac3DrawFrameMap", "wrap",
     "DrawFrame (func_L01_00403440): the draw state followed while it runs", "void (int)", "host/render.c"),
    ("00589890", "draw", "EffectTex0Map", "wrap",
     "EffectTex0 (func_L01_00404040): the image its table names kept against its handle",
     "long long (int)", "host/textures.c"),
    ("005FD068", "render", "rac3GsRegisterMap", "wrap",
     "VU1_addGSregister (func_L01_004C5B90): the register kept as a native value",
     "void (int, unsigned long long)", "host/render.c"),
    ("0058C940", "render", "rac3StripSetupMap", "wrap",
     "the strip routine's setup (func_L01_00407588)", "void (void)", "host/render.c"),
    ("0058DDC4", "render", "rac3StripRoutineMap", "wrap",
     "the strip routine (func_L01_00408AAC), drawn natively", "void (int, int, int, int, int)",
     "host/render.c"),
]

# The runners of DrawFrame's five draw callback lists and the sphere test their callbacks use
# (wide_view.c's MP_MAP_LISTS), as the single-player levels'.
CARRIED_LISTS = [
    ("0058A0A8", "render", "rac3DrawCallbacksFirstMap", "host",
     "the first draw callback list's runner (func_L01_00404858)", "void (void)", "host/wide_view.c"),
    ("0058A2B0", "render", "rac3DrawCallbacksSecondMap", "host",
     "the second list's runner (func_L01_00404A60)", "void (void)", "host/wide_view.c"),
    ("0058A170", "render", "rac3DrawCallbacksThirdMap", "host",
     "the third list's runner (func_L01_00404920)", "void (void)", "host/wide_view.c"),
    ("0058A1E8", "render", "rac3DrawCallbacksFourthMap", "host",
     "the fourth list's runner (func_L01_00404998)", "void (void)", "host/wide_view.c"),
    ("0058A378", "render", "rac3DrawCallbacksFifthMap", "host",
     "the fifth list's runner (func_L01_00404B28)", "void (void)", "host/wide_view.c"),
    ("00591668", "render", "rac3SphereFrustumClassifyMap", "wrap",
     "the bounding sphere test (func_L01_0040F5F0): opened while a draw callback list runs",
     "int (int, float)", "host/wide_view.c"),
]

# The macros of host/mp_maps.h whose lines are one list's places, each row with its signature and its
# host file.
CARRIED_TYPED = {"MP_MAP_CLASSES": CARRIED_CLASSES, "MP_MAP_DRAW": CARRIED_DRAW, "MP_MAP_LISTS": CARRIED_LISTS}

# Every macro of host/mp_maps.h. A file defines the ones it uses; the header gives the others nothing
# and leaves none defined.
MACROS = ["MP_MAP", "MP_MAP_UI", "MP_MAP_HUD", "MP_MAP_VU0", *CARRIED_TYPED, "MP_MAP_WATER"]

# The open water's draw callback (host/mp_maps.c's MP_MAP_WATER): the single-player levels' routine,
# which level 39 has no copy of and only the maps with water carry. The catalogue's row, the row's
# name (the map's number follows), what it is, the host C's signature.
CARRIED_WATER = ("func_L02_00310838", "rac3WaterPlaneDrawMap",
                 "the open water's draw callback (class 2871's, func_L02_00310838), which ran a VU1 program "
                 "of its own: drawn natively", "void (int)")

BEGIN = "# --- the maps' rows: written by mp/maps.py, do not edit by hand ---"
END = "# --- end of the maps' rows ---"


def catalogue(source: Path) -> dict[str, dict[int, str]]:
    """Level 39's place of each catalogue row -> {level: place} of that row."""
    out = {}
    for line in (source / "config/levels/functions.tsv").read_text().splitlines():
        cols = line.split("\t")
        if line.startswith("#") or len(cols) < 7:
            continue
        places: dict[int, str] = {}
        for item in cols[6].split(","):
            level, _, address = item.partition(":")
            if address and level.isdigit():
                places.setdefault(int(level), address)
        if 39 in places:
            out[places[39]] = places
    return out


def all_places(source: Path) -> tuple[dict[tuple[int, str], dict[int, str]], dict[str, dict[int, str]]]:
    """Every catalogue row's places: by (level, place) and by the row's name."""
    by_place, by_name = {}, {}
    for line in (source / "config/levels/functions.tsv").read_text().splitlines():
        cols = line.split("\t")
        if line.startswith("#") or len(cols) < 7:
            continue
        places: dict[int, str] = {}
        for item in cols[6].split(","):
            level, _, address = item.partition(":")
            if address and level.isdigit():
                places.setdefault(int(level), address)
        by_name[cols[0]] = places
        for level, address in places.items():
            by_place[(level, address)] = places
    return by_place, by_name


# The real signatures of catalogue rows whose map copies no other table types: rows level 39 does
# not carry (a single-player routine the maps share, a routine only the maps have), whose copies'
# callers read a float result from $f0 that the signature hostgen infers from their registers
# drops (asm.signature_check). func_L01_004513A8 and func_L01_00451700 are Veldin's C
# (float (gaddr, gaddr, gaddr) and float (int, gaddr, int)). func_L39_005A4290 has C in level 39
# now, so the boot program's hostgen.json types it no more; its map copies keep the signature it had.
# func_L39_00673A80 (a gadget equip by id) is level 39's C, s32 (void *, s32); the keyboard's weapon
# keys call its map copies (host/mp_fixes.c). func_L39_0056DF80 (the follow camera's stick read)
# writes its two values through its pointers and returns nothing; its copies are wrapped there.
ROW_SIGNATURES = {
    "func_00385398": "void (int, float, float)",
    # These seven rows now have C in the boot program. Its old assembly
    # declarations also supplied the prototypes for all 14 map copies.
    "func_00382C58": "float (int, float, float, float, float, float)",
    "func_L39_0059FC80": "void (int, int, int, int, int, int)",
    "func_L39_005A4C78": "void (int, int, int, int, int, int)",
    "func_L39_005A6020": "void (int, int, int, int, int)",
    "func_L39_006086F8": "int (int, int, int, int, int, int)",
    "func_L39_00608778": "void (int, int, int, int, int, int)",
    "func_L39_0066C828": "int (int, int, int)",
    "func_L01_004513A8": "float (int, int, int)",
    "func_L01_00451700": "float (int, int, int)",
    "func_L39_0056DF80": "void (int, int, int)",
    "func_L39_005A4290": "int (int, int, int, int, int, int)",
    "func_L39_00673A80": "int (int, int)",
    "func_L40_003F21B8": "float (int, int, int, int, float)",
}

# The catalogue folds copies by a fingerprint that leaves address fields out, so small routines with
# the same instructions are one row however their copies differ: a wrapper of one jal is one row
# whatever it calls (tools/hostgen/variant_callees.py, whose 64 bytes these are). Such a row's
# signature is not its map copies': map 41's copy of func_L01_0047E548 calls a copy of
# func_L39_00584568, which returns a float, where Veldin's calls func_L01_0047E4B8, typed void, so
# the maps' copies went void and dropped the float. Each map translates its copies from their own
# instructions, so hostgen types them from their own code instead.
FOLDED_SIZE = 64


def folded_rows(source: Path) -> set[str]:
    """The catalogue's rows of FOLDED_SIZE bytes or less whose fingerprint another row has too."""
    rows = [line.split("\t") for line in (source / "config/levels/functions.tsv").read_text().splitlines()
            if not line.startswith("#") and len(line.split("\t")) >= 7]
    shared = Counter(cols[3] for cols in rows)
    return {cols[0] for cols in rows if shared[cols[3]] > 1 and int(cols[2]) <= FOLDED_SIZE}


def map_signatures(source: Path, mp_cfg: dict) -> dict[str, str]:
    """The "asm" "signatures" a map's copies take: level 39's (this executable's hostgen.json) and
    the single-player levels' and frontbin's (the boot program's hostgen.json), which are the same
    routines' (the catalogue's rows), at each map's place, and ROW_SIGNATURES' rows at theirs.
    Level 39's win where both give one. A folded row's (folded_rows) copies take none."""
    by_place, by_name = all_places(source)
    folded = {id(by_name[name]) for name in folded_rows(source) if name in by_name}
    rows: dict[str, str] = {}
    for name, sig in ROW_SIGNATURES.items():
        for m_ in MAPS:
            place = by_name.get(name, {}).get(m_)
            if place:
                rows[f"func_L{m_}_{place}"] = sig
    boot = json.loads((HERE.parent / "hostgen.json").read_text())["asm"]["signatures"]
    out: dict[str, str] = {}
    # "c_signatures": level 39's prototypes for functions it now has C for (hostgen takes no
    # "signatures" for those), kept so their copies in the other maps are typed the same.
    for table in (boot, mp_cfg["asm"]["signatures"], mp_cfg["asm"].get("c_signatures", {})):
        for name, sig in table.items():
            m = re.fullmatch(r"func_L(\d\d)_([0-9A-F]{8})", name)
            if m:
                places = by_place.get((int(m.group(1)), m.group(2)))
            elif name.endswith("__frontbin"):
                places = by_name.get(name[: -len("__frontbin")])
            else:
                continue
            if id(places) in folded:
                continue
            for m_ in MAPS:
                if places and m_ in places:
                    out[f"func_L{m_}_{places[m_]}"] = sig
    return {**rows, **out}


def wrapped_row(m: int, place: str, l39: str, row: tuple, host: str) -> str:
    """A map's row of a CARRIED_UI or CARRIED_HUD entry (level 39's place, library, name, port,
    what[, signature[, host file]]), wrapped as level 39's in `host` unless the entry names its own."""
    _, lib, name, port, what, *more = row
    signature = more[0] if more else ""
    host = more[1] if len(more) > 1 else host
    line = (f"func_L{m}_{place}\t{lib}\t{name}{m}\t{port}\tmap {m}'s copy of {what}, "
            f"wrapped as level 39's {l39} ({host})")
    return line + (f"\t{signature}" if signature else "")


def entry(source: Path, level: int) -> int:
    """The level program's entry, its ELF's e_entry."""
    path = next((source / "baserom/levels").glob(f"{level:02d}_*.elf"))
    head = path.read_bytes()[:0x1C]
    return struct.unpack_from("<I", head, 0x18)[0]


def build(source: Path) -> tuple[dict, list[str], list[str]]:
    """Returns the maps' entry points, the rows for mp/libraries.tsv and the macro lines of
    host/mp_maps.h, each map's places taken from the catalogue in the order of the CARRIED lists."""
    rows = catalogue(source)
    water_places = all_places(source)[1][CARRIED_WATER[0]]
    entries, lines, macros = {}, [], []
    for m in MAPS:
        entries[m] = entry(source, m)
        places = []
        for l39, lib, name, port, what, sig in CARRIED:
            place = rows.get(l39, {}).get(m)
            if place is None:
                raise SystemExit(f"maps.py: level 39's {l39} has no place in map {m} in the catalogue")
            places.append(place)
            lines.append(f"func_L{m}_{place}\t{lib}\t{name}{m}\t{port}\tmap {m}'s copy of {what} "
                         f"(level 39's {l39}; host/mp_maps.c)\t{sig}")
        macros.append(f"MP_MAP({m}, " + ", ".join(places) + ")")
        ui = []
        for row in CARRIED_UI:
            l39, port = row[0], row[3]
            place = rows.get(l39, {}).get(m)
            if place is None:
                raise SystemExit(f"maps.py: level 39's {l39} has no place in map {m} in the catalogue")
            ui.append(place)
            if port != "ref":
                lines.append(wrapped_row(m, place, l39, row, "host/ui2d.c"))
        macros.append(f"MP_MAP_UI({m}, " + ", ".join(ui) + ")")
        hud = []
        for row in CARRIED_HUD:
            l39, port = row[0], row[3]
            place = rows.get(l39, {}).get(m)
            if place is None:
                raise SystemExit(f"maps.py: level 39's {l39} has no place in map {m} in the catalogue")
            hud.append(place)
            if port != "ref":
                lines.append(wrapped_row(m, place, l39, row, "host/hud.c"))
        macros.append(f"MP_MAP_HUD({m}, " + ", ".join(hud) + ")")
        vu0 = []
        for l39, name, what, sig in CARRIED_VU0:
            place = rows.get(l39, {}).get(m)
            if place is None:
                raise SystemExit(f"maps.py: level 39's {l39} has no place in map {m} in the catalogue")
            vu0.append(place)
            if name:
                lines.append(f"func_L{m}_{place}\tvu0\t{name}{m}\thost\tmap {m}'s copy of {what} "
                             f"(level 39's {l39}; host/trig.c)\t{sig}")
        macros.append(f"MP_MAP_VU0({m}, " + ", ".join(vu0) + ")")
        for macro, carried in CARRIED_TYPED.items():
            typed = []
            for row in carried:
                place = rows.get(row[0], {}).get(m)
                if place is None:
                    raise SystemExit(f"maps.py: level 39's {row[0]} has no place in map {m} in the catalogue")
                typed.append(place)
                _, lib, name, port, what, sig, host = row
                lines.append(f"func_L{m}_{place}\t{lib}\t{name}{m}\t{port}\tmap {m}'s copy of {what} "
                             f"(level 39's {row[0]}; {host})\t{sig}")
            macros.append(f"{macro}({m}, " + ", ".join(typed) + ")")
        water, name, what, sig = CARRIED_WATER
        place = water_places.get(m)
        if place is not None:
            lines.append(f"func_L{m}_{place}\trender\t{name}{m}\thost\tmap {m}'s copy of {what} "
                         f"(host/mp_maps.c)\t{sig}")
            macros.append(f"MP_MAP_WATER({m}, {place})")
    return entries, lines, macros


def refresh_references(cfg: dict, source: Path) -> None:
    """Keep functions called through the host's map macros in builds without a disc."""
    rows = catalogue(source)
    references = [r[0] for r in (*CARRIED_UI, *CARRIED_HUD) if r[3] == "ref"]
    references += [r[0] for r in CARRIED_VU0 if not r[1]]
    references += [r[0] for r in FIXED if r[3] in ("ref", "wrap")]
    # A wrap with its own signature is reached through the macro too: typed like the references.
    row_signatures = {r[0]: r[5] for r in (*CARRIED_UI, *CARRIED_HUD, *CARRIED_CLASSES, *CARRIED_DRAW,
                                           *CARRIED_LISTS)
                      if r[3] == "wrap" and len(r) > 5}
    references += list(row_signatures)
    provided = {r[0] for r in CARRIED if r[3] == "host"}
    provided.update(r[0] for r in CARRIED_VU0 if r[1])
    needed = list(dict.fromkeys(r for r in references if r not in provided))
    roots = []
    for level in MAPS:
        for name in needed:
            place = rows.get(name, {}).get(level)
            if place is None:
                raise SystemExit(f"maps.py: level 39's {name} has no place in map {level}")
            roots.append(f"func_L{level}_{place}")
    signatures = {**map_signatures(source, cfg), **cfg["asm"].get("copy_signatures", {})}
    for level in MAPS:
        for name, sig in row_signatures.items():
            place = rows.get(name, {}).get(level)
            if place is not None:
                signatures.setdefault(f"func_L{level}_{place}", sig)
    missing = [name for name in roots if name not in signatures]
    if missing:
        raise SystemExit(f"maps.py: native map references need verified signatures: {', '.join(missing)}")
    # Token-pasted C calls do not contain the expanded names hostgen searches for.
    cfg["roots"] = list(dict.fromkeys([*cfg["roots"], *roots]))
    copies = cfg["asm"].setdefault("copy_signatures", {})
    copies.update((name, signatures[name]) for name in roots)
    cfg["asm"]["copy_signatures"] = dict(sorted(copies.items()))


def keep_wrap_signatures(cfg: dict) -> None:
    """The boot program's and level 39's wraps of libraries.tsv state their prototypes in the row;
    a build without the disc takes them from "copy_signatures"."""
    copies = cfg["asm"].setdefault("copy_signatures", {})
    for line in (HERE / "libraries.tsv").read_text(encoding="utf-8").splitlines():
        cols = line.split("\t")
        if len(cols) >= 6 and cols[3] == "wrap" and cols[5] and re.fullmatch(r"func_(L39_)?[0-9A-F]{8}", cols[0]):
            copies.setdefault(cols[0], cols[5])
    cfg["asm"]["copy_signatures"] = dict(sorted(copies.items()))


def write_signatures(source: Path, cfg: dict) -> None:
    """Level 39's own "asm" "signatures" (the maps' entries left out) and its copies' at each map's
    place in "copy_signatures", from map_signatures alone: a signature written there by hand is
    lost on the next write, and one the catalogue no longer gives that place goes. The rows the port
    answers itself (CARRIED's "host" rows, CARRIED_VU0's named ones) take theirs from the row. Then
    the references' and the wraps' (refresh_references, keep_wrap_signatures). Reads the catalogue,
    not the level programs, so a test can hold hostgen.json to it without the disc."""
    rows = catalogue(source)
    answered = [r[0] for r in (*CARRIED, *CARRIED_LISTS) if r[3] == "host"]
    answered += [r[0] for r in CARRIED_VU0 if r[1]]
    host_rows = {f"func_L{m}_{rows[l39][m]}" for l39 in answered for m in MAPS if m in rows.get(l39, {})}
    host_rows.update(f"func_L{m}_{place}" for m, place in all_places(source)[1][CARRIED_WATER[0]].items()
                     if m in MAPS)
    own = {k: v for k, v in cfg["asm"]["signatures"].items() if not re.match(r"func_L(4\d|5\d)_", k)}
    cfg["asm"]["signatures"] = own
    cfg["asm"]["copy_signatures"] = {k: v for k, v in sorted(map_signatures(
        source, {"asm": {"signatures": own, "c_signatures": cfg["asm"].get("c_signatures", {})}}).items())
        if k not in host_rows}
    refresh_references(cfg, source)
    add_network_references(cfg, source)
    keep_wrap_signatures(cfg)


def main() -> int:
    """Writes the generated files, or with --check only reports those that are out of date."""
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--source", type=Path, default=ROOT / "games/rac3/decomp")
    ap.add_argument("--check", action="store_true", help="fail if a written file would change")
    ap.add_argument("--references-only", action="store_true",
                    help="refresh native references and signatures, keeping the configured map entries")
    args = ap.parse_args()
    if args.references_only:
        cfg_path = HERE / "hostgen.json"
        cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
        write_signatures(args.source, cfg)
        text = json.dumps(cfg, indent=2) + "\n"
        stale = cfg_path.read_text(encoding="utf-8") != text
        if stale and args.check:
            print(f"maps.py: {cfg_path.relative_to(ROOT)} has stale native references", file=sys.stderr)
            return 1
        if stale:
            cfg_path.write_text(text, encoding="utf-8", newline="\n")
            print(f"wrote {cfg_path.relative_to(ROOT)}")
        return 0
    entries, lines, macros = build(args.source)

    cfg_path = HERE / "hostgen.json"
    cfg = json.loads(cfg_path.read_text())
    base_roots = [r for r in cfg["roots"] if not r.startswith(tuple(f"func_L{m}_" for m in range(40, 56)))]
    roots = base_roots[:]
    inner = []
    for m in MAPS:
        # The entry, and the routine 0x484 past it, which main calls through a pointer: a second
        # entry of the same function, whose jump table's labels lie on both sides of it, so it is
        # an "inner_entries" one, no start that cuts the function in two.
        roots += [f"func_L{m}_{entries[m]:08X}", f"func_L{m}_{entries[m] + SECOND_ENTRY:08X}"]
        inner.append(f"func_L{m}_{entries[m] + SECOND_ENTRY:08X}")
    cfg["roots"] = roots
    cfg["inner_entries"] = inner
    cfg["inner_extents"] = {"places": "config/levels/functions.tsv", "levels": list(MAPS)}
    levels = [39, *MAPS]
    cfg["asm"]["discover_levels"] = levels
    cfg["asm"]["retail"]["levels"] = levels
    cfg["level_copies"] = {"places": "config/levels/functions.tsv", "from": 39, "levels": list(MAPS),
                           "corrections": "copies.tsv"}
    write_signatures(args.source, cfg)
    outputs = {cfg_path: json.dumps(cfg, indent=2) + "\n"}

    lib_path = HERE / "libraries.tsv"
    text = lib_path.read_text()
    if BEGIN in text:
        head, _, rest = text.partition(BEGIN)
        _, _, tail = rest.partition(END + "\n")
    else:
        head, tail = text, ""
    outputs[lib_path] = head + BEGIN + "\n" + "\n".join(lines) + "\n" + END + "\n" + tail

    header = HERE.parent / "host/mp_maps.h"
    outputs[header] = (
        "/* SPDX-License-Identifier: GPL-3.0-or-later\n"
        " * Copyright (c) 2026 the OpenRAC contributors\n *\n"
        " * Written by port/game/rac3-pal/mp/maps.py from rac3-decomp's catalogue: do not edit by hand.\n"
        " * Each multiplayer map's places of the functions mp/maps.py CARRIED lists, in its order.\n"
        " *\n"
        " * The includer defines the macros it uses; the others give nothing, and none is left defined. */\n"
        + "/* clang-format off */\n" + "".join(f"#ifndef {n}\n#define {n}(...)\n#endif\n" for n in MACROS)
        + "\n".join(macros) + "\n" + "".join(f"#undef {n}\n" for n in MACROS)
        + "/* clang-format on */\n")

    stale = [p for p, t in outputs.items() if not p.is_file() or p.read_text() != t]
    if args.check:
        for p in stale:
            print(f"maps.py: {p.relative_to(ROOT)} is not what mp/maps.py writes", file=sys.stderr)
        return 1 if stale else 0
    for p in stale:
        p.write_text(outputs[p])
        print(f"wrote {p.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
