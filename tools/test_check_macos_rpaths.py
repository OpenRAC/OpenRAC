"""The check that a macOS program finds its libraries on another Mac."""
import tempfile
import unittest
from pathlib import Path

import check_macos_rpaths as check

# Trimmed `otool -l` output of a program built in CI: the build folder as a full search path.
BAKER = """
Load command 12
          cmd LC_LOAD_DYLIB
      cmdsize 64
         name @rpath/libopenrac-shaders.dylib (offset 24)
Load command 13
          cmd LC_LOAD_DYLIB
      cmdsize 56
         name /usr/lib/libc++.1.dylib (offset 24)
Load command 14
          cmd LC_RPATH
      cmdsize 80
         path /Users/runner/work/OpenRAC/OpenRAC/port/build/standalone (offset 12)
"""


class Problems(unittest.TestCase):
    def setUp(self):
        self.folder = Path(tempfile.mkdtemp())
        (self.folder / "libopenrac-shaders.dylib").write_bytes(b"")
        self.program = self.folder / "openrac-enhanced-baker"

    def test_reads_search_paths_and_libraries(self):
        rpaths, libraries = check.load_commands(BAKER)
        self.assertEqual(rpaths, ["/Users/runner/work/OpenRAC/OpenRAC/port/build/standalone"])
        self.assertEqual(libraries, ["@rpath/libopenrac-shaders.dylib", "/usr/lib/libc++.1.dylib"])

    def test_a_full_search_path_does_not_count(self):
        found = check.problems(self.program, *check.load_commands(BAKER))
        self.assertEqual(len(found), 1)
        self.assertIn("@rpath/libopenrac-shaders.dylib", found[0])

    def test_the_program_folder_finds_the_library(self):
        rpaths, libraries = check.load_commands(BAKER)
        self.assertEqual(check.problems(self.program, rpaths + ["@loader_path"], libraries), [])

    def test_an_app_finds_the_library_five_folders_up(self):
        program = self.folder / "apps/game/Game.app/Contents/MacOS/Game"
        program.parent.mkdir(parents=True)
        found = check.problems(program, ["@executable_path/../../../../.."], ["@rpath/libopenrac-shaders.dylib"])
        self.assertEqual(found, [])

    def test_a_library_outside_macos_is_a_problem(self):
        found = check.problems(self.program, [], ["/opt/homebrew/lib/libembree4.dylib"])
        self.assertEqual(len(found), 1)


if __name__ == "__main__":
    unittest.main()
