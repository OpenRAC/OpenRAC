#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Checks mp/names.py without rac3-decomp: its scanning of the port's files and its NOTES.

Run with python -m unittest discover -s port/game/rac3-pal/mp -p test_names.py. With
OPENRAC_RAC3_DECOMP set to a rac3-decomp checkout it also checks docs/MP_NAMES.md is current.
"""
import contextlib
import importlib.util
import io
import os
from pathlib import Path
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("rac3_mp_names", HERE / "names.py")
NAMES = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = NAMES  # dataclasses look their module up
SPEC.loader.exec_module(NAMES)

HOST = """\
#ifdef RAC3_PAL
#define NET_BLOCK 0x001A5CD0u /* the net block */
#else
#define NET_BLOCK 0x001A5E50u
#endif
/* A comment names mp_func_0015FA68 only. */
int mp_func_0015FA00(void) { return mp_func_0015FB40(1); }
"""
LIBRARIES = "func_0015FA00\tnet\trac3MpRtNetInit\twrap\tSCE-RT net_init\tint (void)\n"


def decomp() -> "NAMES.Decomp":
    d = NAMES.Decomp(root=Path("."))
    d.mp_starts = [0x0015FA00, 0x0015FA68, 0x0015FB40]
    d.mp_size = {a: 4 for a in d.mp_starts}
    return d


def port_of(case: unittest.TestCase, files: dict[str, str]) -> "NAMES.Port":
    tmp = tempfile.TemporaryDirectory()
    case.addCleanup(tmp.cleanup)
    root = Path(tmp.name)
    for rel, text in files.items():
        (root / rel).parent.mkdir(parents=True, exist_ok=True)
        (root / rel).write_text(text)
    port = NAMES.Port(decomp(), pal=root)
    return port


class Scan(unittest.TestCase):
    def test_comment_and_code_uses_are_told_apart(self):
        port = port_of(self, {"host/mp_x.c": HOST})
        port.scan_host()
        init = port.rows["func_0015FA00"]
        self.assertEqual([u.how for u in init.uses], ["host"])
        self.assertEqual([u.how for u in port.rows["func_0015FA68"].uses], ["comment"])
        self.assertEqual([u.how for u in port.rows["func_0015FB40"].uses], ["host"])

    def test_the_ntsc_branch_of_a_define_is_not_a_row(self):
        port = port_of(self, {"host/mp_x.c": HOST})
        port.scan_host()
        self.assertIn("0x001A5CD0", port.rows)
        self.assertNotIn("0x001A5E50", port.rows)
        self.assertEqual(port.ntsc_defs, [("NET_BLOCK", "0x001A5E50")])
        self.assertEqual(port.rows["0x001A5CD0"].names, ["NET_BLOCK"])
        self.assertEqual(port.rows["0x001A5CD0"].notes, ["the net block"])

    def test_library_rows_give_names_and_kinds(self):
        port = port_of(self, {"host/mp_x.c": "", "mp/libraries.tsv": "# header\n" + LIBRARIES})
        port.scan_libraries()
        row = port.rows["func_0015FA00"]
        self.assertEqual(row.names, ["rac3MpRtNetInit"])
        self.assertIn("wrap", row.port_kind)
        self.assertEqual(NAMES.kind_cell(row), "wrap")
        self.assertEqual(NAMES.section_of(row, {}), "NET")


class Text(unittest.TestCase):
    def test_comments_are_masked_across_lines(self):
        masked = NAMES.mask_comments("a /* b\nc */ d // e\nf")
        self.assertEqual([m.strip() for m in masked], ["a", "d", "f"])

    def test_clean_note_makes_a_map_copy_generic(self):
        note = "map 48's copy of the pause menu's camera page update (level 39's 005E9B28): a stock bug fixed (host/mp_fixes.c)"
        self.assertEqual(NAMES.clean_note(note), "pause menu's camera page update: a stock bug fixed")

    def test_first_sentence(self):
        self.assertEqual(NAMES.first_sentence("Does the thing it does very well indeed. And more."), "Does the thing it does very well indeed.")
        self.assertEqual(NAMES.first_sentence("short"), "short")


class Notes(unittest.TestCase):
    def test_every_note_is_well_formed(self):
        notes = NAMES.parse_notes(NAMES.NOTES)
        self.assertGreater(len(notes), 50)
        for key, (section, _name, purpose) in notes.items():
            self.assertRegex(key, r"^(func_(L39_)?[0-9A-F]{8}|0x[0-9A-F]{8})$", key)
            self.assertIn(section, NAMES.SECTION_TITLE, key)
            self.assertTrue(purpose.strip(), key)
            self.assertNotRegex(purpose, "[\\u2013\\u2014]", key)  # no en or em dashes (the escapes are for the regex)

    def test_a_bad_note_row_is_refused(self):
        with self.assertRaises(SystemExit):
            NAMES.parse_notes("func_0015FA00\tNET\tonly three columns")


class ProgramNames(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)

        def write(rel, text):
            path = root / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text)
            return path

        write("config/names.tsv",
              "func_00110000\tstart_mp\tdescriptive\tC\tMP evidence\t\tmp_core\n"
              "func_00110000\tstart_boot\tdescriptive\tC\tOther evidence\n"
              "func_00110010\tboot_only\tdescriptive\tC\tAmbiguous\n"
              "func_00110020\tpoll_mp\tcandidate\tC\tTentative\t\tmp_core\n"
              "func_00400000\tboot_start\tdescriptive\tC\tBoot only\n"
              "D_00123450\tcount_mp\tdescriptive\tC\tA counter\t\tmp_core\n"
              "D_0024D0C0\tmenu_file_list\tdescriptive\tC\tOverlaid\t\tmp_core\n")
        write("config/inventory.tsv", "".join(
            f"{program}\t.text\t{address}\t16\tfunction\n"
            for program in ("mp_core", "boot_elf") for address in ("00110000", "00110010", "00110020")))
        write("config/us/map.tsv",
              "func_00110000\tmp_core\tfunc_00110100\t00110100\t16\tC\tmatch\t100\n"
              "func_00110000\tboot_elf\tfunc_00110200\t00110200\t16\tC\tmatch\t100\n"
              "func_00390000\tfrontbin\tfunc_003A0000\t003A0000\t16\tC\tmatch\t100\n")
        write("config/levels/functions.tsv", "func_00390000\tfrontbin\t16\t0\t0\t1\t39:00500000\n")
        write("config/us/levels/functions.tsv", "func_003A0000\tfrontbin\t16\t0\t0\t1\t39:00500100\n")
        unit = "src/mp_core/110000.c"
        table = "config/mp_core/symbol_addrs_resolved.txt"
        write(unit, "/* localdecomp:start start_mp */\nint start_mp(void) { return poll_mp(); }\n")
        write("src/boot_elf/a.c", "/* localdecomp:start func_00110000 */\nvoid func_00110000(void) {}\n")
        write(table, "count_mp = 0x00123450;\n")
        files = {unit: write("view/" + unit, "/* localdecomp:start func_00110000 */\n"
                             "int func_00110000(void) { return func_00110020(); }\n"
                             "/* localdecomp:end func_00110000 */\n"),
                 table: write("view/" + table, "D_00123450 = 0x00123450;\n")}
        self.d = NAMES.Decomp.load(root, files)
        self.port = NAMES.Port(self.d)

    def test_marker_callees_and_ntsc_place_belong_to_multiplayer(self):
        row = self.port.row("func_00110000", "function")
        self.port.resolve(row)
        self.assertEqual((row.decomp_name, row.decomp_evidence), ("start_mp", "MP evidence"))
        self.assertEqual((row.decomp_file, row.ntsc), ("mp_core/110000.c", "00110100"))
        self.assertIn("calls poll_mp", NAMES.signature_of(row, self.d))
        self.assertIn("int func_00110000(void)", NAMES.signature_of(row, self.d))
        for spelling in ("start_mp", "mp_func_00110000", "0x00110000"):
            with contextlib.redirect_stdout(io.StringIO()) as output:
                self.assertEqual(NAMES.lookup(self.port, {}, self.d, spelling), 0)
            self.assertIn("start_mp", output.getvalue())

    def test_unscoped_collisions_candidates_and_overlaid_data(self):
        self.assertNotIn("func_00110010", self.d.names)
        self.assertEqual(self.d.names["func_00110020"], ("poll_mp", "candidate", "Tentative"))
        self.assertIn(0x00123450, self.d.data)
        for addr, expected in ((0x00123450, "count_mp"), (0x0024D0C0, "")):
            row = self.port.data_row(addr)
            self.port.resolve(row)
            self.assertEqual(row.decomp_name, expected)

    def test_frontbin_copy_uses_the_lobby_place(self):
        row = self.port.row("func_L39_00500000", "function")
        self.port.resolve(row)
        self.assertEqual(row.ntsc, "39:00500100")

    def test_lookup_respects_the_program_and_global_prefix(self):
        self.port.resolve(self.port.data_row(0x00123450))
        for spelling in ("count_mp", "D_00123450", "poll_mp"):
            with contextlib.redirect_stdout(io.StringIO()) as output:
                self.assertEqual(NAMES.lookup(self.port, {}, self.d, spelling), 0)
            self.assertIn("poll_mp" if spelling == "poll_mp" else "count_mp", output.getvalue())
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(NAMES.lookup(self.port, {}, self.d, "boot_start"), 1)


class Document(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("OPENRAC_RAC3_DECOMP"), "needs a rac3-decomp checkout")
    def test_the_document_is_current(self):
        text = NAMES.build(Path(os.environ["OPENRAC_RAC3_DECOMP"]))
        self.assertEqual(NAMES.DOC.read_text(), text)


if __name__ == "__main__":
    unittest.main()
