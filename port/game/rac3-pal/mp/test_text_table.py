# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""text_table.py on a made-up disc (no disc data): the table block, the languages, the TOC.

    python3 -m unittest discover -s port/game/rac3-pal/mp -p test_text_table.py
"""
from __future__ import annotations

import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import text_table  # noqa: E402


def table_block(texts: dict[int, bytes]) -> bytes:
    """A language block holding `texts` (key to bytes), as the game has it: the entries first, so
    the first entry's string offset is also the entry count times 16."""
    base = text_table.ENTRY_BYTES * len(texts)
    entries = bytearray()
    strings = bytearray()
    for key, text in texts.items():
        entries += struct.pack("<IIII", base + len(strings), key, 0, 0)
        strings += text + b"\0"
    return bytes(entries + strings)


def wad_stream(data: bytes) -> bytes:
    """`data` (under 0xEE bytes) as a WAD stream of one literal run."""
    assert len(data) < 0xEE
    body = bytes([0x11 + len(data)]) + data
    return b"WAD" + struct.pack("<I", 16 + len(body)) + bytes(9) + body


class TextTable(unittest.TestCase):
    def test_parse_table(self):
        raw = table_block({0x10C7: b"PROFILES", 0x124: b"\x10 SELECT"})
        self.assertEqual(text_table.parse_table(raw), {0x10C7: "PROFILES", 0x124: "\x10 SELECT"})

    def test_first_key_wins(self):
        raw = table_block({5: b"ONE"})
        self.assertEqual(text_table.parse_table(raw)[5], "ONE")

    def test_language_blocks(self):
        english = wad_stream(table_block({1: b"BACK"}))
        french = wad_stream(table_block({1: b"RETOUR"}))
        image = bytearray(16 + len(english) + len(french))
        struct.pack_into("<IIII", image, 0, 16, len(english), 16 + len(english), len(french))
        image[16:16 + len(english)] = english
        image[16 + len(english):] = french
        self.assertEqual(text_table.parse_table(text_table.language_block(bytes(image), 0)), {1: "BACK"})
        self.assertEqual(text_table.parse_table(text_table.language_block(bytes(image), 1)), {1: "RETOUR"})
        with self.assertRaises(ValueError):
            text_table.language_block(bytes(image), 6)

    def test_read_texts_through_the_toc(self):
        text_file = wad_stream(table_block({0xFF4: b"STAGING"}))
        image = bytearray(text_table.SECTOR * 2)
        struct.pack_into("<II", image, 0, 16, len(text_file))
        image[16:16 + len(text_file)] = text_file
        base, sector = 1002, 3
        disc = bytearray((base + sector + 2) * text_table.SECTOR)
        toc = text_table.TOC_SECTOR * text_table.SECTOR
        struct.pack_into("<I", disc, toc + text_table.TOC_BASE, base)
        struct.pack_into("<II", disc, toc + text_table.TOC_TEXT_SECTOR, sector, 2)
        disc[(base + sector) * text_table.SECTOR:(base + sector) * text_table.SECTOR + len(image)] = image
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "disc.iso"
            path.write_bytes(bytes(disc))
            self.assertEqual(text_table.read_texts(path), {0xFF4: "STAGING"})


if __name__ == "__main__":
    unittest.main()
