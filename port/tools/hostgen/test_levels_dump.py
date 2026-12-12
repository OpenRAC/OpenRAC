# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Tests for levels_dump.py, the level dumps hostgen reads retail code from.

    python3 -m unittest port/tools/hostgen/test_levels_dump.py
"""
from __future__ import annotations

import json
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import levels_dump  # noqa: E402

LIT = bytes(range(16))
TEXT = bytes(range(100, 132))


def make_elf(segments: list[tuple[int, bytes]]) -> bytes:
    """A minimal ELF32 little-endian file: a header and one PT_LOAD program header per segment."""
    header_size, phentsize = 52, 32
    data_at = header_size + phentsize * len(segments)
    header = bytearray(header_size)
    header[0:4] = b"\x7fELF"
    header[4], header[5] = 1, 1
    struct.pack_into("<I", header, 0x1C, header_size)
    struct.pack_into("<HH", header, 0x2A, phentsize, len(segments))
    headers, body, at = b"", b"", data_at
    for vaddr, data in segments:
        headers += struct.pack("<8I", 1, at, vaddr, vaddr, len(data), len(data), 5, 4)
        body += data
        at += len(data)
    return bytes(header) + headers + body


ROW = "\t".join([
    "{n}", "{name}", "Title", "0" * 40, "1" * 40, "00594458",
    ".lit:00100000:10:1,.bss:00200000:40:1,.text:00300000:20:1,net.text:01E00000:20:1,.junk:00400000:10:0", "{n}",
])


class LevelsDumpTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.decomp = Path(self.tmp.name)
        (self.decomp / "config/us").mkdir(parents=True)
        (self.decomp / "baserom/us/levels").mkdir(parents=True)
        self.dump = self.decomp / "baserom/levels_dump"

    def table(self, *names: tuple[int, str]) -> None:
        lines = ["# level table"] + [ROW.format(n=n, name=name) for n, name in names]
        (self.decomp / "config/us/levels.tsv").write_text("\n".join(lines) + "\n")

    def program(self, name: str) -> None:
        elf = make_elf([(0x100000, LIT), (0x300000, TEXT)])
        (self.decomp / f"baserom/us/levels/{name}.elf").write_bytes(elf)

    def test_writes_the_loaded_sections_of_each_missing_level(self):
        self.table((2, "02_catacrom"))
        self.program("02_catacrom")
        self.assertEqual(levels_dump.ensure_levels_dump(self.decomp, self.dump), [2])
        folder = self.dump / "level_02"
        manifest = json.loads((folder / "manifest.json").read_text())
        self.assertEqual(manifest["level"], 2)
        self.assertEqual([(r["name"], r["address"], r["size"]) for r in manifest["records"]],
                         [("lit", 0x100000, 0x10), ("text", 0x300000, 0x20)])
        self.assertEqual((folder / "lit.bin").read_bytes(), LIT)
        self.assertEqual((folder / "text.bin").read_bytes(), TEXT)
        self.assertFalse((folder / "bss.bin").exists())
        self.assertFalse((folder / "net_text.bin").exists())
        self.assertEqual([p.name for p in self.dump.iterdir()], ["level_02"])  # no temporary folder is left

    def test_keeps_a_dump_that_is_there_and_is_idempotent(self):
        self.table((1, "01_station"), (2, "02_catacrom"))
        self.program("01_station")
        self.program("02_catacrom")
        (self.dump / "level_01").mkdir(parents=True)
        (self.dump / "level_01/manifest.json").write_text('{"level": 1, "records": []}')
        self.assertEqual(levels_dump.ensure_levels_dump(self.decomp, self.dump), [2])
        self.assertEqual((self.dump / "level_01/manifest.json").read_text(), '{"level": 1, "records": []}')
        self.assertEqual(levels_dump.ensure_levels_dump(self.decomp, self.dump), [])

    def test_a_level_without_its_program_keeps_no_dump(self):
        self.table((2, "02_catacrom"), (4, "04_sarathos"))
        self.program("04_sarathos")
        self.assertEqual(levels_dump.ensure_levels_dump(self.decomp, self.dump), [4])
        self.assertFalse((self.dump / "level_02").exists())

    def test_only_the_asked_levels(self):
        self.table((2, "02_catacrom"), (4, "04_sarathos"), (5, "05_cathedral"))
        for name in ("02_catacrom", "04_sarathos", "05_cathedral"):
            self.program(name)
        self.assertEqual(levels_dump.ensure_levels_dump(self.decomp, self.dump, levels=[4, 9]), [4])
        self.assertEqual([p.name for p in self.dump.iterdir()], ["level_04"])

    def test_no_table_and_no_programs_do_nothing(self):
        self.assertEqual(levels_dump.ensure_levels_dump(self.decomp, self.dump), [])
        self.table((2, "02_catacrom"))
        self.assertEqual(levels_dump.ensure_levels_dump(self.decomp, self.dump), [])
        self.assertFalse(self.dump.exists())

    def test_a_section_outside_the_program_is_an_error(self):
        self.table((2, "02_catacrom"))
        (self.decomp / "baserom/us/levels/02_catacrom.elf").write_bytes(make_elf([(0x100000, LIT)]))
        with self.assertRaises(ValueError):
            levels_dump.ensure_levels_dump(self.decomp, self.dump)
        self.assertEqual(list(self.dump.iterdir()), [])  # the half-written folder is gone


if __name__ == "__main__":
    unittest.main()
