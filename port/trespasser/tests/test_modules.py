# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Tests for levels that are relocatable modules (modules.py), the functions that they share (shared_modules.py),
the tables of their names (module_names.py) and C++ sources read as C (cxx_c.py).

    python3 -m unittest port/trespasser/tests/test_modules.py

The modules, their objects and the C are the tests' own, byte by byte; the ones that translate need Clang.
"""
from __future__ import annotations

import contextlib
import hashlib
import io
import json
import shutil
import struct
import sys
import tempfile
import unittest
import zlib
from dataclasses import dataclass
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))

from translator.csource import cxx_c  # noqa: E402
from translator import hostgen  # noqa: E402
from translator.match import module_names  # noqa: E402
from translator.catalogue import modules  # noqa: E402
from translator.catalogue import shared_modules  # noqa: E402
from translator.catalogue.modules import R_26, R_32, R_HI16, R_LO16  # noqa: E402

PACKED = {R_LO16: 0, R_HI16: 1, R_26: 2, R_32: 3}


@dataclass(frozen=True)
class Level:
    """One of the test's modules: where its bodies are, its code's end, its data and where the game loads it. Both
    levels have the first body, which calls the one at `called`, and the second; the other level has one more."""
    base: int
    first: int
    second: int
    called: int
    code_end: int
    counter: int
    table: int
    end: int
    third: int = 0


# The counter is far enough that its lower half is negative.
ONE = Level(0x00D00000, 0x80, 0xA0, 0xA0, 0xC0, 0x18010, 0x18014, 0x18020)
TWO = Level(0x00C80000, 0xC0, 0x80, 0xA0, 0xE0, 0x0140, 0x0100, 0x0160, third=0xA0)
FIRST_WORDS = [0x3C020000, 0x8C420000, 0x0C000000, 0x3C030000, 0x24630000, 0x03E00008, 0, 0]
SECOND_WORDS = [0x3C040000, 0x24840000, 0x0C000000, 0x03E00008, 0, 0, 0, 0]
THIRD_WORDS = [0x24020007, 0x03E00008, 0, 0, 0, 0, 0, 0]
SYMBOLS = {"print_number": 0x01E00000, "boot_state": 0x01F00000}


def module_file(level: Level) -> bytes:
    """The module as the disc has it: its references to itself hold offsets, the ones by name only a record."""
    image = bytearray(level.end)
    for start, words in ((level.first, FIRST_WORDS), (level.second, SECOND_WORDS), (level.third, THIRD_WORDS)):
        if start:
            struct.pack_into("<8I", image, start, *words)

    def put(at: int, value: int) -> None:
        struct.pack_into("<I", image, at, struct.unpack_from("<I", image, at)[0] | value)
    # The first: the counter's address, then a call and boot_state + 4 by name.
    first, second = level.first, level.second
    put(first, (level.counter + 0x8000) >> 16)
    put(first + 4, level.counter & 0xFFFF)
    put(first + 8, level.called >> 2)
    # The second: the table's address, then a call of print_number by name.
    put(second, (level.table + 0x8000) >> 16)
    put(second + 4, level.table & 0xFFFF)
    put(level.table, second)
    own = sorted([(first, R_HI16), (first + 4, R_LO16), (first + 8, R_26), (second, R_HI16), (second + 4, R_LO16),
                  (level.table, R_32)])
    symbols = [("", 0, 0), ("print_number", 0, 1), ("boot_state", 0, 1), ("lib_main", first, 2)]
    named = [(second + 8, R_26, 1, 0), (first + 0xC, R_HI16, 2, 4), (first + 0x10, R_LO16, 2, 4)]
    relocations = b"".join(struct.pack("<IIi", at, symbol << 8 | kind, more) for at, kind, symbol, more in named)
    symbols_at = level.end + len(relocations)
    strings_at = symbols_at + 12 * len(symbols)
    table, strings = b"", b""
    for name, offset, kind in symbols:
        table += struct.pack("<IIHBB", strings_at + len(strings), offset, 0, kind, 0)
        strings += name.encode() + b"\0"
    packed_at = strings_at + len(strings)
    # A distance from the reference before it where that fits, else the offset itself.
    packed, before = b"", 0
    for at, kind in own:
        near = 0 < at - before < 0x100
        packed += bytes([at - before | PACKED[kind]]) if near else bytes([PACKED[kind]]) + struct.pack("<I", at)
        before = at
    packed += bytes([0]) + struct.pack("<I", 0)
    struct.pack_into("<15I", image, 0, 0x32524E53, level.end, len(named), symbols_at, len(symbols), 0x80, second, 0, 0, 0,
                     0x80, 0, 0, packed_at, 0)
    return bytes(image) + relocations + table + strings + packed


def object_file(functions: dict[str, int], words: list[int], uses: list[tuple[int, int, str]]) -> bytes:
    """A compiled body: WORDS in .text, FUNCTIONS and where they start, and a relocation for each of USES (offset, kind,
    name)."""
    code = struct.pack(f"<{len(words)}I", *words)
    names = list(dict.fromkeys(name for _at, _kind, name in uses))
    strings = b"\0"
    symbols = bytes(16)
    order = [*functions, *(n for n in names if n not in functions)]
    for name in order:
        section, info = (1, 0x12) if name in functions else (0, 0x10)
        symbols += struct.pack("<IIIBBH", len(strings), functions.get(name, 0), 0, info, 0, section)
        strings += name.encode() + b"\0"
    relocations = b"".join(struct.pack("<II", at, (order.index(name) + 1) << 8 | kind) for at, kind, name in uses)
    section_names = b"\0.text\0.rel.text\0.symtab\0.strtab\0.shstrtab\0"
    parts = [code, relocations, symbols, strings, section_names]
    offsets, at = [], 52
    for part in parts:
        offsets.append(at)
        at += (len(part) + 3) & ~3
    header = struct.pack("<16sHHIIIIIHHHHHH", b"\x7fELF\1\1\1" + bytes(9), 1, 8, 1, 0, 0, at, 0, 52, 0, 0, 40, 6, 5)
    section = lambda name, kind, i, link=0, info=0: struct.pack(  # noqa: E731
        "<10I", section_names.index(name), kind, 0, 0, offsets[i], len(parts[i]), link, info, 4, 0)
    table = (bytes(40) + section(b".text", 1, 0) + section(b".rel.text", 9, 1, 3, 1) + section(b".symtab", 2, 2, 4, 1)
             + section(b".strtab", 3, 3) + section(b".shstrtab", 3, 4))
    return header + b"".join(p.ljust((len(p) + 3) & ~3, b"\0") for p in parts) + table


# The first body's source was written for another module: it spells offsets that are something else here.
FIRST = '''#include "shared.h" /* sha256: {hash} */
/* func_000080 stays as it is in a comment. */
extern int D_00000004;   /* boot_state + 4, by an offset its author did not know */
extern int func_0555A0(int);
extern void test_print(int);
int func_055580(int amount) {{
    D_018F10 += amount;
    D_00000004 = D_018F10_again[0];
    return func_0555A0(D_00000004);
}}
void func_055598(void) {{}}
'''
SHARED = '''extern int D_018F10;
extern int D_018F10_again[] __asm__("D_018F10");
extern int D_007777;
'''
SECOND = '''extern int D_00018014[];
extern "C" int print_number(int);
struct Row { int code; };
extern "C" int func_0000A0(int value) {
    bool known = D_00018014[0] != 0;
    return known ? print_number(value) : 0;
}
'''
# The same body as another level's source has it, which says that it returns nothing.
SECOND_AGAIN = "extern int D_000100[];\nextern int print_number(int);\nvoid func_000080(int v) { if (D_000100[0]) print_number(v); }\n"
THIRD = "int func_0000A0(int value) { return 7; }\n"
OTHER, SECOND_AT, AGAIN_AT, THIRD_AT = ("src/levels/shared/other.c", "src/levels/01_first/second.cc",
                                        "src/levels/02_next/again.c", "src/levels/02_next/third.c")
BODIES = [("LEVEL_01.REL", "0x000080", OTHER), ("LEVEL_01.REL", "160", SECOND_AT), ("LEVEL_02.REL", "0x0000C0", OTHER),
          ("LEVEL_02.REL", "0x000080", AGAIN_AT), ("LEVEL_02.REL", "0x0000A0", THIRD_AT)]
# What the first body calls is its second in one level, and the third in the other.
VARYING = f"varies_L01_00D000A0_{zlib.crc32(b'1:A0,2:A0'):08X}"


class Tree(unittest.TestCase):
    """A decompilation with two modules and the port's folder for it, in a folder of their own."""

    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        root = Path(self.folder.name)
        self.source, self.game, self.objects = root / "decomp", root / "game", root / "objects"
        files = {"LEVEL_01.REL": module_file(ONE), "LEVEL_02.REL": module_file(TWO)}
        sources = {OTHER: FIRST.format(hash="0" * 64), SECOND_AT: SECOND, AGAIN_AT: SECOND_AGAIN, THIRD_AT: THIRD}
        for path, text in {
            **sources, "src/levels/shared/shared.h": SHARED,
            "src/boot/main.c": "extern int state;\nint func_01E00100(void) { return state; }\n",
            "config/levels/bodies.tsv": "module\toffset\tsize\tsource\n" + "".join(
                f"{module}\t{at}\t32\t{source}\n" for module, at, source in BODIES),
            "config/levels/code_intervals.tsv": "module\tstart\tend_exclusive\n" + "".join(
                f"LEVEL_{n:02d}.REL\t0x80\t0x{level.code_end:X}\n" for n, level in ((1, ONE), (2, TWO))),
            "config/levels/modules.tsv": "path\tsize\tsha256\n" + "".join(
                f"LVL/{name}\t{len(data)}\t{hashlib.sha256(data).hexdigest()}\n" for name, data in files.items()),
            "config/levels/body_sources.tsv": "source\tsource_sha256_lf\n" + "".join(
                f"{name}\t{hashlib.sha256(text.encode()).hexdigest()}\n" for name, text in sources.items()),
            "config/boot/symbols.tsv": "symbol\taddress\n" + "".join(f"{n}\t0x{a:08X}\n" for n, a in SYMBOLS.items()),
        }.items():
            (self.source / path).parent.mkdir(parents=True, exist_ok=True)
            (self.source / path).write_text(text, encoding="utf-8", newline="\n")
        (self.source / "baserom/LVL").mkdir(parents=True)
        for name, data in files.items():
            (self.source / "baserom/LVL" / name).write_bytes(data)
        self.objects.mkdir()
        for name, functions, words, uses in (
                ("other", {"func_055580": 0, "func_055598": 0x18}, FIRST_WORDS, [(0, R_HI16, "D_018F10"), (4, R_LO16, "D_018F10"), (8, R_26, "func_0555A0"),
                                                       (12, R_HI16, "D_00000004"), (16, R_LO16, "D_00000004")]),
                ("second", {"func_0000A0": 0}, SECOND_WORDS, [(0, R_HI16, "D_00018014"), (4, R_LO16, "D_00018014"),
                                                         (8, R_26, "print_number")]),
                ("again", {"func_000080": 0}, SECOND_WORDS, [(0, R_HI16, "D_000100"), (4, R_LO16, "D_000100"),
                                                        (8, R_26, "print_number")]),
                ("third", {"func_0000A0": 0}, THIRD_WORDS, [])):
            (self.objects / f"body_{name}.o").write_bytes(object_file(functions, words, uses))
        self.game.mkdir()
        self.config = {
            "id": "test", "title": "Test", "sources": ["src/boot"], "includes": ["src/boot"],
            "names": {"code": [r"^func_L(?P<overlay>\d\d)_(?P<addr>[0-9A-F]{8})(?:_\d+)?$", r"^func_(?P<addr>01E[0-9A-F]{5})$"],
                      "data": [r"^D_L(?P<overlay>\d\d)_(?P<addr>[0-9A-F]{8})(?:_\d+)?$", r"^D_(?P<addr>01F[0-9A-F]{5})$"]},
            "modules": {"names": "tables", "programs": [
                {"overlay": 1, "folder": "01_first", "file": "LVL/LEVEL_01.REL", "base": f"0x{ONE.base:08X}"},
                {"overlay": 2, "folder": "02_next", "file": "LVL/LEVEL_02.REL", "base": f"0x{TWO.base:08X}"}]}}
        self.write_config()

    def write_config(self, **more) -> None:
        """hostgen.json, with MORE in it."""
        self.config.update(more)
        (self.game / "hostgen.json").write_text(json.dumps(self.config))

    def write_tables(self, *options: str) -> tuple[int, str]:
        """module_names.py on the tree: its exit code and what it says."""
        said = io.StringIO()
        with contextlib.redirect_stdout(said), contextlib.redirect_stderr(said):
            code = module_names.main(["--game", str(self.game / "hostgen.json"), "--source", str(self.source),
                                      "--objects", str(self.objects), "--jobs", "1", *options])
        return code, said.getvalue()

    def view(self) -> modules.Modules:
        """The tree's modules."""
        return modules.configured(self.source, self.game, self.config)


class ModuleFile(unittest.TestCase):
    def test_every_reference_is_found(self):
        module = modules.Module("LEVEL_01.REL", module_file(ONE))
        self.assertEqual({at: (s.kind, s.symbol) for at, s in module.sites.items()}, {
            0x80: (R_HI16, None), 0x84: (R_LO16, None), 0x88: (R_26, None), 0x8C: (R_HI16, "boot_state"),
            0x90: (R_LO16, "boot_state"), 0xA0: (R_HI16, None), 0xA4: (R_LO16, None), 0xA8: (R_26, "print_number"),
            ONE.table: (R_32, None)})
        self.assertEqual(module.sites[0x80].whole, ONE.counter)
        self.assertEqual(module.exports, {"lib_main": 0x80})

    def test_the_image_at_its_address(self):
        module = modules.Module("LEVEL_01.REL", module_file(ONE))
        image = module.relocated(ONE.base, SYMBOLS)
        word = lambda at: struct.unpack_from("<I", image, at)[0]  # noqa: E731
        self.assertEqual(len(image), ONE.end)
        # The counter is at 0x00D18010: its lower half is negative, so the upper one is a step higher.
        self.assertEqual((word(0x80), word(0x84)), (0x3C0200D2, 0x8C428010))
        self.assertEqual(word(0x88), 0x0C000000 | (ONE.base + 0xA0) >> 2)
        self.assertEqual((word(0x8C), word(0x90)), (0x3C0301F0, 0x24630004))
        self.assertEqual(word(0xA8), 0x0C000000 | SYMBOLS["print_number"] >> 2)
        self.assertEqual(word(ONE.table), ONE.base + 0xA0)
        self.assertEqual(word(0x94), FIRST_WORDS[5])

    def test_a_place_the_loader_would_not_give(self):
        with self.assertRaises(modules.ModuleError):
            modules.Module("LEVEL_01.REL", module_file(ONE)).relocated(ONE.base + 0x10, SYMBOLS)


class Shared(unittest.TestCase):
    def test_the_same_order_in_both(self):
        self.assertEqual(shared_modules.aligned("abcxde", "abyxde"), [(0, 0), (1, 1), (3, 3), (4, 4), (5, 5)])
        # What is there twice goes with its neighbours.
        self.assertEqual(shared_modules.aligned("raxrbx", "axrbxr"), [(1, 0), (2, 1), (3, 2), (4, 3), (5, 4)])

    def test_copies_in_one_module_are_functions_of_their_own(self):
        self.assertEqual(shared_modules.shared({1: {0: "a", 4: "b", 8: "b"}, 2: {0: "b", 4: "a", 8: "b", 12: "b"}}),
                         [{1: 0, 2: 4}, {1: 4, 2: 8}, {1: 8, 2: 12}, {2: 0}])

    def test_the_first_module_has_the_name(self):
        self.assertEqual(shared_modules.shared({5: {0: "a"}, 1: {8: "a"}}), [{5: 0, 1: 8}])


class Interfaces(unittest.TestCase):
    def takes(self, source: str) -> tuple[str, str]:
        said = module_names.interface(source)
        return said.takes, said.returns

    def test_what_goes_in_which_register(self):
        self.assertEqual(self.takes("typedef float f32; typedef struct { int a; } Pair; typedef unsigned long long u64;\n"
                                    "extern int g(float) __asm__(\"func_1\");\nstatic int h(int a) { return a; }\n"
                                    "f32 func_2(const float *p, f32 x, Pair q,\n    u64 bits, int (*back)(void)) { return x; }\n"),
                         ("ifrli", "f"))
        self.assertEqual(self.takes("void *func_1(void)\n{\n    if (g(1)) {\n        return 0;\n    }\n}\n"), ("", "i"))
        self.assertEqual(self.takes('extern "C" void func_1(int a) {}\nvoid func_2(float b) {}\n'), ("i;f", "v"))
        self.assertEqual(self.takes("int func_1(a, b) int a; float b; { return a; }\n"), ("(a, b)", "i"))
        # A type of a header: by its name.
        self.assertEqual(self.takes("Vec func_1(Mode m) { }"), ("<Mode>", "<Vec>"))


class Names(Tree):
    def test_the_same_code_that_takes_other_things_is_another_function(self):
        # A body that only calls another hands on what is in the registers: its C has to name it.
        path = self.source / AGAIN_AT
        text = path.read_text().replace("func_000080(int v)", "func_000080(int v, float unused)")
        path.write_text(text)
        pins = self.source / "config/levels/body_sources.tsv"
        pins.write_text(pins.read_text().replace(hashlib.sha256(SECOND_AGAIN.encode()).hexdigest(),
                                                 hashlib.sha256(text.encode()).hexdigest()))
        code, said = self.write_tables()
        self.assertEqual(code, 0, said)
        self.assertEqual([row[0] for row in self.rows("functions.tsv")], ["01:000080", "01:0000A0", "02:000080", "02:0000A0"])

    def rows(self, name: str) -> list[list[str]]:
        return [line.split("\t") for line in (self.game / "tables" / name).read_text().splitlines() if line[0] != "#"]

    def test_the_tables_have_what_the_names_do_not_say(self):
        code, said = self.write_tables()
        self.assertEqual(code, 0, said)
        first, second, third = self.rows("functions.tsv")
        # D_007777 is declared and never used, and D_018F10_again is a second declaration: its label is the name.
        self.assertEqual([first[0], *first[2:]], [
            "01:000080", "02:0000C0", "D_00000004=@boot_state+4 D_007777=- D_018F10=018010 D_018F10_again=- "
            "func_055580=000080 func_055598=000098 func_0555A0=0000A0", "func_0555A0@02=0000A0"])
        self.assertEqual([second[0], *second[2:]], ["01:0000A0", "02:000080"])
        self.assertEqual(third[0], "02:0000A0")
        self.assertEqual(self.rows("data.tsv"), [["01:018010", "02:000140"], ["01:018014", "02:000100"]])
        self.assertEqual(self.write_tables("--check")[0], 0)

    def test_the_c_that_says_what_it_returns(self):
        # The order of the modules turned round: the second body's home is LEVEL_02, whose C returns nothing.
        self.config["modules"]["programs"].reverse()
        self.write_config()
        self.write_tables()
        row = next(r for r in self.rows("functions.tsv") if r[0] == "02:000080")
        self.assertEqual(row[5:], ["01"])
        view, out = self.view(), Path(self.folder.name) / "out"
        view.write(out, 1)
        self.assertIn("int func_L02_00C80080(int value)", (out / "modules/levels/02_next/000080.c").read_text())

    def test_check_finds_an_old_table(self):
        self.write_tables()
        path = self.game / "tables/functions.tsv"
        path.write_text(path.read_text().replace("018010", "018014"))
        code, said = self.write_tables("--check")
        self.assertEqual(code, 1)
        self.assertIn("OUT OF DATE", said)
        self.assertIn("018014", path.read_text())

    def test_an_object_of_another_body_is_refused(self):
        (self.objects / "body_second.o").write_bytes((self.objects / "body_other.o").read_bytes())
        code, said = self.write_tables()
        self.assertEqual(code, 1)
        self.assertIn("second.cc at 01:0000A0", said)
        self.assertFalse((self.game / "tables").exists())

    def test_a_changed_module_is_refused(self):
        path = self.source / "baserom/LVL/LEVEL_01.REL"
        data = bytearray(path.read_bytes())
        data[0x94] ^= 1
        path.write_bytes(data)
        self.assertIn("is not the one", self.write_tables()[1])
        pins = self.source / "config/levels/modules.tsv"
        pins.write_text(pins.read_text().replace(hashlib.sha256(module_file(ONE)).hexdigest(), hashlib.sha256(data).hexdigest()))
        self.assertIn("another instruction at +0x14", self.write_tables()[1])

    def test_the_units(self):
        self.write_tables()
        view, out = self.view(), Path(self.folder.name) / "out"
        self.assertEqual(view.units(), ["modules/levels/01_first/000080.c", "modules/levels/01_first/0000A0.c",
                                        "modules/levels/02_next/0000A0.c"])
        view.write(out, 1)
        first = (out / view.units()[0]).read_text()
        # Its own name, the module's data by any name, a call, and a place inside a thing of the executable.
        self.assertIn("int func_L01_00D00080(int amount) {", first)
        self.assertIn("D_L01_00D18010 += amount;", first)
        self.assertIn("D_01F00004 = unref_D_018F10_again[0];", first)
        self.assertIn('extern int unref_D_018F10_again[] __asm__("D_L01_00D18010");', first)
        self.assertIn(f"return {VARYING}(D_01F00004);", first)
        self.assertIn("/* func_000080 stays as it is in a comment. */", first)
        self.assertIn("test_print", first)
        # The C++ one is C, with the executable's function by its name.
        second = (out / view.units()[1]).read_text()
        self.assertIn("_Bool known = D_L01_00D18014[0] != 0;", second)
        self.assertIn("print_number(value)", second)
        self.assertNotIn('"C"', second)
        tables = view.tables(out)
        self.assertEqual([Path(t).read_text() for t in tables["catalogues"]], [
            "func_L01_00D00080\t0x00D00080\t32\nfunc_L01_00D00098\t0x00D00098\t0\nfunc_L01_00D000A0\t0x00D000A0\t32\nfunc_L02_00C800A0\t0x00C800A0\t32\n"])
        self.assertEqual(Path(tables["symbols"][0]).read_text(), "unref_D_007777 = 0x00000000;\n")
        self.assertEqual(view.places(out), {
            "modules": [[1, ONE.base], [2, TWO.base]],
            # The second one that a source defines has its place in each level too.
            "functions": {"func_L01_00D00080": [[1, 0xD00080], [2, 0xC800C0]],
                          "func_L01_00D00098": [[1, 0xD00098], [2, 0xC800D8]],
                          "func_L01_00D000A0": [[1, 0xD000A0], [2, 0xC80080]], "func_L02_00C800A0": [[2, 0xC800A0]]},
            "looked_up": {"D_L01_00D18010": [[1, 0xD18010], [2, 0xC80140]], "D_L01_00D18014": [[1, 0xD18014], [2, 0xC80100]],
                          VARYING: [[1, 0xD000A0], [2, 0xC800A0]]}})

    def test_a_function_from_its_instructions_is_each_modules_own(self):
        self.write_tables()
        self.write_config(from_assembly=["func_L01_00D000A0"], skip=["modules/levels/01_first/000080.c"])
        view, out = self.view(), Path(self.folder.name) / "out"
        self.assertEqual(view.copies("func_L01_00D000A0"), ["func_L01_00D000A0", "func_L02_00C80080"])
        self.assertEqual(view.copies("func_L02_00C800A0"), ["func_L02_00C800A0"])
        # The one in "skip" has no unit, in any module.
        self.assertEqual(view.units(), ["modules/levels/01_first/0000A0.c", "modules/levels/02_next/000080.c",
                                        "modules/levels/02_next/0000A0.c"])
        view.write(out, 1)
        self.assertIn("int func_L02_00C80080(int value)", (out / "modules/levels/02_next/000080.c").read_text())
        self.assertIn("D_L02_00C80100[0]", (out / "modules/levels/02_next/000080.c").read_text())
        self.assertEqual(view.places(out)["looked_up"], {})

    def test_a_source_that_names_other_things_stops(self):
        self.write_tables()
        path = self.source / SECOND_AT
        path.write_text(path.read_text().replace("D_00018014", "D_00018018"))
        with self.assertRaises(modules.ModuleError) as said:
            self.view().write(Path(self.folder.name) / "out", 1)
        self.assertIn("second.cc at 01:0000A0: it has other names than functions.tsv", str(said.exception))

    def test_a_table_of_other_bodies_stops(self):
        self.write_tables()
        path = self.source / "config/levels/bodies.tsv"
        path.write_text(path.read_text() + f"LEVEL_02.REL\t0xC0\t32\t{THIRD_AT}\nLEVEL_01.REL\t0xC0\t32\t{THIRD_AT}\n")
        with self.assertRaises(modules.ModuleError) as said:
            self.view()
        self.assertIn("functions.tsv has 5 of 6 bodies", str(said.exception))

    def test_a_second_name_of_one_thing(self):
        self.write_tables()
        writer = modules.Writer(self.view())
        first = writer.layout.functions[0]
        self.assertEqual(writer.new_names(first, {"D_1": "018010", "D_1_f": "018010", "size": "#1C", "own": "000080"})[0], {
            "D_1": "D_L01_00D18010", "D_1_f": "D_L01_00D18010_1", "size": "D_0000001C", "own": "func_L01_00D00080"})

    def test_the_block_of_assembly(self):
        block = ('__asm__ __volatile__(\n "lq $8, 0(%1)\\n\\tnop\\n\\tlq $9, 16(%1)\\n\\tnop\\n\\tlq $10, 32(%1)\\n\\tnop\\n\\t"\n'
                 '"sq $8, 0(%0)\\n\\tnop\\n\\tsq $9, 16(%0)\\n\\tnop\\n\\tsq $10, 32(%0)"\n'
                 ': : "r"(to), "r"(&from->joint) : "$8", "$9", "$10", "memory");')
        self.assertEqual(modules.assembly_as_c(f"{{ {block} }}"), "{ *to = from->joint; }")

    def test_the_disc_as_the_assembly_stage_reads_it(self):
        self.write_tables()
        parts = modules.retail_parts(self.view().retail_programs(), folder=self.source / "baserom")[1]
        self.assertEqual([(p.name, p.base, len(p.data), p.code) for p in parts], [
            ("header", ONE.base, 0x80, False), ("text", ONE.base + 0x80, ONE.code_end - 0x80, True),
            ("data", ONE.base + ONE.code_end, ONE.end - ONE.code_end, False)])
        self.assertEqual(modules.retail_parts(self.view().retail_programs(), folder=self.source), {})


@unittest.skipUnless(shutil.which("clang"), "needs Clang")
class Translated(Tree):
    def arguments(self) -> list[str]:
        """hostgen's, for the tree."""
        return ["--game", str(self.game / "hostgen.json"), "--source", str(self.source),
                "--out", str(Path(self.folder.name) / "gen"), "--jobs", "1", "--quiet"]

    def test_a_program_with_modules(self):
        self.write_tables()
        out, arguments = Path(self.folder.name) / "gen", self.arguments()
        listed = io.StringIO()
        with contextlib.redirect_stdout(listed):
            self.assertEqual(hostgen.main([*arguments, "--list"]), 0)
        self.assertIn("modules/levels/01_first/000080.c\n", listed.getvalue())
        self.assertEqual(hostgen.main(arguments), 0)
        for unit in listed.getvalue().split():
            self.assertTrue((out / unit).is_file(), unit)
        functions = (out / "functions.c").read_text()
        for name, address in (("func_L01_00D00080", 0xD00080), ("func_L01_00D00080", 0xC800C0),
                              ("func_L01_00D00098", 0xC800D8),
                              ("func_L01_00D000A0", 0xC80080), ("func_L02_00C800A0", 0xC800A0)):
            self.assertIn(f'{{0x{address:08X}u, (openrac_host_fn){name}, "{name}"}}', functions)
        # The table that the shared functions look in, and a call of what is another function in each level.
        self.assertIn("static const gaddr k_places_02[] = {\n    0x00C80140u, 0x00C80100u, 0x00C800A0u,\n};", functions)
        self.assertIn("{2, 0x00C80000u, k_places_02},", functions)
        self.assertIn("openrac_guest_set_module_places(k_module_places, 2, 3);", functions)
        first = (out / "modules/levels/01_first/000080.c").read_text()
        self.assertRegex(first, r"GREF\(int, OPENRAC_PLACE\(0\)\)")
        self.assertRegex(first, r"GFN\(int \(\*\)\(int\), OPENRAC_PLACE\(2\)\)")
        self.assertNotIn(VARYING, (out / "stubs.c").read_text() + (out / "game_protos.h").read_text())
        # Nothing changed: the second run writes nothing; a changed source of a module does.
        stamp = (out / "inputs.sha256").read_text()
        self.assertEqual(hostgen.main(arguments), 0)
        self.assertEqual((out / "inputs.sha256").read_text(), stamp)
        path = self.source / SECOND_AT
        path.write_text(path.read_text().replace(": 0;", ": 2;"))
        self.assertEqual(hostgen.main(arguments), 0)
        self.assertNotEqual((out / "inputs.sha256").read_text(), stamp)

    def test_an_old_table_stops_the_build(self):
        self.write_tables()
        path = self.source / "src/levels/shared/shared.h"
        path.write_text(path.read_text().replace("D_007777", "D_008888"))
        said = io.StringIO()
        with contextlib.redirect_stderr(said):
            code = hostgen.main(self.arguments())
        self.assertEqual(code, 1)
        self.assertIn("module_names.py", said.getvalue())

    def test_a_shared_function_with_no_c_stops_the_build(self):
        # Its instructions are those of one level: run in the other, they would read the first one's data.
        self.write_tables()
        path = self.source / SECOND_AT
        path.write_text(path.read_text().replace("bool known", "static __typeof__(int[value]) *row; bool known"))
        said = io.StringIO()
        with contextlib.redirect_stderr(said):
            code = hostgen.main(self.arguments())
        self.assertEqual(code, 1)
        self.assertIn("func_L01_00D000A0 is in several modules and has no C", said.getvalue())


class CxxAsC(unittest.TestCase):
    def convert(self, text: str) -> str:
        with tempfile.TemporaryDirectory() as folder:
            return cxx_c.convert(text, Path(folder) / "unit.cc")

    def test_a_reference_is_a_pointer(self):
        out = self.convert("struct Vec { float x; };\nstatic void Grow(Vec &v, const float &by) { v.x += by; }\n"
                           "void f(Vec *p) { Grow(*p, p->x); }\n")
        out = " ".join(out.split())
        self.assertIn("typedef struct Vec Vec;", out)
        self.assertIn("Grow(Vec *v, float by) { (*v).x += by; }", out)
        self.assertIn("Grow(p, p->x)", out)

    def test_an_empty_constructor_goes(self):
        out = self.convert("struct Box { Box() {} int size; };\nint f(void) { Box b; b.size = 1; return b.size; }\n")
        self.assertNotIn("Box()", out)
        self.assertIn("int size;", out)

    def test_a_loop_variable_has_a_block(self):
        out = self.convert("int f(int n) { int s = 0; for (int i = 0; i < n; i++) s += i; return s; }\n")
        self.assertIn("{ int i = 0; for ( ; i < n; i++) s += i; }", " ".join(out.split()).replace("(;", "( ;"))

    def test_what_it_does_not_know(self):
        for text, why in {"class A { int x; };": "class", "void f() { throw 1; }": "throw",
                          "struct S { S() { x = 1; } int x; };": "a constructor or destructor that does something",
                          "int &f(int *p) { return *p; }": "a result by reference"}.items():
            with self.assertRaises(cxx_c.NotC) as said:
                self.convert(text)
            self.assertEqual(str(said.exception), why)

    @unittest.skipUnless(shutil.which("clang"), "needs Clang")
    def test_a_template_is_the_functions_made_of_it(self):
        out = self.convert("template <class T> static T Larger(T a, T b) { return a > b ? a : b; }\n"
                           "int f(int a, float b) { return Larger(a, 2) + (int)Larger(b, 1.0f); }\n")
        self.assertNotIn("template", out)
        self.assertIn("static int Larger(int a, int b)", out)
        self.assertIn("static float Larger_2(float a, float b)", out)
        self.assertIn("Larger(a, 2) + (int)Larger_2(b, 1.0f)", out)


if __name__ == "__main__":
    unittest.main()
