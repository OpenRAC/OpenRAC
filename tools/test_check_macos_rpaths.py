"""The check that a macOS program finds its libraries on another Mac."""
import io
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import check_macos_rpaths as check

FULL_PATH = "/Users/runner/work/OpenRAC/OpenRAC/port/build/standalone"


def command(kind: int, name: str, offset: int) -> bytes:
    """One load command naming NAME at OFFSET (12 for LC_RPATH, 24 for a library), 8-byte aligned."""
    body = name.encode() + b"\0"
    size = (offset + len(body) + 7) // 8 * 8
    head = struct.pack("<2II", kind, size, offset)
    return (head + bytes(offset - len(head)) + body).ljust(size, b"\0")


def macho(rpaths: list[str], libraries: list[str]) -> bytes:
    """A 64-bit little-endian Mach-O program with only these load commands."""
    commands = [command(check.LC_RPATH, path, 12) for path in rpaths]
    commands += [command(0x0C, name, 24) for name in libraries]
    body = b"".join(commands)
    return bytes.fromhex("cffaedfe") + struct.pack("<7I", 0x0100000C, 0, 2, len(commands), len(body), 0, 0) + body


# A program as CI built it: the build folder as a full search path.
BAKER = macho([FULL_PATH], ["@rpath/libopenrac-shaders.dylib", "/usr/lib/libc++.1.dylib"])


class Problems(unittest.TestCase):
    def setUp(self):
        self.folder = Path(tempfile.mkdtemp())
        (self.folder / "libopenrac-shaders.dylib").write_bytes(b"")
        self.program = self.folder / "openrac-enhanced-baker"

    def test_reads_search_paths_and_libraries(self):
        rpaths, libraries = check.load_commands(BAKER)
        self.assertEqual(rpaths, [FULL_PATH])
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

    def test_a_name_with_spaces_is_read_whole(self):
        _, libraries = check.load_commands(macho([], ["@rpath/Ratchet & Clank (NTSC).dylib"]))
        self.assertEqual(libraries, ["@rpath/Ratchet & Clank (NTSC).dylib"])

    def test_a_universal_file_reads_every_slice(self):
        arm = macho(["@loader_path"], ["@rpath/libopenrac-shaders.dylib"])
        intel = macho(["@loader_path", FULL_PATH], ["@rpath/libopenrac-shaders.dylib"])
        header = bytes.fromhex("cafebabe") + struct.pack(">I", 2)
        header += struct.pack(">5I", 0x0100000C, 0, 64, len(arm), 3)
        header += struct.pack(">5I", 0x01000007, 3, 64 + len(arm), len(intel), 3)
        rpaths, libraries = check.load_commands(header.ljust(64, b"\0") + arm + intel)
        self.assertEqual(rpaths, ["@loader_path", FULL_PATH])
        self.assertEqual(libraries, ["@rpath/libopenrac-shaders.dylib"])

    def test_a_cut_file_is_a_problem_not_a_crash(self):
        self.program.write_bytes(BAKER[:40])
        with self.assertRaises(ValueError):
            check.load_commands(self.program.read_bytes())
        with mock.patch.object(sys, "argv", ["check", str(self.folder)]), \
             mock.patch("sys.stdout", new_callable=io.StringIO) as out:
            self.assertEqual(check.main(), 1)
        self.assertIn("not a whole Mach-O file", out.getvalue())


if __name__ == "__main__":
    unittest.main()
