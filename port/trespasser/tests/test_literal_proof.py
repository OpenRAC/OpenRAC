# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""literal_proof.py's reading of C, on synthetic C only:

    python3 -m unittest discover -s port/trespasser/tests
"""
import unittest
from unittest import mock

from pathlib import Path
import sys

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.checks import literal_proof


class Expanded(unittest.TestCase):
    def test_a_macro_with_a_number_is_written_out_at_each_use(self):
        source = ("#define FRAMES(x) (((x) * 5 + 2) / 6)\n"
                  "int f(int a) { return FRAMES(g(a, 1)) + FRAMES(20); }\n")
        self.assertEqual(literal_proof.expanded(source), (
            "#define FRAMES(x) (((x) * 5 + 2) / 6)\n"
            "int f(int a) { return (((g(a, 1)) * 5 + 2) / 6) + (((20) * 5 + 2) / 6); }\n"))

    def test_a_macro_of_two_arguments(self):
        source = "#define AT(p, n) (*(int *)((p) + (n) * 4))\nint f(char *q) { return AT(q + 8, h(1, 2)); }\n"
        self.assertIn("return (*(int *)((q + 8) + ( h(1, 2)) * 4));", literal_proof.expanded(source))

    def test_macros_without_a_number_or_with_a_paste_stay(self):
        source = "#define SUM(a, b) ((a) + (b))\n#define NAME(x) x##1\nint f(void) { return SUM(1, NAME(k)); }\n"
        self.assertEqual(literal_proof.expanded(source), source)


class Merged(unittest.TestCase):
    """One load serves several literals of one value: here words 0 and 1 of the code, 5 to 6 by literals 0 to 2."""

    def proof(self, needed: set[int]) -> literal_proof.Function:
        fn = object.__new__(literal_proof.Function)
        fn.uses, fn.built = [("int", 5, 0)] * 4, {}
        fn.conversions = lambda kind: []
        fn.fitting = lambda singles, left: [c for c in singles if c[0] in (0, 1, 2)]
        fn.together = lambda pick, thirds: set(pick)
        # The load changes with all of NEEDED only; literal 2 spoils another word.
        fn.wrong = lambda changes: (set() if needed <= {c[0] for c in changes} else {0, 1}) | ({7} if 2 in {c[0] for c in changes} else set())
        return fn

    def test_all_of_them_less_the_one_that_does_not_fit(self):
        singles, pick, left = [(i, 6, False) for i in range(4)], set(), {0, 1}
        with mock.patch.object(literal_proof, "key_of", lambda use: use):
            self.proof({0, 1}).merged(singles, pick, left)
        self.assertEqual((pick, left), ({(0, 6, False), (1, 6, False)}, set()))

    def test_none_when_they_do_not_change_the_word(self):
        singles, pick, left = [(i, 6, False) for i in range(4)], set(), {0, 1}
        with mock.patch.object(literal_proof, "key_of", lambda use: use):
            self.proof({0, 1, 3}).merged(singles, pick, left)
        self.assertEqual((pick, left), (set(), {0, 1}))


if __name__ == "__main__":
    unittest.main()
