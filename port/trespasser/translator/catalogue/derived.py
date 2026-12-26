#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""The names a decompilation's own build derives, kept beside the game's configuration.

Going Commando's C carries names whose value its build reads from the retail bytes: the
ones from rac1-decomp that state rac1's address (`r1_func_0011DB98`, `r1_D_00130420`) and
the family-qualified ones (`F<hash>_FUN_<addr>`). The build writes them to
`build/boot/placed.json` (`"values"`); hostgen needs them (as aliases and as symbols), or the
functions that use them become stubs. hostgen.json's `"derived"` says where they are:

    "derived": {"build": "build/boot/placed.json", "table": "derived_names.json"}

`build` is the decompilation's own table (relative to it), read when that checkout has been
built; otherwise `table`, a copy beside hostgen.json committed with the port (only names and
addresses, the same kind of data as a decompilation's symbol_addrs.txt). With neither,
hostgen stops instead of writing a program whose functions are stubs.

    python3 port/trespasser/translator/catalogue/derived.py --game port/game/rac2-ntsc/hostgen.json \\
        --source <a built rac2-decomp checkout>        # write the table again
    python3 port/trespasser/translator/catalogue/derived.py --game port/game/rac2-ntsc/hostgen.json \\
        --source games/rac2/decomp --check               # does it cover what the C uses?

The table also lists the names the C uses that the build derived no value for (in
functions its build leaves as assembly), so a check, and hostgen, can tell a table that
falls behind the C (a sync without regenerating it) from those.
"""
from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

# The names whose values only the decompilation's build knows.
# So are the references of a matched function its build derives (`ref_L00_002F5FB8_04`, `ref_002B6658_00`:
# the function's address and the reference's number, after the level whose memory it is in, if any); a
# `__gp` view of one (`ref_L00_00424F98_03__gp`) is the name itself.
DERIVED_NAME = re.compile(r"\b(?:r1_(?:func|D)_(?:L\d\d_)?[0-9A-Fa-f]{8}(?:_[0-9A-Fa-f]{8})?|F[0-9a-f]{8}_(?:FUN|func|D)_[0-9A-Fa-f]{8})\b"
                          r"|\bref_(?:[A-Z][A-Z0-9]*_)*[0-9A-Fa-f]{8}_[0-9A-Fa-f]{2}(?![0-9A-Za-z])")


class Missing(Exception):
    """hostgen.json names derived values, and neither table is there."""


def resolve(source: Path, config_dir: Path, cfg: dict) -> Path | None:
    """The table of derived values to read: the decompilation's build's, else the committed
    copy beside the configuration; None when the game has none ("derived" absent)."""
    d = cfg.get("derived")
    if not d:
        return None
    build = source / d["build"] if d.get("build") else None
    if build is not None and build.is_file():
        return build
    table = config_dir / d["table"] if d.get("table") else None
    if table is not None and table.is_file():
        return table
    raise Missing(
        f"{cfg.get('id', config_dir.name)}: no table of the names the decompilation's build derives: "
        f"neither {build} (a build of the decompilation) nor {table} (the port's copy) is there. "
        f"Without it the functions that use those names become stubs. Regenerate the copy with "
        f"port/trespasser/translator/catalogue/derived.py --game {config_dir / 'hostgen.json'} --source <a built checkout>.")


def used_names(source: Path, cfg: dict) -> set[str]:
    """The derived names the decompilation's C and headers use."""
    out: set[str] = set()
    for d in sorted(set(cfg.get("sources", ["src"]) + cfg.get("includes", ["include", "src"]))):
        root = source / d
        for p in [root] if root.is_file() else root.rglob("*"):
            if p.suffix in (".c", ".h") and p.is_file():
                out.update(DERIVED_NAME.findall(p.read_text(encoding="utf-8", errors="replace")))
    return out


def uncovered(source: Path, cfg: dict, table: dict) -> list[str]:
    """The derived names the C uses that TABLE neither values nor lists as unresolved."""
    known = set(table.get("values", {})) | set(table.get("levels", {})) | set(table.get("unresolved", []))
    known |= {name for names in table.get("level_data", {}).values() for name in names}
    return sorted(used_names(source, cfg) - known)


def source_commit(source: Path) -> str | None:
    """The decompilation checkout's HEAD commit, or None."""
    try:
        r = subprocess.run(["git", "rev-parse", "HEAD"], cwd=source, capture_output=True, text=True, timeout=15)
    except (OSError, subprocess.TimeoutExpired):
        return None
    if r.returncode != 0:
        return None
    return r.stdout.strip() or None


# The names of level code a level's build derives: `ref_L00_0036ADB0_00` states neither the function
# nor its address (level 0 has that one at 0x002EE918). A short `func_2EDE88` is left out: it is
# an address in the level of the file that says it, so one name is many functions.
LEVEL_CODE_NAME = re.compile(r"(?:ref_\w+|r1_func_(?:L\d\d_)?[0-9A-Fa-f]{8}(?:_[0-9A-Fa-f]{8})?|F[0-9a-f]{8}_(?:FUN|func)_[0-9A-Fa-f]{8})")


def level_values(source: Path, boot: dict) -> dict[str, list]:
    """Of the names of level code the executable's table has no value for, name -> [level, address]
    from the build of the level the name gives, else of the first that has one. A level's own
    `placed.json` is beside the executable's (build/00_aranos_tutorial/placed.json)."""
    out: dict[str, list] = {}
    for path in sorted(source.glob("build/[0-9][0-9]_*/placed.json")):
        level = int(path.parent.name[:2])
        for name, value in json.loads(path.read_text()).get("values", {}).items():
            if name in boot or not isinstance(value, str) or not LEVEL_CODE_NAME.fullmatch(name):
                continue
            own = re.match(r"(?:ref|r1_func)_L(\d\d)_", name)
            if name not in out or (own is not None and int(own.group(1)) == level):
                out[name] = [level, value]
    return dict(sorted(out.items()))


LEVEL_DATA_NAME = re.compile(r"D_([0-9A-Fa-f]{8})")
# Other spellings of a datum: a level's build gives each its own value, which the name's D_ form
# need not share (r1_D_0019E7D8 and D_001B19C8_1 are 0x001B2688 in level 6, D_001B19C8 0x001B2348).
OTHER_DATA_NAME = re.compile(r"(?:r1_)?D_\w+")
# A datum's name that spells an executable address (D_001B19C8, r1_D_00110000): measured against it above
# when it is the executable's. A level's spelling (r1_D_L00_001C47B8, rac1's level address) is a level's own.
SPELLED_DATA_NAME = re.compile(r"(?:r1_)?D_[0-9A-Fa-f]{8}")
# Function names, which a level's table also values (code is read from the catalogues, not from here).
FUNCTION_NAME = re.compile(r"(?:r1_)?(?:func|FUN|F[0-9a-f]{8})_|ref_")


def level_data(source: Path, boot: dict | None = None) -> dict[str, dict[str, str]]:
    """Level -> {name: address} for data names a level's build gave another address than the one
    they spell, or, spelled otherwise, than the executable's build gave them: `D_001FEAC0` in a
    level 2 file is 0x001FF1C0 there."""
    boot = boot or {}
    out: dict[str, dict[str, str]] = {}
    for path in sorted(source.glob("build/[0-9][0-9]_*/placed.json")):
        moved = {}
        for name, value in json.loads(path.read_text()).get("values", {}).items():
            if not isinstance(value, str):
                continue
            m = LEVEL_DATA_NAME.fullmatch(name)
            if m:
                if int(value, 0) != int(m.group(1), 16):
                    moved[name] = value
            elif OTHER_DATA_NAME.fullmatch(name) and name in boot and int(value, 0) != int(boot[name], 0):
                moved[name] = value
            elif name not in boot and not FUNCTION_NAME.match(name) and not SPELLED_DATA_NAME.fullmatch(name):
                # A datum only the level's build places (a small-data name such as D_len or g_001B2B0C,
                # read through $gp): the executable's build has no value for it.
                moved[name] = value
        if moved:
            out[str(int(path.parent.name[:2]))] = dict(sorted(moved.items()))
    return out


def make_table(source: Path, cfg: dict, build: dict, commit: str | None, built: Path | None = None) -> dict:
    """The committed form of a build's table: its values, where they come from, and the names
    the C uses that it has no value for. BUILT holds the build (its build/; default SOURCE)."""
    built = built or source
    values = {k: v for k, v in sorted(build.get("values", {}).items()) if isinstance(v, str)}
    levels = level_values(built, values)
    placed = level_data(built, build.get("values", {}))
    return {
        "about": "Names and the addresses the decompilation's own build derived for them from the "
                 "retail bytes. Written by port/trespasser/translator/catalogue/derived.py; do not edit.",
        "source": {"commit": commit, "program": build.get("program"), "table": cfg["derived"]["build"]},
        "values": values,
        "levels": levels,
        "level_data": placed,
        "unresolved": sorted(used_names(source, cfg) - set(values) - set(levels)
                             - {name for names in placed.values() for name in names}),
    }


def main(argv: list[str] | None = None) -> int:
    """Write the derived names table again, or with --check only check it; return the exit code."""
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game", type=Path, required=True, help="the game's hostgen.json")
    ap.add_argument("--source", type=Path, required=True, help="the decompilation (built, unless --check)")
    ap.add_argument("--check", action="store_true",
                    help="only check that the committed table covers every derived name the C uses")
    args = ap.parse_args(argv)
    cfg = json.loads(args.game.read_text())
    d = cfg.get("derived")
    if not d or not d.get("table") or not d.get("build"):
        print(f"derived: {args.game} has no \"derived\" with \"build\" and \"table\"", file=sys.stderr)
        return 2
    table_path = args.game.parent / d["table"]
    source = args.source.resolve()
    if args.check:
        if not table_path.is_file():
            print(f"derived: {table_path} is missing", file=sys.stderr)
            return 1
        missing = uncovered(source, cfg, json.loads(table_path.read_text()))
        if missing:
            print(f"derived: {table_path} has no value for {len(missing)} names the C uses "
                  f"({', '.join(missing[:8])}{', ...' if len(missing) > 8 else ''}); regenerate it", file=sys.stderr)
            return 1
        print(f"derived: {table_path} covers the C")
        return 0
    # The build's facts: SOURCE's own build, else the published bundle of its commit (tools/facts.py).
    # Only this table's maker reads them; hostgen reads the committed table (resolve()).
    sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "tools"))
    import facts
    built = source
    decomp = Path(cfg.get("source", "")).relative_to("games").as_posix() if cfg.get("source", "").startswith("games/") else None
    if not (source / d["build"]).is_file() and decomp in facts.SPECS:
        try:
            built = facts.root(source, decomp, facts.PRIMARY[decomp])
        except facts.FactsError as e:
            print(e, file=sys.stderr)
            return 1
    build_path = built / d["build"]
    if not build_path.is_file():
        print(f"derived: {build_path} is missing: build the decompilation first", file=sys.stderr)
        return 1
    table = make_table(source, cfg, json.loads(build_path.read_text()), source_commit(source), built)
    table_path.write_text(json.dumps(table, indent=1) + "\n")
    print(f"derived: {table_path}: {len(table['values'])} values, {len(table['unresolved'])} names unresolved "
          f"(from {build_path})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
