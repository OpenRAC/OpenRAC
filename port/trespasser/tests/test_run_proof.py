# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""What the run proof works out before and after its trials. The trials need a disc."""
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = next(p for p in Path(__file__).resolve().parents if (p / "CONTRIBUTING.md").is_file())
sys.path.insert(0, str(ROOT / "port" / "trespasser"))

from translator.proof import programs, run_proof  # noqa: E402

JR_RA, NOP, JAL = 0x03E00008, 0, 0x0C040000


def verdict(what, counts=(10, 10, 5, 1, 0)):
    return run_proof.verdict(run_proof.Row(0, 0, "f", what, counts))


class Unread(unittest.TestCase):
    """The parameters that a function's code never reads."""

    def test_a_parameter_that_is_written_first_is_not_read(self):
        # lw v1, 0(a0) / ld a1, 56(v1) / sd a1, 56(a0)
        words = (0x8C830000, 0xDC650038, JR_RA, 0xFC850038)
        self.assertEqual(run_proof.unread(words, "wq"), 0b10)

    def test_a_float_takes_no_integer_register(self):
        # move v0, a0: the second parameter, for the first is a float.
        self.assertEqual(run_proof.unread((0x0080102D, JR_RA, NOP), "fww"), 0b100)

    def test_a_call_may_pass_on_what_is_left(self):
        self.assertEqual(run_proof.unread((JAL, NOP, JR_RA, NOP), "ww"), 0)


class LoadedElsewhere(unittest.TestCase):
    """The programs that another executable of the game loads."""

    def test_the_multiplayer_executables_levels(self):
        with tempfile.TemporaryDirectory() as folder:
            game = Path(folder, "hostgen.json")
            self.assertEqual(programs.loaded_elsewhere(game), frozenset())
            (game.parent / "mp").mkdir()
            mp = game.parent / "mp/hostgen.json"
            mp.write_text('{"asm": {"retail": {"levels": [39, 40]}}}', encoding="utf-8")
            self.assertEqual(programs.loaded_elsewhere(game), {39, 40})
            self.assertEqual(programs.loaded_elsewhere(mp), frozenset())


class Verdict(unittest.TestCase):
    """What a line of results says."""

    def test_no_difference(self):
        self.assertEqual(verdict("", (10, 10, 5, 0, 0)), "same")
        self.assertEqual(verdict("", (10, 6, 5, 0, 0)), "same in part")
        self.assertEqual(verdict("", (10, 6, 0, 0, 5)), "not run")

    def test_the_last_places_of_a_float(self):
        self.assertEqual(verdict("result f: disc 3f800000, C 3f800001"), "float")
        self.assertEqual(verdict("memory 018622b0 w: disc 0, C 80000000"), "float")
        self.assertEqual(verdict("result f: disc 3f800000, C 40000000"), "result")

    def test_small_integers_are_no_floats(self):
        self.assertEqual(verdict("memory 018622b0 w: disc 5, C 6"), "memory")

    def test_a_call_and_its_arguments(self):
        self.assertEqual(verdict("call 7: disc a, C b"), "call")
        self.assertEqual(verdict("call 7 to a argument 1 w: disc 1, C 2"), "argument")
        self.assertEqual(verdict("calls: disc 1, C 2; only C calls a"), "calls")


class Prototypes(unittest.TestCase):
    """game_protos.h as the test program needs it."""

    def test_kinds(self):
        with tempfile.TemporaryDirectory() as tmp:
            header = Path(tmp) / "game_protos.h"
            header.write_text("float f(gaddr a0, long long a1, float a2);\nvoid g(int a0, ...);\nshort h(void);\n")
            found = run_proof.read_prototypes(header)
        self.assertEqual(found["f"].kinds, "wqf")
        self.assertTrue(found["f"].runs())
        self.assertFalse(found["g"].runs())
        self.assertEqual((found["h"].kinds, found["h"].result), ("", "short"))


if __name__ == "__main__":
    unittest.main()
