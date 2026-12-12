# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Checks which compiler and linker tools/asm_part.py builds a part with."""
import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import asm_part  # noqa: E402

VARIABLES = ("OPENRAC_PART_ZIG", "OPENRAC_NATIVE_LIBRARY_DIR", "OPENRAC_PART_CLANG", "OPENRAC_PART_LLD")


class Tools(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.env = {k: v for k, v in os.environ.items() if k not in VARIABLES}

    def test_the_apks_zig_is_clang_and_lld(self):
        (self.dir / asm_part.ZIG_LIBRARY).write_bytes(b"")
        with mock.patch.dict(os.environ, {**self.env, "OPENRAC_NATIVE_LIBRARY_DIR": str(self.dir)}, clear=True):
            clang, lld = asm_part.tools()
        zig = str(self.dir / asm_part.ZIG_LIBRARY)
        self.assertEqual((clang, lld), ([zig, "clang"], [zig, "ld.lld"]))

    def test_a_named_zig_comes_first(self):
        (self.dir / asm_part.ZIG_LIBRARY).write_bytes(b"")
        with mock.patch.dict(os.environ, {**self.env, "OPENRAC_PART_ZIG": "/host/zig",
                                          "OPENRAC_NATIVE_LIBRARY_DIR": str(self.dir)}, clear=True):
            self.assertEqual(asm_part.tools()[1], ["/host/zig", "ld.lld"])

    def test_else_a_clang_and_an_lld(self):
        with mock.patch.dict(os.environ, {**self.env, "OPENRAC_PART_CLANG": "/x/clang",
                                          "OPENRAC_PART_LLD": "/x/lld"}, clear=True):
            self.assertEqual(asm_part.tools(), (["/x/clang"], ["/x/lld", "-flavor", "gnu"]))

    def test_an_installers_zig_comes_after_a_named_one(self):
        zig = asm_part.zig_program(self.dir)
        zig.write_bytes(b"")
        with mock.patch.object(asm_part, "ZIG_FOLDER", self.dir):
            with mock.patch.dict(os.environ, self.env, clear=True):
                self.assertEqual(asm_part.tools(), ([str(zig), "clang"], [str(zig), "ld.lld"]))
            with mock.patch.dict(os.environ, {**self.env, "OPENRAC_PART_ZIG": "/host/zig"}, clear=True):
                self.assertEqual(asm_part.tools()[0], ["/host/zig", "clang"])


def coff(symbols: list[tuple[str, int, int]]) -> bytes:
    """A COFF object's header, symbols (name, value, section; all external) and string table."""
    table, strings = b"", b""
    for name, value, section in symbols:
        if len(name) <= 8:
            raw = name.encode().ljust(8, b"\0")
        else:
            raw = bytes(4) + struct.pack("<I", 4 + len(strings))
            strings += name.encode() + b"\0"
        table += raw + struct.pack("<IhHBB", value, section, 0, 2, 0)
    return struct.pack("<HHIIIHH", 0x8664, 0, 0, 20, len(symbols), 0, 0) + table + struct.pack(
        "<I", 4 + len(strings)) + strings


class Exports(unittest.TestCase):
    def test_what_objects_use_and_do_not_define(self):
        with tempfile.TemporaryDirectory() as tmp:
            one, two = Path(tmp) / "one.o", Path(tmp) / "two.o"
            one.write_bytes(coff([("func_00115200", 0, 0), ("__imp_openrac_guest_base", 0, 0), ("mine", 16, 1)]))
            two.write_bytes(coff([("mine", 0, 0), ("short", 0, 0), ("defined_here", 0, 2)]))
            self.assertEqual(asm_part.external_symbols([str(one), str(two)]),
                             ["__imp_openrac_guest_base", "func_00115200", "short"])

    def test_functions_are_exported_by_name_and_data_as_data(self):
        self.assertEqual(asm_part.exports_text(["__imp_openrac_vu0", "func_00115200"]),
                         "EXPORTS\n  func_00115200\n  openrac_vu0 DATA\n")

    def test_a_part_is_named_as_the_game_looks_for_it_on_each_system(self):
        # program/asm_part.cpp default_part: lib<program>-part, with the system's suffix.
        self.assertEqual(asm_part.part_name("rac3-pal"), "libopenrac-rac3-pal-part.so")
        self.assertEqual(asm_part.part_name("rac3-pal", "windows"), "libopenrac-rac3-pal-part.dll")
        self.assertEqual(asm_part.part_name("rac3-pal", "linux"), "libopenrac-rac3-pal-part.so")
        self.assertEqual(asm_part.part_name("rac3-pal", "macos"), "libopenrac-rac3-pal-part.dylib")

    def test_a_windows_part_links_nothing_but_the_program(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.dict(os.environ, {"OPENRAC_PART_ZIG": "/z/zig"}), \
                mock.patch.object(asm_part.subprocess, "run") as run:
            kit, out = Path(tmp) / "kit", Path(tmp) / "part.dll.tmp"
            asm_part.link_windows("rac2-ntsc", ["a.o"], out, kit)
        dlltool, link = [call.args[0] for call in run.call_args_list]
        self.assertEqual(dlltool[:6], ["/z/zig", "dlltool", "-m", "i386:x86-64", "-D", "openrac-rac2-ntsc.exe"])
        self.assertEqual(link[:2], ["/z/zig", "lld-link"])
        for flag in ("/dll", "/noentry", "/nodefaultlib"):
            self.assertIn(flag, link)


class Programs(unittest.TestCase):
    def test_up_your_arsenals_part_holds_its_game_and_its_multiplayer_game(self):
        programs = asm_part.part_programs("rac3-pal")
        self.assertEqual([folder for folder, _ in programs], ["", "mp"])
        self.assertEqual(programs[1][1], asm_part.ROOT / "port/game/rac3-pal/mp/hostgen.json")

    def test_a_game_with_no_interface_has_no_part(self):
        self.assertEqual(asm_part.part_programs("rac1-pal"), [])

    def test_parts_names_the_games_that_need_a_kit(self):
        with mock.patch("builtins.print") as printed:
            self.assertEqual(asm_part.main(["parts", "rac1-pal", "rac2-pal", "rac3-pal"]), 0)
        printed.assert_called_once_with("rac3-pal")

    def test_a_part_of_several_programs_has_one_entry_that_calls_each(self):
        with tempfile.TemporaryDirectory() as tmp:
            meta = {"programs": [{"entry": "openrac_asm_register_0"}, {"entry": "openrac_asm_register_1"}]}
            [path] = asm_part.write_entry(meta, Path(tmp))
            text = path.read_text()
            self.assertIn("openrac_asm_register_1()", text)
            self.assertIn("OPENRAC_PART_ENTRY int openrac_asm_register(void)", text)
            self.assertEqual(asm_part.write_entry({"programs": [{"entry": "openrac_asm_register"}]}, Path(tmp)), [])

    def test_a_windows_part_carries_its_own_stack_probe(self):
        # The program, built for MSVC, has no ___chkstk_ms to lend it.
        with tempfile.TemporaryDirectory() as tmp:
            [path] = asm_part.write_entry({"system": "windows", "programs": [{"entry": "openrac_asm_register"}]},
                                          Path(tmp))
            self.assertIn(".globl ___chkstk_ms", path.read_text())
            names = [p.name for p in asm_part.write_entry(
                {"system": "linux", "programs": [{"entry": "a"}, {"entry": "b"}]}, Path(tmp))]
            self.assertEqual(names, ["asm_part_entry.c"])

    def test_linux_parts_are_for_the_machines_own_processor(self):
        with mock.patch.object(asm_part.platform, "machine", return_value="x86_64"):
            self.assertEqual(asm_part.linux_target(), "x86_64-linux-gnu")
        with mock.patch.object(asm_part.platform, "machine", return_value="aarch64"):
            self.assertEqual(asm_part.linux_target(), "aarch64-linux-gnu")


class Links(unittest.TestCase):
    def test_two_programs_exports_name_what_both_read_once(self):
        main = asm_part.exports_text(["openrac_ee_memory", "func_00100000", "__imp_openrac_ee"])
        mp = asm_part.exports_text(["openrac_ee_memory", "mp_func_00100000", "__imp_openrac_ee"])
        self.assertEqual(asm_part.merged_exports([main, mp]),
                         "EXPORTS\n  func_00100000\n  mp_func_00100000\n  openrac_ee DATA\n  openrac_ee_memory\n")

    def test_a_macos_part_is_linked_by_zig_with_nothing_of_its_runtime(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.dict(os.environ, {"OPENRAC_PART_ZIG": "/z/zig"}), \
                mock.patch.object(asm_part.subprocess, "run") as run:
            asm_part.link_macos(["a.o"], Path(tmp) / "part.dylib.tmp", asm_part.MACOS_TARGET)
        link = run.call_args.args[0]
        self.assertEqual(link[:3], ["/z/zig", "build-lib", "-dynamic"])
        for flag in ("-fno-compiler-rt", "-fno-ubsan-rt", "-fallow-shlib-undefined", "aarch64-macos-none"):
            self.assertIn(flag, link)

    def test_a_linux_part_finds_the_games_functions_when_it_is_loaded(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.dict(os.environ, {"OPENRAC_PART_ZIG": "/z/zig"}), \
                mock.patch.object(asm_part, "compile_all", return_value=["a.o"]), \
                mock.patch.object(asm_part.subprocess, "run") as run:
            part = Path(tmp) / "libopenrac-rac3-pal-part.so"
            (Path(tmp) / "libopenrac-rac3-pal-part.so.tmp").write_bytes(b"")
            meta = {"system": "linux", "target": "x86_64-linux-gnu", "programs": [{"folder": "", "includes": []}]}
            asm_part.compile_and_link("rac3-pal", {"": [Path("a.c")]}, part, Path(tmp), meta, None, 1, None)
        link = run.call_args.args[0]
        self.assertEqual(link[:3], ["/z/zig", "ld.lld", "-shared"])
        self.assertNotIn("max-page-size=16384", link)


if __name__ == "__main__":
    unittest.main()
