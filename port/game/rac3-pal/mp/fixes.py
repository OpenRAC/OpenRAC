#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""The multiplayer maps' stock-bug fixes (host/mp_fixes.c): which of each map's functions they wrap
or call, at each map's place.

Up Your Arsenal's multiplayer has bugs of its own that show up in online play (a gadget moby whose
class the map never loaded, credit for hitting a player already dead, shooting and jumping while
dead, a flux rifle light left lit for good, remote players dropped for a late packet, ...).
host/mp_fixes.c fixes them in C around the game's own functions. Each map carries its own copy of
the engine (mp/maps.py), so each map's copy of each of those functions is wrapped: this writes,
from rac3-decomp's catalogue (config/levels/functions.tsv), keyed by level 39's or 40's place:

- the rows between the markers in mp/libraries.tsv, one per map and wrapped function;
- host/mp_fixes.h, one MP_FIX(map, ...) line per map with each function's place there, in
  FIXED then NETWORK order (host/mp_fixes.c expands it).

    python3 port/game/rac3-pal/mp/fixes.py [--source games/rac3/decomp] [--check]
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
MAPS = range(40, 54)

# Level 39's place, library, name (map number follows),
# port value ("wrap": host/mp_fixes.c stands in front of it; "ref": it only calls it), what it is.
# The collision line test (level 39's 00580220) is mp/maps.py's wrap in host/coll_line.c.
FIXED = [
    ("00673A80", "", "", "ref",
     "a player's gadget equip by id, when the player owns it (the keyboard's weapon keys)"),
    ("0063FDA8", "gameplay", "rac3HeroEquipGadgetMap", "wrap",
     "the hero's gadget equip (creates the gadget's mobys)"),
    ("005AA140", "gameplay", "rac3CreateMobyMap", "wrap", "CreateMoby (frontbin's func_003C24B0)"),
    ("00626D38", "gameplay", "rac3PlayerHitMap", "wrap", "a player's hit by a damaging moby"),
    ("006606E0", "gameplay", "rac3WeaponUpdateMap", "wrap", "a player's weapon update (firing)"),
    ("005C2F50", "gameplay", "rac3PadPressedMap", "wrap", "a pad's pressed buttons"),
    ("0054F4E0", "gameplay", "rac3FluxFireMap", "wrap", "the flux rifle's shot (its muzzle light)"),
    ("0059ECB8", "", "", "ref", "a point light's delete (func_L01_00424D88)"),
    ("006481F8", "net", "rac3PlayerStateFreshMap", "wrap",
     "whether a remote player's state is recent (turrets wait on it)"),
    ("00666160", "net", "rac3PlayerNetApplyMap", "wrap",
     "a remote player's net state applied (lags out a late player)"),
    ("0065F4B8", "net", "rac3LocalPlayerUpdateMap", "wrap",
     "the local player's update (stalls on a silent host)"),
    ("00656F28", "gameplay", "rac3PlayerUpdateMap", "wrap", "a player's update (deaths, the base)"),
    ("00672DD8", "net", "rac3GadgetEventMap", "wrap", "a gadget event's enqueue (shots at net time)"),
    ("00646B98", "gameplay", "rac3PlayerHeadPointMap", "wrap",
     "the player's camera head point (player +0x1180) from its camera matrix"),
    ("00670D90", "net", "rac3EndResultsMap", "wrap",
     "the match's end (the results block, the winner): slots 8 and up in a wide room"),
    ("005778C8", "", "", "ref", "a local player's profile reset (func_L01_003F1F60)"),
    ("005C2FA8", "gameplay", "rac3PadInputDelayMap", "wrap",
     "a local player's pad input delay (its constructor sets it)"),
    ("00595C18", "gameplay", "rac3CameraSteerMap", "wrap", "the camera's steer by the right stick"),
    ("005E9B28", "gameplay", "rac3CameraPageMap", "wrap",
     "the pause menu's camera page update (its up/down, left/right and speed rows)"),
    ("005EAE70", "gameplay", "rac3CameraModeCommitMap", "wrap",
     "the pause menu's camera mode commit (the player's slot's mode, D_002410F8)"),
    ("0056DF80", "gameplay", "rac3CameraStickMap", "wrap",
     "the follow camera's stick read (third person: the keyboard's mouse turns the camera there)"),
]

# maps.py imports FIXED to find the roots whose signatures come from level 39. These
# additional references include functions with no lobby copy (40:) and one that is absent
# on four maps. Their types are the same on every map: level 39's for its copies, and for the
# functions with no lobby copy those of the C the maps share, which is map 40's own.
NETWORK = [
    ("0061CF78", "", "", "ref", "the session's DME client lookup", "int (int)"),
    ("0066C110", "net", "rac3UnitReceiveMap", "wrap", "channel 7 unit receive",
     "int (int, int, int, int)"),
    ("0066C370", "net", "rac3UnitAllocateMap", "wrap", "the unit receive node allocator", "int (int)"),
    ("0066C1F0", "", "", "ref", "active unit lookup by uid", "int (int)"),
    ("0066BBB8", "net", "rac3UnitPendingMap", "wrap", "pending creates and groups", "int (void)"),
    ("0066C428", "", "", "ref", "registered unit class lookup", "int (int)"),
    ("0066C3C8", "", "", "ref", "return a receive node to the free list", "int (int, int)"),
    ("40:0053F570", "net", "rac3UnitAttachMap", "wrap", "unit attachment to a level moby",
     "unsigned int (int, int, int, int, unsigned int)"),
    ("40:0053F6E0", "net", "rac3UnitDestroyMap", "wrap", "unit destruction", "void (unsigned int)"),
    ("40:003EC320", "gameplay", "rac3BallBotUpdateMap", "wrap", "Ball Bot replica update",
     "void (unsigned int)"),
    ("005B43C8", "gameplay", "rac3UnitRandomRangeMap", "wrap", "the Ball Bot timer draws",
     "int (int, int)"),
    ("0053BED0", "net", "rac3MineEventMap", "wrap", "a mine's net event (landed, target, gone)",
     "void (unsigned int)"),
    ("0053BE50", "", "", "ref", "a player's thrown mine by its shot id", "unsigned int (int, int)"),
    ("00539398", "gameplay", "rac3MineFlightMap", "wrap", "a thrown mine's update",
     "void (unsigned int)"),
    ("00525690", "gameplay", "rac3MorphRayUpdateMap", "wrap", "the Morph-o-Ray's update",
     "void (unsigned int)"),
    ("005F33E0", "gameplay", "rac3MobyPlaySoundMap", "wrap", "a sound of a moby's class",
     "int (int, int, unsigned int)"),
    ("00663DA8", "net", "rac3RemotePlayerUpdateMap", "wrap", "a remote player's update",
     "void (unsigned int)"),
    ("00663900", "net", "rac3RemotePadMap", "wrap", "a remote player's last pad report",
     "void (unsigned int)"),
    ("005B5FD0", "gameplay", "rac3DamageQueueMap", "wrap", "a hit's record queued for a moby",
     "void (unsigned int, unsigned int)"),
    ("005B60C8", "gameplay", "rac3DamageAddMap", "wrap", "a hit queued for a moby",
     "void (unsigned int, unsigned int, int, unsigned int, unsigned int, float)"),
    ("00626998", "gameplay", "rac3HitAttackerMap", "wrap", "who and what hit a player",
     "int (int, int, int)"),
    ("0066A690", "net", "rac3VehicleMotionMap", "wrap", "a vehicle's motion and its sends",
     "void (unsigned int, int)"),
    ("0055E798", "gameplay", "rac3NodeTurretMap", "wrap", "a node turret's update",
     "void (unsigned int)"),
    ("0055E2E0", "", "", "ref", "a node turret's think", "int (unsigned int, int)"),
    ("0061D7B0", "", "", "ref", "a moby's network object", "unsigned int (unsigned int)"),
    ("00673540", "", "", "ref", "a weapon given to a player", "void (unsigned int, int, int)"),
    ("40:003F52E0", "gameplay", "rac3DroidMotionMap", "wrap", "Shock Droid movement",
     "void (unsigned int)"),
]
# Maps 46-49 have no Shock Droid. Keep its address last so the carry to NTSC-U can translate
# every argument (including the two additional split-screen maps) as an actual function.
NO_DROIDS = range(46, 50)
# The rows of FIXED that are the keyboard and mouse's, not stock-bug fixes.
KEYBOARD_ROWS = {"00673A80", "0056DF80"}

BEGIN = "# --- the stock-bug fixes' rows: written by mp/fixes.py, do not edit by hand ---"
END = "# --- end of the stock-bug fixes' rows ---"
MAPS_BEGIN = "# --- the maps' rows: written by mp/maps.py, do not edit by hand ---"


def catalogue(source: Path) -> dict[str, dict[int, str]]:
    """Index by lobby address and by qualified map 40 address for map-only functions."""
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
        if 40 in places:
            out["40:" + places[40]] = places
    return out


def map_rows(rows: dict[str, dict[int, str]], m: int, entries: list[tuple]):
    """Resolve the same places for the macros, library rows and typed roots."""
    for row in entries:
        key = row[0]
        level, _, address = key.rpartition(":")
        source_place = f"level {level or '39'}'s {address}"
        place = rows.get(key, {}).get(m)
        if key == "40:003F52E0" and m in NO_DROIDS:
            if place is not None:
                raise SystemExit(f"fixes.py: unexpected Shock Droid in map {m}")
            continue
        if place is None:
            raise SystemExit(f"fixes.py: {source_place} has no place in map {m} in the catalogue")
        yield place, source_place, row


def add_network_references(cfg: dict, source: Path) -> None:
    """Add the network roots and copy signatures to maps.py's in-memory configuration."""
    rows = catalogue(source)
    signatures = {f"func_L{m}_{place}": row[5] for m in MAPS
                  for place, _, row in map_rows(rows, m, NETWORK)}
    cfg["roots"] = list(dict.fromkeys([*cfg["roots"], *signatures]))
    copies = cfg["asm"].setdefault("copy_signatures", {})
    for name, signature in signatures.items():
        if copies.setdefault(name, signature) != signature:
            raise SystemExit(f"fixes.py: conflicting map signature for {name}")


def build(source: Path) -> tuple[list[str], list[str]]:
    """Return the generated library rows and MP_FIX lines in the C macro's argument order."""
    rows = catalogue(source)
    lines, macros = [], []
    for m in MAPS:
        places = []
        for place, source_place, row in map_rows(rows, m, FIXED + NETWORK):
            key, lib, name, port, what = row[:5]
            places.append(place)
            if port != "ref":
                why = "the keyboard and mouse's hook" if key in KEYBOARD_ROWS else "a stock bug fixed"
                if key in {"40:0053F570", "40:0053F6E0"}:
                    why = "unit diagnostics"
                lines.append(f"func_L{m}_{place}\t{lib}\t{name}{m}\t{port}\tmap {m}'s copy of {what} "
                             f"({source_place}): {why} (host/mp_fixes.c)")
        macros.append(f"MP_FIX({m}, " + ", ".join(places) + ")")
    return lines, macros


def main() -> int:
    """Writes the generated files, or with --check only reports those that are out of date."""
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--source", type=Path, default=ROOT / "games/rac3/decomp")
    ap.add_argument("--check", action="store_true", help="fail if a written file would change")
    args = ap.parse_args()
    lines, macros = build(args.source)
    outputs = {}

    # The rows go just before the maps' block (mp/maps.py keeps what is outside its markers).
    lib_path = HERE / "libraries.tsv"
    text = lib_path.read_text()
    if BEGIN in text:
        head, _, rest = text.partition(BEGIN)
        _, _, tail = rest.partition(END + "\n")
    elif MAPS_BEGIN in text:
        head, _, tail = text.partition(MAPS_BEGIN)
        tail = MAPS_BEGIN + tail
    else:
        head, tail = text, ""
    outputs[lib_path] = head + BEGIN + "\n" + "\n".join(lines) + "\n" + END + "\n" + tail

    header = HERE.parent / "host/mp_fixes.h"
    outputs[header] = (
        "/* SPDX-License-Identifier: GPL-3.0-or-later\n"
        " * Copyright (c) 2026 the OpenRAC contributors\n *\n"
        " * Written by port/game/rac3-pal/mp/fixes.py from rac3-decomp's catalogue: do not edit by hand.\n"
        " * The functions from mp/fixes.py in each map, in FIXED then NETWORK order. */\n"
        + "/* clang-format off */\n" + "\n".join(macros) + "\n/* clang-format on */\n")

    stale = [p for p, t in outputs.items() if not p.is_file() or p.read_text() != t]
    if args.check:
        for p in stale:
            print(f"fixes.py: {p.relative_to(ROOT)} is not what mp/fixes.py writes", file=sys.stderr)
        return 1 if stale else 0
    for p in stale:
        p.write_text(outputs[p])
        print(f"wrote {p.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
