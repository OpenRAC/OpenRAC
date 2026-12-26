# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""trees: one Clang for many files gives what a Clang for each gives."""
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = next(p for p in Path(__file__).resolve().parents if (p / "CONTRIBUTING.md").is_file())
sys.path.insert(0, str(ROOT / "port" / "trespasser"))

from translator import hostgen  # noqa: E402
from translator.csource import clangast  # noqa: E402
from translator.csource import trees  # noqa: E402

FILES = {
    "one.h": "void *shared(int a);\nint table[4];\n",
    "a.c": '#include "one.h"\nint a(void) { return (int)shared(1); }\n',
    # Its definition contradicts the header, whose line becomes the definition's own.
    "b.c": '#include "one.h"\nint shared(int a) { return a; }\n',
    "c.c": 'void c(void) { __asm__ volatile("sync.l"); }\n',
    "d.c": "int d(int n) { int buf[n * 4 + 1]; buf[0] = n; return buf[0]; }\n",
    "e.c": "int e(void) { return (; }\n",
}
UNITS = [name for name in FILES if name.endswith(".c")]


def plain(node: dict) -> dict:
    """A tree without its node addresses, which differ from process to process."""
    return {key: ([plain(c) if isinstance(c, dict) else c for c in value] if isinstance(value, list)
                  else plain(value) if isinstance(value, dict) else value)
            for key, value in node.items() if key not in ("id", "previousDecl", "parentDeclContextId")}


class Trees(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.out = Path(folder.name)
        self.root = self.out / "prep"
        self.root.mkdir()
        for name, text in FILES.items():
            (self.root / name).write_text(text)
        self.flags = clangast.base_flags([Path(hostgen.__file__).parent / "include"], [])
        self.command = trees.frontend_command(clangast.clang_binary(), self.root, self.flags, "a.c")

    def test_refused_names_each_file_clang_does_not_take(self):
        self.assertEqual(trees.refused(self.command, self.root, UNITS), ["b.c", "e.c"])

    def test_a_batch_gives_the_trees_that_reading_alone_gives(self):
        folder = trees.new_folder(self.out)
        trees.read_batch(self.command, self.root, ["a.c", "c.c"],
                         lambda rel, unit: trees.store(folder, unit, rel))
        for rel in ("a.c", "c.c"):
            alone, _ = clangast.parse_unit(clangast.clang_binary(), self.root, rel, self.flags)
            trees.trim(alone.ast)
            self.assertEqual(plain(trees.load(folder, self.root, rel).ast), plain(alone.ast))

    def test_a_file_that_is_corrected_is_left_to_be_read_alone(self):
        read = []
        trees.read_batch(self.command, self.root, ["a.c", "d.c"], lambda rel, unit: read.append(rel))
        self.assertEqual(read, ["a.c"])
        self.assertIsNone(trees.load(trees.new_folder(self.out), self.root, "d.c"))

    def test_read_units_corrects_and_reads_every_unit(self):
        state = {"clang": clangast.clang_binary(), "root": self.root, "flags": self.flags, "out": self.out,
                 "names": {}, "groups": []}
        program, fixes = hostgen.Program(), {}
        problems = hostgen.merge_units(program, hostgen.read_units(state, UNITS, 2), fixes)
        self.assertEqual([p.split(":")[0] for p in problems], ["e.c"])
        self.assertEqual(sorted(fixes), ["b.c", "d.c"])
        self.assertEqual((self.root / "one.h").read_text().splitlines()[0], "int shared(int a);")
        self.assertTrue({"a", "shared", "c", "d"} <= set(program.functions))

    def test_batches_are_bounded_and_keep_the_order(self):
        old = trees.FILES
        self.addCleanup(setattr, trees, "FILES", old)
        trees.FILES = 2
        self.assertEqual(trees.batches(self.root, UNITS), [["a.c", "b.c"], ["c.c", "d.c"], ["e.c"]])


if __name__ == "__main__":
    unittest.main()
