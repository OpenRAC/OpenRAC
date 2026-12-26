#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Another release of a game whose decompilation names everything by one release's addresses.

Going Commando's decompilation builds three releases from one C (games/rac2/decomp/docs/build/versions.md):
USA v1.01, whose addresses every name states (`func_0027F538`, `D_001A7A18`, `func_L05_0041DF58`),
and PAL and USA v2.00, whose programs hold the same code elsewhere. Its build reads each name's
value in another release from that release's bytes, and the release's own functions are named
for it (`func_PAL_...`, `D_US2_L00_...`, at the release's addresses).

hostgen, and every table of the port, knows a function or a global by the address its name
states. So the port of another release reads the decompilation through a table that renames
every address name to the release's address, the "release view": `func_0027F538` is
`func_0027F3D8` in the PAL port, `func_PAL_002907D0` is `func_002907D0`, a v1.01 function the
release does not have is `func_V1_0028E458` (no address, so nothing reaches it). Then the
release's port is what v1.01's is, on the release's addresses, and the same rules hold.

The table is written from a built checkout of the decompilation, beside the release's
hostgen.json (`"release": {"table": ...}`, the same file as its `"derived"` table):

    python3 port/trespasser/translator/catalogue/release.py build --game port/game/rac2-pal/hostgen.json \\
        --source <rac2-decomp built with --version pal and for v1.01> [--map <versionmap>]

Where each name's new address comes from (the table's "evidence" counts them):

- a function: the release's catalogues (`config/<version>/boot/functions.tsv` and
  `levels/functions.tsv`), which name each of its functions by the v1.01 function whose code it
  is (tools/carry.py); a twin entered away from its name keeps that distance;
- a global: the value the release's own build gave the name (its `build/<version>/*/placed.json`,
  every relocation checked against the retail bytes), else, for a name no placed C uses, the
  address versionmap pairs it with by the same instruction of the same code (`exact` only).

A name with neither is not renamed to a guess: it gets the `V1` mark, and what uses it stays a
stub, which hostgen's report lists.

Short names (`func_2F15C8`, an address in the program of the file's level, and kseg0 spellings
`func_80338398`) are renamed per file, from the value that level's build gave them.
"""
from __future__ import annotations

import argparse
import json
import re
import struct
import subprocess
import sys
from collections import Counter, defaultdict
from pathlib import Path

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.csource import decomp_view  # noqa: E402
from translator.catalogue import derived as derived_mod  # noqa: E402

# An address name: func_, FUN_ or D_, a release tag, a level, eight digits; a suffix after it stays. Also behind the
# prefixes of rac1-decomp's VIA_BASE macro (include/via_base.h, OpenRAC's patch): VIA_BASE_D_0013F450.
NAME = re.compile(r"(?:(?<![\w])|(?<=\bVIA_BASE_)|(?<=\bvia_))(func|FUN|D)_(?:(?!L\d\d_)([A-Z][A-Z0-9]{0,3})_)?(?:L(\d\d)_)?([0-9A-Fa-f]{8})(?![0-9A-Za-z])")
# A level's file: its level's number (src/levels/01_oozla/..., src/pal/levels/shared/L00_...), as
# hostgen's program.py reads it.
UNIT_LEVEL = re.compile(r"(?:^|/)(?:L|levels/)(\d\d)_")
# A short name: six digits, or kseg0's 80 and six (an address in the program of the file's level).
SHORT = re.compile(r"(?<![\w])func_(80)?([0-9A-F]{6})(?![0-9A-Za-z_])")
# Either, for a file with short names of its own.
ANY = re.compile(r"(?<![\w])func_(?:80)?[0-9A-F]{6}(?![0-9A-Za-z_])|" + NAME.pattern)
DEFINED = re.compile(r"^[A-Za-z_][\w \t\*]*?\b(func_(?:[A-Z][A-Z0-9]{0,3}_)?(?:L\d\d_)?[0-9A-F]{8})\s*\([^;{}]*\)\s*\{", re.M)
# A definition under any name: an address name, or a readable one the names header gives it.
DEFINED_ANY = re.compile(r"^[A-Za-z_][\w \t\*]*?\b([A-Za-z_]\w*)\s*\([^;{}]*\)\s*\{", re.M)
INCLUDED = re.compile(r"^[ \t]*(?:INCLUDE_ASM|ASM_FUNC)\([^,]*,\s*(func_(?:[A-Z][A-Z0-9]{0,3}_)?(?:L\d\d_)?[0-9A-F]{8})\s*\)", re.M)
UNIT_LEVEL = re.compile(r"(?:^|/)(?:L|levels/)(\d\d)_")
DEAD = "V1"

# The releases tools/levels.py builds: catalogues, build, dumps; where a level's program starts; $gp.
# The primary release's here; each other release's from its facts file (release/release.json).
RAC2_RELEASES = {
    "us": {"config": "config", "build": "build", "baserom": "baserom", "tag": None,
           "level_base": 0x1A7C80, "gp": 0x1AEFF0},
}
GAME_DIR = Path(__file__).resolve().parents[3] / "game"


def read_facts(path: Path) -> dict:
    """A release's facts file (release/release.json), its rows without their "about"."""
    facts = json.loads(Path(path).read_text())
    for value in facts.values():
        if isinstance(value, dict):
            value.pop("about", None)
    return facts


# Each release's facts, by its version (port/game/<release>/release/release.json, "game": "rac2").
FACTS: dict[str, dict] = {}
for _path in sorted(GAME_DIR.glob("*/release/release.json")):
    _facts = read_facts(_path)
    if _facts.get("game") == "rac2":
        FACTS[_facts["version"]] = _facts
        RAC2_RELEASES[_facts["version"]] = {k: _facts[k] for k in ("config", "build", "baserom", "tag")}
        RAC2_RELEASES[_facts["version"]].update(level_base=int(_facts["level_base"], 16), gp=int(_facts["gp"], 16))


_BETWEEN: dict = {}


def _between(versionmap: Path):
    """versionmap's Map of VERSIONMAP, read once."""
    if versionmap not in _BETWEEN:
        sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
        from translator.catalogue.versionmap import Map
        _BETWEEN[versionmap] = Map(versionmap)
    return _BETWEEN[versionmap]


def core(kind: str, level: int | None, address: int, tag: str | None = None) -> str:
    """A name's core: kind, tag, level and address, in one spelling."""
    kind = "func" if kind == "FUN" else kind
    return f"{kind}_{tag + '_' if tag else ''}{f'L{level:02d}_' if level is not None else ''}{address:08X}"


def read_boot(path: Path) -> list[tuple[str, int, int]]:
    """The rows of a boot functions.tsv: name, address and size."""
    rows = []
    for line in path.read_text().splitlines():
        cols = line.split("\t")
        if line.startswith("#") or len(cols) < 3:
            continue
        rows.append((cols[0], int(cols[1], 16), int(cols[2])))
    return rows


def read_levels(path: Path) -> list[tuple[str, str, int, list[tuple[int, int]]]]:
    """The rows of a levels functions.tsv: name, kind, size and places."""
    rows = []
    for line in path.read_text().splitlines():
        cols = line.split("\t")
        if line.startswith("#") or len(cols) < 6:
            continue
        places = [(int(p[:2]), int(p[3:], 16)) for p in cols[5].split(",") if p]
        rows.append((cols[0], cols[1], int(cols[2]), places))
    return rows


# Each release's executable: the primary's, and each other's serial (its facts).
EXECUTABLES = {"us": "SCUS_972.68", **{v: f["serial"] for v, f in FACTS.items()}}
JR_RA = 0x03E00008
# The delay slots of an empty function: nothing, or a zero result (daddu $v0, $zero, $zero).
EMPTY_SLOTS = (0x00000000, 0x0000102D)


def elf_segments(path: Path) -> list[tuple[int, bytes]]:
    """The loaded segments of an executable: (address, bytes)."""
    data = path.read_bytes()
    table, count = struct.unpack_from("<I", data, 28)[0], struct.unpack_from("<H", data, 44)[0]
    out = []
    for i in range(count):
        kind, offset, vaddr, _, size = struct.unpack_from("<5I", data, table + i * 32)
        if kind == 1:
            out.append((vaddr, data[offset:offset + size]))
    return out


def _word(segments: list[tuple[int, bytes]], address: int) -> int | None:
    for start, data in segments:
        if start <= address and address + 4 <= start + len(data):
            return struct.unpack_from("<I", data, address - start)[0]
    return None


def _shape(segments: list[tuple[int, bytes]], address: int, size: int) -> tuple[int, ...] | None:
    """A function's instructions with their immediates and jump targets left out: the same code
    built at other addresses has the same shape."""
    out = []
    for k in range(0, size, 4):
        w = _word(segments, address + k)
        if w is None:
            return None
        op = w >> 26
        out.append(op << 26 if op in (2, 3) else w if op == 0 else w & 0xFFFF0000)
    return tuple(out)


def _jals(segments: list[tuple[int, bytes]], address: int, size: int, targets: set[int]) -> list[tuple[int, int]]:
    out = []
    for k in range(0, size, 4):
        w = _word(segments, address + k)
        if w is not None and w >> 26 == 3 and (t := (w & 0x03FFFFFF) << 2) in targets:
            out.append((k, t))
    return out


def pair_stubs(us_exe: list[tuple[int, bytes]], r_exe: list[tuple[int, bytes]],
               us_boot: list[tuple[str, int, int]], r_boot: list[tuple[str, int, int]]) -> dict[str, int]:
    """v1.01's empty 8-byte functions (the level hooks each level's program fills) -> the release's
    address of the same hook. The hooks are alike, so the catalogues can pair them only by kind and
    order, and they do not hold: USA v2.00 has its hooks 8 bytes on and one more in the second run,
    PAL its 0x190 bytes back and two more, so the catalogues' func_0026F748 (the hero's state change)
    is another hook in both. The calls say which is which: every function of v1.01 that calls a hook
    and has one function of the release's executable of the same shape (the same instructions,
    immediates and targets aside) calls the release's hook at the same place. A hook with no such
    call takes its place in the run between two that have, where both moved alike."""
    def stubs(segments, rows):
        return {a: (_word(segments, a), _word(segments, a + 4)) for _, a, s in rows
                if s == 8 and _word(segments, a) == JR_RA and _word(segments, a + 4) in EMPTY_SLOTS}
    us_stubs, r_stubs = stubs(us_exe, us_boot), stubs(r_exe, r_boot)
    by_shape: dict[tuple, list[int]] = defaultdict(list)
    for _, a, s in r_boot:
        if (sh := _shape(r_exe, a, s)) is not None:
            by_shape[sh].append(a)
    votes: dict[int, Counter] = defaultdict(Counter)
    for _, a, s in us_boot:
        calls = _jals(us_exe, a, s, set(us_stubs))
        if not calls:
            continue
        same = by_shape.get(_shape(us_exe, a, s), [])
        if len(same) != 1:
            continue
        theirs = dict(_jals(r_exe, same[0], s, set(r_stubs)))
        for k, t in calls:
            if k in theirs:
                votes[t][theirs[k]] += 1
    paired = {h: next(iter(c)) for h, c in votes.items() if len(c) == 1}
    claimed = Counter(paired.values())
    paired = {h: r for h, r in paired.items() if claimed[r] == 1 and r_stubs[r] == us_stubs[h]}
    known = sorted(paired)
    for h in sorted(set(us_stubs) - set(paired)):
        before = [k for k in known if k < h]
        after = [k for k in known if k > h]
        if not before or not after:
            continue
        a, b = before[-1], after[0]
        r = paired[a] + (h - a)
        if b - a == paired[b] - paired[a] and r in r_stubs and r_stubs[r] == us_stubs[h] \
                and r not in paired.values():
            paired[h] = r
    return {f"func_{h:08X}": r for h, r in sorted(paired.items())}


def build_folder(source: Path, version: str) -> Path:
    """VERSION's build of rac2-decomp: SOURCE's own (source/build/<version>) when it has one, else
    the published build facts of SOURCE's commit (tools/facts.py), which need no build."""
    sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "tools"))
    import facts
    try:
        return facts.root(source, "rac2/decomp", version) / RAC2_RELEASES[version]["build"]
    except facts.FactsError as e:
        raise SystemExit(str(e)) from None


def placed_values(build: Path) -> dict[str, dict[str, int]]:
    """Program ("boot", "00", ...) -> {name: value} from a build's placed.json files."""
    out = {}
    for path in sorted(build.glob("*/placed.json")):
        name = path.parent.name
        program = "boot" if name == "boot" else name[:2] if name[:2].isdigit() else None
        if program is None:
            continue
        values = json.loads(path.read_text()).get("values", {})
        out[program] = {k: int(v, 0) for k, v in values.items() if isinstance(v, str)}
    return out


def placed_functions(build: Path) -> set[str]:
    """Every C function a build linked into one of its programs (placed.json "functions"): what the
    release is made of, by the decompilation's own check of every byte."""
    out: set[str] = set()
    for path in sorted(build.glob("*/placed.json")):
        out.update(json.loads(path.read_text()).get("functions", {}))
    return out


def folded_places(build: Path, us_levels: list, r_levels: list) -> dict[str, dict[str, str]]:
    """The primary's level functions the release's catalogue folds into another row (it has no row
    of their own) but the release's build places under their own name: name -> {level: place}."""
    rows = {n for n, *_ in r_levels}
    theirs = {n for n, *_ in us_levels} - rows
    out: dict[str, dict[str, str]] = {}
    for path in sorted(build.glob("*/placed.json")):
        program = path.parent.name[:2]
        if not program.isdigit():
            continue
        for name, (address, _size) in json.loads(path.read_text()).get("functions", {}).items():
            if name in theirs:
                out.setdefault(name, {})[program] = f"{address:#010x}"
    return dict(sorted(out.items()))


def _left_out(text: str, span: tuple[int, int], name: str) -> str:
    """What takes the place of a definition TEXT has at SPAN and the release leaves out: as many lines, and its
    prototype when the rest of the file uses NAME and nothing else there declares it (net_start_voice_timer
    installs the handler defined above it)."""
    from translator.csource import prep
    lines = "\n" * text.count("\n", *span)
    rest = prep._STRINGS_AND_COMMENTS.sub("", text[:span[0]] + "\n" + text[span[1]:])
    declared = re.search(rf"^[ \t]*[A-Za-z_][\w \t*]*[ \t*]{re.escape(name)}\s*\([^;{{}}]*\)[^;{{}}]*;", rest, re.M)
    if declared or not re.search(rf"\b{re.escape(name)}\b", rest):
        return lines
    return prep._prototype(text[span[0]:span[1]], name) + lines


class Release:
    """The table: renames and the derived values in the release's names."""

    def __init__(self, table: dict):
        self.table = table
        self.names: dict[str, str] = table.get("names", {})
        self.units: dict[str, dict[str, str]] = table.get("units", {})
        self.gone: list[str] = table.get("gone", [])
        # Where a name is gone, when only in some of the tree (rac3: one PAL name can be a function
        # of the executable and of the front end, gone in one only): name -> directory prefixes.
        self.gone_in: dict[str, list[str]] = table.get("gone_in", {})
        # A level file's eight-digit names of its own level's functions (read_level_local).
        self.level_local: dict[tuple[int, int], str] = {}
        self.exe_starts: set[int] = set()
        self.level_base = 0
        # The release's level catalogue: a function's name there -> {level: its place}.
        self.release_places: dict[str, dict[int, int]] = {}
        # The decompilation's readable names (names.h): readable name -> the primary's address name.
        self.readable: dict[str, str] = {}
        # The release's own tag (PAL, US2): its own data names are at its addresses already.
        self.own_tag: str | None = None

    def _readable_of(self) -> dict[str, list[str]]:
        """The primary's address name -> its readable names (self.readable inverted)."""
        if getattr(self, "_readable_inv", None) is None or self._readable_inv[0] is not self.readable:
            inv: dict[str, list[str]] = {}
            for r, a in self.readable.items():
                inv.setdefault(a, []).append(r)
            self._readable_inv = (self.readable, inv)
        return self._readable_inv[1]

    @classmethod
    def load(cls, path: Path) -> "Release":
        return cls(json.loads(Path(path).read_text()))

    # The release's own definitions (rac1-decomp's src/versions/<key>/<shared file>/<function>.c, and
    # the folders two releases share, src/versions/us_pal_v1/):
    # shared file (its path under the decompilation) -> [(function, the definition's text)].
    splices: dict[str, list[tuple[str, str]]] = {}
    tag: str | None = None

    def read_splices(self, source: Path, directories: list[str], tag: str | None) -> None:
        """The release's definitions under DIRECTORIES (src/versions/<key>), each standing in for the
        shared file's definition of its function, as the release's build compiles it."""
        out: dict[str, list[tuple[str, str]]] = {}
        seen: dict[str, Path] = {}
        for directory in directories:
            root = source / directory
            if not root.is_dir():
                # Without it the primary's C would run in the release, and nothing would say so.
                raise FileNotFoundError(f"no folder {root} of the release's own definitions (hostgen.json \"release\" \"splice\")")
            for path in sorted(root.rglob("*.c")):
                if path.stem in seen:
                    raise ValueError(f"the release has {path.stem} twice: {seen[path.stem]} and {path}")
                seen[path.stem] = path
                shared = (Path("src") / path.relative_to(root).parent).as_posix() + ".c"
                body = path.read_text(encoding="utf-8", errors="surrogateescape")
                out.setdefault(shared, []).append((path.stem, body))
        self.splices, self.tag = out, tag

    def splice(self, text: str, unit: str, readable: dict[str, list[str]] | None = None) -> str:
        """UNIT's text with the release's definitions in place of the shared ones (rac1-decomp's
        tools/version_src.py spliced()): one for a function of the shared file takes the place of
        its definition, found by the function's name or a readable name the names header gives it;
        one for a function only the release has (func_<tag>_...) goes at the end."""
        from translator.csource import prep
        spans, tail = [], []
        own_readable = self._readable_of()
        for name in self.gone:
            # A definition of the primary's the release has no function for: left out (its lines stay).
            if name in self.gone_in and not unit.startswith(tuple(self.gone_in[name])):
                continue
            spellings = list(dict.fromkeys([name] + (readable or {}).get(name, []) + own_readable.get(name, [])))
            found = False
            if not any(x in text for x in spellings):
                spellings = []
            for spelling in spellings + [f"{x}_r" for x in spellings]:
                span = prep._definition(text, spelling) if spelling in text else None
                if span:
                    text = text[:span[0]] + _left_out(text, span, spelling) + text[span[1]:]
                    found = True
                    break
            # Its assembly's marker too, or the primary's assembly comes back as the release's.
            marker = None if not spellings else re.compile(r"^[ \t]*(?:INCLUDE_ASM|ASM_FUNC)\([^,]*,\s*(?:%s)\s*\)[ \t]*;?[ \t]*$"
                                % "|".join(re.escape(x) for x in spellings), re.M)
            text, n = marker.subn("", text) if marker else (text, 0)
            found = found or n > 0
            if not found and unit in self.gone_in.get(name, ()):
                # The table names this file (rac2: one file each): the definition moved or was
                # renamed, and the primary's C would run at the release's place. Rebuild the table.
                raise ValueError(f"{unit}: the release leaves out {name}, which this file no longer defines "
                                 "(rebuild the release table: release.py build)")
        for name, body in self.splices.get(unit, []):
            if self.tag and name.startswith(f"func_{self.tag}_"):
                tail.append(body.rstrip("\n"))
                continue
            span = None
            # rac1-decomp's spellings of a definition: its name, a readable one, either with the `_r`
            # its C gives a function defined under an assembler name (`int func_00227100_r(...)
            # __asm__("func_00227100")`).
            spellings = [name] + (readable or {}).get(name, [])
            for spelling in spellings + [f"{x}_r" for x in spellings]:
                span = prep._definition(text, spelling)
                if span:
                    break
            if span is None:
                raise ValueError(f"{unit}: the release's definition of {name} has no definition there to replace")
            spans.append((span, body.rstrip("\n")))
        for (start, end), body in sorted(spans, reverse=True):
            text = text[:start] + body + text[end:]
        return text + "".join(f"\n{body}\n" for body in tail)

    def name(self, symbol: str) -> str:
        """SYMBOL in the release's names (a suffix kept: func_00280B90_7)."""
        return NAME.sub(self._one, symbol)

    def _one(self, m: re.Match) -> str:
        key = core(m.group(1), int(m.group(3)) if m.group(3) else None, int(m.group(4), 16), m.group(2))
        new = self.names.get(key)
        if new is None and m.group(1) == "D" and self.own_tag and m.group(2) == self.own_tag:
            # A datum of the release's own the table has no row for (D_PAL_L00_001B0800): its name
            # states its address in the release, so it is that address without the tag.
            return m.group(0).replace(f"_{self.own_tag}_", "_", 1)
        if new is None:
            return m.group(0)
        return "FUN" + new[4:] if m.group(1) == "FUN" and new.startswith("func_") else new

    def read_level_local(self, source: Path, version: str) -> None:
        """The catalogues, for a level file's eight-digit names of functions of its own level
        (`func_00312B68` in an Oozla file is level 1's copy of func_002A9640 there, as hostgen reads
        it: Program.level_short_name). The table renames an eight-digit name as the executable's
        address it states, which in a level file is another function, or none."""
        us, rel = RAC2_RELEASES["us"], RAC2_RELEASES[version]
        boot, levels = source / us["config"] / "boot/functions.tsv", source / us["config"] / "levels/functions.tsv"
        r_levels = source / rel["config"] / "levels/functions.tsv"
        if not boot.is_file() or not levels.is_file() or not r_levels.is_file():
            return
        self.exe_starts = {address for _, address, _ in read_boot(boot)}
        self.level_base = us["level_base"]
        for name, _, _, places in read_levels(levels):
            for place in places:
                self.level_local.setdefault(place, name)
        for name, _, _, places in read_levels(r_levels):
            row = self.release_places.setdefault(name, {})
            for level, address in places:
                row.setdefault(level, address)

    def _level_name(self, level: int, word: str) -> str | None:
        """WORD, an eight-digit name in a file of LEVEL, as the release's place of the primary's
        function of that level there, spelled with its level (func_L01_00314908: hostgen reads it
        as that level's function at that place, as it reads the primary's name), or None when it
        is not one or the release's catalogue has no place for it there."""
        m = re.fullmatch(r"func_([0-9A-F]{8})((?:_\w+)?)", word)
        if m is None:
            return None
        address = int(m.group(1), 16)
        if address < self.level_base or address in self.exe_starts:
            return None
        name = self.level_local.get((level, address))
        if name is None:
            return None
        place = self.release_places.get(name, {}).get(level)
        if place is None:
            # A function the release has under its own name: where the table puts it in that level.
            new = NAME.fullmatch(self.name(name))
            if new is None or new.group(2) or new.group(3) is None or int(new.group(3)) != level:
                return None
            place = int(new.group(4), 16)
        # A suffix of its own keeps it apart from the level's name of the same place, which a file
        # can declare too with other types (func_002BEB90 and func_L01_002BEB90 in L01_002A7248.c).
        return f"func_L{level:02d}_{place:08X}{m.group(2) or '_local'}"

    def text(self, text: str, unit: str | None = None) -> str:
        """A file's text in the release's names: every address name, in code, strings (assembler
        names) and comments alike, and the unit's own short names."""
        own = self.units.get(unit or "", {})
        found = UNIT_LEVEL.search(unit or "") if self.level_local else None
        level = int(found.group(1)) if found else None
        exe_unit = level is None and unit is not None and UNIT_LEVEL.search(unit) is None
        if not own and level is None and not (exe_unit and SHORT.search(text)):
            return NAME.sub(self._one, text)

        # One pass, so that a name the unit's table gives (already the release's) is not renamed again.
        def one(m: re.Match) -> str:
            word = m.group(0)
            if word in own:
                return own[word]
            local = self._level_name(level, word) if level is not None else None
            if local is not None:
                return local
            short = SHORT.fullmatch(word) if exe_unit else None
            if short is not None and short.group(1) is None:
                # Six digits in a file of the executable: the executable's address (hostgen reads
                # func_2802E0 there as func_002802E0), renamed as that name is.
                new = self.name(f"func_00{short.group(2)}")
                return new if new != f"func_00{short.group(2)}" else word
            named = NAME.fullmatch(word)
            return self._one(named) if named else word
        # A readable name the unit's table gives (a hook's, as its catalogue names it) goes too.
        words = sorted((w for w in own if not ANY.fullmatch(w)), key=len, reverse=True)
        if words:
            either = re.compile(rf"{ANY.pattern}|(?<![\w])(?:{'|'.join(map(re.escape, words))})(?![\w])")
            return either.sub(one, text)
        return ANY.sub(one, text)


def primary_aliases(source: Path, cfg: dict) -> dict[str, str]:
    """readable name -> the primary's address name, from the names headers hostgen.json lists ("aliases")."""
    from translator.csource import prep
    out: dict[str, str] = {}
    for header in cfg.get("aliases", []):
        path = source / header
        if path.is_file() and path.suffix != ".json":
            out.update(prep.read_aliases(prep.read_alias_header(path)))
    return out


def defined_kinds(text: str, readable: dict[str, str]) -> dict[str, str]:
    """defined_names, each with how: "c" (a C body) or "asm" (its assembly's marker)."""
    out = {name: "asm" for name in INCLUDED.findall(text)}
    for name in defined_names(re.sub(r"\b(INCLUDE_ASM|ASM_FUNC)\(", "_NO_ASM_(", text), readable):
        out[name] = "c"
    return out


def defined_names(text: str, readable: dict[str, str]) -> list[str]:
    """The address names TEXT defines (as C or as its assembly's marker), whatever the spelling:
    the address name, a readable name, or either with the `_r` of a definition under an
    assembler name."""
    out = DEFINED.findall(text) + INCLUDED.findall(text)
    for word in DEFINED_ANY.findall(text):
        base = word[:-2] if word.endswith("_r") and word not in readable else word
        name = readable.get(base, base)
        if name != word and NAME.fullmatch(name):
            out.append(name)
    return list(dict.fromkeys(out))


def configured(source: Path, config_dir: Path, cfg: dict) -> Release | None:
    """The release table hostgen.json names ("release": {"table": ...}), or None for a primary release."""
    r = cfg.get("release")
    if not r:
        return None
    path = config_dir / r["table"]
    if not path.is_file():
        raise FileNotFoundError(f"{cfg.get('id')}: no release table {path}: write it with port/trespasser/translator/catalogue/release.py build")
    table = Release.load(path)
    table.readable = primary_aliases(source, cfg)
    if r.get("version") in RAC2_RELEASES:
        table.read_level_local(source, r["version"])
        table.own_tag = RAC2_RELEASES[r["version"]]["tag"]
    if r.get("splice"):
        table.read_splices(source, r["splice"], RAC1_RELEASES.get(r["version"], {}).get("tag"))
    return table


# ---------------------------------------------------------------- building the table

def build_rac2(source: Path, version: str, versionmap: Path | None, uses: Counter, pair_hooks: bool = True) -> dict:
    """A Going Commando release's table of names, built from the decompilation's catalogues."""
    us, rel = RAC2_RELEASES["us"], RAC2_RELEASES[version]
    tag = rel["tag"]
    evidence: Counter = Counter()
    names: dict[str, str] = {}

    us_boot = read_boot(source / us["config"] / "boot/functions.tsv")
    us_levels = read_levels(source / us["config"] / "levels/functions.tsv")
    r_boot = read_boot(source / rel["config"] / "boot/functions.tsv")
    r_levels = read_levels(source / rel["config"] / "levels/functions.tsv")
    us_entry = {n: a for n, a, _ in us_boot}

    def stated(name: str) -> int:
        return int(name[-8:], 16)

    def own(name: str) -> bool:
        return f"_{tag}_" in name

    def strip(name: str) -> str:
        return name.replace(f"_{tag}_", "_", 1)

    # Functions of the release's executable.
    r_boot_names = set()
    plain: dict[str, int] = {}
    absent: set[str] = set()
    for name, address, _ in r_boot:
        r_boot_names.add(name)
        if own(name):
            new = strip(name)
            evidence["function: the release's own"] += 1
        else:
            m = NAME.fullmatch(name)
            if m is None:
                # A name of the symbol table (_sysbitFlush): the catalogue's address, as a symbol.
                evidence["function: by its own name"] += 1
                plain[name] = address
                continue
            if name not in us_entry:
                raise SystemExit(f"release: {name} of the release's executable is not a v1.01 function")
            # A twin entered away from its name (leftovers in front): the same distance here.
            new = core("func", None, address + stated(name) - us_entry[name])
            evidence["function: carried (same code)"] += 1
        names[name] = new
    # The level hooks by their callers (pair_stubs), over the catalogues' pairing by order.
    hooks: dict[str, int] = {}
    us_exe_path = source / us["baserom"] / EXECUTABLES["us"]
    r_exe_path = source / rel["baserom"] / EXECUTABLES[version]
    if pair_hooks and us_exe_path.is_file() and r_exe_path.is_file():
        hooks = pair_stubs(elf_segments(us_exe_path), elf_segments(r_exe_path), us_boot, r_boot)
        for hook, address in hooks.items():
            new = core("func", None, address)
            if names.get(hook, hook) != new:
                names[hook] = new
                evidence["function: a level hook, by its callers (not the catalogue's)"] += 1
    # Functions of the levels (and executable functions the levels hold only).
    for name, kind, _, places in r_levels:
        if name in names:
            continue
        m = NAME.fullmatch(name)
        if m is None:
            continue
        level = int(m.group(3)) if m.group(3) else None
        if level is None:
            # An executable function the release changed whose level copies stayed v1.01's: here a
            # level function, named for its first place.
            level, address = places[0]
            evidence["function: v1.01's level copies of a changed executable function"] += 1
        else:
            address = next((a for lv, a in places if lv == level), None)
            if address is None:
                level, address = places[0]
            evidence["function: the release's own" if own(name) else "function: carried (same code)"] += 1
        names[name] = core("func", level, address)
    # Where the release's catalogues place each function (their names, before renaming).
    level_base_r = rel["level_base"]
    r_level_place = {}
    for n, _, _, places in r_levels:
        for pl in places:
            r_level_place.setdefault(pl, n)
    r_boot_at = {a: n for n, a, _ in r_boot}
    pending: dict[str, str] = {}
    # Globals and other names: the release's build's values for v1.01's names, program by program.
    r_values = placed_values(build_folder(source, version))
    us_values = placed_values(build_folder(source, "us"))
    # v1.01's functions the release's catalogues do not have: where the release's C takes one's
    # address, the value its build read (the release's changed function there); else no address.
    for name, *_ in us_boot + [(n, 0, 0) for n, *_ in us_levels]:
        if name in names or not (m := NAME.fullmatch(name)):
            continue
        home = f"{int(m.group(3)):02d}" if m.group(3) else "boot"
        value = r_values.get(home, {}).get(name)
        absent.add(name)
        if value is not None:
            names[name] = core("func", int(m.group(3)) if m.group(3) else None, value)
            evidence["function: the release's build (a changed function's address)"] += 1
            continue
        if home == "boot":
            # Only a level's C names it: the release's function at the place that level's build read
            # (a level's copy of it, or the executable's).
            found = None
            for program in sorted(p for p in r_values if p != "boot"):
                v = r_values[program].get(name)
                if v is None:
                    continue
                lv = int(program)
                row = r_level_place.get((lv, v)) if v >= level_base_r else r_boot_at.get(v)
                if row is not None:
                    found = row
                    break
            if found is not None:
                pending[name] = found
                evidence["function: the release's build (a level's, the release's function there)"] += 1
                continue
        names[name] = name.replace("func_", f"func_{DEAD}_", 1)
        evidence["function: not in the release (marked)"] += 1
    vmap = json.loads(versionmap.read_text()) if versionmap else None

    def mapped(program: str, address: int) -> int | None:
        if vmap is None:
            return None
        key = "boot" if program == "boot" else f"level:{program}"
        hit = vmap["programs"].get(key, {}).get("data", {}).get(f"{address:08X}")
        return int(hit, 16) if hit else None

    level_base = us["level_base"]

    def mapped_function(program: str, address: int) -> int | None:
        if vmap is None:
            return None
        key = "boot" if program == "boot" else f"level:{program}"
        hit = vmap["programs"].get(key, {}).get("functions", {}).get(f"{address:08X}")
        return int(hit[0], 16) if hit else None

    # Every other address name the C uses or the builds placed: functions the catalogues do not
    # have (an entry inside one: func_00283208), globals, and names spelled with another release's
    # tag (PAL's C carried from v2.00's says D_US2_...): their value in the release's build.
    cores: set[str] = set()
    for program, values in list(r_values.items()) + list(us_values.items()):
        for sym in values:
            m = NAME.match(sym)
            if m:
                cores.add(core(m.group(1), int(m.group(3)) if m.group(3) else None, int(m.group(4), 16), m.group(2)))
    for sym in uses:
        m = NAME.match(sym)
        if m:
            cores.add(core(m.group(1), int(m.group(3)) if m.group(3) else None, int(m.group(4), 16), m.group(2)))
    for name in sorted(cores - set(names)):
        m = NAME.fullmatch(name)
        kind, tagged = m.group(1), m.group(2)
        level, address = (int(m.group(3)) if m.group(3) else None), int(m.group(4), 16)
        what = "function" if kind == "func" else "global"
        if tagged == tag:
            names[name] = strip(name)
            evidence[f"{what}: the release's own"] += 1
            continue
        if tagged in (DEAD,):
            continue
        home = f"{level:02d}" if level is not None else "boot"
        value, how, at = None, None, level
        if name in r_values.get(home, {}):
            value, how = r_values[home][name], f"{what}: the release's build"
        elif not tagged and (v := (mapped(home, address) if kind == "D" else mapped_function(home, address))) is not None:
            value, how = v, f"{what}: versionmap ({'exact' if kind == 'D' else 'paired'})"
        elif (not tagged and kind == "D" and versionmap
              and (hit := _between(versionmap).data(address, "boot" if home == "boot" else f"level:{home}"))
              and hit[1] == "between"):
            # A datum no function forms by itself (a small-data float only the release's own copy of a
            # changed function reads), between two neighbours that moved alike: versionmap's `between`.
            value, how = hit[0], f"{what}: versionmap (between)"
        else:
            # Used only where another program placed it (a level's C): the first level whose build
            # did (level_data has each level's own).
            for program in sorted(p for p in r_values if p != "boot"):
                if name in r_values[program]:
                    value, how = r_values[program][name], f"{what}: the release's build (a level's)"
                    if kind == "func" and level is None and value >= level_base:
                        at = int(program)     # a level's copy: a function of that level
                    break
        if value is None:
            names[name] = name.replace(f"{'func' if kind == 'func' else 'D'}_", f"{'func' if kind == 'func' else 'D'}_{DEAD}_", 1)
            evidence[f"{what}: no value (marked)"] += 1
            continue
        names[name] = core(kind, at, value)
        evidence[how] += 1
    # Names given as another catalogue row's (above): that row's name in the release.
    for k, v in pending.items():
        names[k] = names.get(v, v)
    # Two v1.01 names of one function here (the release merged two of v1.01's alike empty hooks; a
    # level's short spelling and its catalogue name): one file can declare both, with other types,
    # so all but the catalogue's take another spelling of the same address (FUN_..., F<n>_func_...),
    # which hostgen reads as that function.
    catalogued = {n for n, _, _ in r_boot} | {n for n, _, _, _ in r_levels}
    groups: dict[str, list[str]] = {}
    for k, v in names.items():
        if v.startswith("func_") and f"_{DEAD}_" not in v:
            groups.setdefault(v, []).append(k)
    for v, ks in groups.items():
        if len(ks) < 2:
            continue
        ks.sort(key=lambda k: (k not in catalogued, k))
        m = NAME.fullmatch(v)
        for i, k in enumerate(ks[1:]):
            if i == 0:
                names[k] = "FUN" + v[4:]
            elif m.group(3) is None:
                names[k] = f"F{i:08x}_{v}"
            else:
                continue
            evidence["function: another spelling of a function with two v1.01 names"] += 1
    placed = placed_functions(build_folder(source, version))
    if not placed:
        raise SystemExit(f"release: no {rel['build']}/*/placed.json: build the release first (tools/build.py all --version {version})")
    return {"names": dict(sorted((k, v) for k, v in names.items() if k != v)), "evidence": dict(sorted(evidence.items())),
            "placed": placed, "r_values": r_values, "us_values": us_values, "r_levels": r_levels, "us_levels": us_levels,
            "r_boot": r_boot, "us_boot": us_boot, "plain": plain, "absent": absent, "hooks": hooks}


# ---------------------------------------------------------------- Ratchet & Clank's releases

# rac1-decomp (games/rac1/decomp/docs/build/versions.md) builds PAL v1.00 and NTSC-J from PAL v2.00's C. Each
# release's catalogue (config/versions/<key>/functions.tsv) names every function by its PAL v2.00
# counterpart, or func_<tag>_... for code only it has, with its places; its own definitions
# (src/versions/<key>/) stand in for the shared ones where its code differs; and its check
# (tools/version_check.py) proves every relocation of every function against its bytes, which
# version_relocs.py writes out as the values release.py reads for Going Commando's builds.
MAIN_SEGMENT = 0x15F000     # where PAL v2.00's main segment (the part a level replaces) starts
RAC1_RELEASES = {
    "pal_v1": {"game": "rac1", "tag": "E1", "dead": "V2", "label": "PAL v1.00"},
    "jp": {"game": "rac1", "tag": "J", "dead": "V2", "label": "NTSC-J"},
}


def read_rows(path: Path) -> list[dict]:
    """A rac1-decomp version catalogue (config/versions/<key>/functions.tsv): name, kind, size,
    fingerprint, counterpart, method, similarity, same, places (boot:ADDR or NN:ADDR)."""
    rows = []
    for line in path.read_text().splitlines():
        cols = line.split("\t")
        if line.startswith("#") or len(cols) < 9:
            continue
        places = []
        for item in cols[8].split(","):
            prog, _, addr = item.partition(":")
            if addr:
                places.append(("boot" if prog == "boot" else int(prog), int(addr, 16)))
        rows.append({"name": cols[0], "kind": cols[1], "size": int(cols[2]), "fp": cols[3],
                     "counterpart": None if cols[4] == "-" else cols[4], "same": cols[7] == "yes",
                     "places": places})
    return rows


def build_rac1(source: Path, version: str, relocs: Path, versionmap: Path | None, uses: Counter) -> dict:
    """The release table of a rac1-decomp release: build_rac2()'s, from its catalogue and its check."""
    info = RAC1_RELEASES[version]
    tag, dead = info["tag"], info["dead"]
    evidence: Counter = Counter()
    names: dict[str, str] = {}
    how: dict[str, str] = {}
    primary = {r["name"]: r for r in read_rows(source / "config/versions/pal/functions.tsv")}
    rows = read_rows(source / "config/versions" / version / "functions.tsv")
    r_values = placed_values(relocs)

    def own(name: str) -> bool:
        return name.startswith((f"func_{tag}_", f"D_{tag}_"))

    def strip(name: str) -> str:
        return name.replace(f"_{tag}_", "_", 1)

    def home_of(m: re.Match):
        return int(m.group(3)) if m.group(3) else "boot"

    def mark(name: str) -> str:
        return re.sub(r"^(func|D)_", rf"\1_{dead}_", name)

    def put(name: str, new: str, why: str) -> None:
        names[name] = new
        how[name] = why
        evidence[why] += 1

    # Functions: the release's catalogue places each by its PAL v2.00 name.
    for r in rows:
        name = r["name"]
        if own(name):
            put(name, strip(name), "function: the release's own")
            continue
        m = NAME.fullmatch(name)
        if m is None:
            continue
        home, stated = home_of(m), int(m.group(4), 16)
        mine = sorted(a for p, a in r["places"] if p == home)
        theirs = sorted(a for p, a in primary.get(name, {}).get("places", []) if p == home)
        why = "function: carried (same code)" if r["same"] else "function: carried (the release's own C for it)"
        if mine:
            # The k-th place of PAL v2.00's in that program is the k-th here (version_check.py's table);
            # a name stated away from its place keeps the distance.
            k = theirs.index(stated) if stated in theirs else 0
            base = theirs[k] if theirs else stated
            put(name, core("func", m.group(3) and int(m.group(3)), mine[min(k, len(mine) - 1)] + stated - base), why)
        elif r["places"]:
            # Here only in other programs (an executable function only the levels hold): a function of
            # the first of them, as release.build_rac2() names one.
            level, address = next((p, a) for p, a in sorted(r["places"], key=lambda p: (p[0] == "boot", p)) if p != "boot")
            put(name, core("func", level, address), "function: only in other programs here")
    vmap = json.loads(versionmap.read_text()) if versionmap else None
    between = None
    if versionmap:
        sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
        from translator.catalogue.versionmap import Map
        between = Map(versionmap)
    # PAL v2.00's functions the release does not have: what the release's check placed for the name
    # (a relocation to it, through its counterpart here), else marked.
    absent, gone = set(), set()
    r_at = {}
    for r in rows:
        for p in r["places"]:
            r_at.setdefault(p, r)
    for name in primary:
        if name in names or not (m := NAME.fullmatch(name)):
            continue
        absent.add(name)
        home = "boot" if m.group(3) is None else f"{int(m.group(3)):02d}"
        value = r_values.get(home, {}).get(name)
        if value is None and home == "boot":
            # Reached only from the levels' checked C (a callback a level's code stores): the
            # executable's function whose copy in that level its relocations reached.
            for p in sorted(x for x in r_values if x != "boot"):
                v = r_values[p].get(name)
                row = r_at.get((int(p), v)) if v is not None else None
                if v is not None and v < MAIN_SEGMENT:
                    value = v
                elif row is not None:
                    value = next((a for q, a in row["places"] if q == "boot"), None)
                if value is not None:
                    break
        if value is None and between is not None:
            # No relocation of the release's checked C reaches it: versionmap's pair of the same
            # instructions, where the release's catalogue counts them under another copy (below).
            hit = between.function(int(m.group(4), 16), "boot" if home == "boot" else f"level:{home}")
            if hit is not None and hit[1] == "same":
                cand = r_at.get((home if home == "boot" else int(home), hit[0]))
                if cand is not None and cand["fp"] == primary[name]["fp"]:
                    value = hit[0]
        at = r_at.get((home if home == "boot" else int(home), value)) if value is not None else None
        if at is not None and at["fp"] == primary[name]["fp"]:
            # The same code here, which the release's catalogue counts under another copy's name
            # (an executable function and its level copies folded into one row): its own function.
            put(name, core("func", m.group(3) and int(m.group(3)), value),
                "function: carried (same code; the release's catalogue names it by another copy)")
        elif value is not None:
            # The release has the code PAL v2.00's C calls by this name elsewhere (its own function,
            # or one it changed): the calls go there, spelled FUN_, as hostgen reads another name
            # of a function; PAL v2.00's definition is not the release's (Release.splice drops it).
            new = core("func", m.group(3) and int(m.group(3)), value)
            put(name, "FUN" + new[4:], "function: the release's check (its counterpart here)")
            gone.add(name)
        else:
            put(name, mark(name), "function: not in the release (marked)")

    def mapped(program: str, address: int, kind: str) -> int | None:
        if vmap is None:
            return None
        key = "boot" if program == "boot" else f"level:{program}"
        if kind == "D":
            hit = vmap["programs"].get(key, {}).get("data", {}).get(f"{address:08X}")
            if isinstance(hit, list):
                hit = hit[0] if len(hit) > 1 and hit[1] == "exact" else None
            return int(hit, 16) if isinstance(hit, str) else None
        hit = vmap["programs"].get(key, {}).get("functions", {}).get(f"{address:08X}")
        return int(hit[0], 16) if hit and hit[1] == "same" else None

    # Every other address name the C uses or the check placed: globals, entries inside functions,
    # the release's own data (D_E1_...): the check's value, else versionmap's exact pair.
    def paired_values(program: str) -> set[int]:
        if vmap is None:
            return set()
        data = vmap["programs"].get("boot" if program == "boot" else f"level:{program}", {}).get("data", {})
        return {int(v, 16) for v in data.values() if isinstance(v, str)}

    # The addresses only level programs have a function at -> the first of those levels.
    in_boot = {a for r in rows for p, a in r["places"] if p == "boot"}
    only_in_levels: dict[int, int] = {}
    for p, a in sorted((p, a) for r in rows for p, a in r["places"] if p != "boot"):
        if a not in in_boot:
            only_in_levels.setdefault(a, int(p))

    data_paired_to: dict[str, set[int]] = {}
    cores: set[str] = set()
    for values in r_values.values():
        cores.update(values)
    cores.update(uses)
    for sym in sorted(cores - set(names)):
        m = NAME.fullmatch(sym)
        if m is None:
            continue
        kind, tagged = m.group(1), m.group(2)
        what = "function" if kind == "func" else "global"
        if tagged == tag:
            own_name = strip(sym)
            if kind == "func" and m.group(3) is None and (at := only_in_levels.get(int(m.group(4), 16))) is not None:
                # The C states only an address, and that is a level's code: as the executable's, it
                # would name a function the executable does not have.
                own_name = core("func", at, int(m.group(4), 16))
            put(sym, own_name, f"{what}: the release's own")
            continue
        if tagged:
            continue
        level, address = (int(m.group(3)) if m.group(3) else None), int(m.group(4), 16)
        home = f"{level:02d}" if level is not None else "boot"
        value, why, at = r_values.get(home, {}).get(sym), f"{what}: the release's check", level
        if value is not None and kind == "D" and (pair := mapped(home, address, "D")) not in (None, value) \
                and value in data_paired_to.setdefault(home, paired_values(home)):
            # The check reached this name through a symbol rac1-decomp names wrongly: the value is
            # versionmap's pair of another address, and the same instruction pairs this one elsewhere.
            value, why = pair, f"{what}: versionmap (exact; the check had another datum's address)"
        if value is None and (value := mapped(home, address, "D" if kind == "D" else "func")) is not None:
            why = f"{what}: versionmap ({'exact' if kind == 'D' else 'same'})"
        if value is None:
            # Used only where another program's check placed it (a level's C naming the executable's).
            for program in sorted(p for p in r_values if p != "boot"):
                if sym in r_values[program] and (level is not None or r_values[program][sym] < 0x15F000):
                    value, why = r_values[program][sym], f"{what}: the release's check (a level's)"
                    break
        if value is None and kind == "D" and between is not None:
            # Between two neighbours that moved alike (versionmap's `between`): inferred, listed.
            hit = between.data(address, "boot" if home == "boot" else f"level:{home}")
            if hit is not None and hit[1] == "between":
                value, why = hit[0], "global: versionmap (between)"
        if value is None:
            put(sym, mark(sym), f"{what}: no value (marked)")
            continue
        put(sym, core(kind, at, value), why)
    # The release's own datum that a PAL v2.00 name reaches too (the release's own C names it D_E1_...,
    # the shared C by PAL v2.00's name): one datum, two declarations that may differ in type, so the
    # release's own takes a spelling of its own of the same address (D_..._E1, a view hostgen reads
    # at that address).
    taken = Counter(v for k, v in names.items() if not own(k))
    for k, v in list(names.items()):
        if own(k) and k.startswith("D_") and taken[v]:
            names[k] = f"{v}_{tag}"
            evidence["global: the release's own, spelled apart from a PAL v2.00 name of it"] += 1
    return {"names": dict(sorted((k, v) for k, v in names.items() if k != v)), "evidence": dict(sorted(evidence.items())),
            "how": how, "absent": absent, "gone": sorted(gone), "rows": rows, "primary": primary, "r_values": r_values}


def catalogue_hooks(source: Path, version: str, hooks) -> dict[str, str]:
    """The level hooks the release's catalogue has, each by the name the catalogue alone gives it
    (as build_rac2 without pair_stubs): what the release's own C, built against that catalogue,
    calls it. Needs no disc; a hook the catalogue lacks is named by the release's build (left out)."""
    us_entry = {n: a for n, a, _ in read_boot(source / RAC2_RELEASES["us"]["config"] / "boot/functions.tsv")}
    r_boot = {n: a for n, a, _ in read_boot(source / RAC2_RELEASES[version]["config"] / "boot/functions.tsv")}
    # As build_rac2 carries a function of the same code (a twin entered away from its name too).
    return {h: core("func", None, r_boot[h] + int(h[-8:], 16) - us_entry[h])
            for h in hooks if h in r_boot and h in us_entry and NAME.fullmatch(h)}


def aliases_of(readable: dict[str, str], hooks) -> dict[str, list[str]]:
    """Each hook's readable names (stub_empty_17 for func_0026F790)."""
    out: dict[str, list[str]] = {}
    for word, name in sorted(readable.items()):
        if name in hooks:
            out.setdefault(name, []).append(word)
    return out


def hook_words(text: str, hooks: dict[str, str], aliases: dict[str, list[str]], release: Release) -> dict[str, str]:
    """The words of the release's own C (TEXT) that name a level hook the table pairs elsewhere
    (pair_stubs), each with the name its catalogue gives it (HOOKS: catalogue_hooks)."""
    out = {}
    for hook, old in hooks.items():
        if old == release.name(hook):
            continue
        # By its address name, or by a readable one (stub_empty_17 for func_0026F790).
        for word in (hook, *aliases.get(hook, ())):
            if names_word(text, word, address=word == hook):
                out[word] = old
    return out


def gone_words(text: str, values: dict[str, dict[str, int]], readable: dict[str, str], release: Release,
               row_at) -> dict[str, str]:
    """The words of the release's own C (TEXT) that name a primary function the release has no
    row for (the table's func_V1_...), by its address name or a readable one, each with the
    release's function the release's build linked the name to: the catalogue's row at the value
    the build gave the name (VALUES: program -> name -> value; ROW_AT(program, value): the row
    there, or None). A shared file can be in several programs, so every program's row must be the
    same function; where they differ the word stays. PAL's Maktar code calls
    module_l00_call_handler_2 (func_L00_0030CF60), which PAL has as func_PAL_0029C7F0: without
    this the port called an empty body."""
    out = {}
    for word in sorted(set(re.findall(r"(?<![\w])[A-Za-z_]\w*(?![\w])", text))):
        name = readable.get(word, word)
        if not name.startswith("func_") or NAME.fullmatch(name) is None:
            continue
        if "_V1_" not in release.name(name):
            continue
        found = {release.name(row) for program, vals in values.items()
                 if name in vals and (row := row_at(program, vals[name])) is not None}
        if len(found) == 1:
            new = found.pop()
            if "_V1_" not in new and new != word:
                out[word] = new
    return out


# A function the C declares by a name of its own, with no label (no __asm__("func_...")).
DECLARED_ONLY = re.compile(r"\bextern\b[^;(]*?(?<![\w])([A-Za-z_]\w*)\s*\(([^;]*)\)\s*;")
# A C body's name.
BODY_NAME = re.compile(r"^[A-Za-z_][\w \*]*?\b(\w+)\s*\([^;{]*\)\s*\{", re.M)
# The C library's, which the host provides.
C_LIBRARY = {"memcpy", "memset", "memmove", "memcmp", "strlen", "strcpy", "strncpy", "strcmp", "strncmp",
             "strcat", "sprintf", "snprintf", "printf", "sqrtf", "sinf", "cosf", "atan2f", "fabsf", "abs"}


def link_only_words(text: str, values: dict[str, dict[str, int]], readable: dict[str, str], release: Release,
                    row_at, defined_anywhere: set[str]) -> dict[str, str]:
    """The functions the release's own C (TEXT) declares by a name no C defines and no catalogue
    has, which only the release's build linked to an address (PAL's Dobbo Orbit hero calls PH_G1,
    a copy of func_002836E0 at 0x002F5100): each with the release's function there, as gone_words
    finds it. Without this the port called an empty body that returns 0."""
    out = {}
    for m in DECLARED_ONLY.finditer(text):
        word = m.group(1)
        if "__asm__" in m.group(2) or "MACRO_ADDR" in m.group(2) or word in readable or word in C_LIBRARY \
                or word in defined_anywhere or NAME.fullmatch(word) is not None \
                or re.match(r"(?:F[0-9a-f]{8}_|ref_|r1_|func_|FUN_|D_)", word):
            continue
        found = {release.name(row) for program, vals in values.items()
                 if word in vals and (row := row_at(program, vals[word])) is not None}
        if len(found) == 1:
            new = found.pop()
            if "_V1_" not in new and new != word:
                out[word] = new
    return out


def names_word(text: str, word: str, address: bool) -> bool:
    """Whether TEXT has WORD: an address name (func_0026F790) as ANY reads one, so a suffix after
    an underscore is another name's; a readable one (stub_empty_17) whole."""
    tail = "0-9A-Za-z" if address else r"\w"
    return re.search(rf"(?<![\w]){re.escape(word)}(?![{tail}])", text) is not None


def units(source: Path, version: str, release: Release, parts: dict, sources: list[str],
          readable: dict[str, str] | None = None) -> tuple[dict, Counter, dict]:
    """Each file's short names in the release's names: the function at the value that level's
    build gave the name (the release's, else the primary's renamed); and the primary's definitions
    the release leaves out (name -> the files that define it)."""
    evidence: Counter = Counter()

    def at(rows_levels, boot_rows, level: int, address: int) -> str | None:
        for name, _, _, places in rows_levels:
            if (level, address) in places:
                return name
        for name, a, _ in boot_rows:
            if a == address:
                return name
        return None
    r_at = {}
    for name, _, _, places in parts["r_levels"]:
        for p in places:
            r_at.setdefault(p, name)
    us_at = {}
    for name, _, _, places in parts["us_levels"]:
        for p in places:
            us_at.setdefault(p, name)
    hook_aliases = aliases_of(readable or {}, parts.get("catalogue_hooks", {}))
    r_exe = {a: n for n, a, _ in parts["r_boot"]}
    r_place_of = {}
    for (l, a), n in r_at.items():
        r_place_of.setdefault((l, release.name(n)), a)
    r_exe_names = {release.name(n): a for n, a, _ in parts["r_boot"]}
    us_exe = {a: n for n, a, _ in parts["us_boot"]}

    def row_at(program: str, value: int) -> str | None:
        # The release's catalogue row at a value of a program: a level's place, else the executable's.
        return (None if program == "boot" else r_at.get((int(program), value))) or r_exe.get(value)
    out: dict[str, dict[str, str]] = {}
    gone_in: dict[str, list[str]] = {}
    defined_anywhere = {name for d in sources for path in (source / d).rglob("*.c")
                        for name in BODY_NAME.findall(path.read_text(errors="replace"))}
    for d in sources:
        for path in sorted((source / d).rglob("*.c")):
            rel = path.relative_to(source).as_posix()
            unit_level = UNIT_LEVEL.search(rel)
            level = f"{int(unit_level.group(1)):02d}" if unit_level else "boot"
            mine = rel.startswith(f"src/{version}/")
            text = path.read_text(errors="replace")
            defined = defined_kinds(text, readable or {}) if not mine else {}
            # A shared definition (C, or its assembly's marker) the release's build did not link into
            # any of its programs: not the release's code (a function it does not have, or changed:
            # its own C in src/<version>/ is), so it is left out here (Release.splice), as rac1's
            # releases leave theirs out. What the build placed is the release, byte for byte.
            for name, how in defined.items():
                # C the build did not place; or the assembly of a function the release's catalogue
                # does not have (assembly the release has stays: the port's hand C stands in).
                if name in parts.get("hooks", {}) and how == "c":
                    # A level hook its callers pair with one of the release's (pair_stubs): an empty
                    # body as at every hook place, where the catalogue, by order, has another hook.
                    continue
                if name not in parts["placed"] if how == "c" else name in parts["absent"]:
                    gone_in.setdefault(name, []).append(rel)
                    evidence["function: a shared definition the release's build did not place (gone)"] += 1
            if mine:
                # The release's own C was built against its catalogue: a v1.01 hook name there is the
                # hook its catalogue gave the name (PAL's func_PAL_00310BE8 calls func_0026F770 at
                # 0x0026F5D8), which pair_stubs pairs with another of v1.01's: the name the table
                # gives it without the pairing.
                for word, old in hook_words(text, parts.get("catalogue_hooks", {}), hook_aliases, release).items():
                    out.setdefault(rel, {})[word] = old
                    evidence["function: a hook named as the release's catalogue does"] += 1
                # A v1.01 function the release has no row for, which that C still calls by v1.01's
                # name or a readable one: the function the release's build linked the call to.
                for word, new in gone_words(text, parts["r_values"], readable or {}, release, row_at).items():
                    if word not in out.get(rel, {}):
                        out.setdefault(rel, {})[word] = new
                        evidence["function: one the release lacks, where its build linked the release's own C"] += 1
                for word, new in link_only_words(text, parts["r_values"], readable or {}, release, row_at,
                                                 defined_anywhere).items():
                    if word not in out.get(rel, {}):
                        out.setdefault(rel, {})[word] = new
                        evidence["function: one only the release's build gave an address, by a name of its own C"] += 1
            else:
                # The same for the primary's C: a call to a v1.01 function the release has no row
                # for goes where the release's build linked it, not to an empty func_V1_ body. PAL's
                # ResetGornStageCounters calls table_reset_working_values, which PAL has as
                # func_PAL_L05_0037FEB0: the port called an empty body and the Nuke was not refilled.
                # A word the file defines stays (its definition is the release's or left out).
                for word, new in gone_words(text, parts["r_values"], readable or {}, release, row_at).items():
                    if (readable or {}).get(word, word) in defined or word in out.get(rel, {}):
                        continue
                    out.setdefault(rel, {})[word] = new
                    evidence["function: one the release lacks, where its build linked the primary's C"] += 1
            if unit_level is None:
                continue
            found = {m.group(0) for m in SHORT.finditer(text)}
            found |= set(re.findall(r"(?<![\w])func_80[0-9A-F]{6}(?![0-9A-Za-z_])", text))
            lv = int(level)
            for short in sorted(found):
                # The same spelling at the release's address of that function in this level's program,
                # so hostgen reads it as it reads v1.01's (hostgen.json "level_short_names").
                value = parts["r_values"].get(level, {}).get(short)
                how = "short name: the release's build"
                if value is None and not mine:
                    old = parts["us_values"].get(level, {}).get(short)
                    name = (us_at.get((lv, old)) or us_exe.get(old)) if old is not None else None
                    renamed = release.name(name) if name else None
                    value = r_place_of.get((lv, renamed)) if renamed else None
                    if value is None and renamed and renamed in r_exe_names and old is not None and old < 0x1000000:
                        value = r_exe_names[renamed]
                    how = "short name: v1.01's build, the same function's place here"
                if value is None or value >= 0x1000000:
                    evidence["short name: left as it is"] += 1
                    continue
                new = f"func_80{value:06X}" if short.startswith("func_80") and len(short) == 13 else f"func_{value:06X}"
                evidence[how] += 1
                if new != short:
                    out.setdefault(rel, {})[short] = new
    return out, evidence, gone_in


def derived_values(parts: dict, release: Release, level_base: int, primary: dict | None = None,
                   versionmap: Path | None = None) -> dict:
    """The derived table (derived.py's form) in the release's names: every value the release's build
    gave, the executable's as values, a level's where it moved."""
    values = {release.name(k): v for k, v in parts["r_values"].get("boot", {}).items()}
    # A hook's value in the release's build is where its catalogue put the name, not the hook's.
    for hook, address in parts.get("hooks", {}).items():
        values[release.name(hook)] = address
    for k, v in parts["plain"].items():
        values.setdefault(k, v)
    # A named global only levels' C uses (g_pHeroMoby): one value in every level below the levels'
    # programs is the executable's datum.
    seen: dict[str, set[int]] = {}
    for program, vals in parts["r_values"].items():
        if program != "boot":
            for k, v in vals.items():
                if NAME.match(k) is None and not k.startswith(("ref_", "r1_", "func_", "FUN_")) \
                        and not re.match(r"F[0-9a-f]{8}_", k):
                    seen.setdefault(k, set()).add(v)
    for k, vs in seen.items():
        if k not in values and len(vs) == 1 and next(iter(vs)) < level_base:
            values[k] = next(iter(vs))
    levels: dict[str, list] = {}
    level_data: dict[str, dict[str, str]] = {}
    for program, vals in sorted(parts["r_values"].items()):
        if program == "boot":
            continue
        lv = int(program)
        moved = {}
        for k, v in vals.items():
            name = release.name(k)
            if name.startswith(("ref_", "r1_func_")) or re.fullmatch(r"F[0-9a-f]{8}_(?:FUN|func)_[0-9A-F]{8}", name):
                if name not in values:
                    own = re.match(r"(?:ref|r1_func)_L(\d\d)_", name)
                    if name not in levels or (own is not None and int(own.group(1)) == lv):
                        levels[name] = [lv, f"{v:#010x}"]
                    if name.startswith("ref_"):
                        # A derived datum each level's build places on its own (ref_L00_00410D20_01, a particle
                        # table: 0x00257960 in a release's level 1, 0x0025AF70 in its level 3): each level's own
                        # value, which a function shared by the levels reads there (lower.py, level_data).
                        moved[name] = f"{v:#010x}"
                continue
            m = NAME.match(name)
            if m and m.group(1) == "D":
                stated = int(m.group(4), 16)
                if v != stated or (m.group(0) == name and stated >= level_base and name not in values):
                    moved[name] = f"{v:#010x}"
            elif name.startswith(("D_", "r1_D_")) or (m is None and not name.startswith(("func_", "FUN_"))):
                if name in values and int(values[name]) != v:
                    moved[name] = f"{v:#010x}"
                elif name not in values and not name.startswith(("func_", "FUN_")):
                    moved[name] = f"{v:#010x}"
        if moved:
            level_data[str(lv)] = dict(sorted(moved.items()))
    # A level's derived datum the release's build placed nowhere (its own copy of the function spells it
    # otherwise): the primary's address of it (PRIMARY, the primary release's derived table) where versionmap pairs
    # it, by the same instruction or between two neighbours that moved alike.
    if primary and versionmap:
        for name, (lv, at) in sorted(primary.get("levels", {}).items()):
            if not name.startswith("ref_") or name in levels or name in values:
                continue
            address = int(str(at), 16)
            hit = _between(versionmap).data(address, f"level:{int(lv):02d}")
            if hit is not None and hit[1] in ("exact", "between"):
                levels[name] = [int(lv), f"{hit[0]:#010x}"]
    return {"values": {k: f"{v:#010x}" for k, v in sorted(values.items())},
            "levels": dict(sorted(levels.items())), "level_data": level_data}


def check_gone(source: Path, table: dict, readable: dict[str, str], sources: list[str],
               version: str) -> list[str]:
    """The table's left-out definitions against the decompilation, without a disc: each "gone_in"
    file still defines its function, and the shared C defines no other function the release does
    not have ("absent") but gives a place. A rename or a move in the decompilation shows here."""
    placed = set(table.get("placed", []))
    absent = set(table.get("absent", []))
    hooks = set(table.get("hooks", []))
    if not placed:
        return []
    gone_in = table.get("gone_in", {})
    expected = {(rel, name) for name, rels in gone_in.items() for rel in rels}
    found = set()
    for d in sources:
        for path in sorted((source / d).rglob("*.c")):
            rel = path.relative_to(source).as_posix()
            if rel.startswith(f"src/{version}/"):
                continue
            for name, how in defined_kinds(path.read_text(errors="replace"), readable).items():
                if name in hooks and how == "c":
                    continue
                if name not in placed if how == "c" else name in absent:
                    found.add((rel, name))
    out = [f"{rel}: defines {name}, which the release's build did not place, but the table does not leave it out"
           for rel, name in sorted(found - expected)]
    out += [f"{rel}: the table leaves out {name}, which this file no longer defines"
            for rel, name in sorted(expected - found)]
    return out


def used_tokens(source: Path, sources: list[str], skip: list[str] = (),
                readable: dict[str, str] | None = None) -> Counter:
    """How often each identifier is used in the decompilation's sources."""
    out: Counter = Counter()
    word = re.compile(r"(?<![\w])[A-Za-z_]\w*")
    for d in sources:
        for p in (source / d).rglob("*"):
            rel = p.relative_to(source).as_posix()
            if any(rel == s or rel.startswith(s.rstrip("/") + "/") for s in skip):
                continue
            if p.suffix in (".c", ".h") and p.is_file():
                text = p.read_text(errors="replace")
                out.update(m.group(0) for m in NAME.finditer(text))
                if readable:
                    # A readable name is a use of its address name (names.h).
                    out.update(readable[w] for w in word.findall(text) if w in readable)
    return out


def main(argv: list[str] | None = None) -> int:
    """Run the build or name command and return the exit code."""
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build", help="write the release's table from a built decompilation")
    b.add_argument("--game", type=Path, required=True, help="the release's hostgen.json")
    b.add_argument("--source", type=Path, required=True,
                   help="the decompilation, built for v1.01 and for the release (build/, build/<version>/)")
    b.add_argument("--map", type=Path, help="versionmap.py's map from v1.01 to the release (globals no placed C uses)")
    b.add_argument("--relocs", type=Path,
                   help="Ratchet & Clank: version_relocs.py's output for the release (what its check proved)")
    n = sub.add_parser("name", help="print names in the release's names")
    n.add_argument("--game", type=Path, required=True)
    n.add_argument("names", nargs="+")
    args = ap.parse_args(argv)
    cfg = json.loads(args.game.read_text())
    table_path = args.game.parent / cfg["release"]["table"]
    if args.cmd == "name":
        r = Release.load(table_path)
        for x in args.names:
            print(x, r.name(x))
        return 0
    if cfg["release"]["version"] in RAC1_RELEASES and args.relocs is None:
        ap.error("a Ratchet & Clank release needs --relocs (version_relocs.py's output)")
    # The table goes by the files' addresses, as hostgen does.
    with decomp_view.address_view(args.source.resolve(), cfg.get("game", "")) as source:
        write_table(args, cfg, table_path, source)
    return 0


def write_table(args: argparse.Namespace, cfg: dict, table_path: Path, source: Path) -> None:
    """The build command: the release's table from the decompilation at SOURCE."""
    version = cfg["release"]["version"]
    roots = sorted(set(cfg.get("sources", ["src"]) + cfg.get("includes", ["include"]) + ["nonmatching"]))
    readable = primary_aliases(source, cfg)
    # What hostgen leaves out (other releases' code; rac1's src/data, read from the disc) is no use.
    uses = used_tokens(source, roots, cfg.get("skip", []), readable=None if version in RAC1_RELEASES else readable)
    if version in RAC1_RELEASES:
        # The release's own definitions are its C too (hostgen splices them in: "release" "splice").
        uses.update(used_tokens(source, cfg["release"]["splice"]))
        parts = build_rac1(source, version, args.relocs.resolve(), args.map, uses)
        release = Release({"names": parts["names"]})
        unit_names, unit_evidence, gone_in = {}, Counter(), {}
        derived = {"values": {}, "levels": {}, "level_data": {}}
        DEAD_NOW = RAC1_RELEASES[version]["dead"]
        source_note = {"commit": None, "version": version, "table": "version_relocs.py (rac1-decomp's tools/version_check.py)"}
    else:
        parts = build_rac2(source, version, args.map, uses)
        if parts["hooks"]:
            # What the catalogues alone name each hook, for the release's own C (units).
            unpaired = build_rac2(source, version, args.map, uses, pair_hooks=False)["names"]
            parts["catalogue_hooks"] = {h: unpaired.get(h, h) for h in parts["hooks"]}
        release = Release({"names": parts["names"]})
        release.readable = readable
        unit_names, unit_evidence, gone_in = units(source, version, release, parts, cfg.get("sources", ["src"]), readable)
        release.units = unit_names
        primary_table = args.game.parent.parent / FACTS[version]["primary"] / "tables" / "derived_names.json"
        derived = derived_values(parts, release, RAC2_RELEASES[version]["level_base"],
                                 json.loads(primary_table.read_text()) if primary_table.is_file() else None,
                                 args.map)
        # Another spelling of a name (F<hash>_FUN_<address>, F<hash>_D_<address>) that no C the release's
        # build placed uses has no value of its own: the release's address of that name, never the primary's.
        if cfg.get("derived"):
            for name in derived_mod.used_names(source, cfg) - set(derived["values"]) - set(derived["levels"]):
                m = re.fullmatch(r"F[0-9a-f]{8}_(FUN|D)_([0-9A-F]{8})", name)
                new = release.name(f"{'func' if m.group(1) == 'FUN' else 'D'}_{m.group(2)}") if m else ""
                if re.fullmatch(r"(?:func|FUN|D)_[0-9A-F]{8}", new):
                    derived["values"][name] = f"{int(new[-8:], 16):#010x}"
            derived["values"] = dict(sorted(derived["values"].items()))
        DEAD_NOW = DEAD
        source_note = {"commit": None, "version": version, "table": f"{RAC2_RELEASES[version]['build']}/*/placed.json"}
    try:
        commit = subprocess.run(["git", "rev-parse", "HEAD"], cwd=source, capture_output=True, text=True,
                                timeout=15).stdout.strip() or None
    except (OSError, subprocess.TimeoutExpired):
        commit = None
    # The decompilation's candidates (C for functions it has as assembly) for functions this release
    # does not have, or that name what it does not: the release's assembly is translated instead.
    left_out = {}
    table_path_c = source / cfg.get("candidates", "nonmatching/functional.tsv")
    if table_path_c.is_file():
        for line in table_path_c.read_text().splitlines():
            if not line.strip() or line.startswith("#"):
                continue
            cname, _, crel = line.partition("\t")
            cname, cpath = cname.strip(), source / crel.strip()
            if f"_{DEAD_NOW}_" in release.name(cname) or cname in gone_in:
                left_out[cname] = "not in this release"
                continue
            if cpath.is_file():
                from translator.csource import prep
                text = release.text(prep.unalias(cpath.read_text(errors="replace"), readable))
                # In its code: a comment naming rac1's address of the same routine is no use of it.
                code = re.sub(r"/\*.*?\*/|//[^\n]*", " ", text, flags=re.S)
                marked = sorted(set(re.findall(rf"\b(?:func|D)_{DEAD_NOW}_\w+", code)))
                if marked:
                    left_out[cname] = f"names what this release does not have ({', '.join(marked[:3])})"
    unresolved = sorted({release.name(t) for t in uses if t.startswith(("D_", "func_"))
                         and f"_{DEAD_NOW}_" in release.name(t) and uses[t]})
    table = {
        "about": "The release view of the decompilation: each v1.01 address name and the release's name for it, "
                 "and the values the release's build derived, in those names. Written by "
                 "port/trespasser/translator/catalogue/release.py build; do not edit.",
        "source": {**source_note, "commit": commit},
        "evidence": {**parts["evidence"], **dict(sorted(unit_evidence.items()))},
        "names": parts["names"],
        "units": unit_names,
        **derived,
        # The derived names the C uses that this release's build gave no value (their C is v1.01's
        # only, or left as assembly here): derived.py's check tells them from a stale table.
        "unresolved": (sorted(derived_mod.used_names(source, cfg) - set(derived["values"]) - set(derived["levels"]))
                       if cfg.get("derived") else []),
        "candidates_left_out": dict(sorted(left_out.items())),
        "marked_in_use": unresolved,
    }
    if parts.get("placed"):
        # The functions the release's build linked, and those its catalogue does not have
        # (check_gone reads them).
        table["placed"] = sorted(parts["placed"])
        table["absent"] = sorted(parts["absent"])
        # Where the build places the copies its catalogue folds away (release_carry's split places).
        table["folded_places"] = folded_places(source / RAC2_RELEASES[version]["build"], parts["us_levels"], parts["r_levels"])
        # The level hooks pair_stubs paired: their empty bodies stay (units, check_gone).
        table["hooks"] = sorted(parts.get("hooks", {}))
    if gone_in:
        # Their definitions in the shared C, each left out of the file named (Release.splice).
        table["gone"] = sorted(gone_in)
        table["gone_in"] = {k: sorted(v) for k, v in sorted(gone_in.items())}
    if parts.get("gone"):
        # PAL v2.00's definitions the release has no function for (another of its own is called).
        table["gone"] = parts["gone"]
    if parts.get("how"):
        # How each name rests (Ratchet & Clank's releases: release_rac1.py lists what is inferred).
        table["how"] = {k: v for k, v in sorted(parts["how"].items()) if parts["names"].get(k, k) != k
                        or not v.startswith("function: carried (same code)")}
    table_path.write_text(json.dumps(table, indent=1) + "\n")
    print(f"release: {table_path}: {len(table['names'])} names, {len(unit_names)} files with short names, "
          f"{len(table['values'])} values; {len(unresolved)} marked names the C uses")
    for k, v in table["evidence"].items():
        print(f"  {k}: {v}")


if __name__ == "__main__":
    sys.exit(main())
