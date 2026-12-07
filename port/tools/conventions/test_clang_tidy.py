# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
Tests for port/.clang-tidy: each rule the conventions page asks of it, on small made-up files.
Skipped when clang-tidy is not installed.

  python3 -m unittest discover -s port/tools/conventions
"""
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

CONFIG = Path(__file__).resolve().parents[2] / ".clang-tidy"
CLANG_TIDY = shutil.which("clang-tidy")


def checks(source: str) -> list[str]:
    """The check names clang-tidy reports on SOURCE, a C++20 file, in order."""
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "t.cpp"
        path.write_text(source)
        out = subprocess.run([CLANG_TIDY, f"--config-file={CONFIG}", str(path), "--", "-std=c++20"],
                             capture_output=True, text=True, check=False).stdout
    return re.findall(r"warning: .*\[([a-z0-9.,-]+)\]$", out, re.M)


def header_checks(header: str, text: str) -> list[str]:
    """The check names clang-tidy reports on HEADER (a path under port/, holding TEXT) when a C++ file
    includes it."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / "port"
        path = root / header
        path.parent.mkdir(parents=True)
        path.write_text(text)
        source = root / "t.cpp"
        source.write_text(f'#include "{header}"\n')
        out = subprocess.run([CLANG_TIDY, f"--config-file={CONFIG}", str(source), "--", "-std=c++20",
                              f"-I{root}"], capture_output=True, text=True, check=False).stdout
    return re.findall(r"warning: .*\[([a-z0-9.,-]+)\]$", out, re.M)


def nested(levels: int) -> str:
    """A function with LEVELS nested `if`s inside its body."""
    body = "--a;"
    for _ in range(levels):
        body = f"if (a > 0) {{ {body} }}"
    return f"int f(int a) {{ {body} return a; }}\n"


@unittest.skipUnless(CLANG_TIDY, "clang-tidy is not installed")
class ClangTidyConfig(unittest.TestCase):
    def test_three_nested_levels_pass_and_four_do_not(self):
        self.assertNotIn("readability-function-size", checks(nested(3)))
        self.assertIn("readability-function-size", checks(nested(4)))

    def test_macro_needs_the_openrac_prefix(self):
        self.assertIn("readability-identifier-naming", checks("#define BAD 2\n"))
        self.assertEqual(checks("#define OPENRAC_GOOD 2\n"), [])

    def test_a_global_pointer_is_g_prefixed(self):
        self.assertIn("readability-identifier-naming", checks("namespace { int* state = nullptr; }\n"))
        named = checks("namespace { int* g_state = nullptr; }\n")
        self.assertNotIn("readability-identifier-naming", named)

    def test_a_commented_number_is_not_reported(self):
        self.assertEqual(checks("int f(int a) {\n    // Seven frames a step.\n    return a * 7;\n}\n"), [])

    def test_one_declaration_a_statement_each_initialised(self):
        found = checks("int f() { int a, b; a = 0; b = 0; return a + b; }\n")
        self.assertIn("readability-isolate-declaration", found)
        self.assertIn("cppcoreguidelines-init-variables", found)

    def test_a_switch_names_every_enumerator(self):
        source = ("enum class Mode { A, B };\n"
                  "int f(Mode m) { switch (m) { case Mode::A: return 0; default: return 1; } }\n")
        self.assertIn("clang-diagnostic-switch-enum", checks(source))

    def test_const_cast_is_reported(self):
        self.assertIn("cppcoreguidelines-pro-type-const-cast",
                      checks("int f(const int* p) { return *const_cast<int*>(p); }\n"))

    def test_a_c_contract_is_left_to_the_c_rules(self):
        text = "typedef int openrac_s32;\n"
        self.assertEqual(header_checks("runtime/include/openrac/ee.h", text), [])
        self.assertEqual(header_checks("game/common/include/openrac/ui.h", text), [])
        self.assertIn("modernize-use-using", header_checks("runtime/include/openrac/memory.h", text))


if __name__ == "__main__":
    unittest.main()
