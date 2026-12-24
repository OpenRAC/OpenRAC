#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Up Your Arsenal's frontbin_copies.tsv: the levels' copies of front-end functions that can run their C.

Every story level carries its own copy of many front-end (frontbin) functions: the catalogue's
"frontbin" rows (config/levels/functions.tsv), which hostgen names after their first place
(func_L01_003F27B0 is level 1's copy of func_003820F0; hostgen.json "place_kinds_as_levels"). The
copy is the same code linked again at the level's own addresses: its calls go to the level's copies
of the other front-end functions and its globals are the level's, so the front end's C, written
with frontbin's addresses, cannot run in its place as it is, and hostgen translated every copy from
the level's instructions. This lists the copies whose C can run once renamed: the front end's
words and the copy's first place are read side by side, and must be the same instruction for
instruction but for the addresses they call or form (a jal, a lui and what completes it, a $gp
offset). Each address that differs is a rename of the name the C has for it: a call of
func_0038CB78 is the level's copy of it, a global D_002D2100 the level's D_L01_001F4B40. A function
is left out when its C names an address of the front end that no pair accounts for (a literal, a
symbol no instruction forms), when an address is formed apart from the name the C has for it (two
pairs for one name), or when its words differ otherwise. hostgen.json "frontbin_copies" reads the
table: the C is put into a level unit of its own under the copy's name, with the renames applied
(hostgen.py frontbin_copy_units), and translated as that level's C; the other levels' copies are
the copy's places as before. One row per copy:

    copy  front_end_name  file  renames

copy: the level name; file: the front end's C file (from the decompilation's top); renames:
old=new pairs, comma-separated. A copy whose unit Clang cannot read alone (its block uses a static
helper or a type another block defines) is left out too: --prep checks each unit in a hostgen run's
prepared copy. Re-run after a catalogue change (a decomp pin bump), after a hostgen run:

    python3 port/tools/hostgen/frontbin_copies_rac3.py --source games/rac3/decomp \\
        --baserom <rac3-decomp>/baserom --game port/game/rac3-pal/hostgen.json \\
        --prep <hostgen out>/prep --out port/game/rac3-pal/tables/frontbin_copies.tsv
"""
from __future__ import annotations

import argparse
import json
import re
import shutil
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import decomp_view  # noqa: E402
from copycalls import COMPLETES, elf_sections, formed, jal_target, words  # noqa: E402

HEADER = "# copy\tfront_end_name\tfile\trenames -- port/tools/hostgen/frontbin_copies_rac3.py\n"
MULTIPLAYER = 39  # the multiplayer menus and maps: another executable's levels
# Copies left to their own code, each with why (found by hostgen on the table's first run): C that
# calls a level function with fewer arguments than it takes (the callee, translated from its code,
# reads registers the front end's C does not pass), C whose result a caller's code reads where the C
# returns none, and VU0 inline assembly hostgen does not write as C (a second translation).
LEFT_OUT = {
    "func_L01_00400CF0": "returns void in C, and func_L01_00400DA8's code reads its $v0",
    "func_L01_004DCAD0": "returns void in C, and func_L01_004DDDE0's and func_L01_004DF2A0's code read its $v0",
    "func_L01_003F31E0": ("declares func_L01_003F35B0 (frontbin's func_00382C58) void, which the port's C keeps "
                          "to its code, whose callers' code reads its $f0"),
    "func_L01_0040E898": "VU0 inline assembly (qmtc2, vitof0) hostgen does not write as C",
    "func_L01_00412C78": "calls func_L01_00411438 without its argument 6",
    "func_L01_00481198": "calls func_L01_00518D40 without its arguments 2 to 4",
    "func_L01_00481DA8": "calls func_L01_004810C8 without its argument 1",
    "func_L01_004989F8": "calls func_L01_00518D40 without its arguments 2 to 4",
    "func_L01_00516350": "calls func_L01_004126A8 without its argument 4",
    "func_L01_004A4090": "reads an int result of func_L01_004A3D10 and func_L01_004A3EC0, which return void in C",
    "func_L01_005160B0": "calls a menu page's function without the page, which its $a0 still holds",
    "func_L01_005160D8": "calls a menu page's function without the page, which its $a0 still holds",
    "func_L01_00516100": "calls a menu page's function without the page, which its $a0 still holds",
    "func_L01_00516128": "calls a menu page's function without the page, which its $a0 still holds",
    "func_L01_00516150": "calls a menu page's function without the page, which its $a0 still holds",
}
NAME = re.compile(r"\b(func|D)_([0-9A-F]{6,8})\w*")
HEX = re.compile(r"\b0[xX]([0-9A-Fa-f]+)\b")
DECIMAL = re.compile(r"(?<![\w.])(\d{6,8})(?![\w.])")
END_OF_DECLARATIONS = "/* --- end of declarations from other files --- */"


def blocks(source: Path) -> dict[str, tuple[str, str, str]]:
    """The front end's C, function by function: name -> (file, the file's head, the function's
    block between its localdecomp markers). Only blocks that define their function."""
    out = {}
    for path in sorted((source / "src/frontbin").glob("*.c")):
        text = path.read_text(encoding="utf-8", errors="surrogateescape")
        head, sep, _ = text.partition(END_OF_DECLARATIONS)
        if not sep:
            continue
        head += sep + "\n"
        for m in re.finditer(r"/\* localdecomp:start (func_[0-9A-F]{8}) \*/\n(.*?)/\* localdecomp:end \1 \*/",
                             text, re.S):
            name, body = m.group(1), m.group(2)
            if re.search(rf"^[^\n;]*\b{name}\s*\([^;]*\)\s*\{{", body, re.M) is None:
                continue
            out[name] = (path.relative_to(source).as_posix(), head, body)
    return out


def catalogue(path: Path) -> list[tuple[str, str, int, list[tuple[int, int]]]]:
    """The catalogue's rows: name, kind, size, places."""
    out = []
    for line in path.read_text().splitlines():
        cols = line.split("\t")
        if line.startswith("#") or len(cols) < 7:
            continue
        places = [(int(p[:2]), int(p[3:], 16)) for p in cols[6].split(",") if p]
        out.append((cols[0], cols[1], int(cols[2]), places))
    return out


def level_name(name: str, kind: str, places: list[tuple[int, int]]) -> str:
    """The name hostgen gives a row (place_kinds_as_levels: a front-end row's after its first place)."""
    return f"func_L{places[0][0]:02d}_{places[0][1]:08X}" if kind == "frontbin" else name


def pair(front: tuple[int, ...], copy: tuple[int, ...], gp: int) -> tuple[dict[int, set[int]], dict[int, set[int]]] | str:
    """The addresses the front end's words and the copy's differ by: (code pairs, data pairs), each
    front end address -> the copy's; or why the two are not the same code."""
    fa, ca = formed(front, gp), formed(copy, gp)
    code: dict[int, set[int]] = {}
    data: dict[int, set[int]] = {}
    for i, (f, c) in enumerate(zip(front, copy)):
        op = f >> 26
        if i in fa or i in ca:
            if i not in fa or i not in ca or (f & 0xFFFF0000) != (c & 0xFFFF0000):
                return f"word {i}: an address formed in one only"
            data.setdefault(fa[i], set()).add(ca[i])
            continue
        if f == c:
            continue
        if op == 3 and c >> 26 == 3:
            code.setdefault(jal_target(f), set()).add(jal_target(c))
        elif op == 0x0F and c >> 26 == 0x0F and (f >> 16) == (c >> 16):
            continue  # a lui: its completion pairs the address
        else:
            return f"word {i}: {f:08X} / {c:08X}"
    return code, data


def renames(body: str, code: dict[int, set[int]], data: dict[int, set[int]], level: int,
            names_at: dict[tuple[int, int], str], front: tuple[int, int], entry: int) -> dict[str, str] | str:
    """The front end's names in BODY -> the copy's, or why the C cannot be renamed."""
    lo, hi = front
    out: dict[str, str] = {}
    # (kind, address) -> the C's spellings of it (D_2D2100, D_002D2100 and the per-caller
    # D_002D2100_003822C8 are one address).
    named: dict[tuple[str, int], set[str]] = {}
    for m in NAME.finditer(body):
        named.setdefault((m.group(1), int(m.group(2), 16)), set()).add(m.group(0))

    def rename(kind: str, address: int, new: str) -> str | None:
        spellings = named[(kind, address)]
        if len(spellings) > 1:
            return f"names {kind}_{address:08X} several ways"
        out[next(iter(spellings))] = new
        return None

    # The calls and code addresses: the copy's function at the paired place.
    for f, cs in sorted(code.items()):
        if len(cs) != 1:
            return f"calls {f:08X} as several functions"
        (c,) = cs
        if c == f:
            continue
        if ("func", f) not in named:
            return f"calls {f:08X} by no name of its C"
        target = names_at.get((level, c))
        if target is None:
            return f"its copy calls {c:08X}, which the catalogue does not name"
        if (why := rename("func", f, target)) is not None:
            return why
    # The globals: each name of the C whose address the copy has elsewhere, by the nearest name at
    # or below each formed address (within 0x1000), all its addresses moved by one distance; an
    # address that does not move near a name that does is another datum the C does not name.
    data_names = sorted(a for kind, a in named if kind == "D")
    moved: dict[int, int] = {}
    for f, cs in sorted(data.items()):
        if len(cs) != 1:
            return f"forms {f:08X} as several addresses"
        (c,) = cs
        if c != f and ("func", f) in named:
            target = names_at.get((level, c))
            if target is None:
                return f"forms {c:08X}, which the catalogue does not name"
            if (why := rename("func", f, target)) is not None:
                return why
            continue
        below = [a for a in data_names if a <= f]
        if not below or f - below[-1] >= 0x1000:
            if c != f:
                return f"forms {f:08X} by no name of its C"
            continue
        base = below[-1]
        if moved.setdefault(base, c - f) != c - f:
            return f"forms D_{base:08X} at two distances"
    for base, delta in sorted(moved.items()):
        if delta and (why := rename("D", base, f"D_L{level:02d}_{base + delta:08X}")) is not None:
            return why
    # Every other name of the front end's own range, and every literal that is an address that
    # moves, is one no pair accounts for.
    moving = {f for f, cs in data.items() if cs != {f}} | {f for f, cs in code.items() if cs != {f}}
    for (kind, a), spellings in named.items():
        if lo <= a < hi and not spellings <= set(out) and not (kind == "func" and a == entry):
            return f"names {kind}_{a:08X}, which no pair accounts for"
    short = re.search(r"\b(?:func|D)_[0-9A-F]{1,5}\b", body)
    if short:
        return f"names {short.group(0)}, an address only the front end's names resolve"
    for m in HEX.finditer(body):
        if int(m.group(1), 16) in moving:
            return f"has the literal {m.group(0)}"
    for m in DECIMAL.finditer(body):
        if int(m.group(1)) in moving:
            return f"has the literal {m.group(0)}"
    return out


def rows(source: Path, baserom: Path, gp: int, left_out: set[str], split: set[str]) -> tuple[list, dict]:
    """The table's rows, and a count of why the others are left out."""
    table = catalogue(source / "config/levels/functions.tsv")
    names_at = {}
    for name, kind, _size, places in table:
        for place in places:
            names_at.setdefault(place, level_name(name, kind, places))
    c_of = blocks(source)
    front = elf_sections(baserom / "frontbin.elf")
    lo = min(a for a, _ in front)
    hi = max(a + len(d) for a, d in front)
    programs = {int(p.name[:2]): elf_sections(p) for p in sorted((baserom / "levels").glob("*.elf"))
                if p.name[:2].isdigit()}
    out, why = [], {}

    def leave(reason: str) -> None:
        key = re.sub(r"[0-9A-F]{8}|\d+", "N", reason)
        why[key] = why.get(key, 0) + 1

    for name, kind, size, places in table:
        if kind != "frontbin" or not places:
            continue
        copy = level_name(name, kind, places)
        if name not in c_of:
            leave("no C")
            continue
        if copy in left_out or name in left_out:
            leave("translated from its code on purpose (retail_patches, candidates_left_out, the port's own C)")
            continue
        if copy in LEFT_OUT:
            leave("left out by hand (LEFT_OUT)")
            continue
        if copy in split:
            leave("split places")
            continue
        level, address = places[0]
        if level >= MULTIPLAYER:
            leave("multiplayer")
            continue
        size &= ~3
        f = words(front, int(name[5:], 16), size)
        c = words(programs.get(level, []), address, size)
        if f is None or c is None:
            leave("code not found")
            continue
        paired = pair(f, c, gp)
        if isinstance(paired, str):
            leave(paired)
            continue
        file, head, body = c_of[name]
        if "$vf" in body:
            # VU0 inline assembly: most of it is no C to hostgen (vu0_assembly_from_retail), which
            # would translate the whole program a second time to leave it to the assembly.
            leave("VU0 inline assembly")
            continue
        renamed = renames(body, *paired, level, names_at, (lo, hi), int(name[5:], 16))
        if isinstance(renamed, str):
            leave(renamed)
            continue
        if set(renamed.values()) & split:
            # A call of a function whose places split_places.tsv splits (a folded wrapper): the
            # call goes by the caller's own jal, with registers, and passes no result on.
            leave("calls a function whose places are split")
            continue
        # The definition, and the C's per-caller spellings of its own name (a recursive call).
        renamed.update({s: copy for s in re.findall(rf"\b{name}\w*", body)})
        out.append((copy, name, file, ",".join(f"{k}={v}" for k, v in sorted(renamed.items()))))
    return out, why


def readable_rows(table: list, prep: Path, game: Path, cfg: dict) -> list:
    """The rows whose unit (hostgen.frontbin_copy_text, from the prepared copy's front-end file)
    Clang reads with hostgen's flags: a block can lean on a static helper or datum of another."""
    import clangast
    import hostgen
    headers = [(game.parent / cfg["headers"]).resolve()] if cfg.get("headers") else []
    flags = clangast.base_flags(headers + [Path(i) for i in cfg["includes"]] + [Path(hostgen.__file__).parent / "include"],
                                cfg["defines"])
    clang = clangast.clang_binary()
    folder = prep / "src/levels/frontbin_copies_check"
    folder.mkdir(parents=True, exist_ok=True)
    texts: dict[str, str] = {}

    def readable(row: tuple) -> bool:
        copy, name, file, pairs = row
        if file not in texts:
            texts[file] = (prep / file).read_text(encoding="utf-8", errors="surrogateescape")
        text = hostgen.frontbin_copy_text(texts[file], name, dict(p.split("=", 1) for p in pairs.split(",") if p))
        if text is None:
            return False
        (folder / f"{copy}.c").write_text(text, encoding="utf-8", errors="surrogateescape", newline="\n")
        rel = Path(f"src/levels/frontbin_copies_check/{copy}.c")
        return clangast.run(clang, rel, prep, flags, json_out=False).returncode == 0

    for row in table:  # read each file once, before the threads
        texts.setdefault(row[2], (prep / row[2]).read_text(encoding="utf-8", errors="surrogateescape"))
    with ThreadPoolExecutor(max_workers=8) as pool:
        keep = list(pool.map(readable, table))
    shutil.rmtree(folder, ignore_errors=True)
    return [row for row, ok in zip(table, keep) if ok]


def main() -> int:
    """Write the table."""
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--source", type=Path, required=True, help="rac3-decomp (its config and src)")
    ap.add_argument("--baserom", type=Path, help="its baserom (frontbin.elf, levels/); default: SOURCE/baserom")
    ap.add_argument("--game", type=Path, required=True, help="rac3-pal's hostgen.json")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--prep", type=Path, help="a hostgen run's prepared copy (OUT/prep): only the copies "
                    "whose unit Clang reads there are kept")
    args = ap.parse_args()
    cfg = json.loads(args.game.read_text())
    gp = int(cfg["asm"]["gp"], 16)
    left_out = set(cfg.get("candidates_left_out", {}))
    patches = cfg.get("retail_patches", {}).get("table")
    if patches:
        for line in (args.game.parent / patches).read_text().splitlines():
            cols = line.split("\t")
            if not line.startswith("#") and len(cols) > 1:
                left_out.add(cols[1])
    # A copy the port's own C or tables name (host C that calls, wraps or replaces it, a library
    # row, a signature) keeps the prototype it is named with there: translated from its code.
    game = args.game.parent
    texts = [game / "hostgen.json", game / "libraries.tsv"]
    for folder in [game / d for d in cfg.get("host_shared", [])] or [game.parent / str(cfg.get("game", "")) / "host"]:
        texts += sorted(folder.glob("*.[ch]"))
    texts += sorted((game / cfg.get("host_dir", "host")).glob("*.[ch]"))
    port_text = "".join(p.read_text(encoding="utf-8", errors="replace") for p in texts if p.is_file())
    left_out |= set(re.findall(r"\bfunc_L\d\d_[0-9A-F]{8}\b", port_text))
    split = set()
    if cfg.get("split_places"):
        for line in (args.game.parent / cfg["split_places"]).read_text().splitlines():
            if not line.startswith("#") and "\t" in line:
                split.add(line.split("\t")[0])
    # The folded wrappers whose copies call different functions (hostgen.json "folded_wrappers",
    # variant_callees.tsv): called the same way, by the caller's own jal.
    if cfg.get("folded_wrappers"):
        for line in (args.game.parent / cfg["folded_wrappers"]).read_text().splitlines():
            if not line.startswith("#") and "\t" in line:
                split.add(line.split("\t")[0])
    with decomp_view.address_view(args.source.resolve(), "rac3") as source:
        table, why = rows(source, args.baserom or source / "baserom", gp, left_out, split)
    if args.prep:
        readable = readable_rows(table, args.prep, args.game, cfg)
        why["Clang cannot read its unit alone (a helper or datum of another block)"] = len(table) - len(readable)
        table = readable
    args.out.write_text(HEADER + "".join("\t".join(r) + "\n" for r in table), newline="\n")
    print(f"{len(table)} copies run their C; left out:")
    for reason, n in sorted(why.items(), key=lambda kv: -kv[1]):
        print(f"  {n:5d}  {reason}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
