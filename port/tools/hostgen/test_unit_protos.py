# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import unit_protos

PROTOS = ("/* Generated. */\n#ifndef OPENRAC_GAME_PROTOS_H\n#define OPENRAC_GAME_PROTOS_H\n#include <stdarg.h>\n"
          "#include \"openrac/guest.h\"\n\nint func_A(int a0);\nvoid func_B(void);\nfloat func_C(float a0);\n\n#endif")


class UnitProtosTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.out = Path(self.dir.name)
        (self.out / "game_protos.h").write_text(PROTOS)
        self.env = mock.patch.dict(os.environ, {"OPENRAC_HOSTGEN_WHOLE_PROTOS": ""})
        self.env.start()

    def tearDown(self):
        self.env.stop()
        self.dir.cleanup()

    def test_localize_names_the_files_own_header(self):
        text = '#include "openrac/guest.h"\n#include "game_protos.h"\n\nint x;\n'
        self.assertEqual(unit_protos.localize(Path("game/0010.c"), text),
                         '#include "openrac/guest.h"\n#include "0010.protos.h"\n\nint x;\n')
        self.assertEqual(unit_protos.localize(Path("game_protos.h"), text), text)

    def test_header_declares_the_names_used_in_order(self):
        (self.out / "game").mkdir()
        (self.out / "game" / "u.c").write_text('#include "u.protos.h"\nint f(void) { func_C(1.0f); return func_A(2); }\n')
        self.assertEqual(unit_protos.write_headers(self.out, ["game/u.c"]), 1)
        header = (self.out / "game" / "u.protos.h").read_text()
        self.assertIn("int func_A(int a0);\nfloat func_C(float a0);\n", header)
        self.assertNotIn("func_B", header)
        self.assertTrue(header.startswith("/* Generated. */\n#ifndef OPENRAC_GAME_PROTOS_H"))
        self.assertTrue(header.endswith("\n#endif"))
        # Written again only when its text changes.
        self.assertEqual(unit_protos.write_headers(self.out, ["game/u.c"]), 0)

    def test_listing_and_whole_switch(self):
        self.assertEqual(unit_protos.listed(["a.c", "game_protos.h", "game/b.c"]), ["a.protos.h", "game/b.protos.h"])
        with mock.patch.dict(os.environ, {"OPENRAC_HOSTGEN_WHOLE_PROTOS": "1"}):
            self.assertEqual(unit_protos.listed(["a.c"]), [])
            text = '#include "game_protos.h"\n'
            self.assertEqual(unit_protos.localize(Path("a.c"), text), text)

    def test_unexpected_layout_gives_every_declaration(self):
        (self.out / "game_protos.h").write_text("int func_A(int a0);\n#ifdef X\nvoid func_B(void);\n#endif\n")
        (self.out / "u.c").write_text("int y;\n")
        unit_protos.write_headers(self.out, ["u.c"])
        self.assertEqual((self.out / "u.protos.h").read_text(), (self.out / "game_protos.h").read_text())


if __name__ == "__main__":
    unittest.main()
