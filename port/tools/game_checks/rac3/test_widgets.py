# SPDX-License-Identifier: GPL-3.0-or-later
"""widgets.py finds a widget in a made-up dump and reads its anchors."""
import struct
import unittest

import widgets


class Widgets(unittest.TestCase):
    def test_a_text_in_the_top_right_corner(self) -> None:
        ram = bytearray(widgets.FIRST + 0x1000)
        at, string = widgets.FIRST + 0x100, widgets.FIRST + 0x800
        struct.pack_into("<II4f", ram, at + 8, 0x00245D38, 0x0D | 2 << 9 | 1 << 11, 0.3235, 0.058, 1.1, 1.1)
        struct.pack_into("<I", ram, at + 0x3C, string)
        ram[string:string + 8] = b"500/500\0"
        found = widgets.widgets(bytes(ram))
        self.assertEqual([(w["kind"], w["across"], w["down"], w["text"], w["visible"]) for w in found],
                         [("text", "right", "top", "500/500", True)])


if __name__ == "__main__":
    unittest.main()
