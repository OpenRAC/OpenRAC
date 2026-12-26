#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Up Your Arsenal's NTSC-U port tables, carried from PAL's (rac3-pal is the primary release).

rac3-pal's port names what it knows by PAL's functions and addresses: the host replacements and
wraps (libraries.tsv), the entry and roots, the functions read from their assembly, the shared
host C (port/game/rac3-pal/host). This writes rac3-ntsc's in NTSC-U's names, as release_carry.py
does for Going Commando's releases, from what rac3-decomp proves:

- config/us/map.tsv: each PAL function, its program (boot_elf, frontbin, i5bootn, levels) and its
  NTSC-U name; `match` (the same code), `differs` (NTSC-U's own code in that place), `none`;
- release/release_names.json (release_rac3.py): every global's NTSC-U address;
- release/release.json (by hand): the release's facts and the pairs and addresses checked by hand,
  each with its evidence, its own result_allow rows ("caller callee": why) and overrides of one line.

It writes, in port/game/rac3-ntsc:

- hostgen.json: rac3-pal's, renamed, with release.json's own keys over it;
- hand/: the tables of rac3-pal's hand C whose routines NTSC-U has word for word, and NTSC-U's
  names for what that C names (release/hand_pairs.json); the C is read where it is;
- libraries.tsv: rac3-pal's rows, the symbol renamed; a row whose function NTSC-U does not have is
  left out (listed in release_carry.json);
- host/rac3_names.tsv: the shared host C's function names (PAL's) and NTSC-U's
  (trespasser/translator/match/release_host.py writes the shared C with them, cmake/Games.cmake);
- host/rac3_addresses.h: each RAC3_ADDR(0x...u) the shared host C and profile write, at NTSC-U's
  address (the global of that address renamed, else release.json's `addresses`);
- tables/call_copies.tsv: the calls a folded level function takes from its running copy, from
  NTSC-U's own level programs (call_copies_rac3.py --version us; skipped without them);
  tables/misnamed_calls.tsv: PAL's rows, at NTSC-U's addresses;
- release/release_carry.json: what rests on less than the same code: the host functions and wraps
  whose NTSC-U twin is other code (`differs`), the rows left out, the addresses not found, and the
  literal addresses the shared host C writes outside RAC3_ADDR() whose global NTSC-U has elsewhere.

    python3 port/trespasser/translator/match/release_carry_rac3.py --source games/rac3/decomp
"""
from __future__ import annotations

import argparse
import copy
import json
import re
import sys
from collections.abc import Callable
from pathlib import Path

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
sys.path.insert(1, str(next(p for p in Path(__file__).resolve().parents if (p / "tools/openrac_common").is_dir()) / "tools"))
from openrac_common import tables  # noqa: E402

from translator.csource import decomp_view  # noqa: E402
from translator.match import release_hand  # noqa: E402
from translator.match.release_hand import strip_comments  # noqa: E402

PORT = Path(__file__).resolve().parents[3]
PRIMARY = PORT / "game/rac3-pal"
RELEASE = PORT / "game/rac3-ntsc"

# A function or global name of the decompilation: func_0038EBC8, func_L01_00436F60,
# func_003A8F90__frontbin (frontbin's own), func_0038EBC8__game (the game's body of a wrap), D_001D89B8.
NAME = re.compile(r"\b(func|D)_(?:(L\d\d)_)?([0-9A-F]{8})(?:__(\w+))?(?![0-9A-Za-z_])")
ADDR = re.compile(r"\bRAC3_ADDR\(\s*0x([0-9A-Fa-f]{1,8})u?\s*\)")
LADDR = re.compile(r"\bRAC3_LADDR\(\s*(\d+)\s*,\s*0x([0-9A-Fa-f]{1,8})u?\s*\)")
HOST_DEF = re.compile(r"^((?:unsigned |signed )?(?:void|int|float|gaddr|unsigned int|long long|unsigned long long|"
                      r"uint32_t|int32_t)) (func_L\d\d_[0-9A-F]{8})\(([^)]*)\)\s*\{", re.M)
MP_TOKEN = re.compile(r"\bmp_func_(?:L\d\d_)?[0-9A-F]{8}(?:__\w+)?\b")
MADDR = re.compile(r"\bRAC3_MADDR\(\s*0x([0-9A-Fa-f]{1,8})u?\s*\)")
ALIAS = re.compile(r"(func_(?:L\d\d_)?[0-9A-F]{8})(_[0-9A-F]{8})")
ALIAS_TOKEN = re.compile(r"\bfunc_(?:L\d\d_)?[0-9A-F]{8}_[0-9A-F]{8}(?![0-9A-Za-z_])")
RESIDENT_END = 0x001D5680  # below: the engine core, at the same addresses on both discs
CORE_TEXT_END = 0x0013D420  # the engine core's code ends here (core.text 0x116F80-0x13D420)
LITERAL = re.compile(r"\b0x(00[1-3][0-9A-Fa-f]{5})u?\b")  # an address of the executable's memory


class Names:
    """PAL's function and global names -> NTSC-U's (map.tsv, release_names.json, release.json)."""

    def __init__(self, source: Path, table: dict, hand: dict):
        self.boot: dict[str, str] = {}
        self.front: dict[str, str] = {}
        self.levels: dict[str, str] = {}
        self.status: dict[tuple[str, str], str] = {}
        self.own_c: set[str] = set()    # NTSC-U's functions with C of their own (src/us) and no PAL twin in map.tsv
        for line in (source / "config/us/map.tsv").read_text(encoding="utf-8").splitlines():
            cols = line.split("\t")
            if line.startswith("#") or len(cols) < 7:
                continue
            pal, program, us, _place, _size, state, status = cols[:7]
            if program not in ("boot_elf", "i5bootn", "frontbin", "levels"):
                continue
            if pal == "-":
                if state == "C":
                    self.own_c.add(us + ("__frontbin" if program == "frontbin" else ""))
                continue
            which = {"frontbin": self.front, "levels": self.levels}.get(program, self.boot)
            kind = "frontbin" if program == "frontbin" else "levels" if program == "levels" else "boot"
            if pal in which and (us == "-" or not which[pal].startswith("func_PAL_")):
                continue  # a second row of one name: the first with a twin is its place
            which[pal] = us if us != "-" else pal.replace("func_", "func_PAL_", 1)
            self.status[(kind, pal)] = status
        # The levels' copies of frontbin's functions (the catalogues' "frontbin" rows) are named after
        # their first place (hostgen's place_kinds_as_levels): PAL's func_L01_00436F60 is the row of
        # frontbin's func_003A0760, NTSC-U's that of frontbin's twin, at its own first place.
        def first_places(path: Path) -> dict[str, str]:
            out = {}
            if not path.is_file():
                return out
            for line in path.read_text(encoding="utf-8").splitlines():
                cols = line.split("\t")
                if line.startswith("#") or len(cols) < 7 or cols[1] != "frontbin":
                    continue
                level, _, address = cols[6].split(",")[0].partition(":")
                if address:
                    out[cols[0]] = f"func_L{int(level):02d}_{int(address, 16):08X}"
            return out
        us_first = first_places(source / "config/us/levels/functions.tsv")
        # Every name NTSC-U's level functions go by in hostgen: its catalogue's rows and the levels'
        # copies of frontbin's functions after their first place.
        self.us_level_names = set(us_first.values())
        us_catalogue = source / "config/us/levels/functions.tsv"
        if us_catalogue.is_file():
            self.us_level_names |= {line.split("\t")[0] for line in us_catalogue.read_text(encoding="utf-8").splitlines()
                                    if not line.startswith("#")}
        # And the variants split_places.tsv names in it.
        self.us_level_names |= {variant for _, variant, *_ in tables.read_tsv(RELEASE / "tables/split_places.tsv")}
        for row, first in first_places(source / "config/levels/functions.tsv").items():
            twin = self.front.get(row)
            if first not in self.levels and twin in us_first:
                self.levels[first] = us_first[twin]
                self.status[("levels", first)] = self.status.get(("frontbin", row))
        self.data = {k: v for k, v in table["names"].items() if k.startswith("D_")}
        # Reviewed counterparts also identify the steering routine's copies on each map.
        self.twins = {k: v["is"] for k, v in hand.get("twins", {}).items() if not k.startswith("about")}
        self.pairs = {k: v["is"] for k, v in hand.get("pairs", {}).items() if not k.startswith("about")}

    def function(self, name: str) -> tuple[str, str | None]:
        """NAME's NTSC-U spelling and its status (None: not a function of map.tsv)."""
        alias = ALIAS.fullmatch(name)
        if alias:
            # A per-caller spelling (func_003D3158_003C1558): the function renamed, the caller's
            # place kept, as the release view writes it (release.py).
            new, status = self.function(alias.group(1))
            return new + alias.group(2), status
        m = NAME.fullmatch(name)
        if not m:
            return name, None
        kind, level, address, suffix = m.groups()
        base = f"{kind}_{level + '_' if level else ''}{address}"
        if kind == "D":
            return (self.pairs.get(name) or self.data.get(base, base)) + (f"__{suffix}" if suffix else ""), "data"
        if name in self.pairs:
            return self.pairs[name], "hand"
        if level:
            table, which = self.levels, "levels"
        elif suffix is not None and suffix.split("__")[0] == "frontbin":
            table, which = self.front, "frontbin"
        else:
            table, which = self.boot, "boot"
        if base not in table:
            # A PAL function map.tsv has no row for, outside the resident core (which keeps PAL's
            # addresses): its PAL spelling is another function's on NTSC-U (PAL's func_0038D0A8 is
            # not NTSC-U's func_0038D0A8, the twin of PAL's func_0038D160), so it is PAL's own.
            if level or int(address, 16) >= RESIDENT_END:
                return name.replace("func_", "func_PAL_", 1), "none"
            return name, None
        new = table[base]
        return new + (f"__{suffix}" if suffix else ""), self.status.get((which, base))

    def own_functions(self, source: Path) -> list[str]:
        """NTSC-U's inventory functions of the executable and frontbin that are no PAL function's
        twin and hold none (config/us/inventory.tsv against map.tsv and the hand pairs)."""
        path = source / "config/us/inventory.tsv"
        if not path.is_file():
            return []
        named = {"boot_elf": set(), "frontbin": set()}
        for program, table in (("boot_elf", self.boot), ("frontbin", self.front)):
            for new in table.values():
                m = NAME.fullmatch(new)
                if m and "PAL" not in new:
                    named[program].add(int(m.group(3), 16))
        for pal, new in self.pairs.items():
            m = NAME.fullmatch(new)
            if m:
                named["frontbin" if pal.endswith("__frontbin") else "boot_elf"].add(int(m.group(3), 16))
        out = []
        for line in path.read_text(encoding="utf-8").splitlines():
            cols = line.split("\t")
            if line.startswith("#") or len(cols) < 5 or cols[0] not in named or cols[4] != "function":
                continue
            start, size = int(cols[2], 16), int(cols[3])
            if any(start <= a < start + size for a in named[cols[0]]):
                continue
            out.append(f"func_{start:08X}" + ("__frontbin" if cols[0] == "frontbin" else ""))
        return out

    def gone_twins(self, table: dict) -> list[str]:
        """NTSC-U's names of the PAL definitions release_names.json leaves out ("gone"), in the
        executable and frontbin: NTSC-U's own code there, translated from the disc."""
        out = []
        for pal in table.get("gone", []):
            places = table.get("gone_in", {}).get(pal, ["src/boot_elf/"])
            for program, suffix in (("boot_elf", ""), ("frontbin", "__frontbin")):
                if not any(p.rstrip("/").endswith(program) for p in places):
                    continue
                new, _status = self.function(pal + suffix)
                if NAME.fullmatch(new) and "PAL" not in new:
                    out.append(new)
        return sorted(set(out))

    def text(self, text: str) -> str:
        return NAME.sub(lambda m: self.function(m.group(0))[0], text)


# NTSC-U's own multiplayer maps: split-screen builds of PAL's 44 and 45, which PAL does not have.
MP_OWN_MAPS = {54: 44, 55: 45}


class MpNames:
    """The multiplayer executable's names (port/game/rac3-pal/mp, the host C's mp_func_): its own
    functions paired by release/mp_pairs.json (rac3_mp_pairs.py), level 39's by their places
    (the menus' program the executable loads, named after its own places there, not the
    catalogue's first place)."""

    def __init__(self, source: Path, names: Names, twins: dict[str, str] | None = None):
        path = RELEASE / "release/mp_pairs.json"
        self.pairs = json.loads(path.read_text(encoding="utf-8")) if path.is_file() else {"functions": {}, "addresses": {}}
        self.functions = {k: v["is"] for k, v in self.pairs["functions"].items() if v["is"]}
        # The executable's others, by rac3-decomp's map.
        for cols in tables.read_tsv(source / "config/us/map.tsv"):
            if len(cols) > 6 and cols[1] == "mp_core" and cols[2] != "-":
                self.functions.setdefault(cols[0], cols[2])
        # release.json "mp_twins": what neither has.
        self.functions = {**(twins or {}), **self.functions}

        def rows(path: Path) -> dict[str, tuple[str, dict[int, int]]]:
            out = {}
            for line in path.read_text(encoding="utf-8").splitlines() if path.is_file() else []:
                cols = line.split("\t")
                if line.startswith("#") or len(cols) < 7:
                    continue
                places = {}
                for item in cols[6].split(","):
                    level, _, address = item.partition(":")
                    if address and level.isdigit():
                        places[int(level)] = int(address, 16)
                out[cols[0]] = (cols[1], places)
            return out
        pal_rows = rows(source / "config/levels/functions.tsv")
        us_rows = rows(source / "config/us/levels/functions.tsv")
        # Level 39's and the maps' (40 and up, the same numbers on both discs) places, PAL's -> NTSC-U's.
        self.levels: dict[int, dict[int, int]] = {}
        for pal, (kind, places) in pal_rows.items():
            twin = names.front.get(pal) if kind == "frontbin" else names.twins.get(pal, names.levels.get(pal))
            if not twin or twin not in us_rows:
                continue
            for level, address in places.items():
                if level >= 39 and level in us_rows[twin][1]:
                    self.levels.setdefault(level, {})[address] = us_rows[twin][1][level]
        self.l39 = self.levels.get(39, {})
        # Every PAL place of a twinned row -> NTSC-U's places of that row (own_map).
        self.us_places: dict[tuple[int, int], dict[int, int]] = {}
        for pal, (kind, places) in pal_rows.items():
            twin = names.front.get(pal) if kind == "frontbin" else names.twins.get(pal, names.levels.get(pal))
            if twin and twin in us_rows:
                for level, address in places.items():
                    self.us_places[(level, address)] = us_rows[twin][1]

    def own_map(self, name: str, us_level: int) -> str | None:
        """PAL's func_L<pal>_ADDR as NTSC-U's own map us_level spells the same row (NTSC-U's maps 54
        and 55 are split-screen builds of 44 and 45, which PAL does not have)."""
        m = re.fullmatch(r"func_L(\d\d)_([0-9A-F]{8})(__\w+)?", name)
        if not m:
            return None
        pal_level, address = int(m.group(1)), int(m.group(2), 16)
        places = self.us_places.get((pal_level, address))
        if places is None or us_level not in places:
            return None
        return f"func_L{us_level}_{places[us_level]:08X}{m.group(3) or ''}"

    def function(self, name: str) -> str | None:
        """NAME (func_..., without the mp_ prefix) as NTSC-U's executable spells it, or None."""
        m = NAME.fullmatch(name)
        if not m or m.group(1) != "func":
            return None
        _kind, level, address, suffix = m.groups()
        tail = f"__{suffix}" if suffix else ""
        if level == "L39":
            new = self.l39.get(int(address, 16))
            if new is None:  # rac3-decomp's map has no twin: the same instructions (mp_pairs.json)
                row = self.pairs.get("level39", {}).get(f"func_L39_{address}") or {}
                return row["is"] + tail if row.get("is") else None
            return f"func_L39_{new:08X}{tail}"
        if level and int(level[1:]) > 39:
            new = self.levels.get(int(level[1:]), {}).get(int(address, 16))
            return f"func_{level}_{new:08X}{tail}" if new is not None else None
        if level:
            return None
        new = self.functions.get(f"func_{address}")
        return new + tail if new else None


def absent(name: str, names: Names) -> bool:
    """A function name NTSC-U's program has no such function for (PAL's own, or a level copy
    NTSC-U's levels do not have)."""
    if name.startswith("func_PAL_"):
        return True
    plain = re.fullmatch(r"func_([0-9A-F]{6,8})", name)
    if plain and CORE_TEXT_END <= int(plain.group(1), 16) < RESIDENT_END:
        # Past the engine core's code and below the levels: the multiplayer executable's
        # (I5BOOTN.ELF: PAL's func_00193590 and func_1488A8, which level 39's shared C calls), loaded over the boot
        # program's data. NTSC-U's port does not translate that executable.
        return True
    alias = ALIAS.fullmatch(name)
    if alias and alias.group(1).startswith("func_L"):
        # A level function's per-caller spelling (func_L39_006ABFA8_006AE3D8): NTSC-U's function
        # with PAL's caller place kept, as hostgen names it from the PAL C NTSC-U's levels build
        # from. NTSC-U has it when its catalogue has the function.
        return alias.group(1) not in names.us_level_names
    if re.fullmatch(r"func_L\d\d_[0-9A-F]{8}_\w+", name) and not name.endswith(("__game", "__frontbin")):
        # Any other level spelling with a tail: no function of NTSC-U's catalogue.
        return name not in names.us_level_names
    m = NAME.fullmatch(name)
    return bool(m) and m.group(1) == "func" and (
        "_PAL_" in name or (m.group(2) is not None and name.split("__")[0] not in names.us_level_names))


def leave_out_absent(value, names: Names, report: dict, where: str = ""):
    """VALUE without the keys and list items that name a function NTSC-U does not have."""
    if isinstance(value, dict):
        out = {}
        for k, v in value.items():
            if absent(k, names):
                report.setdefault(where or "hostgen.json", []).append(k)
                continue
            out[k] = leave_out_absent(v, names, report, f"{where}.{k}" if where else k)
        return out
    if isinstance(value, list):
        kept = [v for v in value if not (isinstance(v, str) and absent(v, names))]
        report_list = [v for v in value if isinstance(v, str) and absent(v, names)]
        if report_list:
            report.setdefault(where, []).extend(report_list)
        return [leave_out_absent(v, names, report, where) for v in kept]
    return value


def one_name(text: str) -> bool:
    """Whether TEXT is one name or alias and nothing else."""
    return bool(NAME.fullmatch(text) or ALIAS.fullmatch(text))


def rename_json(value, names: Names):
    """VALUE with every key and string that is one name renamed (prose left as it is)."""
    if isinstance(value, dict):
        return {(names.function(k)[0] if one_name(k) else k): rename_json(v, names) for k, v in value.items()}
    if isinstance(value, list):
        return [rename_json(v, names) for v in value]
    if isinstance(value, str) and one_name(value):
        return names.function(value)[0]
    return value


def merge(base: dict, over: dict) -> dict:
    """BASE with OVER applied: None removes a key, dicts merge unless "replace", notes are left
    out."""
    out = dict(base)
    for k, v in over.items():
        if k.startswith("about") or k.endswith("_why"):
            continue
        if v is None:
            out.pop(k, None)
        elif isinstance(v, dict) and isinstance(out.get(k), dict) and not v.get("replace"):
            out[k] = merge(out[k], v)
        elif (isinstance(v, list) and isinstance(out.get(k), list) and v
              and all(isinstance(x, str) and x.startswith("func_") for x in v)):
            # A list of function names (from_assembly): the release's added to the carried ones.
            # Any other list (sources, skip) replaces the carried one.
            out[k] = out[k] + [x for x in v if x not in out[k]]
        else:
            out[k] = {kk: vv for kk, vv in v.items() if kk != "replace"} if isinstance(v, dict) else v
    return out


def misnamed_calls(rows: list[list[str]], name: Callable[[str], str], places: dict[str, tuple[int, dict[int, int]]],
                   primary: Callable[[int, int, int], tuple[int, ...] | None],
                   own: Callable[[int, int, int], tuple[int, ...] | None]) -> list[list[str]]:
    """The primary's misnamed_calls.tsv ROWS (hostgen.json "misnamed_calls") for the release: the call at the same
    place among the caller's calls, and the wrapper the release's code calls there. NAME: a function's name in the
    release; PLACES: the release's catalogue, name -> size and level -> address; PRIMARY, OWN: the two discs' words
    (level, address, bytes). A row can list several calls of one function. A caller whose code has other calls,
    or that the level does not have, is an error: its row has to be read on the release's disc."""
    from translator.links.copycalls import jal_target
    out = []
    for caller, callee, home, canon, size, _own, exe, word in rows:
        new, level = name(caller), int(home)
        length, at = places.get(new, (0, {}))
        ours, theirs = ([(i, t) for i, w in enumerate(read or ()) if (t := jal_target(w)) is not None]
                        for read in (own(level, at.get(level, 0), length & ~3), primary(level, int(canon, 16), int(size) & ~3)))
        if not ours or len(ours) != len(theirs):
            raise SystemExit(f"misnamed_calls: {caller} ({new}) has {len(ours)} calls in level {level}, not {len(theirs)}")
        calls = [ours[[i for i, _ in theirs].index(int(w))] for w in word.split(",")]
        target = calls[0][1]
        if any(t != target for _, t in calls):
            raise SystemExit(f"misnamed_calls: {caller} ({new}): the calls at {word} go to several functions")
        out.append([new, name(callee), home, f"{at[level]:08X}", str(length), f"{target:08X}", exe,
                    ",".join(str(i) for i, _ in calls)])
    return out


def own_misnamed_calls(text: str, carried: list[list[str]]) -> list[list[str]]:
    """The rows of the release's misnamed_calls.tsv (TEXT) that PAL's do not give (CARRIED): calls in C NTSC-U
    has for itself (rac3-decomp's src/us), kept by hand."""
    have = {tuple(row[:2]) for row in carried}
    return [row for line in text.splitlines() if line and not line.startswith("#")
            if tuple((row := line.split("\t"))[:2]) not in have]


def level_data(names: str) -> dict[tuple[int, str], str]:
    """(level, PAL's address of a global of that level) -> NTSC-U's, from the text of config/us/levels/names.tsv
    (level, the C's name of a global, its value). A name of another level's datum says nothing of this one's."""
    out: dict[tuple[int, str], str] = {}
    for line in names.splitlines():
        m = re.match(r"(\d+)\tD_(?:L(\d\d)_)?([0-9A-F]{8})(?:_\w+)?\t([0-9A-F]{8})$", line)
        if m and (m[2] is None or int(m[2]) == int(m[1])):
            out.setdefault((int(m[1]), m[3]), m[4])
    return out


def write_copy_tables(source: Path, names: Names) -> None:
    """call_copies_rac3.py's table for NTSC-U (call_copies), from NTSC-U's own level programs
    (baserom/us/levels, rac3-decomp's `tools/levels.py --version us dump`), as
    release_carry.py's run_copycalls writes each Going Commando release's from its own disc. Never
    carried from PAL's: a place's jals and globals are read from the code that runs there. PAL's
    misnamed_calls.tsv says which calls to look at (misnamed_calls)."""
    from translator.links import call_copies_rac3
    from translator.links.copycalls import words
    from translator.links.variant_callees import catalogue, level_programs
    if not any((source / "baserom/us/levels").glob("*.elf")):
        print("rac3-ntsc: no NTSC-U level programs in baserom/us/levels: "
              "tables/call_copies.tsv left as it is", file=sys.stderr)
        return
    split = RELEASE / "tables/split_places.tsv"
    call_copies_rac3.write(source, RELEASE / "tables/call_copies.tsv", split, "us")
    primary = PRIMARY / "tables/misnamed_calls.tsv"
    if not primary.is_file() or not any((source / "baserom/levels").glob("*.elf")):
        return
    text = primary.read_text(encoding="utf-8")
    programs = [level_programs(source / "baserom" / d / "levels") for d in ("", "us")]
    rows = misnamed_calls([line.split("\t") for line in text.splitlines() if line and not line.startswith("#")],
                          lambda name: names.function(name)[0],
                          {n: (size, dict(reversed(at))) for n, size, at in catalogue(source / "config/us/levels/functions.tsv")},
                          *(lambda level, at, size, of=of: words(of[level], at, size) for of in programs))
    head = "".join(line + "\n" for line in text.splitlines() if line.startswith("#"))
    path = RELEASE / "tables/misnamed_calls.tsv"
    rows += own_misnamed_calls(path.read_text(encoding="utf-8") if path.is_file() else "", rows)
    path.write_text(head + "".join("\t".join(r) + "\n" for r in rows),
                    encoding="utf-8", newline="\n")


def both_programs(source: Path) -> set[str]:
    """The function names NTSC-U's boot program and its front end both have, each its own function."""
    places = {(row[0], row[2]) for row in tables.read_tsv(source / "config/us/inventory.tsv")}
    return {f"func_{at}" for program, at in places if program == "boot_elf" and ("frontbin", at) in places}


def hand_rows(path: Path) -> list[tuple[str, str, str]]:
    """The rows of a hand table: (name, file, the function as hostgen names it: a front end's file's, or
    its source directory's, is frontbin's). A file with a { is the function itself (hostgen.py
    read_table_of_c)."""
    return [(name, file, name + "__frontbin" if "__" not in name and (
        file.startswith("frontbin_") or program[:1] == ["src/frontbin"]) else name)
        for name, file, *program in tables.read_tsv(path)]


def copies_with_c(folder: Path) -> set[str]:
    """The levels' copies of front-end functions that run the front end's C in the game of FOLDER."""
    table = folder / "tables/frontbin_copies.tsv"
    return {name for name, *_ in tables.read_tsv(table)} if table.is_file() else set()


def carry_hand(source: Path, primary: dict, names: Names, report: dict, pinned: set[str], c_ran: dict,
               own_c: dict[str, dict[str, dict[str, str]]]) -> dict[str, str]:
    """rac3-ntsc's hand tables: file -> text. The rows of rac3-pal's hand C whose routine NTSC-U has
    word for word, and what each of its files calls the same things there (release/hand_pairs.json,
    read from both discs by rac3_hand_pairs.py). A file's C is not copied (hostgen.json "hand_shared");
    an override of one line is written in NTSC-U's names. A routine without a pair is left to NTSC-U's
    disc and named in the report, as is an override of one of PINNED, which NTSC-U takes from its disc. C_RAN
    is release.json's "c_checks_ran": what the check of a function of NTSC-U runs, where that is not PAL's
    row or PAL has none: "ran" instructions "of" all, the "why" of the rest, its "args", a "seed" file, with the "numbers"
    that are other ones in it here; null for one whose file NTSC-U skips.
    OWN_C is its "overrides" and "own_units": the "c" NTSC-U has and PAL does not (one line, or a file in rac3-ntsc's
    hand/), "why", and "in", the program."""
    path = RELEASE / "release/hand_pairs.json"
    known = json.loads(path.read_text(encoding="utf-8")) if path.is_file() else {}
    pairs, lines = known.get("files", {}), known.get("lines", {})
    shared, both, left = PRIMARY / "hand", both_programs(source), report.setdefault("hand_left_out", {})
    head = "# Written by port/trespasser/translator/match/release_carry_rac3.py from rac3-pal's table; do not edit.\n"
    out, new_names = {}, {}

    def unpaired(known: dict, text: str) -> str:
        """Why no routine of a file (its TEXT, what is KNOWN of its names) can be carried, or nothing."""
        have = {n for n, row in known.get("names", {}).items() if row["is"]} | set(known.get("constants", []))
        gone = sorted(release_hand.words(text) - have)
        return f"not paired: {', '.join(gone)} (run rac3_hand_pairs.py)" if gone else ""

    reasons = {}

    for key in ("hand", "overrides", "own_units"):
        if not primary.get(key):
            continue
        rows = []
        for _, file, full in hand_rows(PRIMARY / primary[key]):
            line = "{" in file
            pair = lines.get(full, {}) if line else pairs.get(file, {})
            row = pair.get("functions", {}).get(full, {"is": None, "why": "not paired (run rac3_hand_pairs.py)"})
            if row["is"] is None:
                why = row["why"]
            elif key != "hand" and row["is"] in pinned:
                why = f"NTSC-U takes {row['is']} from its disc (from_assembly)"
            elif key == "overrides" and row["is"] in own_c[key]:
                why = f"release.json's \"overrides\" has NTSC-U's own line for {row['is']}"
            elif line:
                why = unpaired(pair, file)
            else:
                why = reasons.setdefault(file, unpaired(pair, (shared / file).read_text(encoding="utf-8")))
            if why:
                left[full] = why
                continue
            new_names[full] = row["is"]
            new = row["is"].removesuffix("__frontbin")
            if line:
                file = release_hand.rename(file, {n: r["is"] for n, r in pair["names"].items()})
            rows.append((new, file, "src/frontbin" if row["is"].endswith("__frontbin") else "src/boot_elf"))
        rows += [(name, own["c"], own.get("in", "")) for name, own in own_c.get(key, {}).items()]
        # A file goes into its program once, by one kind of row: with the program on all of them or on none.
        apart = {file for new, file, _ in rows if new in both}
        out[primary[key]] = (head + "# The C is rac3-pal's (port/game/rac3-pal/hand), read in the names of names.tsv.\n"
                             "# name\tfile\tits program, where both the boot program and frontbin have the name\n"
                             + "".join("\t".join(row if row[1] in apart else row[:2]) + "\n" for row in rows))

    if not out:
        return out

    # The routines a check runs that the catalogue does not have (NAME:BYTES).
    every = [*pairs.values(), *lines.values()]
    helpers = {name: row["is"] for file in every for name, row in file.get("run", {}).items()}
    # What a check has to run where NTSC-U's instructions are not PAL's (release.json "hand_same").
    ran = {name: str(row["ran"]) for file in every for name, row in file["functions"].items() if "ran" in row}

    def own_check(own: dict, cols: list[str]) -> list[str]:
        """The columns of a row of C_RAN, with the arguments, seed file and routines run in COLS."""
        args, seed, run = (cols + [""] * 3)[:3]
        note = f"{own['ran']} of its {own['of']} instructions" + (f": {own['why']}" if "why" in own else "")
        return [str(own["ran"]), own.get("args", args), own.get("seed", seed), run, note if own["ran"] < own["of"] else ""]

    def checks(table: str, new_names: dict[str, str]) -> str:
        """The rows of one of PAL's tables of checks for the functions of NEW_NAMES, in NTSC-U's names."""
        rows: dict[str, str] = {}

        for name, *cols in tables.read_tsv(shared / table):
            # Two of PAL's functions can be one of NTSC-U's (func_L01_003C7618, PAL's level 1's and level 4's).
            if name in new_names and new_names[name] not in rows:
                cols[0] = ran.get(name, cols[0])
                if len(cols) > 3:
                    run = [n.partition(":") for n in cols[3].split(",") if n]
                    if lost := [n for n, colon, _ in run if colon and not helpers.get(n)]:
                        report.setdefault("checks_left_out", {})[name] = f"runs {', '.join(lost)}: not paired"
                        continue
                    cols[3] = ",".join((helpers[n] if colon else new_names.get(n) or names.function(n)[0]) + colon + size
                                       for n, colon, size in run)
                if table == "c_checks.tsv" and (own := c_ran.get(new_names[name])):
                    cols = own_check(own, cols[1:4])
                elif len(cols) > 4:
                    # PAL's numbers are rewritten for 60 Hz; NTSC-U's are its disc's.
                    cols[4] = cols[4].replace("; its new numbers are proved by literal_proof.py", "")
                rows[new_names[name]] = "\t".join([new_names[name], *cols]).rstrip("\t") + "\n"

        return "".join(rows.values())

    columns = "# name\tinstructions run\targs\tseed file (checks/)\trun on the disc's side\tnote\n"
    out["hand/checks.tsv"] = (head + "# How each function of hand.tsv is checked against NTSC-U's disc (discdiff.py, which says what the\n"
                              "# columns are). The notes are PAL's.\n" + columns + checks("checks.tsv", new_names))

    # What the seed file of a check with no hand file calls the same things: NTSC-U's function -> PAL's -> its.
    seeded: dict[str, dict[str, str]] = {}

    if (shared / "c_checks.tsv").is_file():
        from_c, gone = {}, report.setdefault("c_checks_left_out", {})
        pal_copies, copies = copies_with_c(PRIMARY), copies_with_c(RELEASE)

        for name, *_ in tables.read_tsv(shared / "c_checks.tsv"):
            new, status = new_names.get(name) or names.function(name)[0], names.function(name)[1]
            if name in left:
                gone[name] = "its override is not carried (hand_left_out)"
            elif absent(new, names):
                gone[name] = f"NTSC-U has no such function ({status})"
            elif new in pinned:
                gone[name] = f"NTSC-U takes {new} from its disc (from_assembly)"
            elif name in pal_copies and new not in copies:
                gone[name] = f"NTSC-U takes {new} from its disc (tables/frontbin_copies.tsv has no row)"
            elif c_ran.get(new, {}) is None:
                gone[name] = f"NTSC-U takes {new} from its disc (release.json skips its file)"
            else:
                numbers = {old: row["is"] for old, row in {**known.get("checks", {}), **lines}.get(name, {}).get("names", {}).items()
                           if old.startswith("0x")}
                if lost := sorted(old for old, is_at in numbers.items() if is_at is None):
                    gone[name] = f"its seed's {', '.join(lost)}: not paired"
                    continue
                from_c[name] = new
                seeded[new] = {old: is_at for old, is_at in numbers.items() if is_at != old}

        out["hand/c_checks.tsv"] = (
            head + "# How the functions of rac3-pal's table are checked against NTSC-U's disc, as the whole game's translation\n"
            "# has them (discdiff.py --gen, which says what the columns are).\n" + columns
            + checks("c_checks.tsv", from_c)
            + "".join("\t".join([name, *own_check(own, [])]).rstrip("\t") + "\n"
                      for name, own in c_ran.items() if own and name not in from_c.values()))

    for name, own in c_ran.items():
        if own and own.get("numbers"):
            seeded[name] = {**seeded.get(name, {}), **own["numbers"]}

    files = sorted({row[1] for key in ("hand", "overrides", "own_units") if key in primary for row in hand_rows(PRIMARY / primary[key])
                    if "{" not in row[1]})
    out["hand/names.tsv"] = (head.replace("rac3-pal's table", "release/hand_pairs.json")
                             + "# What each file of rac3-pal's hand C names, where NTSC-U's disc has it under another name or address.\n"
                             "# A function in place of the file: the addresses in the seed file of its check (c_checks.tsv).\n"
                             "# file\tPAL's\tNTSC-U's\n"
                             + "".join(f"{file}\t{old}\t{row['is']}\n" for file in files if not reasons.get(file, "unused")
                                       for old, row in sorted(pairs[file]["names"].items()) if row["is"] != old)
                             + "".join(f"{name}\t{old}\t{new}\n" for name, row in sorted(seeded.items())
                                       for old, new in sorted(row.items())))
    return out


def host_files() -> list[Path]:
    """The primary's host C files and profile.cpp."""
    return sorted([*(PRIMARY / "host").glob("*.c"), *(PRIMARY / "host").glob("*.h"), PRIMARY / "profile.cpp"])


def main(argv: list[str] | None = None) -> int:
    """Carry rac3-pal's tables to rac3-ntsc (or with --check, compare them) and return the exit
    code."""
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--source", type=Path, default=PORT.parent / "games/rac3/decomp",
                    help="rac3-decomp (default: games/rac3/decomp)")
    ap.add_argument("--check", action="store_true",
                    help="write nothing: fail when a table differs from what it would be written as")
    ap.add_argument("--no-copycalls", action="store_true",
                    help="leave the copy tables (call_copies_rac3.py's) as they are")
    args = ap.parse_args(argv)
    with decomp_view.address_view(args.source.resolve(), "rac3") as source:
        return carry(args, source)


def carry(args: argparse.Namespace, source: Path) -> int:
    """main's work on the decompilation by address (decomp_view.address_view)."""
    stale: list[str] = []

    def put(name: str, text: str) -> None:
        path = RELEASE / name
        if not args.check:
            path.parent.mkdir(parents=True, exist_ok=True)
        if args.check:
            if not path.is_file() or path.read_text(encoding="utf-8") != text:
                stale.append(name)
            return
        path.write_text(text, encoding="utf-8", newline="\n")
    hand = json.loads((RELEASE / "release/release.json").read_text(encoding="utf-8"))
    table = json.loads((RELEASE / "release/release_names.json").read_text(encoding="utf-8"))
    names = Names(source, table, hand)
    report: dict = {"about": "What rac3-ntsc's carried tables rest on besides the same code, written by "
                             "port/trespasser/translator/match/release_carry_rac3.py; do not edit.",
                    "differs": {}, "left_out": {}, "addresses_not_found": [], "hand_addresses": {}}

    # hostgen.json: PAL's, renamed, then the release's own keys.
    primary = json.loads((PRIMARY / "hostgen.json").read_text(encoding="utf-8"))
    carried = rename_json(copy.deepcopy(primary), names)
    # The candidates left out are named as the release view names the candidates' files: a PAL
    # name with no map row keeps its spelling there.
    if "candidates_left_out" in primary:
        carried["candidates_left_out"] = {
            (lambda new: k if new.startswith("func_PAL_") else new)(names.function(k)[0]) if one_name(k) else k: v
            for k, v in primary["candidates_left_out"].items()}
    report["hostgen_left_out"] = {}
    kept = carried.pop("candidates_left_out", None)
    carried = leave_out_absent(carried, names, report["hostgen_left_out"])
    if kept is not None:
        carried["candidates_left_out"] = kept
    out = {"about": "Written by port/trespasser/translator/match/release_carry_rac3.py from port/game/rac3-pal/hostgen.json, "
                    "config/us/map.tsv and release/release.json; do not edit by hand (release_carry.json "
                    "says what rests on less than the same code)."}
    out.update(merge(carried, hand.get("hostgen", {})))
    # release.json's own rows too: a level name NTSC-U's catalogue does not have is no function of
    # its program (a row written from a build that read PAL's level spellings).
    own_rows = {k: out[k] for k in ("asm", "from_assembly") if k in out}
    own_rows = leave_out_absent(own_rows, names, report["hostgen_left_out"])
    out.update(own_rows)
    # An interface (asmext.py) is one disc's program, written with that disc: NTSC-U's own, written
    # with the NTSC-U disc beside this hostgen.json (port/game/rac3-ntsc/README.md), never PAL's.
    if "asm" in out:
        out["asm"]["interface"] = "asm_interface.json"
    # "frontbin_copies" (the levels' copies of frontbin functions that run frontbin's C) and "asm"
    # "never_run" (what nothing the program runs reaches) stay: the tables beside this hostgen.json are
    # NTSC-U's own, read from its programs (frontbin_copies_rac3.py, never_run.py).
    # NTSC-U's own functions of the executable and frontbin, which no PAL function is the twin of
    # (the Options page's PROGRESSIVE SCAN and LANGUAGE actions, 0x003B6430 and 0x003B64D8, which
    # its items table points at): roots, translated from the disc's instructions. An inventory row
    # holding a paired function after a remnant (0x003F0140 and its 0x003F0168) is that function's.
    own = names.own_functions(source)
    report["own_functions"] = own
    # The twins of PAL definitions the release view leaves out (release_names.json "gone": NTSC-U's
    # code differs there): roots too. One no C calls by name has no stub for the assembly stage to
    # write, so a call through a pointer table finds no function: level 27's and 28's load runs
    # NTSC-U's 0x003BE710 (PAL's func_003BE800) from the loader's state table at 0x0031C910, and
    # without it the pack's WAD destination is never set ("WAD buffer lies outside game RAM").
    gone = names.gone_twins(table)
    report["gone_roots"] = gone
    out["roots"] = list(dict.fromkeys([*out.get("roots", []), *own, *gone]))
    # The levels' functions the shared host C defines (wraps and replacements): PAL's prototype is
    # its C's, NTSC-U's would be its registers' (its levels are translated from the disc), and the
    # two clash where the host C defines it. The host C's own prototype is the assembly signature.
    signatures = out.setdefault("asm", {}).setdefault("signatures", {})
    # (Not the libraries' host rows: hostgen takes no assembly signature for a function the port
    # answers itself.)
    host_rows = {names.function(c[0])[0] for c in (line.split("\t") for line in
                 (PRIMARY / "libraries.tsv").read_text(encoding="utf-8").splitlines())
                 if not c[0].startswith("#") and len(c) > 3 and c[3] == "host"}
    # (Nor one release.json's hostgen "asm" "signatures" removes with null: NTSC-U's C defines it
    # now, and hostgen takes the prototype from that C.)
    removed = {k for k, v in hand.get("hostgen", {}).get("asm", {}).get("signatures", {}).items() if v is None}
    for path in host_files():
        if path.suffix != ".c":
            continue
        for m in HOST_DEF.finditer(strip_comments(path.read_text(encoding="utf-8"))):
            ret, name, params = m.group(1), m.group(2), m.group(3)
            new, _status = names.function(name)
            if absent(new, names) or new in signatures or new in host_rows or new in removed:
                continue
            types = [] if params.strip() in ("", "void") else [
                re.sub(r"\s*\b\w+$", "", p.strip()) or p.strip() for p in params.split(",")]
            signatures[new] = f"{ret} ({', '.join(t.replace('gaddr', 'unsigned int') for t in types) or 'void'})"
    put("hostgen.json", json.dumps(out, indent=2) + "\n")
    if out.get("hand"):
        for name, text in carry_hand(source, primary, names, report, set(out.get("from_assembly", ())),
                                     hand.get("c_checks_ran", {}),
                                     {key: hand.get(key, {}) for key in ("overrides", "own_units")}).items():
            put(name, text)
    # tables/level_values.tsv (hostgen.json "data_copies"): PAL's hand rows under NTSC-U's names, the
    # address as NTSC-U's build has it (level_data).
    values = PRIMARY / "tables/level_values.tsv"
    if values.is_file():
        rows, data = [], level_data((source / "config/us/levels/names.tsv").read_text(encoding="utf-8"))
        for line in values.read_text(encoding="utf-8").splitlines():
            if not line or line.startswith("#"):
                rows.append(line)
                continue
            name, address, *own_place = line.split("\t")
            new, _status = names.function(name)
            # A row with a place of its own (level, address) is PAL's place: NTSC-U needs its own.
            if absent(new, names) or own_place:
                report["hostgen_left_out"].setdefault("level_values", []).append(name)
                continue
            level = int(name[6:8]) if re.match(r"func_L\d\d_", name) else 1
            at = hand.get("level_values", {}).get(f"{name} {address}") or data.get((level, address))
            if at is None:
                raise SystemExit(f"level_values: NTSC-U's address of {address} in level {level} ({name}) is not in "
                                 "config/us/levels/names.tsv: give it in release.json's \"level_values\"")
            rows.append(f"{new}\t{at}")
        put("tables/level_values.tsv", "\n".join(rows) + "\n")

    # checks/result_allow.tsv: PAL's rows (caller, callee, why) in NTSC-U's names.
    if primary.get("result_allow"):
        allow = ["# Written by port/trespasser/translator/match/release_carry_rac3.py from rac3-pal's table, in NTSC-U's names;",
                 "# do not edit."]
        for line in (PRIMARY / primary["result_allow"]).read_text(encoding="utf-8").splitlines():
            cols = line.split("\t")
            if line.startswith("#") or len(cols) < 3:
                if line.startswith("#"):
                    allow.append(line)
                continue
            new = [names.function(c)[0] if one_name(c) else c for c in cols[:2]]
            # A caller NTSC-U takes from its disc is no C that reads the result.
            if new[0] in out.get("from_assembly", ()) or any(absent(c, names) for c in new):
                continue
            allow.append("\t".join([*new, *cols[2:]]))
        # release.json's own rows (caller, callee: why), for NTSC-U's calls PAL has no row for.
        for pair, why in hand.get("result_allow", {}).items():
            if not pair.startswith("about"):
                allow.append("\t".join([*pair.split(" ", 1), why]))
        put(primary["result_allow"], "\n".join(allow) + "\n")

    # checks/stub_allow.tsv: PAL's rows (function, why) in NTSC-U's names; the engine core's stubs
    # are at the same addresses on both discs. Not when release.json turns the guard off.
    if primary.get("stub_allow") and out.get("stub_allow"):
        allow = ["# Written by port/trespasser/translator/match/release_carry_rac3.py from rac3-pal's table, in NTSC-U's names;",
                 "# do not edit."]
        for line in (PRIMARY / primary["stub_allow"]).read_text(encoding="utf-8").splitlines():
            cols = line.split("\t")
            if line.startswith("#") or len(cols) < 2:
                if line.startswith("#"):
                    allow.append(line)
                continue
            new = names.function(cols[0])[0] if one_name(cols[0]) else cols[0]
            if absent(new, names):
                continue
            allow.append("\t".join([new, *cols[1:]]))
        put(primary["stub_allow"], "\n".join(allow) + "\n")

    # libraries.tsv: the rows renamed.
    lines = (PRIMARY / "libraries.tsv").read_text(encoding="utf-8").splitlines()
    rows = ["# Written by port/trespasser/translator/match/release_carry_rac3.py from port/game/rac3-pal/libraries.tsv in",
            "# NTSC-U's names (config/us/map.tsv); do not edit. The notes are PAL's, its addresses as PAL has them.",
            "# Rows of a function NTSC-U does not have are left out (release/release_carry.json)."]
    drop = set(hand.get("libraries_left_out", {}))
    for line in lines:
        if line.startswith("#") or not line.strip():
            if line.startswith("# symbol"):
                rows.append(line)
            continue
        cols = line.split("\t")
        new, status = names.function(cols[0])
        if cols[0] in drop:
            report["left_out"][cols[0]] = hand["libraries_left_out"][cols[0]]
            continue
        if new.startswith("func_PAL_") or status == "none" or absent(new, names):
            report["left_out"][cols[0]] = f"NTSC-U has no such function ({status})"
            continue
        if status not in ("match", "asm", None, "data", "hand"):
            report["differs"][cols[0]] = {"is": new, "status": status, "port": cols[3] if len(cols) > 3 else ""}
        cols[0] = new
        rows.append("\t".join(cols))
    put("libraries.tsv", "\n".join(rows) + "\n")

    # host/rac3_names.tsv: the shared host C's function names.
    used: dict[str, str] = {}
    for path in host_files():
        if path.suffix == ".cpp":
            continue
        text = strip_comments(path.read_text(encoding="utf-8"))
        # A per-caller spelling (func_003CB798_003C3C18, a function's place of its own in the
        # catalogue) is no NAME token: renamed as names.function renames it (ALIAS).
        tokens = [m.group(0) for m in NAME.finditer(text) if m.group(1) == "func"]
        tokens += [m.group(0) for m in ALIAS_TOKEN.finditer(text)]
        for token in tokens:
            new, status = names.function(token)
            if new != token:
                used[token] = new
                if status not in ("match", "asm", "hand"):
                    report["differs"].setdefault(token, {"is": new, "status": status, "port": "host C"})
    mp = MpNames(source, names, {pal: row["is"] for pal, row in hand.get("mp_twins", {}).items() if isinstance(row, dict)})
    for path in host_files():
        if path.suffix == ".cpp":
            continue
        for m in MP_TOKEN.finditer(strip_comments(path.read_text(encoding="utf-8"))):
            new = mp.function(m.group(0)[3:])
            if new is None:
                report["mp_not_paired"] = sorted({*report.get("mp_not_paired", []), m.group(0)})
            elif "mp_" + new != m.group(0):
                used[m.group(0)] = "mp_" + new
    if not args.check:
        (RELEASE / "host").mkdir(exist_ok=True)
    put("host/rac3_names.tsv", 
        "# The shared host C's function names (PAL's, port/game/rac3-pal/host) and NTSC-U's. Written by\n"
        "# port/trespasser/translator/match/release_carry_rac3.py from config/us/map.tsv; do not edit.\n"
        + "".join(f"{k}\t{v}\n" for k, v in sorted(used.items())))

    # host/rac3_addresses.h: every RAC3_ADDR the shared C and the profile write.
    addresses = {}
    hand_addresses = {k: v for k, v in hand.get("addresses", {}).items() if not k.startswith("about")}
    for path in host_files():
        for m in ADDR.finditer(strip_comments(path.read_text(encoding="utf-8"))):
            pal = int(m.group(1), 16)
            key = f"0x{pal:08X}u"
            if key in addresses:
                continue
            hand_row = hand_addresses.get(f"0x{pal:08X}")
            if hand_row:
                addresses[key] = (int(hand_row["is"], 16), "release.json: " + hand_row["why"])
                report["hand_addresses"][f"0x{pal:08X}"] = hand_row
                continue
            found = None
            for kind in ("D", "func"):
                new, status = names.function(f"{kind}_{pal:08X}")
                if new != f"{kind}_{pal:08X}" or (status is not None and status != "data"):
                    if "PAL" not in new:
                        found = (int(new.split("_")[-1], 16), f"{kind}_{pal:08X} ({'map.tsv ' + status if kind == 'func' else 'names.tsv'})")
                        break
                elif kind == "D" and f"D_{pal:08X}" in names.data:
                    found = (pal, f"D_{pal:08X} (names.tsv, the same address)")
                    break
                elif kind == "func" and status == "match":
                    found = (pal, f"func_{pal:08X} (map.tsv, the same place)")
                    break
            if found is None:
                report["addresses_not_found"].append(f"0x{pal:08X}")
                addresses[key] = (None, "not known on NTSC-U")
            else:
                addresses[key] = found
    # Each RAC3_LADDR(level, 0x...u): a level's own global, paired by rac3_level_pairs.py.
    level_rows = {k: v for k, v in hand.get("level_addresses", {}).items() if not k.startswith("about")}
    level_addresses = {}
    for path in host_files():
        for m in LADDR.finditer(strip_comments(path.read_text(encoding="utf-8"))):
            level, pal = int(m.group(1)), int(m.group(2), 16)
            row = level_rows.get(f"L{level:02d}:{pal:08X}")
            key = f"{level}_0x{pal:08X}u"
            if row:
                level_addresses[key] = (int(row["is"], 16), row["why"])
            else:
                level_addresses[key] = (None, "not paired (rac3_level_pairs.py)")
                report["addresses_not_found"].append(f"L{level:02d}:{pal:08X}")
    head = ("/* Written by port/trespasser/translator/match/release_carry_rac3.py; do not edit. */\n"
            "/* SPDX-License-Identifier: GPL-3.0-or-later\n"
            " * Copyright (c) 2026 the OpenRAC contributors\n"
            " *\n"
            " * NTSC-U's address for each PAL address the shared host C writes as RAC3_ADDR(0x...u) (rac3_version.h):\n"
            " * the global or function of that address renamed (config/us/names.tsv, config/us/map.tsv), else\n"
            " * release/release.json's `addresses`. One not known is 0: what reads it reads nothing of the game's. */\n"
            "#ifndef OPENRAC_RAC3_ADDRESSES_H\n#define OPENRAC_RAC3_ADDRESSES_H\n\n")
    # Each one's evidence on a line of its own above it: the defines stay within the line length.
    body = "".join(f"/* {v[1]} */\n#define RAC3_ADDR_{k} {('0x%08Xu' % v[0]) if v[0] is not None else '0u'}\n"
                   for k, v in sorted(addresses.items()))
    maddr = {}
    for path in host_files():
        for m in MADDR.finditer(strip_comments(path.read_text(encoding="utf-8"))):
            pal = int(m.group(1), 16)
            row = mp.pairs["addresses"].get(f"0x{pal:08X}") or {}
            fn = mp.functions.get(f"func_{pal:08X}")
            hand_mp = hand.get("mp_addresses", {}).get(f"0x{pal:08X}")
            if hand_mp:
                maddr[f"0x{pal:08X}u"] = (int(hand_mp["is"], 16), "release.json: " + hand_mp["why"])
            elif row.get("is"):
                maddr[f"0x{pal:08X}u"] = (int(row["is"], 16), row["why"])
            elif fn:
                maddr[f"0x{pal:08X}u"] = (int(fn[5:13], 16),
                                          "the function's pair: " + mp.pairs["functions"][f"func_{pal:08X}"]["why"])
            else:
                maddr[f"0x{pal:08X}u"] = (None, "not paired (rac3_mp_pairs.py)")
                report["addresses_not_found"].append(f"mp:{pal:08X}")
    body += "\n/* The multiplayer executable's (release/mp_pairs.json). */\n" + "".join(
        f"/* {v[1]} */\n#define RAC3_MADDR_{k} {('0x%08Xu' % v[0]) if v[0] is not None else '0u'}\n"
        for k, v in sorted(maddr.items()))
    body += "\n/* Levels' own globals (release.json's level_addresses). */\n" + "".join(
        f"/* {v[1]} */\n#define RAC3_LADDR_{k} {('0x%08Xu' % v[0]) if v[0] is not None else '0u'}\n"
        for k, v in sorted(level_addresses.items()))
    put("host/rac3_addresses.h", head + body + "\n#endif /* OPENRAC_RAC3_ADDRESSES_H */\n")

    # Literal addresses outside RAC3_ADDR() and RAC3_LADDR() whose global NTSC-U has
    # elsewhere: the shared C reads PAL's there on NTSC-U too. Listed, and printed, for whoever wrote them to wrap.
    report["unwrapped"] = {}
    for path in host_files():
        if path.suffix == ".cpp" or path.name == "pal60_words.h":
            continue  # the profile holds each disc's table (kPal, kUs); the words are PAL's alone
        text = re.sub(r'"(?:[^"\\\n]|\\.)*"', '""', strip_comments(path.read_text(encoding="utf-8")))
        text = LADDR.sub("", ADDR.sub("", text))
        for m in LITERAL.finditer(text):
            pal = int(m.group(1), 16)
            new = names.data.get(f"D_{pal:08X}")
            if new and new != f"D_{pal:08X}" and "_PAL_" not in new:
                report["unwrapped"].setdefault(path.relative_to(PORT).as_posix(), []).append(
                    f"0x{pal:08X} (NTSC-U's {new})")
    # mp/: the multiplayer executable's program, rac3-pal's in NTSC-U's names.
    if (PRIMARY / "mp/hostgen.json").is_file() and mp.functions:
        def mp_json(value):
            if isinstance(value, dict):
                return {(mp.function(k) if NAME.fullmatch(k) else k): mp_json(v)
                        for k, v in value.items() if not (NAME.fullmatch(k) and mp.function(k) is None)}
            if isinstance(value, list):
                return [mp_json(v) for v in value
                        if not (isinstance(v, str) and NAME.fullmatch(v) and mp.function(v) is None)]
            if isinstance(value, str) and NAME.fullmatch(value):
                return mp.function(value) or value
            return value
        pal_mp = json.loads((PRIMARY / "mp/hostgen.json").read_text(encoding="utf-8"))
        mp_cfg = mp_json(pal_mp)
        # NTSC-U's own maps (MP_OWN_MAPS): what PAL's hostgen.json says for the map each is a build
        # of, in that map's spelling.
        if pal_mp.get("level_copies"):
            for us_level, pal_level in MP_OWN_MAPS.items():
                for key in ("retail", ):
                    mp_cfg["asm"][key]["levels"] = sorted({*mp_cfg["asm"][key]["levels"], us_level})
                for key in ("level_copies", "inner_extents"):
                    if key in mp_cfg:
                        mp_cfg[key]["levels"] = sorted({*mp_cfg[key]["levels"], us_level})
                # ps2_float too: the map's copies of the functions computed with the EE's floats.
                for key in ("roots", "ps2_float"):
                    own = [mp.own_map(n, us_level) for n in pal_mp.get(key, [])
                           if n.startswith(f"func_L{pal_level}_")]
                    mp_cfg[key] = [*mp_cfg.get(key, []), *[n for n in own if n]]
                sigs = mp_cfg["asm"].setdefault("copy_signatures", {})
                for n, sig in pal_mp["asm"].get("copy_signatures", {}).items():
                    if n.startswith(f"func_L{pal_level}_"):
                        own = mp.own_map(n, us_level)
                        if own:
                            sigs[own] = sig
        # The wide-room patch (mp/wide.json) is PAL's: its sites are PAL's instructions, and NTSC-U's
        # rooms stay at 8 players, so the carry leaves the sites and their places in the C (wide_c.tsv)
        # out rather than name files it lacks.
        for key in ("wide", "wide_c"):
            mp_cfg.get("asm", {}).pop(key, None)
        if "asm" in mp_cfg:
            mp_cfg["asm"]["interface"] = "asm_interface.json"
        mp_out = {"about": "Written by port/trespasser/translator/match/release_carry_rac3.py from port/game/rac3-pal/mp/hostgen.json "
                           "and release/mp_pairs.json; do not edit by hand."}
        mp_out.update(merge(mp_cfg, hand.get("mp_hostgen", {})))
        # PAL's "c_signatures": the prototypes of functions PAL has C for, which its host C calls them by
        # (game_copies_rac3.py). A release that reads none of that C ("sources" empty) translates them from
        # its disc: they are its "signatures" then.
        if not mp_out.get("sources"):
            signatures = mp_out["asm"].setdefault("signatures", {})
            for name, sig in mp_out["asm"].pop("c_signatures", {}).items():
                signatures.setdefault(name, sig)
        put("mp/hostgen.json", json.dumps(mp_out, indent=2) + "\n")
        # mp/checks/: what may stay a stub or with its assembly (function, why), in NTSC-U's names.
        for key in ("assembly_allow", "stub_allow"):
            if not (pal_mp.get(key) and mp_out.get(key)):
                continue
            allow = ["# Written by port/trespasser/translator/match/release_carry_rac3.py from rac3-pal's table, in NTSC-U's names;",
                     "# do not edit."]
            for line in (PRIMARY / "mp" / pal_mp[key]).read_text(encoding="utf-8").splitlines():
                name, *why = line.split("\t")
                new = name if line.startswith("#") else mp.function(name)
                if new is None:
                    report["left_out"][f"mp:{key} {name}"] = "no NTSC-U pair (release/mp_pairs.json)"
                elif new:
                    # The words name PAL's functions too.
                    why = [re.sub(r"\bfunc_[0-9A-Z_]+\b", lambda m: mp.function(m[0]) or m[0], w) for w in why]
                    allow.append("\t".join([new, *why]))
            put(f"mp/{pal_mp[key]}", "\n".join(allow) + "\n")
        # host/mp_maps.h: each multiplayer map's places of the functions its host C stands for
        # (rac3-pal/mp/maps.py), NTSC-U's. A map whose places are not all known is left out, its
        # libraries rows with it.
        maps_lines = ["/* SPDX-License-Identifier: GPL-3.0-or-later",
                      " * Copyright (c) 2026 the OpenRAC contributors",
                      " *",
                      " * Written by port/trespasser/translator/match/release_carry_rac3.py from rac3-pal's (port/game/rac3-pal/mp/maps.py):",
                      " * do not edit by hand. Each multiplayer map's places of the functions mp/maps.py CARRIED lists,",
                      " * NTSC-U's. */",
                      "/* clang-format off */"]
        maps_left = set()
        own_lines: list[str] = []
        undefs: list[str] = []
        for line in (PRIMARY / "host/mp_maps.h").read_text(encoding="utf-8").splitlines() if (PRIMARY / "host/mp_maps.h").is_file() else []:
            m = re.fullmatch(r"(MP_MAP\w*)\((\d+), (.*)\)", line)
            # What an includer did not define, before the lines, and none left defined after them.
            if line.startswith("#"):
                (undefs if line.startswith("#undef") else maps_lines).append(line)
            # The classes of other maps are PAL's alone (host/mp_foreign_class.c).
            if not m or m.group(1) == "MP_MAP_CLASSES":
                continue
            level = int(m.group(2))
            new_places = [mp.function(f"func_L{level}_{a}") for a in m.group(3).split(", ")]
            if any(p is None for p in new_places):
                maps_left.add(level)
                continue
            maps_lines.append(f"{m.group(1)}({level}, " + ", ".join(p.split("_")[-1] for p in new_places) + ")")
            for us_level, pal_level in MP_OWN_MAPS.items():
                if level == pal_level:
                    own = [mp.own_map(f"func_L{level}_{a}", us_level) for a in m.group(3).split(", ")]
                    if all(own):
                        own_lines.append(f"{m.group(1)}({us_level}, " + ", ".join(p.split("_")[-1] for p in own) + ")")
                    else:
                        maps_left.add(us_level)
        maps_lines += own_lines
        maps_lines = [line for line in maps_lines
                      if not (re.match(r"MP_MAP\w*\((\d+),", line)
                              and int(re.match(r"MP_MAP\w*\((\d+),", line).group(1)) in maps_left)]
        if maps_left:
            report["mp_maps_left_out"] = sorted(maps_left)
        put("host/mp_maps.h", "\n".join(maps_lines + undefs) + "\n/* clang-format on */\n")
        # host/mp_fixes.h (rac3-pal/mp/fixes.py) the same way: a map whose places are not all known,
        # or that mp_maps.h left out, loses its MP_FIX line and the fixes' rows.
        fixes_left = set(maps_left)
        fixes_found: list[tuple[int, str]] = []
        for line in (PRIMARY / "host/mp_fixes.h").read_text(encoding="utf-8").splitlines() if (PRIMARY / "host/mp_fixes.h").is_file() else []:
            m = re.fullmatch(r"(MP_FIX)\((\d+), (.*)\)", line)
            if not m:
                continue
            level = int(m.group(2))
            new_places = [mp.function(f"func_L{level}_{a}") for a in m.group(3).split(", ")]
            if any(p is None for p in new_places):
                fixes_left.add(level)
            else:
                fixes_found.append((level, f"MP_FIX({level}, " + ", ".join(p.split("_")[-1] for p in new_places) + ")"))
            for us_level, pal_level in MP_OWN_MAPS.items():
                if level == pal_level:
                    own = [mp.own_map(f"func_L{level}_{a}", us_level) for a in m.group(3).split(", ")]
                    if all(own):
                        fixes_found.append((us_level, f"MP_FIX({us_level}, " + ", ".join(p.split("_")[-1] for p in own) + ")"))
                    else:
                        fixes_left.add(us_level)
        if fixes_left - maps_left:
            report["mp_fixes_left_out"] = sorted(fixes_left - maps_left)
        if (PRIMARY / "host/mp_fixes.h").is_file():
            put("host/mp_fixes.h", "\n".join(
                ["/* SPDX-License-Identifier: GPL-3.0-or-later",
                 " * Copyright (c) 2026 the OpenRAC contributors",
                 " *",
                 " * Written by port/trespasser/translator/match/release_carry_rac3.py from rac3-pal's (port/game/rac3-pal/mp/fixes.py):",
                 " * do not edit by hand. Each multiplayer map's places of the functions mp/fixes.py FIXED lists,",
                 " * NTSC-U's. */",
                 "/* clang-format off */"]
                + [line for level, line in fixes_found if level not in fixes_left]) + "\n/* clang-format on */\n")

        def fixes_row_left(cols: list[str], level: int) -> bool:
            return level in fixes_left and len(cols) > 4 and cols[4].endswith("(host/mp_fixes.c)")

        # NTSC-U retains the translated eight-slot builders, including on 54 and 55, and runs no
        # moby classes of other maps (host/mp_foreign_class.c).
        def pal_only(cols: list[str]) -> bool:
            return len(cols) >= 3 and cols[2].startswith(("rac3LiveScoresMap", "rac3ClassSizesMap"))

        mp_rows = ["# Written by port/trespasser/translator/match/release_carry_rac3.py from port/game/rac3-pal/mp/libraries.tsv in",
                   "# NTSC-U's names (release/mp_pairs.json); do not edit. The notes are PAL's."]
        for line in (PRIMARY / "mp/libraries.tsv").read_text(encoding="utf-8").splitlines():
            if line.startswith("#") or not line.strip():
                if line.startswith("# symbol"):
                    mp_rows.append(line)
                continue
            cols = line.split("\t")
            if pal_only(cols):
                continue
            new = mp.function(cols[0])
            mm = re.match(r"func_L(\d\d)_", cols[0])
            if mm and int(mm.group(1)) in maps_left:
                new = None
            if mm and fixes_row_left(cols, int(mm.group(1))):
                new = None
            if new is None:
                report["left_out"]["mp:" + cols[0]] = "no NTSC-U pair (release/mp_pairs.json)"
                continue
            mp_rows.append("\t".join([new, *cols[1:]]))
        for us_level, pal_level in MP_OWN_MAPS.items():
            if us_level in maps_left:
                continue
            for line in (PRIMARY / "mp/libraries.tsv").read_text(encoding="utf-8").splitlines():
                cols = line.split("\t")
                if line.startswith("#") or not cols[0].startswith(f"func_L{pal_level}_"):
                    continue
                if pal_only(cols) or fixes_row_left(cols, us_level):
                    continue
                own = mp.own_map(cols[0], us_level)
                if own is None:
                    report["left_out"][f"mp:{cols[0]} as map {us_level}"] = "no NTSC-U place"
                    continue
                cols[2] = cols[2].replace(f"Map{pal_level}", f"Map{us_level}")
                cols[4] = cols[4].replace(f"map {pal_level}'s", f"map {us_level}'s (NTSC-U's, a build of map {pal_level})")
                mp_rows.append("\t".join([own, *cols[1:]]))
        put("mp/libraries.tsv", "\n".join(mp_rows) + "\n")
    report["differs"] = dict(sorted(report["differs"].items()))
    put("release/release_carry.json", json.dumps(report, indent=1) + "\n")
    print(f"rac3-ntsc: {len(rows) - 4} library rows ({len(report['left_out'])} left out), {len(used)} host names, "
          f"{len(addresses)} addresses ({len(report['addresses_not_found'])} not found), "
          f"{len(report['differs'])} on other code")
    for file, found in report["unwrapped"].items():
        print(f"  {file}: not in RAC3_ADDR(), elsewhere on NTSC-U: {', '.join(dict.fromkeys(found))}")
    if not args.check and not args.no_copycalls:
        write_copy_tables(source, names)
    if stale:
        print(f"rac3-ntsc: {', '.join(stale)} not what release_carry_rac3.py writes from rac3-pal's tables "
              f"and the decompilation: run it (port/game/rac3-ntsc/README.md)", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
