#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Tests rac3 configuration merging, native pad carry and per-program function identities.

Run with python3 -m unittest discover -s port/trespasser/tests -p test_release_carry_rac3.py.
The syntax test needs Clang, not private disc or generated game inputs.
"""
import contextlib
import io
import json
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.match.release_carry_rac3 import merge  # noqa: E402
from translator.match import release_carry_rac3 as carry  # noqa: E402
from translator.match import release_rac3  # noqa: E402
from translator.match.release_host import read_names, rename  # noqa: E402


class Merge(unittest.TestCase):
    def test_dicts_merge_and_lists_of_names_add(self):
        carried = {"asm": {"signatures": {"func_a": "int (int)"}, "enabled": True},
                   "from_assembly": ["func_a", "func_b"]}
        over = {"asm": {"signatures": {"func_c": "float (void)"}, "signatures_why": "evidence"},
                "from_assembly": ["func_b", "func_d"], "from_assembly_why": "evidence"}
        self.assertEqual(merge(carried, over), {
            "asm": {"signatures": {"func_a": "int (int)", "func_c": "float (void)"}, "enabled": True},
            "from_assembly": ["func_a", "func_b", "func_d"]})

    def test_values_and_other_lists_replace_and_null_removes(self):
        out = merge({"frame_rate": 50, "places": "x.tsv", "sources": ["src/a", "src/levels"]},
                    {"frame_rate": 60, "places": None, "sources": ["src/a", "src/us"]})
        self.assertEqual(out, {"frame_rate": 60, "sources": ["src/a", "src/us"]})


class SharedHeaders(unittest.TestCase):
    """rac3-pal/host: the headers NTSC-U's program compiles too."""

    def test_no_header_includes_the_version(self):
        # A quoted include looks beside the header first, so NTSC-U's program would read PAL's
        # rac3_version.h: PAL's disc name and addresses.
        for path in carry.host_files():
            if path.suffix == ".h":
                with self.subTest(header=path.name):
                    self.assertNotIn('#include "rac3_version.h"', path.read_text(encoding="utf-8"))


class FrontGlobals(unittest.TestCase):
    """release_rac3.py: a front-end global names.tsv places for the executable only."""

    def test_hand_value_is_the_front_end_files_own(self):
        # NTSC-U's frontbin has func_003BD030's scene tables 0x3FB0 below PAL's; names.tsv's only
        # row, the boot program's (+0x90), is frontbin's code there.
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp)
            use = "extern int D_0037FBE0[];\nint {}(void) {{ return D_0037FBE0[0]; }}\n"
            files = {
                "config/us/map.tsv": "func_003BD3E8\tboot_elf\tfunc_003BD310\t003BD310\t860\tC\tmatch\n"
                                     "func_003BD030\tfrontbin\tfunc_003B7B50\t003B7B50\t860\tC\tmatch\n",
                "config/us/names.tsv": "boot_elf\tD_0037FBE0\t0037FC70\tpair\n",
                "src/boot_elf/a.c": use.format("func_003BD3E8"),
                "src/frontbin/b.c": use.format("func_003BD030"),
                "src/us/frontbin/c.c": "",
            }
            for name, text in files.items():
                (source / name).parent.mkdir(parents=True, exist_ok=True)
                (source / name).write_text(text)
            cfg = {"sources": ["src/boot_elf", "src/frontbin"], "includes": []}
            before = release_rac3.build(source, cfg)
            self.assertNotIn("D_0037FBE0", before["units"].get("src/frontbin/b.c", {}))
            after = release_rac3.build(source, cfg, front_globals={"D_0037FBE0": 0x0037BC30})
            self.assertEqual(after["names"]["D_0037FBE0"], "D_0037FC70")
            self.assertEqual(after["units"]["src/frontbin/b.c"]["D_0037FBE0"], "D_0037BC30")
            self.assertNotIn("src/boot_elf/a.c", after["units"])


class NativePads(unittest.TestCase):
    """The real host source must compile when release pairs fold two clear names into one."""

    def carried_pad(self, temporary):
        """Returns the real carried source and compiler includes, without private game inputs."""
        port = Path(__file__).resolve().parents[2]
        names = read_names(port / "game/rac3-ntsc/host/rac3_names.tsv")
        text = rename((port / "game/rac3-pal/host/pad.c").read_text(encoding="utf-8"), names)
        source = Path(temporary) / "pad.c"
        source.write_text(text, encoding="utf-8")
        includes = [port, port / "runtime/include", port / "game/common/include",
                    port / "game/rac3-ntsc/host", port / "game/rac3-pal/host"]
        command = [shutil.which("clang"), "-std=gnu11", "-Wall", "-Wextra"]
        for path in includes:
            command += ["-I", str(path)]
        return port, source, command

    @unittest.skipUnless(shutil.which("clang"), "clang not available")
    def test_renamed_pad_declarations_agree(self):
        """Compiles the real carried C so conflicting folded declarations cannot pass silently."""
        with tempfile.TemporaryDirectory() as temporary:
            _, source, command = self.carried_pad(temporary)
            result = subprocess.run([*command, "-fsyntax-only", str(source)],
                                    capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)

    @unittest.skipUnless(shutil.which("clang"), "clang not available")
    def test_native_pad_graph_has_no_unresolved_release_symbols(self):
        """Requires a closed NTSC pad graph and a definition for every native pad binding."""
        with tempfile.TemporaryDirectory() as temporary:
            port, source, command = self.carried_pad(temporary)
            result = subprocess.run([*command, "-E", "-P", str(source)],
                                    capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        unresolved = sorted(set(re.findall(r"\bfunc_PAL_\w+", result.stdout)))
        self.assertEqual(unresolved, [], "unresolved nodes in compiled NTSC pad graph")
        token = r"func_(?:L\d\d_)?[0-9A-F]{8}(?:__\w+)?"
        references = set(re.findall(r"\b" + token + r"\b", result.stdout))
        definitions = set(re.findall(r"\b(?:void|int)\s+(" + token + r")\([^;{}]*\)\s*\{",
                                     result.stdout))
        # Only proved clear/reader bodies belong outside the native host source.
        self.assertEqual(references - definitions, {
            "func_003A2F98", "func_003A3088", "func_0039DB38__frontbin", "func_L01_0045D5C8"})
        rows = [line.split("\t") for line in
                (port / "game/rac3-ntsc/libraries.tsv").read_text().splitlines()]
        bindings = {row[0] for row in rows if len(row) > 3 and row[1] == "pad" and row[3] == "host"}
        self.assertIn("func_003A2E80", bindings, "the real boot initializer must remain native")
        self.assertEqual(bindings, definitions)


class ProgramIdentity(unittest.TestCase):
    """Program entry identity must not overwrite an existing per-program function mapping."""

    def test_boot_and_frontbin_function_mappings_stay_distinct(self):
        """Keeps program classification fixes from rewriting the genuine boot function mapping."""
        port = Path(__file__).resolve().parents[2]
        path = port / "game/rac3-ntsc/release/release_names.json"
        table = json.loads(path.read_text(encoding="utf-8"))
        self.assertEqual(table["names"]["func_00381250"], "func_00381280")
        front = {names["func_00381250"] for names in table["units"].values()
                 if "func_00381250" in names}
        self.assertEqual(front, {"func_0037D200"})


class OwnC(unittest.TestCase):
    """The functions of NTSC-U with C of their own and no PAL twin in map.tsv, whatever release.json pairs them with."""

    def test_a_row_without_a_pal_name(self):
        with tempfile.TemporaryDirectory() as tmp:
            rows = Path(tmp) / "config/us/map.tsv"
            rows.parent.mkdir(parents=True)
            rows.write_text("-\tfrontbin\tfunc_0039DB38\t0039DB38\t2412\tC\tmatch\t100.00\n"
                            "-\tboot_elf\tfunc_0039DB40\t0039DB40\t8\tasm\tmatch\t0.00\n"
                            "func_003A2DC8\tfrontbin\t-\t-\t2412\tC\tnone\t0.00\n")
            pairs = {"func_003A2DC8__frontbin": {"is": "func_0039DB38__frontbin"}}
            names = carry.Names(Path(tmp), {"names": {}}, {"pairs": pairs})
            self.assertEqual(names.own_c, {"func_0039DB38__frontbin"})
            self.assertEqual(names.function("func_003A2DC8__frontbin"), ("func_0039DB38__frontbin", "hand"))
            self.assertEqual(names.front, {"func_003A2DC8": "func_PAL_003A2DC8"})


class MultiplayerNames(unittest.TestCase):
    """MpNames: the multiplayer executable's functions by name."""

    def test_a_function_neither_table_pairs_is_the_hand_rows(self):
        # The network library's SHA-1 block function is among its data, which map.tsv does not cover:
        # without release.json's "mp_twins" row, NTSC-U's program had no library row for it.
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(carry, "RELEASE", Path(tmp)):
            source = Path(tmp)
            (source / "config/us").mkdir(parents=True)
            (source / "config/us/map.tsv").write_text(
                "func_00120000\tmp_core\tfunc_00120040\t0x00120040\t16\tC\tmatch\t100.00\tx\n")
            names = mock.Mock(front={}, twins={}, levels={})
            self.assertIsNone(carry.MpNames(source, names).function("func_001B8C20"))
            mp = carry.MpNames(source, names, {"func_001B8C20": "func_001B8DA0", "func_00120000": "func_00120080"})
            self.assertEqual(mp.function("func_001B8C20"), "func_001B8DA0")
            self.assertEqual(mp.function("func_00120000"), "func_00120040")


class NtscLevelNames(unittest.TestCase):
    """NTSC-U's level calls reach the functions its disc calls (release_rac3.py, release_carry_rac3.py)."""

    def setUp(self):
        port = Path(__file__).resolve().parents[2]
        self.game = port / "game/rac3-ntsc"
        self.table = json.loads((self.game / "release/release_names.json").read_text(encoding="utf-8"))

    def test_pal_front_end_name_with_no_ntsc_level_copy_is_pals(self):
        """func_0038CAD0 in NTSC-U's level C is PAL's (the disc calls func_00388398's copy)."""
        units = self.table["units"]
        self.assertEqual(units["src/us/levels/func_L01_00306658.c"]["func_0038CAD0"], "func_00388398")

    def test_ntsc_front_end_name_with_a_level_copy_stays(self):
        """func_0039BEC0 has an NTSC-U level copy, which the disc calls: the name stays NTSC-U's."""
        units = self.table["units"]
        self.assertEqual(units["src/us/levels/func_L01_0032A998.c"]["func_0039BEC0"], "func_0039BEC0")

    def test_hand_pair_of_a_level_function_renames_it(self):
        """release.json's level pairs reach the release table, not a func_PAL_ stub."""
        self.assertEqual(self.table["names"]["func_L01_003303B8"], "func_L01_0032FE90")

    def test_a_split_place_is_a_function_ntsc_has(self):
        """split_places.tsv's variants (func_L03_0047EFA0) take PAL's hand C and signatures as the catalogue's rows do."""
        rows = [line.split("\t") for line in (self.game / "hand/units.tsv").read_text(encoding="utf-8").splitlines()]
        self.assertIn("func_L03_0047EFA0", {row[0] for row in rows})
        cfg = json.loads((self.game / "hostgen.json").read_text(encoding="utf-8"))
        self.assertIn("func_L39_005187A0", cfg["asm"]["signatures"])

    def test_level_per_caller_spelling_is_renamed_and_kept(self):
        """func_LNN_X_Y: X renamed to NTSC-U's, PAL's caller place kept, present when NTSC-U has X."""
        names = mock.Mock(us_level_names={"func_L39_006ABFA8"})
        self.assertFalse(carry.absent("func_L39_006ABFA8_006AE3D8", names))
        self.assertTrue(carry.absent("func_L39_00000000_006AE3D8", names))
        cfg = json.loads((self.game / "hostgen.json").read_text(encoding="utf-8"))
        self.assertIn("func_L39_006ABFA8_006AE3D8", cfg["asm"]["signatures"])

    def test_release_result_allow_rows_are_carried(self):
        """release.json's own result_allow rows join PAL's in checks/result_allow.tsv."""
        rows = (self.game / "checks/result_allow.tsv").read_text(encoding="utf-8").splitlines()
        self.assertTrue(any(r.startswith("func_L39_00519E98\tfunc_1488A8\t") for r in rows))


class MisnamedCalls(unittest.TestCase):
    """The primary's rows of calls whose C names another wrapper, for the release."""

    row = "func_L03_003A0000\tfunc_L01_003F0000\t3\t003A0000\t16\t003B0000\t00000000\t2".split("\t")
    places = {"func_L03_00390000": (20, {3: 0x00390000, 5: 0x003C0000})}

    @staticmethod
    def jal(address: int) -> int:
        return 3 << 26 | address >> 2

    def rows(self, own: list[int]) -> list[list[str]]:
        names = {"func_L03_003A0000": "func_L03_00390000", "func_L01_003F0000": "func_L01_003E0000"}
        return carry.misnamed_calls([self.row], names.__getitem__, self.places,
                                    lambda *_: (self.jal(0x00118E80), 0, self.jal(0x003B0000), 0),
                                    lambda level, at, size: tuple(own) if (level, at, size) == (3, 0x00390000, 20) else None)

    def test_the_row_takes_the_same_call_of_the_releases_code(self):
        self.assertEqual(self.rows([0, self.jal(0x00118E80), 0, self.jal(0x003A8000), 0]),
                         [["func_L03_00390000", "func_L01_003E0000", "3", "00390000", "20", "003A8000", "00000000", "3"]])

    def test_a_row_can_list_several_calls_of_one_function(self):
        self.row = [*self.row[:7], "0,2"]
        self.assertEqual(self.rows([self.jal(0x003A8000), self.jal(0x003A8000), 0, 0, 0])[0][5:],
                         ["003A8000", "00000000", "0,1"])
        with self.assertRaises(SystemExit):
            self.rows([self.jal(0x003A8000), self.jal(0x003A9000), 0, 0, 0])

    def test_a_caller_with_other_calls_is_an_error(self):
        with self.assertRaises(SystemExit):
            self.rows([0, self.jal(0x003A8000), 0, 0, 0])

    def test_the_releases_own_rows_stay(self):
        """A call in C only NTSC-U has is in no row of PAL's: writing the table again keeps it."""
        own = ["func_L07_003AA4C0", "func_L03_0032D348", "7", "003AA4C0", "1464", "00333E48", "00000000", "171"]
        text = "# head\n" + "\t".join(self.row) + "\n" + "\t".join(own) + "\n"
        self.assertEqual(carry.own_misnamed_calls(text, [self.row]), [own])


class LevelData(unittest.TestCase):
    def test_a_levels_own_names_give_the_releases_address(self):
        names = ("# level, name, value\n"
                 "01\tD_L01_00276E60_0032B408\t00276EE0\n"
                 "02\tD_L01_00276E60_0032B408\t00275C30\n"
                 "12\tD_001DEF0C\t001DEF4C\n")
        self.assertEqual(carry.level_data(names),
                         {(1, "00276E60"): "00276EE0", (12, "001DEF0C"): "001DEF4C"})


class CarryEncoding(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        root = Path(self.temp.name)
        self.primary = root / "game/rac3-pal"
        self.release = root / "game/rac3-ntsc"
        self.source = root / "decomp"
        self.note = "caf\u00e9 \u0101"
        files = {
            self.primary / "hostgen.json": json.dumps({"result_allow": "checks/result_allow.tsv"}),
            self.primary / "libraries.tsv": "func_00100000\tlibc\tsample\thost\t" + self.note + "\n",
            self.primary / "checks/result_allow.tsv": "# " + self.note + "\n",
            self.primary / "host/options.c": "/* " + self.note + " */\n",
            self.primary / "profile.cpp": "RAC3_ADDR(0x00123456u)\n",
            self.primary / "mp/hostgen.json": json.dumps(
                {"prefix": "mp_", "asm": {"wide": "wide.json", "wide_c": "wide_c.tsv"}}),
            self.primary / "mp/libraries.tsv": "func_00100000\tlibc\tsample\thost\t" + self.note + "\n",
            self.release / "release/release.json": json.dumps({"addresses": {
                "0x00123456": {"is": "0x00123458", "why": self.note}}}, ensure_ascii=False),
            self.release / "release/release_names.json": '{"names": {}}',
            self.release / "release/mp_pairs.json": json.dumps({"functions": {
                "func_00100000": {"is": "func_00100004", "why": self.note}}, "addresses": {}},
                ensure_ascii=False),
            self.source / "config/us/map.tsv": "# " + self.note + "\n"
                "func_00100000\tboot_elf\tfunc_00100004\t0\t4\tC\tmatch\n",
            self.source / "config/levels/functions.tsv": "# " + self.note + "\n",
            self.source / "config/us/levels/functions.tsv": "# " + self.note + "\n",
        }
        for path, text in files.items():
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
        for name, value in (("PORT", root), ("PRIMARY", self.primary), ("RELEASE", self.release)):
            self.enterContext(mock.patch.object(carry, name, value))
        self.enterContext(contextlib.redirect_stdout(io.StringIO()))
        self.enterContext(contextlib.redirect_stderr(io.StringIO()))

    @contextlib.contextmanager
    def default_encoding(self, default):
        # Simulate a legacy locale and Windows newlines even on a UTF-8-only CI runner.
        read, write = Path.read_text, Path.write_text

        def read_text(path, encoding=None, errors=None):
            return read(path, encoding=encoding or default, errors=errors)

        def write_text(path, data, encoding=None, errors=None, newline=None):
            return write(path, data, encoding=encoding or default, errors=errors,
                         newline="\r\n" if newline is None else newline)

        with mock.patch.object(Path, "read_text", read_text), mock.patch.object(Path, "write_text", write_text):
            yield

    def snapshot(self):
        return {p.relative_to(self.release): p.read_bytes() for p in self.release.rglob("*") if p.is_file()}

    def test_generation_and_check_do_not_depend_on_the_locale(self):
        for encoding in ("utf-8", "cp1252"):
            with self.subTest(encoding=encoding), self.default_encoding(encoding):
                self.assertEqual(carry.main(["--source", str(self.source)]), 0)
                self.assertEqual(carry.main(["--source", str(self.source), "--check"]), 0)
                if encoding == "utf-8":
                    expected = self.snapshot()
                else:
                    self.assertEqual(self.snapshot(), expected)
        self.assertIn(self.note.encode("utf-8"), (self.release / "host/rac3_addresses.h").read_bytes())
        for path in self.release.rglob("*"):
            if path.is_file():
                self.assertNotIn(b"\r\n", path.read_bytes(), str(path))

    def test_the_wide_rooms_stay_with_pal(self):
        self.assertEqual(carry.main(["--source", str(self.source)]), 0)
        asm = json.loads((self.release / "mp/hostgen.json").read_text(encoding="utf-8"))["asm"]
        self.assertEqual({"wide", "wide_c"} & set(asm), set())

    def test_stub_allow_rows_are_carried_in_ntsc_names(self):
        (self.primary / "hostgen.json").write_text(json.dumps({"stub_allow": "checks/stub_allow.tsv"}),
                                                   encoding="utf-8")
        (self.primary / "checks/stub_allow.tsv").write_text(
            "# " + self.note + "\nfunc_00100000\ta system call\n", encoding="utf-8")
        with self.default_encoding("utf-8"):
            self.assertEqual(carry.main(["--source", str(self.source)]), 0)
        rows = (self.release / "checks/stub_allow.tsv").read_text(encoding="utf-8").splitlines()
        self.assertIn("func_00100004\ta system call", rows)
        self.assertIn("# " + self.note, rows)
        self.assertEqual(json.loads((self.release / "hostgen.json").read_text(encoding="utf-8"))["stub_allow"],
                         "checks/stub_allow.tsv")

    def test_a_release_that_turns_the_stub_guard_off_gets_no_table(self):
        (self.primary / "hostgen.json").write_text(json.dumps({"stub_allow": "checks/stub_allow.tsv"}),
                                                   encoding="utf-8")
        (self.primary / "checks/stub_allow.tsv").write_text("func_00100000\ta system call\n", encoding="utf-8")
        release = self.release / "release/release.json"
        hand = json.loads(release.read_text(encoding="utf-8"))
        hand["hostgen"] = {"stub_allow": None}
        release.write_text(json.dumps(hand), encoding="utf-8")
        with self.default_encoding("utf-8"):
            self.assertEqual(carry.main(["--source", str(self.source)]), 0)
        self.assertNotIn("stub_allow", json.loads((self.release / "hostgen.json").read_text(encoding="utf-8")))
        self.assertFalse((self.release / "checks/stub_allow.tsv").exists())

    def test_hand_c_is_carried_where_both_discs_have_the_routine(self):
        """hand/: the paired routines' rows and names, never a file with a name that has no pair."""
        pairs = {
            "boot_a.c": {"functions": {"func_00100000": {"is": "func_00100004", "why": "the same"},
                                       "func_00100100": {"is": None, "why": "other code"}},
                         "names": {"func_00100000": {"is": "func_00100004", "why": ""},
                                   "func_00100100": {"is": "func_PAL_00100100", "why": ""},
                                   "D_00200000": {"is": "D_00200080", "why": ""},
                                   "0x00200010": {"is": "0x00200090", "why": ""},
                                   "D_00200020": {"is": "D_00200020", "why": ""}},
                         "constants": ["0x003FFFFF"], "run": {"func_00100A00": {"is": "func_00100A04", "why": "the same call"},
                                                              "func_00100A20": {"is": None, "why": "no call to it"}}},
            "boot_new.c": {"functions": {"func_00100200": {"is": "func_00100204", "why": "the same"}},
                           "names": {"func_00100200": {"is": "func_00100204", "why": ""}}},
            "boot_unit.c": {"functions": {"func_00100500": {"is": "func_00100504", "why": "the same"}},
                            "names": {"func_00100500": {"is": "func_00100504", "why": ""}}},
            "boot_unit2.c": {"functions": {"func_00100600": {"is": None, "why": "other code"}}, "names": {}},
            "frontbin_b.c": {"functions": {"func_00100300__frontbin": {"is": "func_00100304__frontbin", "ran": 8, "why": ""},
                                           "func_00100310__frontbin": {"is": "func_00100314__frontbin", "why": ""}},
                             "names": {"func_00100300": {"is": "func_00100304", "why": ""},
                                       "func_00100310": {"is": "func_00100314", "why": ""}}}}
        files = {
            self.primary / "hostgen.json": json.dumps({"hand": "hand/hand.tsv", "overrides": "hand/overrides.tsv",
                                                       "own_units": "hand/units.tsv"}),
            self.primary / "hand/units.tsv": "func_00100500\tboot_unit.c\nfunc_00100600\tboot_unit2.c\n",
            self.primary / "hand/boot_unit.c": "void func_00100500(void) {}\n",
            self.primary / "hand/boot_unit2.c": "void func_00100600(void) {}\n",
            self.primary / "hand/hand.tsv": "# " + self.note + "\nfunc_00100000\tboot_a.c\nfunc_00100100\tboot_a.c\n"
                                            "func_00100200\tboot_new.c\nfunc_00100400\tboot_later.c\n",
            self.primary / "hand/overrides.tsv": "func_00100300\tfrontbin_b.c\nfunc_00100310\tfrontbin_b.c\n",
            self.primary / "hand/checks.tsv": "func_00100000\t7\tpp\tseed.h\tfunc_00100000,func_00100900,func_00100A00:16\t"
                                              + self.note
                                              + "\nfunc_00100100\t3\nfunc_00100300__frontbin\t9\n"
                                              + "func_00100310__frontbin\t9\t\t\tfunc_00100A20:8\n",
            self.primary / "hand/boot_a.c": "/* D_00209999 */ void func_00100000(void) { D_00200000[0x3FFFFF] = "
                                            "0x200010 + D_00200020; func_00100100(); }\n",
            self.primary / "hand/boot_new.c": "void func_00100200(void) { D_00300000 = 0x00310000; }\n",
            self.primary / "hand/boot_later.c": "void func_00100400(void) {}\n",
            self.primary / "hand/frontbin_b.c": "void func_00100300(void) {}\nvoid func_00100310(void) {}\n",
            self.release / "release/hand_pairs.json": json.dumps({"files": pairs}),
            self.source / "config/us/map.tsv": "func_00100900\tboot_elf\tfunc_00100904\t00100904\t8\tC\tmatch\n",
            self.source / "config/us/inventory.tsv": "boot_elf\t.text\t00100304\t8\tfunction\n"
                                                     "frontbin\t.text\t00100304\t8\tfunction\n",
        }
        for path, text in files.items():
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
        with self.default_encoding("cp1252"):
            self.assertEqual(carry.main(["--source", str(self.source)]), 0)

        def rows(name):
            lines = (self.release / "hand" / name).read_text(encoding="utf-8").splitlines()
            return [line for line in lines if not line.startswith("#")]

        self.assertEqual(rows("hand.tsv"), ["func_00100004\tboot_a.c"])
        self.assertEqual(rows("units.tsv"), ["func_00100504\tboot_unit.c"])
        # Only the first is a name of both programs, but a file's rows say the program all or none:
        # read under both, the file would be put into its unit twice.
        self.assertEqual(rows("overrides.tsv"), ["func_00100304\tfrontbin_b.c\tsrc/frontbin",
                                                 "func_00100314\tfrontbin_b.c\tsrc/frontbin"])
        run = "func_00100004,func_00100904,func_00100A04:16"
        self.assertEqual(rows("checks.tsv"), [f"func_00100004\t7\tpp\tseed.h\t{run}\t" + self.note,
                                              "func_00100304__frontbin\t8"])
        self.assertEqual(rows("names.tsv"), [
            "boot_a.c\t0x00200010\t0x00200090", "boot_a.c\tD_00200000\tD_00200080",
            "boot_a.c\tfunc_00100000\tfunc_00100004", "boot_a.c\tfunc_00100100\tfunc_PAL_00100100",
            "boot_unit.c\tfunc_00100500\tfunc_00100504",
            "frontbin_b.c\tfunc_00100300\tfunc_00100304", "frontbin_b.c\tfunc_00100310\tfunc_00100314"])
        report = json.loads((self.release / "release/release_carry.json").read_text(encoding="utf-8"))
        self.assertEqual(report["checks_left_out"], {"func_00100310__frontbin": "runs func_00100A20: not paired"})
        left = report["hand_left_out"]
        self.assertEqual(sorted(left), ["func_00100100", "func_00100200", "func_00100400", "func_00100600"])
        self.assertIn("0x00310000, D_00300000", left["func_00100200"])

    def test_one_line_overrides_and_the_whole_translations_checks_are_carried(self):
        """hand/overrides.tsv's C of one line in NTSC-U's names, and c_checks.tsv's rows: but for a function
        release.json's "from_assembly" keeps on NTSC-U's disc code, one NTSC-U does not have, a level's copy
        whose front-end C NTSC-U cannot run there, and one whose file release.json skips."""
        def line(name, new, call, new_call):
            return {"functions": {name: {"is": new, "why": "the same"}}, "names": {
                name.removesuffix("__frontbin"): {"is": new.removesuffix("__frontbin"), "why": ""},
                call: {"is": new_call, "why": ""}}}
        files = {
            self.primary / "hostgen.json": json.dumps({
                "hand": "hand/hand.tsv", "overrides": "hand/overrides.tsv", "own_units": "hand/units.tsv",
                "result_allow": "checks/result_allow.tsv",
                "from_assembly": ["func_00100000"]}),
            self.primary / "checks/result_allow.tsv": "func_00100200\tfunc_00100000\twhy\nfunc_00100500\tfunc_00100200\twhy\n",
            self.primary / "hand/hand.tsv": "", self.primary / "hand/checks.tsv": "", self.primary / "hand/units.tsv": "",
            self.primary / "hand/c_checks.tsv": "func_00100200\t4\nfunc_00100300__frontbin\t4\tp\tseed.h\nfunc_L01_00100400\t4\n"
                                                "func_00100500\t5\t\t\t\t5 of its 9 instructions; its new numbers are "
                                                "proved by literal_proof.py\nfunc_00100600\t6\nfunc_00100700\t5\tp\n"
                                                "func_00100800\t5\t\t\t\t5 of its 9 instructions\n"
                                                "func_00100B00\t5\nfunc_00100C00\t5\nfunc_00100D00\t5\n",
            # Two of the levels' copies of front-end functions, one of which NTSC-U has from the front end's C.
            self.primary / "tables/frontbin_copies.tsv": "func_00100B00\tfunc_00100300\ta.c\nfunc_00100C00\tfunc_00100300\ta.c\n",
            self.release / "tables/frontbin_copies.tsv": "func_00100C00\tfunc_00100300\ta.c\n",
            self.release / "release/release.json": json.dumps({
                "hostgen": {"from_assembly": ["func_00100200"]},
                "overrides": {"func_L01_00100A00": {"c": "int func_L01_00100A00(void) { return 1; }", "why": "its own", "in": "src/us/levels"}},
                "own_units": {"func_L02_00100E00": {"c": "levels_100E00.c", "why": "no row of the map"}},
                "c_checks_ran": {"func_00100700": {"ran": 7, "of": 9}, "func_00100800": {"ran": 8, "of": 8, "seed": "a.h"},
                                 "func_00100900": {"ran": 2, "of": 5, "why": "the rest is data"}, "func_00100D00": None,
                                 "func_L02_00100E00": {"ran": 3, "of": 3, "args": "p", "seed": "a.h",
                                                       "numbers": {"0x00200000": "0x00200100"}}}}),
            self.release / "release/hand_pairs.json": json.dumps({"files": {}, "checks": {
                "func_00100800": line("func_00100800", "func_00100800", "0x00200000", "0x00200080"),
                "func_00100500": line("func_00100500", "func_00100500", "0x00200000", "0x00200000")}, "lines": {
                "func_00100200": line("func_00100200", "func_00100200", "func_00100000", "func_00100004"),
                "func_00100300__frontbin": line("func_00100300__frontbin", "func_00100304__frontbin",
                                                "func_00100000_00100300", "func_00100004_00100300")}}),
            self.primary / "hand/overrides.tsv": "func_00100200\tvoid func_00100200(void) { func_00100000(); }\n"
                                                 "func_00100300\tvoid func_00100300(void) { func_00100000_00100300(); }\tsrc/frontbin\n"
                                                 "func_00100600\tvoid func_00100600(void) {}\n",
            self.source / "config/us/inventory.tsv": "boot_elf\t.text\t00100304\t8\tfunction\n"
                                                     "frontbin\t.text\t00100304\t8\tfunction\n",
        }
        for path, text in files.items():
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
        self.assertEqual(carry.main(["--source", str(self.source)]), 0)

        def lines(name):
            return [line for line in (self.release / name).read_text(encoding="utf-8").splitlines() if line[:1] != "#"]

        self.assertEqual(json.loads((self.release / "hostgen.json").read_text(encoding="utf-8"))["from_assembly"],
                         ["func_00100004", "func_00100200"])
        self.assertEqual(lines("hand/overrides.tsv"),
                         ["func_00100304\tvoid func_00100304(void) { func_00100004_00100300(); }\tsrc/frontbin",
                          "func_L01_00100A00\tint func_L01_00100A00(void) { return 1; }"])
        self.assertEqual(lines("hand/c_checks.tsv"), ["func_00100304__frontbin\t4\tp\tseed.h",
                                                      "func_00100500\t5\t\t\t\t5 of its 9 instructions",
                                                      "func_00100700\t7\tp\t\t\t7 of its 9 instructions",
                                                      "func_00100800\t8\t\ta.h", "func_00100C00\t5",
                                                      "func_00100900\t2\t\t\t\t2 of its 5 instructions: the rest is data",
                                                      "func_L02_00100E00\t3\tp\ta.h"])
        self.assertEqual(lines("hand/units.tsv"), ["func_L02_00100E00\tlevels_100E00.c"])
        self.assertEqual(lines("hand/names.tsv"), ["func_00100800\t0x00200000\t0x00200080",
                                                   "func_L02_00100E00\t0x00200000\t0x00200100"])
        self.assertEqual(lines("checks/result_allow.tsv"), ["func_00100500\tfunc_00100200\twhy"])
        report = json.loads((self.release / "release/release_carry.json").read_text(encoding="utf-8"))
        self.assertEqual({n: why.split(" (")[0] for n, why in report["hand_left_out"].items()},
                         {"func_00100200": "NTSC-U takes func_00100200 from its disc", "func_00100600": "not paired"})
        self.assertEqual(list(report["c_checks_left_out"]), ["func_00100200", "func_L01_00100400", "func_00100600",
                                                             "func_00100B00", "func_00100D00"])

    def test_check_reports_stale_utf8_output_without_rewriting_it(self):
        with self.default_encoding("utf-8"):
            self.assertEqual(carry.main(["--source", str(self.source)]), 0)
        (self.release / "host/rac3_addresses.h").write_text("/* " + self.note + " stale */\n", encoding="utf-8")
        before = self.snapshot()
        with self.default_encoding("cp1252"):
            self.assertEqual(carry.main(["--source", str(self.source), "--check"]), 1)
        self.assertEqual(self.snapshot(), before)


if __name__ == "__main__":
    unittest.main()
