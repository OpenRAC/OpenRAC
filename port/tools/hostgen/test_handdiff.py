# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""handdiff.py's register kinds of C types (no compiler needed).

    python3 -m unittest discover -s port/tools/hostgen -p test_handdiff.py
"""
import unittest

import handdiff


class CtypeKindTest(unittest.TestCase):
    def test_floats_doubles_and_64_bit_types_have_kinds_of_their_own(self):
        self.assertEqual(handdiff.ctype_kind("float"), "f")
        self.assertEqual(handdiff.ctype_kind("const openrac_f32"), "f")
        self.assertEqual(handdiff.ctype_kind("double"), "d")
        self.assertEqual(handdiff.ctype_kind("unsigned long long"), "q")
        self.assertEqual(handdiff.ctype_kind("u64"), "q")

    def test_every_other_type_is_a_word(self):
        for t in ("int", "unsigned char", "char *", "struct moby *"):
            self.assertEqual(handdiff.ctype_kind(t), "w", t)


if __name__ == "__main__":
    unittest.main()
