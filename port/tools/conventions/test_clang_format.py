# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
Tests for port/.clang-format's include groups (CODING_CONVENTIONS.md, 9.5). Skipped when
clang-format is not installed.

  python3 -m unittest discover -s port/tools/conventions
"""
import shutil
import subprocess
import unittest
from pathlib import Path

CONFIG = Path(__file__).resolve().parents[2] / ".clang-format"
CLANG_FORMAT = shutil.which("clang-format")


def formatted(source: str) -> str:
    """SOURCE laid out by the port's .clang-format, as a .cpp file."""
    return subprocess.run([CLANG_FORMAT, f"--style=file:{CONFIG}", "--assume-filename=x.cpp"],
                          input=source, capture_output=True, text=True, check=True).stdout


@unittest.skipUnless(CLANG_FORMAT, "clang-format is not installed")
class IncludeGroups(unittest.TestCase):
    def test_the_groups_in_order(self):
        source = ('#include "common/log.h"\n#include <vulkan/vulkan.h>\n#include <sys/mman.h>\n'
                  '#include <SDL3/SDL.h>\n#include <cstdint>\n#include <windows.h>\n#include <mach/mach.h>\n')
        self.assertEqual(formatted(source),
                         "#include <windows.h>\n#include <cstdint>\n#include <mach/mach.h>\n#include <sys/mman.h>\n\n"
                         "#include <SDL3/SDL.h>\n\n"
                         '#include "common/log.h"\n\n'
                         "#include <vulkan/vulkan.h>\n")


    def test_windows_h_leads_its_group(self):
        source = "#include <psapi.h>\n#include <dbghelp.h>\n#include <cstdint>\n#include <windows.h>\n"
        self.assertEqual(formatted(source),
                         "#include <windows.h>\n#include <cstdint>\n#include <dbghelp.h>\n#include <psapi.h>\n")


if __name__ == "__main__":
    unittest.main()
