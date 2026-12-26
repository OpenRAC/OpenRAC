#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Finds which literals of a function's C hold the numbers a "retail_patches" row changes, where
patched_c.py cannot tell: the same number changed in some places only, or worked out with another.

The decompilation's C compiles to the disc's code with the original compiler. So: change one literal,
compile the function, and see which words change. A literal is changed for good when the words it owns
are ones the patch changes, to the numbers the patch gives. Some cases need more than that:

  - a number whose new value gives code of another shape (x * 5 / 5, a float with no lower half): a
    stand-in of the same shape shows which words are the literal's own;
  - (x * 5 + 2) / 6, the 50 Hz conversion the patch turns into x, in floats or integers: its three
    literals become ones that leave x alone;
  - a range (46 <= x && x < 51, one subtraction and one comparison): both its literals together.
  - a number in a macro that takes arguments (FRAMES(x)): the macro is written out first (expanded);
  - a word that comes out only with literals found before it: tried together with those (finish).
  - one load for literals of one value in several places: all changed, less those that do not fit (merged).

First hostgen writes what it reads of the functions, then this proves them, with the decompilation
set up for its own checks (its tools/check.py, the original compiler; UYA_* as there):

    python3 port/trespasser/translate.py ... --patched-c-out <table> --patched-c-uses uses.pkl
    python3 port/trespasser/translator/checks/literal_proof.py --decomp <rac3-decomp> --uses uses.pkl --table <table> [names]

It adds a row per function proved to the table ("#12>i27": literal 12 becomes 27). Then check them
against the patched code: discdiff.py --gen. That is needed: a constant two literals make (0.3f * 1.44f)
can be proved by either of them.
"""
from __future__ import annotations

import argparse
import contextlib
import difflib
import io
import os
import pickle
import re
import struct
import subprocess
import sys
import tempfile
from collections import Counter, defaultdict
from multiprocessing import Pool
from pathlib import Path


sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.csource import patched_c

NUMBER = re.compile(r"//[^\n]*|/\*.*?\*/|\"(?:\\.|[^\"\\])*\"|'(?:\\.|[^'\\])*'|(?<![\w.])(?:0[xX][0-9a-fA-F]+[uUlL]*"
                    r"|(?:\d+\.\d*|\.\d+|\d+)(?:[eE][-+]?\d+)?[fFuUlL]*)(?![\w.])|[A-Za-z_]\w*", re.S)
BLANK = re.compile(r"//[^\n]*|/\*.*?\*/|\"(?:\\.|[^\"\\\n])*\"", re.S)
UNIT_LINES = re.compile(r"(?m)^(?:ASM_FUNC|INCLUDE_ASM|TEXT_PADDING|TEXT_FILL|INCLUDE_RODATA|LINKER_REMNANT)\(.*$")
RATIOS = (1.2, 1.44, 1.728, 1 / 1.2, 1 / 1.44)  # what 60 Hz over 50 makes of a rate, a square, a cube
BUDGET = 100  # compiles for the runs of literals one load serves
MERGED = 40  # the most literals of one value tried together
# A change: the literal's index, its new value, whether that is a float.
Change = tuple[int, float, bool]


class PatientSubprocess:
    """subprocess for the decompilation's check: a compiler that hangs (wibo does at times) is started again."""

    CompletedProcess = subprocess.CompletedProcess

    @staticmethod
    def run(cmd: list, **options) -> subprocess.CompletedProcess:
        for _ in range(3):
            with contextlib.suppress(subprocess.TimeoutExpired):
                return subprocess.run(cmd, timeout=10, **options)
        return subprocess.run(cmd, timeout=60, **options)


class Compiler:
    """The decompilation's own check, asked for the words a function compiles to."""

    def __init__(self, decomp: Path):
        sys.path.insert(0, str(decomp / "tools"))
        os.chdir(decomp)
        os.environ.setdefault("UYA_VERSION", "pal")
        arguments, sys.argv = sys.argv, ["check.py"]
        import check
        import level_tree
        import memo
        sys.argv = arguments
        memo.enable()  # the catalogue and the sources are read once: they do not change here
        contexts: dict[str, tuple] = {}
        read = level_tree.function_context

        def context(name: str, own_src: str = "", rows: list | None = None) -> tuple:
            if name not in contexts:
                contexts[name] = read(name, own_src, rows)
            return contexts[name]

        level_tree.function_context = context
        self.check, self.level_tree, self.words = check, level_tree, None
        check.diff_object = self._keep
        check.subprocess = PatientSubprocess

    def _keep(self, path: str, names: list[str], _retail, _quiet) -> dict:
        from elftools.elf.elffile import ELFFile

        with open(path, "rb") as f:
            elf = ELFFile(f)
            text = elf.get_section_by_name(".text").data()
            resolved, mask = self.check.resolve_relocations(elf, text)
            symbols = {s.name: s for s in elf.get_section_by_name(".symtab").iter_symbols()}

        name = names[0]
        s = symbols.get(name) or symbols.get(self.check.symbols.source(self.check.targets.get().name, name))

        if s is not None:
            at = s["st_value"]
            self.words = [(resolved.get(at + i, struct.unpack_from("<I", text, at + i)[0]), mask.get(at + i, 0xFFFFFFFF))
                          for i in range(0, s["st_size"] & ~3, 4)]
        return {}

    def compile(self, source: str, name: str, target: str | None) -> list[tuple[int, int]] | None:
        """The function's words with the bits of each that count, or None when it does not compile."""
        self.words = None
        os.environ.pop("UYA_TARGET", None)

        with tempfile.NamedTemporaryFile("w", suffix=".c") as f:
            f.write(source)
            f.flush()
            said = io.StringIO()
            with contextlib.redirect_stdout(said), contextlib.redirect_stderr(said), contextlib.suppress(SystemExit):
                self.check.main([f.name, name, *(["--target", target] if target else [])])

        self.check.remove_tmpdirs()
        return self.words

    def spelled(self, name: str, program: str) -> str:
        """The function's name in the C: the multiplayer executable's has readable ones (include/bytematch_names.h)."""
        if program != "mp_core":
            return name
        row = re.search(rf"(?m)^#define {name} (\w+)$", Path("include/bytematch_names.h").read_text())
        return row[1] if row else name

    def source(self, name: str, program: str = "") -> str | None:
        """The function's C with the declarations in front of it."""
        if entry := self.level_tree.source_entries().get(name):
            return next(body for n, _, body in self.level_tree.parse_source(entry[0])[1] if n == name)

        bare = name.removesuffix("__frontbin")
        folder = "src/frontbin" if name != bare else "src/mp_core" if program == "mp_core" else "src/boot_elf"
        for path in sorted(Path(folder).rglob("*.c")):
            text = path.read_text()
            if bare in text and (span := body_span(text, bare)):
                start = text.rfind("\n}\n", 0, span[0])
                start = text.find("\n", start + 1) + 1 if start >= 0 else 0
                return UNIT_LINES.sub("", text[start:span[0]]) + text[span[0]:span[1]] + "\n"
        return None


def closing(text: str, at: int, pair: str) -> int:
    """The place after the bracket that closes the one before AT."""
    depth = 1
    while depth and at < len(text):
        depth += (text[at] == pair[0]) - (text[at] == pair[1])
        at += 1
    return at


def expanded(source: str) -> str:
    """The C with its macros that take arguments and hold a number written out: each use is a literal of its own."""
    macros = [m for m in re.finditer(r"(?m)^[ \t]*#[ \t]*define[ \t]+(\w+)\(([\w, ]*)\)[ \t]+(.*[^\\\n])$", source)
              if re.search(r"(?<!\w)\d", m[3])]
    for m in macros:
        name, body = m[1], m[3]
        names = [p.strip() for p in m[2].split(",")]
        at = m.end()
        while use := re.compile(rf"\b{name}\(").search(source, at):
            end = closing(source, use.end(), "()") - 1
            given, depth, start = [], 0, use.end()
            for i in range(start, end):
                depth += (source[i] in "([{") - (source[i] in ")]}")
                if source[i] == "," and not depth:
                    given.append(source[start:i])
                    start = i + 1
            given = dict(zip(names, [*given, source[start:end]]))
            text = re.sub(r"\w+", lambda w: given.get(w[0], w[0]), body) if "#" not in body else None
            if text is None:
                break
            source = source[:use.start()] + text + source[end + 1:]
            at = use.start()
    return source


def body_span(source: str, name: str) -> tuple[int, int] | None:
    """Where a function's body is, its braces included."""
    text = BLANK.sub(lambda m: re.sub(r"[^\n]", " ", m[0]), source)
    for m in re.finditer(rf"\b{name}\s*\(", text):
        end = closing(text, m.end(), "()")
        at = end
        while at < len(text) and text[at] not in "{;,)=":
            at += 1
        if text[at:at + 1] == ";" and re.match(r"(\s*[\w *,\[\]]+;)+\s*\{", text[end:]):
            at = text.index("{", end)  # K&R parameters
        if text[at:at + 1] == "{":
            return at, closing(text, at + 1, "{}")
    return None


def numbers(source: str, span: tuple[int, int]) -> list[tuple[int, int, str, tuple]]:
    """The number tokens in a body: place, end, text and a key to compare with a literal's."""
    out = []
    for m in NUMBER.finditer(source, *span):
        t = m[0]
        if not (t[0].isdigit() or t[0] == "." and len(t) > 1):
            continue
        if t[:2].lower() == "0x":
            key = ("i", int(t.rstrip("uUlL"), 16))
        elif re.search(r"[.eE]|[fF]$", t):
            value = float(t.rstrip("fFlL"))
            key = ("f", patched_c.float_bits(value) if value < 3e38 else 0)
        else:
            digits = t.rstrip("uUlL")
            key = ("i", int(digits, 8 if len(digits) > 1 and digits[0] == "0" else 10))
        out.append((m.start(), m.end(), t, key))
    return out


def real(use: dict) -> float | None:
    """A float literal's value."""
    return patched_c.bits_float(use["bits"]) if "bits" in use else None


def key_of(use: dict) -> tuple:
    """A literal's key, as its token's (`numbers`)."""
    if use["kind"] == "int":
        return "i", use["value"]
    bits = use["bits"] & 0x7FFFFFFF
    return ("i", int(patched_c.bits_float(bits))) if use.get("integral") else ("f", bits)


def tokens_of(tokens: list, uses: list[dict]) -> dict[int, int]:
    """The token of each literal: hostgen reads the port's headers and macros too, so some have none."""
    a, b = [t[3] for t in tokens], [key_of(u) for u in uses]
    if len(a) == len(b) and sum(x != y for x, y in zip(a, b)) <= sum(u["kind"] == "double" for u in uses):
        return {i: i for i in range(len(b))}
    blocks = difflib.SequenceMatcher(None, a, b, autojunk=False).get_matching_blocks()
    return {j + k: i + k for i, j, n in blocks for k in range(n)}


def signed(word: int) -> int:
    """An instruction's immediate."""
    return (word & 0xFFFF) - ((word & 0x8000) << 1)


class Function:
    """One function: its C, its literals and the code before and after the patch."""

    def __init__(self, compiler: Compiler, name: str, use: dict):
        self.name, self.bare = name, name.removesuffix("__frontbin")
        self.uses, self.fingerprint = use["lits"], use["fp"]
        level = re.match(r"func_L(\d\d)_", name)
        home = int(level[1]) if level else None
        place = next((p for p in use["places"] if p[2] == home), use["places"][0])
        program, _, at, _, self.before, self.after = place[:6]
        program = {"mp_boot": "mp_core"}.get(program, program)  # its name in the decompilation
        self.target = (None if at == home else f"level_{at:02}") if level else program
        suffix = name[len(self.bare):]
        self.bare = self.bare if level else compiler.spelled(self.bare, program)
        self.compiler, self.source = compiler, expanded(compiler.source(self.bare + suffix, program) or "")
        self.built: dict[frozenset, list | None] = {}
        self.changed = {i for i, (a, b) in enumerate(zip(self.before, self.after)) if a != b}
        self.pairs_before, self.now, _ = patched_c.constants(self.before)
        self.pairs_after, self.then, _ = patched_c.constants(self.after)

    def ready(self) -> str:
        """Compiles the C as it is; why it cannot be used, or nothing."""
        span = body_span(self.source, self.bare) if self.source else None
        if span is None:
            return "no C found"
        self.tokens = numbers(self.source, span)
        self.token = tokens_of(self.tokens, self.uses)
        self.base = self.build([])
        if self.base is None:
            return "its C does not compile alone"
        words = [w & m for w, m in self.base]
        same = [w & m for w, (_, m) in zip(self.before, self.base)]
        return "" if words[:len(same)] == same else "its C is not the disc's code"

    def build(self, changes) -> list[tuple[int, int]] | None:
        """The words with some literals changed."""
        key = frozenset(changes)
        if key not in self.built:
            text = self.source
            for k, value, is_float in sorted(key, key=lambda c: -self.tokens[self.token[c[0]]][0]):
                start, end, old, _ = self.tokens[self.token[k]]
                if is_float:
                    new = repr(float(f"{abs(value):.9g}"))
                    new += "f" if "." in new or "e" in new else ".0f"
                else:
                    new = (hex if old[:2].lower() == "0x" else str)(value) + re.search(r"[uUlL]*$", old)[0]
                text = text[:start] + new + text[end:]
            self.built[key] = self.compiler.compile(text, self.bare, self.target)
        return self.built[key]

    def owns(self, changes) -> set[int] | None:
        """The words that differ from the disc's with some literals changed; None for another shape."""
        words = self.build(changes)
        if words is None or len(words) != len(self.base):
            return None
        return {i for i, ((x, m), (y, _)) in enumerate(zip(words, self.base)) if x & m != y & m}

    def helps(self, changes) -> set[int]:
        """The words it owns when they all become the patch's; none else."""
        own, words = self.owns(changes), self.build(changes)
        if not own or any(words[i][0] & words[i][1] != self.after[i] & words[i][1] for i in own):
            return set()
        return own

    def candidates(self) -> list[Change]:
        """Every literal that could be one of the changed numbers, with what it would become."""
        floats = {(x[2], y[2]) for x, y in zip(self.pairs_before, self.pairs_after) if x[2] != y[2]}
        ints = {(x[2], y[2]) for x, y in zip(self.now, self.then) if x[2] != y[2] and x[0] == y[0]}
        thirds = {k + 2 for k in self.conversions("int")}
        out: list[Change] = []
        for k, u in enumerate(self.uses):
            if k not in self.token:
                continue
            new: set[tuple[float, bool]] = set()
            if u["kind"] in ("float", "double"):
                new |= {(abs(patched_c.bits_float(w)), True) for o, w in floats if (u["bits"] ^ o) & 0x7FFFFFFF == 0}
                if u["kind"] == "float" and u["folded"] and real(u):
                    # worked out with its neighbour: 1.44 of 0.3f * 1.44f goes, or the product's ratio
                    if any(abs(real(u) - r) < 1e-6 for r in RATIOS):
                        new.add((1.0, True))
                    else:
                        new |= {(abs(real({"bits": patched_c.float_bits(real(u) * patched_c.bits_float(w)
                                                                       / patched_c.bits_float(o))})), True)
                                for o, w in floats if 0 < abs(patched_c.bits_float(o)) < 1e6}
            else:
                for o, w in ints:
                    if u["imm"] == o:
                        value = patched_c._new_int(u, w)
                        new |= {(value, False)} if value is not None else set()
                    elif abs(abs(o) - u["value"]) <= 1:
                        new.add((u["value"] + abs(w) - abs(o), False))
                new |= {(abs(patched_c.bits_float(w)), True) for o, w in floats
                        if u["value"] and patched_c.float_bits(float(u["value"])) == o & 0x7FFFFFFF}
                if (6, 5) in ints and thirds and u["value"] == 6 and k not in thirds:
                    new.discard((5, False))
            out += [(k, v, f) for v, f in sorted(new) if v >= 0]
        return out

    def conversions(self, kind: str) -> list[int]:
        """Where three literals after each other are those of (x * 5 + 2) / 6."""
        def value(u: dict):
            return u["value"] if u["kind"] == "int" else real(u)
        same = [u["kind"] == kind for u in self.uses]
        return [k for k in range(len(self.uses) - 2)
                if all(same[k:k + 3]) and [value(u) for u in self.uses[k:k + 3]] == [5, 2, 6]
                and all(k + n in self.token for n in range(3))]

    def undone(self) -> tuple[set[Change], set[int]]:
        """The conversions the patch undoes outright, and its words that do."""
        moves, sums = defaultdict(set), set()
        for i in self.changed:
            b, a = self.before[i], self.after[i]
            if b >> 21 == 0x230 and b & 0x3F < 4 and a & 0x3F == 6:
                moves[b & 0x3F].add(i)  # mul.s, add.s, div.s made mov.s
            if b >> 26 == patched_c.ADDIU and b & 0xFFFF == 2 and a >> 26 == 0 and a & 0x7FF == 0x21:
                sums.add(i)             # the + 2 made + x: x * 6 / 6
        out: set[Change] = set()
        words: set[int] = set()
        floats, ints = self.conversions("float"), self.conversions("int")
        if floats and len(moves[0]) == len(moves[2]) == len(moves[3]) == len(floats):
            out |= {c for k in floats for c in ((k, 1.0, True), (k + 1, 0.0, True), (k + 2, 1.0, True))}
            words |= moves[0] | moves[2] | moves[3]
            divides = {k + 2 for k in floats}
            if not any(u["kind"] == "float" and real(u) == 6 and k not in divides for k, u in enumerate(self.uses)):
                # the 6.0 made 5.0 that nothing divides by any more
                words |= {i for i in self.changed if self.before[i] & 0xFFE0FFFF == 0x3C0040C0
                          and self.after[i] & 0xFFFF == 0x40A0}
        if sums and len(sums) == len(ints):
            out |= {c for k in ints for c in ((k + 1, 0, False), (k + 2, 5, False))}
            words |= sums
        return out, words

    def ranges(self) -> list[frozenset[Change]]:
        """Both literals of each range test the patch moves: addiu -low, sltiu count."""
        out = []
        whole = [(k, u["value"]) for k, u in enumerate(self.uses) if k in self.token and u["kind"] == "int"]
        for (i, op, low), (_, _, new_low) in zip(self.now, self.then):
            for (j, op2, count), (_, _, new_count) in zip(self.now, self.then):
                if (op != patched_c.ADDIU or low >= 0 or op2 not in (patched_c.SLTI, patched_c.SLTIU)
                        or not i < j <= i + 4 or (low, count) == (new_low, new_count)):
                    continue
                firsts = [(k, -new_low - e, False) for e in (0, 1) for k, v in whole if v == -low - e]
                lasts = [(k, new_count - new_low - e, False) for e in (0, 1) for k, v in whole if v == count - low - e]
                out += [frozenset((a, b)) for a in firsts for b in lasts if 0 < b[0] - a[0] <= 3]
        return out

    def stand_in(self, group: list[Change]) -> set[int] | None:
        """The words a group of literals of one value loads, when the patch gives each the new number."""
        k, value, is_float = group[0]
        u = self.uses[k]
        pairs = {}
        for (i, j, old), (_, _, new) in zip(self.pairs_before, self.pairs_after):
            for at in (i, j):
                pairs[at] = (old, new, {i, j} - {None})
        if is_float:
            bits = patched_c.float_bits(float(u["value"])) if u["kind"] == "int" else u["bits"] & 0x7FFFFFFF
            steps = (1, 2, 0x11) if bits & 0xFFFF else (0x10000, 0x20000, 0x50000)
            others = [patched_c.bits_float(bits + d) for d in steps]
        else:
            others = [u["value"] + d for d in (1, 5, 2, -1, 8, 11) if u["value"] + d >= 0]
        for other in others:
            own = self.owns([(g[0], other, is_float) for g in group])
            if not own:
                continue
            words = self.build([(g[0], other, is_float) for g in group])
            if is_float:
                fits = all(i in pairs and pairs[i][1] & 0x7FFFFFFF == patched_c.float_bits(value)
                           and (pairs[i][0] ^ pairs[i][1]) >> 31 == 0 for i in own)
                own |= {w for i in own if i in pairs for w in pairs[i][2] if w in self.changed}
            else:
                fits = all(self.before[i] >> 16 == self.after[i] >> 16 == words[i][0] >> 16
                           and signed(self.before[i]) + (signed(words[i][0]) - signed(self.before[i]))
                           * (value - u["value"]) // (other - u["value"]) == signed(self.after[i]) for i in own)
            if fits:
                return own
        return None

    def sixths(self, pick: set[Change], left: set[int]) -> None:
        """(x * 5 + 2) / 6 made x * 5 / 5 by its 6 alone: every such 6 the code still loads."""
        words = {i for i in left if self.after[i] == self.before[i] - 1 and self.before[i] >> 21 == patched_c.ADDIU << 5
                 and self.before[i] & 0xFFFF == 6
                 and any(w >> 26 == 0 and w & 0xFFFF == 0x1A and w >> 16 & 31 == self.before[i] >> 16 & 31
                         for w in self.before[i:i + 60])}
        sixes = [k + 2 for k in self.conversions("int") if k + 2 in self.token and k + 2 not in {c[0] for c in pick}]
        if words and len(words) == len(sixes):
            pick.update((k, 5, False) for k in sixes)
            left -= words
            return
        for k in sixes if words else []:
            if (own := self.stand_in([(k, 5, False)])) and own <= left:
                pick.add((k, 5, False))
                left -= own

    def wrong(self, changes) -> set[int] | None:
        """The words that are not the patch's with some literals changed; None for another shape."""
        words = self.build(changes)
        if words is None or len(words) != len(self.base):
            return None
        return {i for i, (w, m) in enumerate(words) if w & m != self.after[i] & m}

    def together(self, pick: set[Change], thirds: set[int]) -> set[Change]:
        """As many of the literals found as keep the code's shape when all are changed."""
        if self.wrong(pick) is not None:
            return set(pick)
        context: set[Change] = set()

        def add(group: list[Change]) -> None:
            if self.wrong(context | set(group)) is not None:
                context.update(group)
            elif len(group) > 1:
                add(group[:len(group) // 2])
                add(group[len(group) // 2:])

        add(sorted(c for c in pick if c[0] not in thirds))
        return context

    def fitting(self, singles: list[Change], words: set[int]) -> list[Change]:
        """The literals whose new number some of the words load."""
        floats = {new & 0x7FFFFFFF for (a, b, _), (_, _, new) in zip(self.pairs_before, self.pairs_after) if {a, b} & words}
        whole = {abs(new) + e for (a, _, _), (_, _, new) in zip(self.now, self.then) if a in words for e in (-1, 0, 1)}
        return [c for c in singles if (patched_c.float_bits(c[1]) in floats if c[2] else c[1] in whole)
                or self.uses[c[0]].get("folded")]

    def finish(self, singles: list[Change], pick: set[Change], left: set[int]) -> None:
        """Literals that load the patch's words only together with those already found, the nearest ones first."""
        thirds = {k + n for k in self.conversions("int") + self.conversions("float") for n in range(3)}
        places = sorted((k, i) for k, v, f in pick if (own := self.owns([(k, v, f)])) for i in [min(own)])
        for i in sorted(left):
            if i not in left:
                continue
            context = self.together(pick, thirds)
            now = self.wrong(context)
            fits = self.fitting([c for c in singles if c[0] not in {p[0] for p in pick}], {i})
            below = max((p for p in places if p[1] <= i), default=(0, 0), key=lambda p: p[1])
            above = min((p for p in places if p[1] > i), default=(len(self.uses), len(self.base)), key=lambda p: p[1])
            share = (i - below[1]) / max(above[1] - below[1], 1)
            guess = below[0] + share * (above[0] - below[0])
            near = sorted(fits, key=lambda c: abs(c[0] - guess))
            groups = [[c] for c in near[:8]]
            for size in (2, 3, 4):
                runs = [fits[j:j + size] for j in range(len(fits) - size + 1)]
                groups += sorted(runs, key=lambda g: abs(g[0][0] - guess))[:5]
            for group in groups:
                got = self.wrong(context | set(group)) if len({c[0] for c in group}) == len(group) else None
                if got is not None and got < now and i not in got:
                    pick.update(group)
                    left -= now - got
                    break

    def merged(self, singles: list[Change], pick: set[Change], left: set[int]) -> None:
        """Literals of one value the compiler loads once, wherever they are (the same call at the end of several
        cases): all of them changed, less those the code is nearer the patch's without."""
        thirds = {k + n for k in self.conversions("int") + self.conversions("float") for n in range(3)}
        families = defaultdict(list)
        for c in self.fitting(singles, left):
            if c[0] not in {p[0] for p in pick}:
                families[key_of(self.uses[c[0]]), c[1]].append(c)
        for family in sorted(families.values(), key=len):
            context = self.together(pick, thirds)
            now, group = self.wrong(context), set(family)
            if not left or now is None or not 1 < len(family) <= MERGED:
                continue
            got = self.wrong(context | group)
            for c in family:
                without = self.wrong(context | group - {c})
                if without is not None and (got is None or len(without) <= len(got)):
                    group, got = group - {c}, without
            if got is not None and got < now and left & (now - got):
                pick.update(group)
                left -= now - got

    def prove(self) -> tuple[set[Change] | None, str]:
        """The literals to change, or None and why not."""
        if why := self.ready():
            return None, why
        pick, gone = self.undone()
        left = self.changed - gone

        def take(group, own: set[int]) -> None:
            pick.update(group)
            left.difference_update(own)

        def free(group) -> bool:
            return not {c[0] for c in group} & {c[0] for c in pick}

        singles = self.candidates()
        for group in [[c] for c in singles] + self.ranges():
            if left and free(group) and (own := self.helps(group)) and own <= left:
                take(group, own)
        self.sixths(pick, left)
        self.finish(singles, pick, left)
        budget = len(self.built) + BUDGET
        families = defaultdict(list)
        for c in self.fitting(singles, left):
            if free([c]):
                families[key_of(self.uses[c[0]]), c[1]].append(c)
        # One load can serve several literals after each other: try runs of them.
        for family in families.values():
            for size in range(1, 9):
                for group in [family[i:i + size] for i in range(len(family) - size + 1)]:
                    if left and len(self.built) < budget and free(group) and (own := self.stand_in(group)) and own <= left:
                        take(group, own)
        self.merged(singles, pick, left)
        if left:
            i = min(left)
            return None, f"{len(left)} words left, first +{i * 4:X} {self.before[i]:08X} to {self.after[i]:08X}"
        return pick, ""


_compiler: Compiler | None = None


def _start(decomp: Path) -> None:
    global _compiler
    _compiler = Compiler(decomp)


def _one(job: tuple[str, dict]) -> tuple[str, set[Change] | None, str]:
    name, use = job
    changes, why = Function(_compiler, name, use).prove()
    return name, changes, why


def main(argv: list[str] | None = None) -> int:
    """Prove the functions named, or every one the table has no row for."""
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--decomp", type=Path, required=True, help="the decompilation, set up for its tools/check.py")
    ap.add_argument("--uses", type=Path, required=True, help="what hostgen.py --patched-c-uses wrote")
    ap.add_argument("--table", type=Path, required=True, help="the table the rows go to (tables/pal60_c.tsv)")
    ap.add_argument("--jobs", type=int, default=os.cpu_count())
    ap.add_argument("names", nargs="*")
    args = ap.parse_args(argv)
    table = args.table.resolve()
    uses = pickle.loads(args.uses.read_bytes())
    rows = patched_c.read(table)
    names = args.names or [n for n, u in uses.items() if u and n not in rows]
    why: Counter = Counter()
    # A worker's tables of the levels grow: it is replaced after some functions.
    with Pool(args.jobs, _start, (args.decomp.resolve(),), maxtasksperchild=40) as pool:
        for name, changes, reason in pool.imap_unordered(_one, [(n, uses[n]) for n in names if uses.get(n)]):
            print(f"{name}: {'proved' if changes else reason}", flush=True)
            why["proved" if changes else "not"] += 1
            if changes:
                new = {k: ("f", patched_c.float_bits(v)) if f else ("i", v) for k, v, f in changes}
                rows[name] = (uses[name]["fp"], {"f": {}, "i": {}, "n": new})
                patched_c.write(table, rows)
    print(f"literal_proof: {why['proved']} proved, {why['not']} not")
    return 0


if __name__ == "__main__":
    sys.exit(main())
