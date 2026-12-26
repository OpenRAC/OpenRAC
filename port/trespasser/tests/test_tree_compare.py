# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""The comparison of two translations: equal ones are equal, and a planted change is found."""
import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.proof import tree_compare  # noqa: E402

UNIT = "int twice(int a)\n{\n    return a * 2;\n}\n"


class Compare(unittest.TestCase):
    """Two small folders in the form the translator writes."""

    def setUp(self) -> None:
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        self.a, self.b = (self.tree(name) for name in "ab")

    def tree(self, name: str) -> Path:
        """A finished translation of one C file."""
        out = Path(self.folder.name) / name
        (out / "src").mkdir(parents=True)
        (out / "src" / "unit.c").write_text(UNIT)
        (out / "rows.tsv").write_text("1\n")
        (out / "inputs.sha256").write_text(name)
        (out / "report.json").write_text(name)
        return out

    def compare(self, objects: bool = False) -> tuple[int, str]:
        """The exit status and the words."""
        words = io.StringIO()
        with contextlib.redirect_stdout(words):
            status = tree_compare.compare("game", self.a, self.b, objects)
        return status, words.getvalue()

    def test_equal_folders_are_equal_whatever_the_reports_say(self) -> None:
        self.assertEqual(self.compare(), (0, "game: same bytes (2 files)\n"))

    def test_a_changed_line_is_found_and_shown(self) -> None:
        (self.b / "src" / "unit.c").write_text(UNIT.replace("* 2", "* 3"))
        for objects in (False, True):
            status, words = self.compare(objects)
            self.assertEqual(status, 1)
            self.assertIn("+    return a * 3;", words)

    def test_other_c_with_the_same_machine_code(self) -> None:
        (self.b / "src" / "unit.c").write_text(UNIT.replace("a * 2", "a + a"))
        self.assertEqual(self.compare()[0], 1)
        self.assertEqual(self.compare(objects=True)[0], 0)

    def test_a_changed_table_is_never_the_same_machine_code(self) -> None:
        (self.b / "rows.tsv").write_text("2\n")
        self.assertEqual(self.compare(objects=True)[0], 1)

    def test_a_file_on_one_side_only(self) -> None:
        (self.b / "src" / "more.c").write_text(UNIT)
        status, words = self.compare(objects=True)
        self.assertEqual(status, 1)
        self.assertIn("only in B: src/more.c", words)

    def test_an_unfinished_translation_is_missing(self) -> None:
        (self.b / "inputs.sha256").unlink()
        self.assertEqual(self.compare()[0], 2)


if __name__ == "__main__":
    unittest.main()
