# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""discdiff.py's reading of the C it checks, and which calls it takes for the same (no disc needed; the
calls' test needs Clang).

    python3 -m unittest discover -s port/trespasser/tests -p test_discdiff.py
"""
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.proof import discdiff

GP = 0x001DC8B0


def lui(register: int, high: int) -> int:
    return 0x3C000000 | register << 16 | high


def addiu(to: int, of: int, low: int) -> int:
    return 0x24000000 | of << 21 | to << 16 | low & 0xFFFF


def lw(to: int, of: int, low: int) -> int:
    return 0x8C000000 | of << 21 | to << 16 | low & 0xFFFF


class PatchedTest(unittest.TestCase):
    """The words of hostgen.json "retail_patches" that go into the disc's side."""

    def disc(self) -> discdiff.Disc:
        disc = discdiff.Disc.__new__(discdiff.Disc)
        disc.patches = [["levels", "func_L39_00510000", "8", "24020005", "24020006"],
                        ["mp_core", "func_00195C7C", "0", "26420014", "26420010"],
                        ["mp_core", "func_001959F8", "4", "24020019", "2402001E"],
                        ["mp_core", "func_00180000", "0", "24020019", "2402001E"]]
        return disc

    def test_a_level_function_takes_its_own_rows(self):
        place = discdiff.Place("levels", 39, 0x00510000, 0x40)
        self.assertEqual(self.disc().patched("func_L39_00510000", place), {8: 0x24020006})
        self.assertEqual(self.disc().patched("func_L39_00520000", place), {})

    def test_the_executables_rows_go_by_their_address(self):
        # A row can name a place inside the function (func_00195C7C, in func_001959F8).
        place = discdiff.Place("mp_core", 0, 0x001959F8, 0x2F0)
        self.assertEqual(self.disc().patched("func_001959F8", place), {4: 0x2402001E, 0x284: 0x26420010})


class MovedFromTest(unittest.TestCase):
    """Up Your Arsenal's func_L13_003ABD48, level 13's copy, has level 16's names in its C."""

    def disc(self) -> discdiff.Disc:
        disc = discdiff.Disc.__new__(discdiff.Disc)
        places = {13: 0x003ABD48, 16: 0x003D8058}
        disc.level_copies = {(level, at): places for level, at in places.items()}
        disc.level_copies |= {(level, at): {13: 0x00410000, 16: 0x00420000}
                              for level, at in ((13, 0x00410000), (16, 0x00420000))}
        disc.gp = {"level_13": GP, "level_16": GP}
        code = {13: (lui(2, 0x2F), addiu(2, 2, 0x100), lw(3, 28, 0x20)),
                16: (lui(2, 0x30), addiu(2, 2, -0x200), lw(3, 28, 0x40))}
        disc.words = lambda place, _at, _count: code[place.level]
        return disc

    def moved(self, text: str) -> list[tuple[int, int, int]]:
        return self.disc().moved_from("func_L13_003ABD48", discdiff.Place("levels", 13, 0x003ABD48, 12), text)

    def test_an_address_goes_where_the_same_instruction_of_the_copy_has_it(self):
        self.assertEqual(self.moved("GREF(s32, OPENRAC_LDATA(16, 0x002FFE00u)) + OPENRAC_LDATA(16, 0x001DC8F0u)"),
                         [(16, 0x001DC8F0, 0x001DC8D0), (16, 0x002FFE00, 0x002F0100)])

    def test_a_field_goes_with_its_record(self):
        self.assertEqual(self.moved("OPENRAC_LDATA(16, 0x002FFE08u)"), [(16, 0x002FFE08, 0x002F0108)])

    def test_a_function_goes_to_its_place_in_the_level(self):
        self.assertEqual(self.moved("OPENRAC_LCODE(16, 0x00420000u)"), [(16, 0x00420000, 0x00410000)])

    def test_the_level_s_own_and_an_address_the_code_does_not_form_stay(self):
        self.assertEqual(self.moved("OPENRAC_LDATA(13, 0x002F0100u) + OPENRAC_LDATA(16, 0x00500000u)"), [])


class CompilersTest(unittest.TestCase):
    """The compiler's double routines run on the disc's side, with what they call."""

    def test_a_call_and_the_calls_of_what_it_calls(self):
        def jal(at: int) -> int:
            return 0x0C000000 | at >> 2

        code = {0x00136C98: (jal(0x00131680), jal(0x00133648)), 0x00131680: (jal(0x00131308),), 0x00131308: (0,)}
        disc = discdiff.Disc.__new__(discdiff.Disc)
        disc.core, disc.compiler = "mp_core", {0x00131680}
        disc.sizes = {("mp_core", at): 4 * len(words) for at, words in code.items()} | {("mp_core", 0x00133648): 4}
        disc.words = lambda place, _at, _count: code[place.address]
        found = disc.compilers([discdiff.Place("mp_core", 0, 0x00136C98, 8)])
        self.assertEqual([p.address for p in found], [0x00131308, 0x00131680])


class NamesTest(unittest.TestCase):
    def test_the_function_s_own_name_is_the_last_of_an_address(self):
        # func_L01_003C3D08 calls 0x004AABF0 through its address; level 1's C declares it void without the level too.
        names = ["func_L01_004AABF0", "func_004AABF0", "func_L01_004AABF0_003C3D08", "func_003A52A0_003AF340"]
        self.assertEqual(sorted(names, key=discdiff.own_name)[-1], "func_L01_004AABF0")
        self.assertEqual(sorted(["func_0038CAD0", "func_0038CAD0_00386B38"], key=discdiff.own_name)[-1], "func_0038CAD0")


class WithoutResultTest(unittest.TestCase):
    """A void function hostgen gives its last call's result (func_L23_003AAA58)."""

    def test_the_decompilation_s_c_says_it(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "src/levels").mkdir(parents=True)
            (root / "src/levels/a.c").write_text("void func_L01_00400000(void)\n{\n}\nint func_L01_00400100(void) {}\n"
                                                 "extern void func_L01_00400200(void);\n")
            for name, void in (("func_L01_00400000", True), ("func_L01_00400100", False), ("func_L01_00400300", False)):
                with self.subTest(name=name):
                    self.assertEqual(discdiff.without_result(root, root / "gen", root / "gen/levels/a.c", name), void)
            self.assertFalse(discdiff.without_result(root, root / "gen", root / "gen/levels/none.c", "func_L01_00400000"))


CALLS = """
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

constexpr uint32_t kRam = 0x1000, kStack = 0x1000, kStackLow = 0x800;
constexpr bool DECOMPILED = true;
uint8_t memory[kRam], *openrac_guest_base = memory;
#include "discdiff_calls.h"

int main() {
    // Two functions that only return, and one with work before it does.
    const uint32_t code[] = {0x03E00008, 0, 0x03E00008, 0, 0x24020001, 0x03E00008, 0};
    memcpy(memory + 0x100, code, sizeof code);
    stack_unset = 0x5EED;
    const bool same[] = {
        same_call({0x100, {}, {}}, {0x108, {}, {}}),
        same_call({0x100, {}, {}}, {0x110, {}, {}}),
        same_call({0x110, {}, {}}, {0x100, {}, {}}),
        same_call({0x100, {1}, {}}, {0x108, {2}, {}}),
        same_call({0x110, {0x900}, {7}}, {0x110, {0x980}, {0x5EED}}),
        same_call({0x110, {0x900}, {0x5EED}}, {0x110, {0x980}, {7}}),
    };
    for (const bool s : same) {
        putchar(s ? '1' : '0');
    }
}
"""


@unittest.skipUnless(shutil.which("clang++") and sys.platform != "win32", "needs Clang on a POSIX host")
class CallsTest(unittest.TestCase):
    """tests/discdiff_calls.h: the disc's call first, the C's second."""

    def test_which_calls_are_the_same(self):
        with tempfile.TemporaryDirectory() as folder:
            source, program = Path(folder) / "calls.cpp", Path(folder) / "calls"
            source.write_text(CALLS)
            subprocess.run(["clang++", "-std=c++20", "-I", str(Path(__file__).parent / "support"),
                            str(source), "-o", str(program)], check=True)
            told = subprocess.run([str(program)], check=True, capture_output=True, text=True).stdout
        # Empty functions (func_L39_00587458's call), the first against one that does something and the other way
        # round, empty ones with other arguments; a local the C has not set, and one only the disc's code has not.
        self.assertEqual(told, "100010")


if __name__ == "__main__":
    unittest.main()
