#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Writes docs/MP_NAMES.md: every game function and global the multiplayer port names by address.

The multiplayer port (host/mp_*.c, mp/libraries.tsv, mp/hostgen.json, mp/fixes.py, mp/maps.py,
mp/wide.json and the NTSC-U port's mp/) refers to Up Your Arsenal's multiplayer executable
(I5BOOTN.ELF) and its level programs by PAL address. This tool collects each reference, looks the
address up in rac3-decomp (the matched C), and writes one table row per function or global: its
PAL and NTSC-U addresses, the name rac3-decomp gives it, the decomp file that holds its C, the
port files and lines that use it, how the port uses it, and what it does.

The purposes come from rac3-decomp's config/names.tsv where it names the symbol, from the port's
own library rows and comments where they say it, and from NOTES below, read from the decomp's C.

    python3 port/game/rac3-pal/mp/names.py --source /path/to/rac3-decomp [--check] [--lookup SYMBOL]

--source defaults to games/rac3/decomp. --check fails if docs/MP_NAMES.md is not what the tool
writes. --lookup prints one symbol's row (a PAL address or name) without writing anything.
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from collections import defaultdict
from collections.abc import Iterator
from contextlib import contextmanager
from dataclasses import dataclass, field
from pathlib import Path

HERE = Path(__file__).resolve().parent
PAL = HERE.parent
ROOT = HERE.parents[3]
DOC = PAL / "docs/MP_NAMES.md"
NTSC = PAL.parent / "rac3-ntsc"
PAIRS = NTSC / "release/mp_pairs.json"

sys.path.insert(0, str(ROOT / "port/tools/hostgen"))
from decomp_view import address_paths, address_view  # noqa: E402
from release_carry_rac3 import MpNames, Names  # noqa: E402

# The port files that refer to the game by address (each path is under port/game/rac3-pal).
HOST_GLOBS = ("host/mp_*.c", "host/mp_*.h")
DATA_FILES = ("mp/fixes.py", "mp/maps.py", "mp/wide.py", "mp/libraries.tsv", "mp/hostgen.json",
              "mp/wide.json")
LEVELS = range(39, 54)
MP_PROGRAMS_LOW = 0x00241A00  # host/mp.c, where the lobby replaces the core's front end

FUNC_RE = re.compile(r"\b(?:mp_)?func_(?:L(\d\d)_)?([0-9A-F]{8})\b")
DATA_RE = re.compile(r"\bD_(?:L(\d\d)_)?([0-9A-F]{8})\b")
SHORT_RE = re.compile(r"\bL(39|4\d|5[0-3])_([0-9A-F]{8})\b")
ADDR_RE = re.compile(r"\b0x(00[0-9A-Fa-f]{6})u?\b")
ADDR8_RE = re.compile(r"\b([0-9A-F]{8})\b")


@dataclass
class Decomp:
    """What rac3-decomp knows: its names, catalogue, and where each function's C lives."""

    root: Path  # decomp_view's address view of the checkout
    named: dict[str, str] = field(default_factory=dict)  # a file's path there -> its path in the checkout
    names: dict[str, tuple[str, str, str]] = field(default_factory=dict)  # symbol -> (name, tier, evidence)
    mp_names: set[str] = field(default_factory=set)  # keys explicitly assigned to mp_core
    rows: dict[str, dict[int, str]] = field(default_factory=dict)  # catalogue row -> {level: place}
    row_kind: dict[str, str] = field(default_factory=dict)
    by_place: dict[tuple[int, str], str] = field(default_factory=dict)  # (level, place) -> row
    files: dict[tuple[str, str], str] = field(default_factory=dict)  # (program, symbol) -> file
    mp_starts: list[int] = field(default_factory=list)  # the multiplayer executable's functions
    l39_starts: list[int] = field(default_factory=list)  # level 39's places in the catalogue
    mp_size: dict[int, int] = field(default_factory=dict)
    ntsc: dict[str, str] = field(default_factory=dict)  # PAL core or level 39 key -> NTSC-U place
    assembly: set[str] = field(default_factory=set)
    data: set[int] = field(default_factory=set)  # the executable's globals the decomp knows

    def text(self, rel: str) -> str:
        """Read markers, bodies and linker assignments with the same keys as hostgen."""
        return (self.root / rel).read_text(errors="replace")

    def named_file(self, r: "Row") -> str:
        """Where the checkout has the C a row's function is in, below src/."""
        return self.named.get(f"src/{r.decomp_file}", f"src/{r.decomp_file}").removeprefix("src/")

    @classmethod
    def load(cls, root: Path, named: dict[str, str]) -> "Decomp":
        d = cls(root, named)
        for line in (root / "config/names.tsv").read_text().splitlines():
            cols = line.split("\t")
            if line.startswith("#") or cols[0] == "symbol" or len(cols) < 5:
                continue
            program = cols[6] if len(cols) > 6 else ""
            if program == "mp_core":
                d.mp_names.add(cols[0])
            elif program or cols[0] in d.mp_names:
                continue
            d.names[cols[0]] = (cols[1], cols[2], cols[4])
        for line in (root / "config/levels/functions.tsv").read_text().splitlines():
            cols = line.split("\t")
            if line.startswith("#") or len(cols) < 7:
                continue
            places = {}
            for item in cols[6].split(","):
                level, _, place = item.partition(":")
                if place and level.isdigit():
                    places.setdefault(int(level), place)
                    d.by_place.setdefault((int(level), place), cols[0])
            d.rows[cols[0]] = places
            d.row_kind[cols[0]] = cols[1]
        mark = re.compile(r"localdecomp:start (\S+)")
        for program in ("mp_core", "levels", "frontbin"):
            for path in sorted((root / "src" / program).rglob("*.c")):
                rel = path.relative_to(root).as_posix()
                for m in mark.finditer(d.text(rel)):
                    d.files[program, m.group(1)] = rel
        other: set[int] = set()
        for line in (root / "config/inventory.tsv").read_text().splitlines():
            cols = line.split("\t")
            if len(cols) < 5 or line.startswith("#"):
                continue
            if cols[0] == "mp_core" and cols[4] == "function":
                d.mp_starts.append(int(cols[2], 16))
                d.mp_size[int(cols[2], 16)] = int(cols[3])
            elif cols[0] in ("boot_elf", "frontbin", "i5bootn"):
                other.add(int(cols[2], 16))
        # Older tables have no program column. At shared addresses the name
        # could describe boot_elf, even when seen as a callee in MP code.
        for addr in other.intersection(d.mp_starts):
            key = f"func_{addr:08X}"
            if key not in d.mp_names:
                d.names.pop(key, None)
        d.mp_starts.sort()
        d.l39_starts = sorted({int(p[39], 16) for p in d.rows.values() if 39 in p})
        for line in (root / "config/us/map.tsv").read_text().splitlines():
            cols = line.split("\t")
            if line.startswith("#") or len(cols) < 8:
                continue
            key, program, _, place = cols[:4]
            if program == "mp_core":
                if place != "-":
                    d.ntsc[key] = place
                if cols[5] == "ASM_FUNC":
                    d.assembly.add(key)
            elif program == "levels" and place.startswith("39:"):
                d.ntsc[key] = place
        # A shared row can start in frontbin or another level. Use the carry's
        # actual lobby place and its disc pairs for gaps in the decomp's map.
        release = NTSC / "release"
        names = Names(root, json.loads((release / "release_names.json").read_text()),
                      json.loads((release / "release.json").read_text()))
        pairs = MpNames(root, names)
        for addr in d.l39_starts:
            key = f"func_L39_{addr:08X}"
            twin = pairs.function(key)
            if twin:
                d.ntsc[key] = "39:" + twin[-8:]
        for key, twin in pairs.functions.items():
            d.ntsc.setdefault(key, twin[-8:])
        for m in re.finditer(r"\bD_([0-9A-F]{8})\b", d.text("config/mp_core/symbol_addrs_resolved.txt")):
            d.data.add(int(m.group(1), 16))
        return d


# ---- The port's references ----


@dataclass
class Use:
    """One place in the port that refers to a symbol."""

    path: str  # relative to port/game/rac3-pal
    line: int
    how: str  # "host", "row", "root", "signature", "table" ...


@dataclass
class Row:
    """One game function or global, with everything the port and the decomp say about it."""

    key: str  # "func_0015FA00", "func_L39_0067CEA0" or "0x001A30DC"
    kind: str  # "function" or "data"
    pal: str = ""
    ntsc: str = ""
    names: list[str] = field(default_factory=list)  # the port's names (library row, #define)
    uses: list[Use] = field(default_factory=list)
    port_kind: set[str] = field(default_factory=set)  # wrap, stand-in, host, data, call, root
    library: str = ""
    notes: list[str] = field(default_factory=list)  # the port's own words
    maps: dict[int, str] = field(default_factory=dict)  # the maps' copies' places
    decomp_name: str = ""
    decomp_tier: str = ""
    decomp_evidence: str = ""
    family: str = ""
    decomp_file: str = ""
    decomp_symbol: str = ""  # marker in decomp_file, possibly a shared catalogue key
    subsystem: str = ""
    purpose: str = ""


def hexaddr(a: int) -> str:
    return f"0x{a:08X}"


def lines_of(path: Path) -> list[str]:
    return path.read_text(errors="replace").splitlines()


def mask_comments(text: str) -> list[str]:
    """Each line of C with its comments blanked (block comments may span lines)."""
    out, in_block = [], False
    for line in text.splitlines():
        buf, i = [], 0
        while i < len(line):
            if in_block:
                end = line.find("*/", i)
                if end < 0:
                    buf.append(" " * (len(line) - i))
                    i = len(line)
                else:
                    buf.append(" " * (end + 2 - i))
                    i, in_block = end + 2, False
            elif line.startswith("/*", i):
                in_block = True
            elif line.startswith("//", i):
                buf.append(" " * (len(line) - i))
                i = len(line)
            else:
                buf.append(line[i])
                i += 1
        out.append("".join(buf))
    return out


class Port:
    """Reads every port file that names the game by address."""

    def __init__(self, decomp: Decomp, pal: Path = PAL):
        self.d = decomp
        self.pal = pal
        self.rows: dict[str, Row] = {}
        self.tables: list[tuple[str, str, str, str, str]] = []
        self.programs: dict[int, dict[str, list[str]]] = {}
        self.ntsc_defs: list[tuple[str, str]] = []  # (#define name, NTSC-U address) of an #else branch
        self.mp_set = set(decomp.mp_starts)
        self.l39_set = set(decomp.l39_starts)

    # -- keys
    def func_key(self, level: int | None, addr: int) -> str | None:
        """The row key of a function symbol: maps' copies fold into level 39's place."""
        place = f"{addr:08X}"
        if level is None:
            return f"func_{place}" if addr in self.mp_set else None
        if level == 39:
            return f"func_L39_{place}" if addr in self.l39_set else None
        row = self.d.by_place.get((level, place))
        l39 = self.d.rows.get(row, {}).get(39) if row else None
        if l39 and int(l39, 16) in self.l39_set:
            r = self.rows.get(f"func_L39_{l39}")
            if r is None:
                r = self.row(f"func_L39_{l39}", "function")
            r.maps[level] = place
            return r.key
        return None

    def row(self, key: str, kind: str) -> Row:
        r = self.rows.get(key)
        if r is None:
            r = Row(key=key, kind=kind)
            if kind == "function":
                r.pal = key.replace("func_", "").replace("L39_", "39:") if "L39" in key else key[5:]
            self.rows[key] = r
        return r

    def data_row(self, addr: int, level: int | None = None) -> Row:
        key = hexaddr(addr) if level is None else f"{hexaddr(addr)}@{level}"
        r = self.rows.get(key)
        if r is None:
            r = Row(key=key, kind="data", pal=hexaddr(addr))
            r.port_kind.add("data")
            self.rows[key] = r
        return r

    # -- scanning
    def scan_host(self) -> None:
        for path in sorted(p for g in HOST_GLOBS for p in self.pal.glob(g)):
            rel = str(path.relative_to(self.pal))
            ifdef: list[str] = []
            masked = mask_comments(path.read_text(errors="replace"))
            for no, line in enumerate(lines_of(path), 1):
                code = masked[no - 1]
                st = line.strip()
                if st.startswith("#if"):
                    ifdef.append(st)
                elif st.startswith("#else") and ifdef:
                    ifdef[-1] = "!" + ifdef[-1]
                elif st.startswith("#endif") and ifdef:
                    ifdef.pop()
                dm = re.match(r"#define\s+([A-Z][A-Z0-9_]*)\s+(.*)", st)
                name = dm.group(1) if dm else ""
                ntsc_branch = bool(ifdef) and ifdef[-1].startswith("!") and "RAC3_PAL" in ifdef[-1]
                for m in FUNC_RE.finditer(line):
                    lv = int(m.group(1)) if m.group(1) else None
                    k = self.func_key(lv, int(m.group(2), 16))
                    if k:
                        how = "host" if code[m.start():m.end()].strip() else "comment"
                        self.row(k, "function").uses.append(Use(rel, no, how))
                for m in SHORT_RE.finditer(line):
                    k = self.func_key(int(m.group(1)), int(m.group(2), 16))
                    if k:
                        self.row(k, "function").uses.append(Use(rel, no, "comment"))
                for m in ADDR_RE.finditer(line):
                    a = int(m.group(1), 16)
                    ctx = line[max(0, m.start() - 12):m.start()]
                    lm = re.search(r"RAC3_LADDR\((\d+),\s*$", ctx)
                    in_code = bool(code[m.start():m.end()].strip())
                    if a in self.mp_set and not lm:
                        self.row(f"func_{a:08X}", "function").uses.append(
                            Use(rel, no, "host" if in_code else "comment"))
                        continue
                    if a in self.l39_set and (lm is None or lm.group(1) == "39") and not name.endswith("_WIDGET"):
                        self.row(f"func_L39_{a:08X}", "function").uses.append(Use(rel, no, "comment"))
                        continue
                    isdef = bool(dm) or "RAC3_MADDR" in ctx or lm is not None
                    if rel.endswith("mp_wide.c") and lm is not None:
                        continue  # the per-program tables have their own section
                    if isdef or a in self.d.data:
                        if dm and ntsc_branch:
                            self.ntsc_defs.append((name, hexaddr(a)))
                            continue
                        r = self.data_row(a, int(lm.group(1)) if lm else None)
                        r.uses.append(Use(rel, no, "host"))
                        if name and name not in r.names:
                            r.names.append(name)
                        if dm:
                            c = re.search(r"/\*\s*(.*?)\s*\*/", dm.group(2))
                            if c and c.group(1) not in r.notes:
                                r.notes.append(c.group(1))

    def scan_libraries(self) -> None:
        path = self.pal / "mp/libraries.tsv"
        for no, line in enumerate(lines_of(path), 1):
            cols = line.split("\t")
            if line.startswith("#") or len(cols) < 5:
                continue
            m = FUNC_RE.fullmatch(cols[0])
            if not m:
                continue
            k = self.func_key(int(m.group(1)) if m.group(1) else None, int(m.group(2), 16))
            if not k:
                continue
            r = self.row(k, "function")
            r.uses.append(Use("mp/libraries.tsv", no, "row"))
            r.library = r.library or cols[1]
            if cols[2] not in r.names:
                r.names.append(cols[2])
            r.port_kind.add({"wrap": "wrap", "host": "stand-in"}.get(cols[3], cols[3]))
            note = cols[4]
            if note not in r.notes:
                r.notes.append(note)
            if len(cols) > 5 and cols[5]:
                r.port_kind.add("signature")

    def scan_json(self) -> None:
        hg = self.pal / "mp/hostgen.json"
        # PAL uses the definitions in the decompilation for c_signatures. NTSC-U still
        # needs the register signatures of those same functions to translate its disc.
        section = ""
        for no, line in enumerate(lines_of(hg), 1):
            header = re.match(r'  (?:  )?"(\w+)": [\[{]$', line)
            if header:
                section = header.group(1)
            if section not in ("roots", "inner_entries", "ps2_float", "signatures", "c_signatures"):
                continue
            entry = re.match(r'\s*"func_(?:L(\d\d)_)?([0-9A-F]{8})"', line)
            if entry:
                k = self.func_key(int(entry[1]) if entry[1] else None, int(entry[2], 16))
                if k:
                    kind = "signature" if section.endswith("signatures") else section
                    self.row(k, "function").uses.append(Use("mp/hostgen.json", no, kind))

    def scan_fixes_maps(self) -> None:
        """The wrapped and called functions of mp/fixes.py and mp/maps.py, by level 39's place."""
        for rel in ("mp/fixes.py", "mp/maps.py"):
            for no, line in enumerate(lines_of(self.pal / rel), 1):
                m = re.match(r'\s*\("([0-9A-F]{8})",', line)
                if m:
                    k = self.func_key(39, int(m.group(1), 16))
                    if k:
                        self.row(k, "function").uses.append(Use(rel, no, "table"))

    def scan_wide(self) -> None:
        text = (self.pal / "host/mp_wide.c").read_text()
        for m in re.finditer(r"X\((\w+),\s*(\w+),\s*([^,]+),\s*([^)]+)\)\s*(?:/\*\s*(.*?)\s*\*/)?", text):
            self.tables.append((m.group(1), m.group(2), re.sub(r"RAC3_MADDR\((.*?)\)", r"\1", m.group(3)).strip(),
                                m.group(4).strip(), m.group(5) or ""))
        for m in re.finditer(r"\{RAC3_LADDR\((\d+), (0x[0-9A-F]+u)\),\s*RAC3_LADDR\(\d+, (0x[0-9A-F]+u)\),\s*"
                             r"\{([^}]*)\}\}", text):
            progs = re.findall(r"0x[0-9A-F]+u", m.group(4))
            self.programs[int(m.group(1))] = {"players": [m.group(2)], "mode": [m.group(3)], "prog": progs}

    # -- the decomp's side
    def resolve(self, r: Row) -> None:
        """Resolve addresses in the program that owns the port's reference."""
        d = self.d
        if r.kind != "function":
            key = "D_" + r.pal[2:]
            if key in d.mp_names and int(r.pal, 16) < MP_PROGRAMS_LOW:
                r.decomp_name, r.decomp_tier, r.decomp_evidence = d.names[key]
            return
        if r.key.startswith("func_L39_"):
            family = d.by_place.get((39, r.key[-8:]), "")
            r.family = family if family != r.key else ""
            program = "frontbin" if d.row_kind.get(family) == "frontbin" else "levels"
        else:
            program = "mp_core"
        for key in (r.key, r.family):
            if not key:
                continue
            if key in d.names and not r.decomp_name:
                r.decomp_name, r.decomp_tier, r.decomp_evidence = d.names[key]
            if (program, key) in d.files and not r.decomp_file:
                r.decomp_file = d.files[program, key].removeprefix("src/")
                r.decomp_symbol = key
        r.ntsc = d.ntsc.get(r.key, "")
        if not r.decomp_file and r.key in d.assembly:
            r.decomp_file = "(assembly only)"

    def complete_maps(self) -> None:
        """Each level 39 function's place in maps 40 to 53, from the catalogue."""
        for r in self.rows.values():
            if r.kind == "function" and r.key.startswith("func_L39_"):
                row = self.d.by_place.get((39, r.key[-8:]))
                places = self.d.rows.get(row, {})
                r.maps = {m: places[m] for m in range(40, 54) if m in places}

    def ntsc_data(self) -> None:
        """NTSC-U's address of each data row: the #else branch, then the carry's tables."""
        by_name = {n: a for n, a in self.ntsc_defs}
        addresses: dict[str, str] = {}
        header = NTSC / "host/rac3_addresses.h"
        if header.is_file():
            for m in re.finditer(r"#define RAC3_[MLA]ADDR_(?:\d+_)?(0x[0-9A-F]+)u\s+(0x[0-9A-F]+)u",
                                 header.read_text()):
                addresses.setdefault(m.group(1).upper().replace("0X", "0x"), m.group(2))
        if PAIRS.is_file():
            for k, v in json.loads(PAIRS.read_text()).get("addresses", {}).items():
                addresses.setdefault(k.upper().replace("0X", "0x"), v["is"])
        for r in self.rows.values():
            if r.kind != "data":
                continue
            for n in r.names:
                if n in by_name:
                    r.ntsc = by_name[n]
            if not r.ntsc:
                got = addresses.get("0x" + r.pal[2:].upper())
                if got:
                    r.ntsc = "0x" + got[2:].upper().rjust(8, "0")

    def wide_names(self) -> None:
        """Names the settings tables' addresses by the table that uses them."""
        for name, where, base, _stride, comment in self.tables:
            m = re.fullmatch(r"0x([0-9A-Fa-f]+)u", base)
            if where == "AT" and m:
                r = self.data_row(int(m.group(1), 16))
                if name not in r.names:
                    r.names.append(name)
                if comment and comment not in r.notes:
                    r.notes.append(comment)
                if not any(u.path == "host/mp_wide.c" for u in r.uses):
                    r.uses.append(Use("host/mp_wide.c", 1, "table"))


# ---- Purposes and sections ----

SECTIONS = [
    ("NET", "Network libraries: SCE-RT (rt_msg_client), the platform net layer and the network modules"),
    ("MEDIUS", "Network libraries: Medius (the lobby)"),
    ("DME", "Network libraries: DME (the room's peer messages)"),
    ("DNAS", "Network libraries: DNAS"),
    ("OBJ", "Net objects (the settings and player objects, the net block, per-slot tables)"),
    ("LOBBY", "Lobby screens"),
    ("MATCH", "Match flow"),
    ("PLAYER", "Player and hero"),
    ("MOBY", "Mobys, spawning and world drawing"),
    ("HUD", "HUD, text and scoreboard"),
    ("MC", "Memory card and stats"),
    ("ENGINE", "Other: game code the port does not touch (translated as is)"),
    ("REND", "Other: rendering, VU0 and sound stand-ins"),
    ("SDK", "Other: SDK, libc, libm and kernel"),
]
SECTION_TITLE = dict(SECTIONS)

LIBRARY_SECTION = {
    "net": "NET", "dme": "DME", "medius": "MEDIUS", "dnas": "DNAS", "mc": "MC", "ui": "LOBBY",
    "hud": "HUD", "gameplay": "PLAYER", "collision": "MOBY", "draw": "HUD", "render": "REND",
    "vu0": "REND", "989snd": "REND", "kernel": "SDK", "libc": "SDK", "libgcc": "SDK", "sif": "SDK",
    "graph": "SDK", "dma": "SDK", "cdvd": "SDK", "fileio": "SDK", "scf": "SDK", "timing": "SDK",
    "vu": "SDK", "wad": "SDK", "pad": "SDK", "boot": "SDK",
}
FILE_SECTION = {"mp_ui.c": "LOBBY", "mp_ui_backdrop.c": "LOBBY", "mp_ui_keyboard.c": "LOBBY",
                "mp_ui_notices.c": "LOBBY", "mp_ui_pointer.c": "LOBBY", "mp_live_scores.c": "HUD",
                "mp_room.c": "LOBBY", "mp_presence.c": "LOBBY",
                "mp_net.c": "NET", "mp_fixes.c": "PLAYER", "mp_maps.c": "MOBY", "mp_wide.c": "OBJ",
                "mp_standins.c": "NET", "mp_link.c": "NET", "mp_packets.c": "NET",
                "mp_cities.c": "MEDIUS", "mp_lobby.c": "MEDIUS", "mp_party.c": "MEDIUS",
                "mp_stats.c": "MEDIUS", "mp_netobj.c": "OBJ", "mp_dme.c": "DME",
                "mp_pal60.c": "MATCH", "mp_keyboard.c": "LOBBY"}
NAME_SECTION = [
    (r"^rac3MpNetObj|^rac3MpNetType", "OBJ"),
    (r"^rac3MpDnas|^rac3MpResolver", "DNAS"),
    (r"^rac3MpRt|^rac3MpNetCnf|^rac3MpNetCtl|^rac3MpNetModules|^rac3MpNetPump", "NET"),
    (r"^rac3EndResults|^rac3MpEnd", "MATCH"),
    (r"^rac3(PlayerStateFresh|PlayerNetApply|LocalPlayerUpdate|GadgetEvent|PadUpdate)", "PLAYER"),
    (r"^rac3(CreateMoby|ShotCollision)", "MOBY"),
    (r"^rac3MpProfiles|^rac3MpRoom|^rac3MpUi", "LOBBY"),
]


def section_of(r: Row, notes: dict[str, tuple[str, str, str]]) -> str:
    """The subsystem of a row: the notes' choice, the port's name, the library, the file."""
    if r.key in notes and notes[r.key][0]:
        return notes[r.key][0]
    for name in r.names:
        for pattern, section in NAME_SECTION:
            if re.search(pattern, name):
                return section
    if r.library in LIBRARY_SECTION:
        return LIBRARY_SECTION[r.library]
    for u in r.uses:
        sec = FILE_SECTION.get(Path(u.path).name)
        if sec:
            return sec
    if r.kind == "function" and r.key.startswith("func_0"):
        a = int(r.key[-8:], 16)
        for lo, hi, sec in ((0x118E80, 0x140000, "SDK"), (0x140000, 0x152000, "DME"),
                            (0x152000, 0x17D000, "NET"), (0x17D000, 0x190000, "MEDIUS"),
                            (0x190000, 0x1A0000, "OBJ")):
            if lo <= a < hi:
                return sec
    return "ENGINE" if r.kind == "function" else "OBJ"


def clean_note(note: str) -> str:
    """The port's note as a purpose: the map copies' wording made generic."""
    note = re.sub(r"^map \d+'s copy of (?:the )?", "", note)
    note = re.sub(r" \(level 39's [0-9A-F]{8}\)", "", note)
    note = re.sub(r"wrapped as level 39's [0-9A-F]{8}", "wrapped", note)
    note = re.sub(r"\s*\(host/[\w./, ]+\)\s*$", "", note)
    return note.strip()


def first_sentence(text: str, limit: int = 300) -> str:
    """The first sentence of evidence text, or its first `limit` characters at a word."""
    text = re.sub(r"\s+", " ", text).strip()
    m = re.match(r"(.{30,%d}?\.)(\s|$)" % limit, text)
    if m:
        return m.group(1)
    if len(text) <= limit:
        return text
    return text[:limit].rsplit(" ", 1)[0] + " ..."


def purpose_of(r: Row, notes: dict[str, tuple[str, str, str]], d: Decomp) -> str:
    """One line on what the function or global does."""
    if r.key in notes and notes[r.key][2]:
        return notes[r.key][2]
    if r.notes:
        seen: list[str] = []
        for n in r.notes:
            c = clean_note(n)
            if c and c not in seen:
                seen.append(c)
        return seen[0]
    if r.decomp_evidence:
        text = first_sentence(re.sub(r"^NTSC-U 0x[0-9A-Fa-f]+:\s*", "", r.decomp_evidence))
        return f"{r.decomp_name} {text}" if text.startswith("(") else text
    return signature_of(r, d)


# Groups of functions the port does not touch (hostgen starts from them or needs their signature),
# described as a group from the decomp's types and calls: first address, last address, what the group is.
CORE_GROUPS = [
    (0x0015D6A8, 0x0015F9E0, "SCE-RT crypto: digest and keyed digest helpers, the key registry and the connection header's cipher and hash check"),
    (0x0015FC68, 0x00161B18, "SCE-RT's socket calls over the platform layer (a socket item, error 2 for a bad argument and 12 for the wrong socket kind)"),
    (0x00162D70, 0x00166280, "SCE-RT's service (endpoint) calls: endpoint options, the peer table, send to a target, rate statistics"),
    (0x0016A758, 0x0016B3F8, "rt_msg_client calls: startup, status, connect, send an app message, shutdown (the table at 0x001D7E30)"),
    (0x0016F050, 0x00170DF8, "Net object calls (nwobj): create and publish an object, object requests"),
    (0x001725C0, 0x00175298, "DME session calls: connections, groups and streams, peer selection and configuration"),
    (0x001883C8, 0x0018B158, "Voice: analysis of the headset samples (period and energy)"),
]
LEVEL_GROUPS = [
    (0x006CD218, 0x006DEAC0, "A Medius lobby reply handler: takes the reply block and works on the lobby context (D_L39_0024D760)"),
]


def callees(r: Row, d: Decomp, text: str, own: str) -> list[str]:
    """Readable names of the functions a body calls: the decomp's names first."""
    out: list[str] = []
    for m in FUNC_RE.finditer(text):
        sym = m.group(0).removeprefix("mp_")
        if sym == own or sym == r.key:
            continue
        name = d.names.get(sym, ("", "", ""))[0]
        if not name:
            row = d.by_place.get((int(m.group(1)), m.group(2))) if m.group(1) else None
            name = d.names.get(row or "", ("", "", ""))[0]
        if name and name not in out:
            out.append(name)
    return out[:4]


def signature_of(r: Row, d: Decomp) -> str:
    """For a function nothing describes: its group, its callees and its C signature in the decomp."""
    group = ""
    addr = int(r.key[-8:], 16)
    for lo, hi, text in (LEVEL_GROUPS if r.key.startswith("func_L39_") else CORE_GROUPS):
        if lo <= addr <= hi:
            group = text
    sym = r.decomp_symbol
    sig = calls = ""
    if sym:
        text = d.text("src/" + r.decomp_file)
        m = re.search(r"localdecomp:start " + re.escape(sym) + r"\b(.*?)localdecomp:end", text, re.S)
        if m:
            for line in m.group(1).splitlines():
                if re.search(r"\b" + re.escape(sym) + r"\s*\(", line) and not line.strip().startswith(
                        ("extern", "/*", "*")) and not line.rstrip().endswith(";"):
                    sig = re.sub(r"\s+", " ", line.strip().rstrip("{").strip())
                    break
            names = callees(r, d, m.group(1), sym)
            if names:
                calls = "calls " + ", ".join(names)
    if not sig and r.decomp_file == "(assembly only)":
        return "assembly only in the decomp (no C to read)"
    parts = [p for p in (group, calls) if p]
    parts.append("not read in detail; C: `%s`" % sig if sig else "not read in detail")
    return "; ".join(parts)


def parse_notes(text: str) -> dict[str, tuple[str, str, str]]:
    """NOTES: key, section, suggested name, purpose (tab separated; # lines are comments)."""
    out = {}
    for line in text.splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        cols = line.split("\t")
        if len(cols) != 4:
            raise SystemExit(f"names.py: bad NOTES row: {line[:80]}")
        out[cols[0]] = (cols[1], cols[2], cols[3])
    return out


def use_cell(r: Row) -> str:
    """The port files and lines that use the row: file:line,line, the tables by file."""
    per: dict[str, list[int]] = defaultdict(list)
    for u in r.uses:
        if u.line not in per[u.path]:
            per[u.path].append(u.line)
    parts = []
    for path in sorted(per, key=lambda p: (not p.startswith("host/"), p)):
        lines = sorted(per[path])
        short = Path(path).name
        shown = ",".join(str(n) for n in lines[:4]) + (f" +{len(lines) - 4}" if len(lines) > 4 else "")
        tag = ""
        if path == "mp/hostgen.json":
            kinds = sorted({u.how for u in r.uses if u.path == path})
            tag = " (" + "/".join(kinds) + ")"
        parts.append(f"{short}:{shown}{tag}")
    return "<br>".join(parts)


def kind_cell(r: Row) -> str:
    if r.kind == "data":
        return "data"
    k = r.port_kind
    if "wrap" in k:
        return "wrap"
    if "stand-in" in k:
        return "stand-in"
    if any(u.how == "host" for u in r.uses):
        return "called by the port"
    if any(u.how == "table" for u in r.uses):
        return "wrapped or called (per map)"
    if any(u.how == "root" or u.how == "roots" for u in r.uses):
        return "translated as is (root)"
    if any(u.how == "signature" for u in r.uses):
        return "translated as is (signature)"
    if any(u.how == "ps2_float" for u in r.uses):
        return "PS2 float arithmetic"
    return "named in a comment"


def pal_cell(r: Row) -> str:
    if r.kind == "data":
        return f"`{r.pal}`"
    if r.key.startswith("func_L39_"):
        return f"`L39 {r.key[-8:]}`"
    return f"`{r.key[-8:]}`"


def cells(r: Row, notes, d: Decomp) -> list[str]:
    other = []
    for n in r.names:
        if r.maps and re.search(r"Map(4\d|5[0-3])$", n):
            n = n[:-2] + "NN"  # one name per map: mp/maps.py and fixes.py number them
        if n not in other:
            other.append(n)
    suggested = notes.get(r.key, ("", "", ""))[1]
    if suggested and suggested not in other:
        other.append(suggested + " (suggested)")
    name = f"`{r.decomp_name}`" if r.decomp_name else ("placeholder" if r.kind == "function" else "(data)")
    if r.decomp_name and r.decomp_tier == "candidate":
        name += " (candidate)"
    file = (r.decomp_file and d.named_file(r)) or ("(none)" if r.kind == "function" else "-")
    if r.kind == "data":
        file = "-"
    purpose = purpose_of(r, notes, d).replace("|", "/").replace("\n", " ")
    ntsc = r.ntsc.replace("39:", "L39 ") if r.ntsc else "-"
    return [pal_cell(r), f"`{ntsc}`" if r.ntsc else "-", name, ", ".join(f"`{o}`" for o in other) or "-",
            f"`{file}`" if file not in ("-", "(none)", "(assembly only)") else file, use_cell(r) or "-",
            kind_cell(r), purpose or "(not described)"]


HEADER = ["PAL", "NTSC-U", "Decomp name", "Port/other names", "Decomp file", "Port use", "How", "What it does"]


def render(port: Port, notes, d: Decomp) -> str:
    rows = list(port.rows.values())
    by_section: dict[str, list[Row]] = defaultdict(list)
    for r in rows:
        by_section[section_of(r, notes)].append(r)
    nf = sum(1 for r in rows if r.kind == "function")
    nd = len(rows) - nf
    named = sum(1 for r in rows if r.decomp_name)
    undescribed = sum(1 for r in rows if not purpose_of(r, notes, d) or "not read in detail" in purpose_of(r, notes, d))
    out = [INTRO.format(functions=nf, data=nd, named=named, undescribed=undescribed)]
    n = 0
    for code, title in SECTIONS:
        group = by_section.get(code, [])
        if not group:
            continue
        n += 1
        group.sort(key=lambda r: (r.kind != "function", not r.key.startswith("func_0"), r.key))
        out.append(f"\n## {n}. {title}\n")
        out.append(f"{len(group)} rows.\n")
        out.append("| " + " | ".join(HEADER) + " |")
        out.append("|" + "---|" * len(HEADER))
        for r in group:
            out.append("| " + " | ".join(cells(r, notes, d)) + " |")
    out.append(wide_section(port))
    out.append(maps_section(port))
    return "\n".join(out) + "\n"


def wide_section(port: Port) -> str:
    lines = ["\n## Per-slot tables widened to 24 players (host/mp_wide.c, mp/wide.json)\n",
             "The game's per-player tables hold 8 entries; the port moves slots 8 to 23 into its own "
             "tables. `Where` says how the table is found: `AT` a fixed PAL address, `IN_GS` an offset of "
             "the settings object's data (`GS_POINTER`, 0x00241640), `IN_MODE` of the program's game-mode "
             "struct, `IN_PLAYERS` of its players array, `IN_PROG` one of the program's own per-slot "
             "tables, `IN_REC` of the per-player record the mode struct points to.\n",
             "| Table | Where | Base | Stride | What |", "|---|---|---|---|---|"]
    for name, where, base, stride, comment in port.tables:
        lines.append(f"| `{name}` | {where} | `{base}` | {stride} | {comment.replace('|', '/') or '-'} |")
    lines += ["\nEach program (level 39 and maps 40 to 53) has its own addresses for the program-owned "
              "tables, in the order `SLOT_A, SLOT_B, SLOT_C, SLOT_D, EFFECT_POOL, ...` of `WIDE_TABLES`'s "
              "`IN_PROG` entries (PAL addresses; level 39's copy of each is the NTSC-U port's too, which "
              "has no wide rooms):\n",
              "| Program | Players array | Game-mode struct | Program tables (IN_PROG order) |", "|---|---|---|---|"]
    for lvl in sorted(port.programs):
        p = port.programs[lvl]
        lines.append(f"| {lvl} | `{p['players'][0].rstrip('u')}` | `{p['mode'][0].rstrip('u')}` | "
                     + ", ".join(f"`{x.rstrip('u')}`" for x in p["prog"]) + " |")
    return "\n".join(lines)


def maps_section(port: Port) -> str:
    d = port.d
    fam = {k: r for k, r in port.rows.items() if r.maps}
    lines = ["\n## Per-map places of level 39's functions\n",
             "Every multiplayer map carries a copy of the engine that level 39 carries (the decomp's "
             "catalogue, `config/levels/functions.tsv`). The port names the copy by level 39's place; "
             "this lists each such function's place in maps 40 to 53 (the table rows above fold them).\n",
             "| L39 | " + " | ".join(str(m) for m in range(40, 54)) + " |",
             "|---|" + "---|" * 14]
    for k in sorted(fam):
        r = fam[k]
        lines.append(f"| `{k[-8:]}` | " + " | ".join(f"`{r.maps[m]}`" if m in r.maps else "-"
                                                     for m in range(40, 54)) + " |")
    return "\n".join(lines)


def scan(d: Decomp) -> Port:
    port = Port(d)
    port.scan_host()
    port.scan_libraries()
    port.scan_json()
    port.scan_fixes_maps()
    port.scan_wide()
    port.wide_names()
    port.complete_maps()
    port.ntsc_data()
    for r in port.rows.values():
        port.resolve(r)
    return port


@contextmanager
def decomp_of(source: Path) -> Iterator[Decomp]:
    """What the checkout at SOURCE knows, read by address."""
    source = source.resolve()
    with address_view(source, "rac3") as view:
        yield Decomp.load(view, {address: path for path, address in address_paths(source).items()})


def build(source: Path) -> str:
    with decomp_of(source) as d:
        return render(scan(d), parse_notes(NOTES), d)


INTRO = """# Multiplayer: the game's functions and globals, by address and name

`port/game/rac3-pal/mp/names.py` generates this index from the port and rac3-decomp.
It covers {functions} functions and {data} globals that the multiplayer port refers to by address.
Each row gives both discs' addresses, the decomp name and source file, the port's references
and a description. The decomp's `config/names.tsv` supplies names for {named} rows.
For the {undescribed} rows marked "not read in detail", follow the source file to read the body.

## How the port uses these addresses

- **The program.** The multiplayer executable (I5BOOTN.ELF, PAL) and the level programs it loads
  (level 39, the lobby menus, and levels 40 to 53, the maps) use the matched C in rac3-decomp
  and the disc's instructions. The latter supply functions without C and the instructions that
  widen player tables. NTSC-U translates multiplayer from its own disc. The port uses
  `func_XXXXXXXX` for core addresses, `func_L39_XXXXXXXX` for level 39, and each map NN uses
  `func_LNN_XXXXXXXX`. The host C (`host/mp_*.c`) names them `mp_func_...` (the `mp_`
  prefix is `hostgen.json`'s `prefix`). `L39 0067CEA0` in the PAL column means level 39's place.
- **Maps.** Every map carries a copy of the engine that level 39 carries, so the port's host C for a
  map's function is level 39's, with its globals relocated (`OPENRAC_LDATA`, `RAC3_LADDR`). The rows
  below fold the 14 copies into level 39's place; the last section lists each copy's place.
- **How.** The "How" column says what `mp/libraries.tsv` does with the function. `wrap`: the host
  C function of the same name runs in front, and the game's translated C is kept as
  `<name>__game` (see `host/mp_lobby.c`, `host/mp_dme.c` and `host/mp_ui.c`). `stand-in`
  (a `host` row): the host C replaces the function (the SDK, libc, kernel and renderer calls, and
  the lobby's network setup). `called by the port`: the port's C calls the translated function (a
  game routine such as the net update or DME's receive dispatcher) through `mp_func_...` or
  `GFN(type, RAC3_MADDR(addr))`. `translated as is`: hostgen starts from it (`roots`) or needs its
  signature, and the port does not touch it. `data`: a global the port reads or writes by address
  (`GREF`, `RAC3_MADDR`, `RAC3_LADDR`).
- **NTSC-U.** `port/game/rac3-ntsc` has the same tables in NTSC-U's addresses, carried over by
  `port/tools/hostgen/rac3_mp_pairs.py` (`release/mp_pairs.json`) and rac3-decomp's
  `config/us/map.tsv`; the host C is shared and reads the NTSC-U value of an address from
  `RAC3_MADDR(...)` and `RAC3_LADDR(...)` (`rac3-ntsc/host/rac3_addresses.h`). For a shared function
  the NTSC-U column gives the address of its level 39 copy, as in the release carry.
- **Names.** In newer checkouts rac3-decomp uses recovered and descriptive names directly in
  `src/mp_core`. Candidates keep their address spelling in C. Both hostgen and this index use
  `tools/rename.py --address-view` to recover PAL keys before reading those files. Older checkouts
  already use those keys. "Port/other names" lists host wrappers, macros and suggested names.
- **Scope.** The rows cover the addresses named in the handwritten files. Use `--lookup` for
  other addresses. The generated `mp/asm_interface.json` describes the disc translation and
  `mp/asm_part_exports.def` lists the symbols it imports from the host. The individual instruction
  sites in `mp/wide.json` are inside functions. The last two sections list the tables they index.
  Addresses inside a function and console hardware registers have no rows of their own.
- **Shared addresses.** A row scoped to `mp_core` takes precedence in `config/names.tsv`.
  A function address shared with another core program needs an explicit multiplayer name.
  The lobby and maps load at `0x00241A00`, where their globals can overlap the executable's
  front-end data. Only resident globals use names from `mp_core` here.

## How to regenerate

```
python3 port/game/rac3-pal/mp/names.py --source <rac3-decomp checkout> [--check]
python3 port/game/rac3-pal/mp/names.py --source <rac3-decomp checkout> --lookup 0x0015FA00
python3 port/game/rac3-pal/mp/names.py --source <rac3-decomp checkout> --lookup rt_net_init
```

`--source` defaults to `games/rac3/decomp` (the submodule). The tool reads `host/mp_*.[ch]`,
`mp/libraries.tsv`, `mp/hostgen.json`, `mp/fixes.py`, `mp/maps.py` and `mp/wide.json`, the decomp's
`config/` (names, catalogue, inventory, NTSC-U map) and `src/` (which file holds each function), and
the NTSC-U port's address tables. The purposes of rows nothing else describes live in `NOTES` at the
end of `names.py`: add a line there (address, section, suggested name, purpose) and regenerate.
"""


def lookup(port: Port, notes, d: Decomp, what: str) -> int:
    """Prints one row (a PAL address or symbol name) without writing the document."""
    want = what.upper().removeprefix("0X")
    if want.startswith("MP_FUNC_"):
        want = want[3:]
    if re.fullmatch(r"D_[0-9A-F]{8}", want):
        want = "0X" + want[2:]
    for r in port.rows.values():
        if want in (r.key[-8:], r.key.upper(), r.pal.removeprefix("0x"), r.decomp_name.upper(),
                    *[n.upper() for n in r.names]):
            print(" | ".join(cells(r, notes, d)))
            return 0
    # For an unreferenced function, check the program too. The name table
    # contains boot-only identifiers alongside multiplayer's.
    keys = [key for key, (name, _, _) in d.names.items() if name.upper() == want]
    if ADDR8_RE.fullmatch(want):
        keys.extend((f"func_{want}", f"func_L39_{want}"))
    elif re.fullmatch(r"FUNC_(?:L39_)?[0-9A-F]{8}", want):
        keys.append("func_" + want[5:])
    for key in keys:
        match = FUNC_RE.fullmatch(key)
        if not match:
            continue
        level, place = match.groups()
        key = port.func_key(int(level) if level else None, int(place, 16))
        if not key:
            continue
        r = Row(key=key, kind="function", pal=key)
        port.resolve(r)
        if r.decomp_file or r.decomp_name or r.ntsc:
            print(f"{key}: decomp name {r.decomp_name or 'placeholder'}, file {r.decomp_file and d.named_file(r) or '?'}, "
                  f"NTSC-U {r.ntsc or '?'}; {purpose_of(r, notes, d) or 'not described'}")
            return 0
    print(f"{what}: not found", file=sys.stderr)
    return 1


# Rows nothing else describes: key (a PAL function name or a global's address), the section code
# (see SECTIONS), a suggested name (not the decomp's), and what it does, read from the decomp's C
# and the port's comments. Tab separated.
NOTES = """\
0x001A2A58	NET	NET_TRANSPORT_UP	SCE-RT's "network started" word; the local address is the next word (+4).
0x001A30DC	MEDIUS	NET_LOBBY_HANDLE	The lobby connection's handle (0 when none).
0x001A5810	PLAYER	CAMERA_SETTINGS	Level 39's settings block the camera words come from (mode x local player: up/down +0x14, left/right +0x44, speed +0x74); the 60 Hz speed scales are also set from a state word in it.
0x001A58D0	PLAYER	SENS_TABLES	The camera sensitivity tables (two banks of 0x120 bytes in the game, widened to slots 8 to 23 by the port).
0x001A5CD0	OBJ	NET_BLOCK (D_001A5CD0)	The executable's net state block (a NetworkState struct in the decomp: state, ready, host, clientCount, clients, indices ...). Fields the port uses: +0x120 module state (2 = network modules in), +0x128 net time in ms, +0x12C players, +0x134 slot count, +0x148 DME client by slot, +0x170 no-wait word, +0x182 server IP string, +0x1A2 resolved host names, +0x242/+0x2A2 other server IPs, +0x2C9 adaptor byte, +0x640..+0x7DD per-slot tables, +0x7D0 time the host was last heard.
0x001FC6B0	MC	NET_PROFILES	The online profiles: eight records of 0x1F0 bytes (camera mode byte at +0x1C, per-mode movement bytes at +4 + 8m); the profile editor saves them to the memory card.
0x001FD7E8	MATCH	RESULTS	The end-of-match results block the map leaves for level 39 (0x82C bytes in the core): names, flags, teams, scores, columns, shares, suicides and weapon counts per slot.
0x0022F3D0	OBJ	NET_PLAYERS_TABLE	The remote players' table (jitter buffer at +0x1F0), 0xC70 bytes per entry.
0x00240200	MATCH	FRAME_CLOCK	Level 39's frame clock, which the match's clock and time limit run on; the multiplayer programs add timer 1's count to it each loop and write 0 back.
0x00241128	MATCH	GAME_STATE	The game state word the maps' main loop switches on.
0x00241164	LOBBY	ACTIVE_PAD	The pad record the menus read (pressed buttons at +0x1C4).
0x00241470	MATCH	PING_FONT	The selected HUD font. The ping pass restores it after printing in the player name font.
0x00241640	OBJ	GAME_SETTINGS_POINTER	The data pointer of the OBJECT_GAME_SETTINGS net object (tNW_GameSettings); 0 outside a room. Names, clans, skins, teams, clients, states and counters of the room's 8 slots live in it.
0x002416E4	NET	VOICE_ALARM_STATE	The voice timer's alarm state: an enabled flag and the remaining sub-tick count the voice stop waits on.
0x00241704	NET	NET_VBLANKS	The vblank count of the network's vblank handler (func_0019BC10): the talking flag is sent every 60th ($gp - 0x68BC).
0x00245BB4	MOBY	MAP_GLOW_WORD	Level 39's word of the screen glow (the glow routines' on word); the port's native glow reads it.
0x00245BD8	MOBY	MAP_GLOW_WORD_2	Level 39's blur byte of the screen glow (0x24 after the glow word): passed with the glow word and the list pointer to the port's glow draw.
0x00246750	DNAS	DNAS_PROXY_FLAG	The DNAS screen's proxy flag byte; the DNAS init stand-in clears it (no proxy).
0x00246864	LOBBY	NETCNF_STATE	The NETWORK STARTUP page's state ($gp - 0x175C); its Cross and Triangle next-state words follow at +4, +8 and +12.
0x00247914	LOBBY	SCREEN_MANAGER	The lobby screen manager object; 0 before the lobby is up.
0x00247B04	LOBBY	PROFILES_SUBSTATE	The PROFILES screen's substate ($gp - 0x4BC).
0x00248130	MATCH	METROPOLIS_DEATH_HEIGHT	Map 44's death height (a float): the height below which a player dies.
0x00249578	LOBBY	STAGING_COLUMNS	The staging rows' column places (floats), read by the staging row fill.
0x0024B9FC	MOBY	MAP_TEXTURE_UPLOADS	Level 39's effect textures' upload count.
0x0024C188	MOBY	MAP_PARTICLE_POOL	Level 39's particle pool pointer (the particles the maps' PartProc walks).
0x0024BF5C	MOBY	PING_MOBYS	The active map's moby pool. The word at +8 points at the final 0x100-byte record. A line query can stamp +0xA0 on any visited moby.
0x0024C190	MOBY	MAP_PARTICLE_HIGHEST	Level 39's highest used particle slot.
0x0024C880	PLAYER	CAMERA_PAGE_MODE_OPENED	Level 39's words [local player]: the camera mode the page was opened on, so the close can tell a change.
0x0024C890	PLAYER	CAMERA_PAGE_MODE	Level 39's words [local player]: the mode the pause menu's camera page has chosen (each map has its own copy).
0x0024C940	MOBY	MAP_SKY_MATRIX	Level 39's sky shell matrix, which the port's native sky draw reads.
0x0024CAD0	MOBY	MAP_LIST_POINTER	Level 39's list pointer of the screen glow and the second screen effect (the screen softening reads it).
0x0024CD5C	LOBBY	ELEMENT_FONT	The font the GUI elements print in.
0x0024D0C0	DNAS	DNAS_STATE	The DNAS screen's state word; state 10 waits for the resolver thread to write the server addresses, which the port writes before the screen looks.
0x0024D158	LOBBY	KEYBOARD_KEYS	The USB keyboard's keys this frame: a count then up to five codes (0x18 bytes).
0x0024D760	MEDIUS	LOBBY_CONTEXT	The Medius lobby's context (game list state at +0x70, groups at +0x2C).
0x0024DE20	MATCH	PING_ROWS	The current view's forward, left and up rows, 16 bytes apart. Its eye is 0x20 bytes earlier.
0x0024DEE0	PLAYER	CAMERA_ENTRIES	Level 39's global (each map has its own copy): one 0x460-byte camera entry per local screen; the arm's axis at +0x20, the pad it reads at +0x224, its screen's camera at +0x94.
0x0025D6C0	MATCH	MAP_VIEW_CONTEXT	The view context (UpdateViewContext's block): the view's scissor in screen pixels at +0x240 (left), +0x244 (right), +0x248 (top), +0x24C (bottom), written by the view layout.
0x0025F740	MATCH	PING_HIT	The map's collision result, cache pointers and query counter. The hit point is at +0x20. Team pings restore the record, both caches and moby stamps.
0x0025D9C0	MOBY	MAP_TEXTURE_RECORDS	Level 39's effect texture records.
0x002961C0	MOBY	MAP_PARTICLE_TEXTURES	Level 39's particle texture table.
0x00372840	LOBBY	NETCNF_MESSAGE	The NETWORK STARTUP page's message (0x100 bytes, printed through a 0xC0-byte buffer).
0x004B0A98	LOBBY	CHAT_KEYS	The five language tables read by the lobby keyboard. Only the printable keys are carried into the maps.
0x004B1710	LOBBY	SKIN_TEXT_IDS	Level 39's table of the text id of each skin's name.
func_0011FCE8	SDK	scalbnf	libm scalbnf: x times 2^n on a float by adjusting the exponent bits (the hostgen signature float (float, int)).
func_001260A0	SDK	ExitThread (likely)	A kernel system-call stub in the thread block (between CreateThread 0x00126060 and GetThreadId 0x00126150); the resolver thread's last call, so it ends the calling thread. Assembly only, no C.
func_0012CFD0	SDK	_InitSys	The startup init chain the executable runs before main: the SDK's CRT init calls, then libc setup (host/mp.c calls it as _InitSys).
func_00131ED8	SDK	__truncdfsf2	libgcc: double to float (unpacks the double, packs the float through __make_fp).
func_00132198	SDK	__make_fp	libgcc fp-bit helper: packs a class, sign, exponent and fraction into a float.
func_00134EB0	SDK	logf	libm logf (the natural logarithm of a float).
func_001369D0	SDK	ceilf	libm ceilf: clears the fraction bits by exponent, rounds a positive fraction up to 1.0 and a negative one to -0.
func_00136AA8	SDK	cosf	libm cosf: reduces the argument (func_00135A58), then the kernel cosine or sine by the quadrant.
func_00136BA8	SDK	floorf	libm floorf: clears the fraction bits by exponent, rounds a negative fraction down to -1.0 and a positive one to 0.
func_00136CC8	SDK		A one-line libm entry point: calls func_001348B8 on its float argument.
func_00136CF8	SDK		A one-line libm entry point: calls logf (func_00134EB0).
func_00136D10	SDK		A one-line libm entry point: calls func_00135190 on its float argument.
func_00136D28	SDK		A one-line libm entry point: calls func_00135278 with its two float arguments.
func_00137008	NET	ezNetCnfGetCombination	Network configuration library: the n-th (1-based) entry of the combination list, or NULL (printing an error) when n is out of range. The port's NETWORK STARTUP page reads its slots directly (host/mp_standins.c).
func_0014ADB8	DME	DmeSetAllocator	DME: installs the allocate and free hooks (calls func_0014C258). The port installs newlib-sized hooks over a fixed heap (0x00198608, 0x00198660).
func_0014C6B0	DME	DmeGetTime	DME's clock in ms (returns the connection block's time word D_001A1B38->time); ROOM_PING carries it. The port replaces the time source with the server's clock.
func_0014CE48	DME	DmeReceive	DME's receive entry: hands (index, connection, source client, bytes, length) to the library's dispatcher func_00152FB8 and stores its result per transport. The port feeds relayed room packets here.
func_0014DA30	DME	DmeOnClientEvent	DME's connect/disconnect callback for one client of a connection: on a connect creates the peer (func_0014F910), notifies the session plug-in and the game's connect callback.
func_0014DCE0	DME	DmeOnDisconnect	DME: builds a disconnect event for the connection (reason 1) and calls the game's disconnect callback.
func_00150440	DME	DmeInjectPacket	DME: stores a sender address and port in the connection block and feeds the packet to DmeReceive (func_0014CE48) as a message of the room (256-byte capacity).
func_00152FB8	DME	DmeDispatch	The library's receive dispatcher: walks one app message's records [class][id][payload], looks each up in the 6 x 256 handler registry (table 0x001A27CC) and runs the registered handler. DME's and Medius's replies both go through it.
func_00183BDC	MEDIUS	MediusGetApplicationId	Returns the game's application id (D_001A3358: 10683 on PAL, 10684 on NTSC-U); the port's game-info answer puts it first in the settings block it sends.
func_001932A0	MATCH	main	The executable's main(argc, argv): counts the start arguments (one with a 5-character prefix, or one equal to a second string), runs the front-end program func_0027B1C0, then loops: func_00192F68 (LoadNextProgram) returns the next program's entry (menus, then a map ...) and main runs that.
func_001951A0	NET	NetPowerOffThread	Thread body (the power button's thread, per the port's comment): waits on a semaphore, suspends the main thread, takes the network down (ezNetCtlDownInterface), waits 30 vsyncs, then retries sceDevctl on the adaptor ("dev9x:" DDIOC_OFF, 0x4402) until it answers 0 or more.
func_00195338	NET	NetShutdownAdaptor	EXIT MULTIPLAYER's network shutdown (per the port's comment): if the network modules are loaded (sceSifSearchModuleByName), stops the net thread and deletes its semaphore, then retries sceDevctl DDIOC_OFF on the adaptor until it answers 0 or more.
func_001959F8	MATCH	NWUpdate	The executable's per-frame net update (returns at once below net state 5): reads DME's time into the net block, runs the Medius update (func_0017E208 in the lobby, the A/B variants in a game), reports the player's and the world's stats every 15 s, collects DME's error events and counts stalled frames. The maps' main loop calls it (host/mp_fixes.c hooks it).
func_001966E8	MC	StatsReplyHandler	Medius reply handler for a stats request: clears the net block's pending flag and stores the reply's status.
func_001970E0	MC	StatsReplyHandler2	Medius reply handler for a second stats request: clears the net block's pending flag and stores the reply's status.
func_001970F8	OBJ	NetClientEvent	DME client event callback (kind 0 a member joined, kind 1 left): a join appends the client to the net block's client list and index table (the host also queues it); a leave clears that client's slot of 8 in the settings object (saves its name, drops the player count, resets name, team, skin, rating, account and tag) and moves slot 0 to state 7 or the others to 0.
func_001981D8	NET	NetLoadModules	The front end's load of the network IRX modules: retries loading DEV9 until it loads, then looks the adaptor up by name and sets the net block's ready byte. The port answers it without loading anything.
func_00198A38	OBJ	NetChannelRecv0	App channel 0 receive wrapper: stamps the sender slot's last-message time (net block) and calls the game's handler for that channel from the table at D_002405E8.
func_00198A98	OBJ	NetChannelRecv1	App channel 1 receive wrapper: stamps the sender slot's last-message time and calls the game's handler for the channel (table D_002405E8).
func_00198AF8	OBJ	NetChannelRecv2	App channel 2 receive wrapper: stamps the sender slot's last-message time and calls the game's handler for the channel (table D_002405E8).
func_00198B58	OBJ	NetChannelRecv3	App channel 3 receive wrapper: stamps the sender slot's last-message time and calls the game's handler for the channel (table D_002405E8).
func_00198BB8	OBJ	NetChannelRecv4	App channel 4 receive wrapper: stamps the sender slot's last-message time and calls the game's handler for the channel (table D_002405E8).
func_00198C18	OBJ	NetChannelRecv5	App channel 5 receive wrapper: stamps the sender slot's last-message time and calls the game's handler for the channel (table D_002405E8).
func_00198C78	OBJ	NetChannelRecv6	App channel 6 receive wrapper: stamps the sender slot's last-message time and calls the game's handler for the channel (table D_002405E8).
func_00198CD8	OBJ	NetChannelRecv7	App channel 7 receive wrapper: stamps the sender slot's last-message time and calls the game's handler for the channel (table D_002405E8).
func_00198D38	OBJ	NetChannelRecv8	App channel 8 receive wrapper: stamps the sender slot's last-message time and calls the game's handler for the channel (table D_002405E8).
func_00198D98	OBJ	NetChannelRecv9	App channel 9 receive wrapper: stamps the sender slot's last-message and last-state times and the host's last-heard time, then calls the game's handler (table D_002405E8, entry 9).
func_00198E10	OBJ	NetChannelRecv10	App channel 10 receive wrapper: stamps the sender slot's last-message time and calls the game's handler for the channel (table D_002405E8).
func_00198E70	OBJ	NetChannelRecv11	App channel 11 receive wrapper: stamps the sender slot's last-message time and calls the game's handler for the channel (table D_002405E8).
func_00198ED0	OBJ	NetChannelRecv12	App channel 12 receive wrapper: stamps the sender slot's last-message time and calls the game's handler for the channel (table D_002405E8).
func_00198F30	OBJ	NetChannelRecv13	App channel 13 receive wrapper: stamps the sender slot's last-message time and calls the game's handler for the channel (table D_002405E8).
func_00198F90	OBJ	NetChannelRecv14	App channel 14 receive wrapper: stamps the sender slot's last-message time and calls the game's handler for the channel (table D_002405E8).
func_00198FF0	OBJ	NetChannelRecv15	App channel 15 receive wrapper: stamps the sender slot's last-message time and calls the game's handler for the channel (table D_002405E8).
func_001998C0	OBJ	PlayerNameApply	Copies a received player name (slot, name) into the remote players' table D_0022F3D0 (the OBJECT_PLAYER_DATA name).
func_00199968	OBJ	GameSettingsOnCreate	on_create callback of the OBJECT_GAME_SETTINGS net object: stores the object's data pointer at D_00241640 and its id. The port's wide tables read the settings through that pointer.
func_0019A4D0	MATCH	HandleSlotUpdate	App channel 17 (CHANNEL_SLOT_UPDATE) handler: the host applies a client's slot state change (ready, leave, map loaded) to the settings object, a client applies the host's.
func_0019A6F8	MATCH	HandleJoinRequest	App channel 16 (CHANNEL_ROOM_JOIN_REQUEST) handler: every peer consumes the request, only the host answers (channel 18): picks a free slot or team slot, checks reservations and ratings, fills the net block's per-slot tables.
func_0019BC10	NET	NetVblankHandler	The network's vblank handler: counts vblanks at D_00241704 (the talking flag is sent every 60th) and arms the voice timer's alarm chain (func_0012E3E8, handler func_0019BCD0). The port runs no timer interrupt.
func_0019BCD0	NET	NetVoiceAlarmHandler	Alarm handler of the voice timer: wakes the voice thread and re-arms the next alarm until the sub-tick count reaches 0. The port runs it at once.
func_0019BF20	NET	VoiceStop	Stops the voice timer: removes the interrupt handler, then waits in a loop for the alarm chain's pending count (D_002416E4) to reach 0 (START in the staging room calls it).
func_0027B1C0	MATCH	FrontEndLoop	The multiplayer front end's program entry: sets up the frame systems, then loops each frame (adds timer 1's count to the frame clock D_00240200, then runs the frame's update and draw calls) until the program asks to load the next one.
func_L39_00576E48	MATCH	RenderView	Renders one local player's view in split screen: keeps the view's player, runs its callback and lays the view out; the maps' view loop (func_L39_005771D0) calls it once per player.
func_L39_00588CE0	MATCH	DrawView	Draws the current player's view. The reticle pass runs before the next player's camera and scissor are installed.
func_L39_005771D0	MATCH	ViewLoop	The maps' per-frame view loop: draws every local player's view through RenderView.
func_L39_00591BA0	HUD	FontSelect	Selects the font (by index) the next FontPrint draws with; the port's GUI text calls it first.
func_L39_00591F98	HUD	FontTextWidth	Width of a text (buffer, length, scale) in the current font, used to centre and lay out text.
func_L39_005A12B8	MATCH	LevelLoad	Level 39's level load: sets the speed scales from the 60 Hz state word (D_001A5810) through func_L39_005BA0F8.
func_L39_005ABFE8	MOBY	DrawObjectJob	Draws an object through MobyProc with the job list (func_003A9440 0x47 sets the list); the profile editor's skin preview draws its two mobys with it.
func_L39_005C34A8	PLAYER	PadRead	The pad reader: keeps the last seven pad samples (ring at pad+0x34C, analog at +0x38C) and hands the game the one pad+0x568 ticks old (the input delay mp_fixes.c sets).
func_L39_00619B48	HUD	GuiElementTextDraw	Draws a GUI element's text (its height is 1/0.9286 of its width) by calling the glyph print with the element's colour, shadow and flags; the port's native lobby text mirrors its parameters.
func_L39_0061C118	MATCH	MapStart	The map's start routine: among other things sets the pad input delay word (0x001D5A50) to 5, 100 ms on PAL.
func_L39_00661A40	PLAYER	PlayerConstruct	The local player's constructor: builds the player object and sets its pad input delay through func_L39_005C2FA8.
func_L39_0066C788	LOBBY	TeamColour	Team index to colour: reads the three bytes at D_L39_002462A8 + 3 * team and returns 0x80000000 | RGB; the staging room's team widget colour.
func_L39_00673A80	PLAYER	PlayerEquipGadgetById	Equips a gadget by id in the player's gadget box (player+0x368 -> +0x1A40) only if the player owns it, and returns whether it did; the port's keyboard weapon keys call it.
func_L39_0067C9C0	LOBBY	MenusFrame	The lobby's per-frame routine: updates the screen manager (object D_L39_00247914), draws the GUI elements (func_003B3158) and the profile editor's skin preview (func_L39_006B7EB0). The port's wraps hook the manager's update and the GUI draw.
func_L39_0067D758	LOBBY	NetworkStartupPage	The NETWORK STARTUP page: lists the network configurations, brings the interface up (ezNetCtlUpInterface) and waits for status 3; its Square runs the disc's network setup in the console.
func_L39_0067EC30	LOBBY	KeyboardPoll	Per-frame USB keyboard poll: clears and fills the 0x18-byte key block D_L39_0024D158 (count then up to five codes) from the USB keyboard library.
func_L39_00682028	LOBBY	ListSetCursor	A list widget's SetCursor (widget, row): -1 first row, -2 last row, else that row; sets the cursor (+0x10168) and the shown row (+0x1016C).
func_L39_00682308	LOBBY	WidgetDraw	Draws a screen widget: picks its colour (gold, grey when disabled, the focused pulse in mode 4) and calls the text, picture or box draw by the widget's kind.
func_L39_00682840	LOBBY	SpinnerConstruct	Constructor of a spinner widget (a number between a minimum and maximum, here at most 0x70); the CREATE page's number-of-players widget is one.
func_L39_00635270	MATCH	DrawPlayerNames	Uses a visibility line with mask 0x82 and font 1 for player names. The ping pass uses the same mask and font.
func_L39_00683CE8	LOBBY	TextWidgetConstruct	Constructor of a text widget: copies its name, picks the font (+0xC4: 1 selects font 1, else font 0) and the scale.
func_L39_00686810	LOBBY	ScreenCreate	Makes the screen object of an id (the staging room, lists, results, keyboard ...): the largest is the city lobby's (0x8768 bytes).
func_L39_00688108	LOBBY	DisconnectScreen	The Disconnect step (Yes on the PROFILES page or a logout): takes the interface down and waits for status 5 or 30 s.
func_L39_0069A630	LOBBY	CreateGameScreen	The CREATE page's screen: its widgets (name, number of players, level, skill ...); the create flow reads them.
func_L39_0069AEF0	LOBBY	CreateGameFlow	The created game's flow after CREATE: builds the game info and takes its city from the lobby channel's name (LOBBY_GAME_CREATE_REQUEST via func_L39_006D3A30).
func_L39_006A69C0	LOBBY	ResultsRowTables	The results screen's layout tables: the eight rows at 230 + 21 r pixels, the header at 208.
func_L39_006A6FC8	MATCH	ResultsRank	Ranks the players of the results: best first by the shown score (kills less suicides), then fewer deaths.
func_L39_006A83B8	LOBBY	ResultsScreen	The results screen: builds its widgets (rows 0x1A + 5r to 0x1E + 5r, team colour bars 0xD + r) from the results block.
func_L39_006A9160	LOBBY	KeyboardScreen	The on-screen keyboard popup's screen (title, name field and key items).
func_L39_006AAA08	LOBBY	KeyboardType	The on-screen keyboard's input: types each USB key (Latin-1 0x20 to 0xFF, 8 backspace, 9 two spaces, 10 done, 0x1B cancel) and its delete key.
func_L39_006B7EB0	LOBBY	ProfileSkinPreview	The profile editor's skin preview: draws the two preview mobys with MobyProc through func_L39_005ABFE8.
func_L39_006BD408	LOBBY	CityLobby	The city lobby screen: finds its city by the channel name's LocationID number and lists the games and players.
func_L39_006C1730	LOBBY	StagingHandler	The staging room's event handler (ready, leave, start): changes the settings object's slot states.
func_L39_006C20B0	LOBBY	StagingRowsFill	Fills the staging room's rows from the settings object: names, team widget, skill icons, ready ticks, the PLAYER n/m line (MaxPlayers at +0x2F8) and the mode name.
func_L39_006C4448	LOBBY	StagingTransition	A staging-room handler around START: frees the eight rows' buffers, runs the screen's cleanup and stops the voice (func_0019BF20), which waits on the voice alarm chain.
func_L39_006D55E0	LOBBY	GameListHandle	Medius reply handler of LOBBY_GAME_LIST_ENTRY: keeps records with status 0 and PlayerCount not 0 that are not "[DEAD GAME]", up to the request's PageSize (+0x18).
func_L39_006D5AB8	LOBBY	GameListRefresh	The game list screens' refresh: builds the request (page size, world) and sends LOBBY_GAME_LIST_REQUEST (func_0017F8D0); the port's comment says its serial comes from timer 0's clock.
func_L39_006DB948	LOBBY	ChannelAutoPick	The channel picker: chooses a lobby channel from the channel list by player count (numbered channels below the limit) and reads the channel number from its name.
func_L39_006DF598	LOBBY	SkillIconCount	How many skill icons (1 to 4) a player's two skill floats earn; the staging room draws that many.
"""


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--source", type=Path, default=ROOT / "games/rac3/decomp")
    ap.add_argument("--check", action="store_true", help="fail if docs/MP_NAMES.md would change")
    ap.add_argument("--lookup", metavar="SYMBOL", help="print one row and write nothing")
    args = ap.parse_args()
    if args.lookup:
        with decomp_of(args.source) as d:
            return lookup(scan(d), parse_notes(NOTES), d, args.lookup)
    text = build(args.source)
    if args.check:
        if not DOC.is_file() or DOC.read_text() != text:
            print("names.py: docs/MP_NAMES.md is not what names.py writes", file=sys.stderr)
            return 1
        return 0
    DOC.write_text(text)
    print(f"wrote {DOC.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
