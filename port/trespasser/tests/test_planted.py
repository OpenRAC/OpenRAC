# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Faults planted in a translation (translator/proof/planted.py)."""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from translator.proof import planted

C = """int func_00100000(gaddr a, int b)
{
    (GREF(int, 0x00160000u) = (int)(5));
    if ((b < 3))
    {
        return (int)(func_00100010((a), (int)(((b) + (7)))));
    }
    return (int)(func_00100020((a), (int)(b)));
}
"""
PROTOS = "".join(f"int func_001000{n}0(gaddr a0, int a1);\n" for n in range(3))


class Planted(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.work = Path(work.name)
        (self.work / "good").mkdir()
        (self.work / "good/a.c").write_text(C)
        (self.work / "good/game_protos.h").write_text(PROTOS)
        self.results("same")

    def results(self, kind):
        (self.work / "results.tsv").write_text(f"-1\t00100000\tfunc_00100000\t{kind}\t9 9 40 0 0\t\n")

    def test_arguments(self):
        line = "f((a), g(1, 2), 3);"
        self.assertEqual([line[a:b] for a, b in planted.arguments(line, 2)], ["(a)", " g(1, 2)", " 3"])
        self.assertEqual(planted.arguments("f()", 2), [])

    def test_one_fault_in_a_function(self):
        out = self.work / "out"
        self.assertEqual(sum(planted.plant(self.work / "good", self.work / "results.tsv", out, 5, 1).values()), 1)
        changed = [a for a, b in zip(C.split("\n"), (out / "a.c").read_text().split("\n")) if a != b]
        self.assertEqual(len(changed), 1)

    def test_not_in_a_function_that_differs(self):
        self.results("memory")
        self.assertFalse(planted.plant(self.work / "good", self.work / "results.tsv", self.work / "out", 5, 1))

    def test_count(self):
        out = self.work / "out"
        planted.plant(self.work / "good", self.work / "results.tsv", out, 5, 1)
        self.assertIn("func_00100000", planted.count(out, self.work / "results.tsv").split("missed:")[1])
        self.results("call")
        self.assertNotIn("func_00100000", planted.count(out, self.work / "results.tsv").split("missed:")[1])


if __name__ == "__main__":
    unittest.main()
