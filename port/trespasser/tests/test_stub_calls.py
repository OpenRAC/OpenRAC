# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Tests for stub_calls.py: calls from generated C to functions with no C.

    python3 -m unittest port/trespasser/tests/test_stub_calls.py
"""
from __future__ import annotations

import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock


sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.checks import stub_calls

STUBS = """#include "openrac/guest.h"

void func_V1_L05_0037D6E8(void) {
    static openrac_reach_site site_ = {"func_V1_L05_0037D6E8", "no-c", 0, 0, 0};
    openrac_guest_reach(&site_);
}

float game_PH_G1(gaddr a0) {
    static openrac_reach_site site_ = {"PH_G1", "no-c", 0, 0, 0};
    openrac_guest_reach(&site_);
    return 0;
}

void func_00100000(void) {
    static openrac_reach_site site_ = {"func_00100000", "asm", 0, 0, 0};
    openrac_guest_reach(&site_);
}
"""

GORN = """void func_V1_L05_0037D6E8(void);

void func_L15_00435780(gaddr a0)
{
    if (a0) {
        func_V1_L05_0037D6E8();
    }
    func_00100000();
}

static void func_L15_00435800(void) {
    float f = game_PH_G1(0);
    s->func_V1_L05_0037D6E8(f);
}
"""


class StubCalls(unittest.TestCase):
    def gen(self, root: Path) -> Path:
        (root / "levels").mkdir(parents=True)
        (root / "stubs.c").write_text(STUBS)
        (root / "levels" / "gorn.c").write_text(GORN)
        (root / "functions.c").write_text("{0x1u, (openrac_host_fn)func_V1_L05_0037D6E8, \"x\"},\n")
        return root

    def test_finds_calls_and_callers(self):
        with tempfile.TemporaryDirectory() as tmp:
            gen = self.gen(Path(tmp))
            names = stub_calls.stubs(gen)
            # Only "no-c" bodies: a function run as its assembly is not empty.
            self.assertEqual(names, {"func_V1_L05_0037D6E8", "game_PH_G1"})
            # The declaration, the field call and functions.c's address are not calls.
            self.assertEqual(stub_calls.calls(gen, names),
                             {("func_V1_L05_0037D6E8", "func_L15_00435780"): "levels/gorn.c",
                              ("game_PH_G1", "func_L15_00435800"): "levels/gorn.c"})

    def test_allow_table(self):
        with tempfile.TemporaryDirectory() as tmp:
            allow = Path(tmp) / "allow.tsv"
            allow.write_text("# name\tcaller\twhy\nf\tg\tnever reached\n")
            self.assertEqual(stub_calls.read_allow(allow), {("f", "g"): "never reached"})
            allow.write_text("f\tg\n")
            with self.assertRaises(SystemExit):
                stub_calls.read_allow(allow)

    def run_main(self, gen: Path, allow: Path, *more: str) -> tuple[int, str]:
        out = io.StringIO()
        argv = ["stub_calls.py", "--gen", str(gen), "--allow", str(allow), *more]
        with mock.patch.object(sys, "argv", argv), contextlib.redirect_stdout(out):
            status = stub_calls.main()
        return status, out.getvalue()

    def test_row_for_a_function_from_the_disc(self):
        # With the disc, func_00100000 is translated from its assembly; without it, a stub.
        with tempfile.TemporaryDirectory() as tmp:
            gen = self.gen(Path(tmp))
            (gen / "report.json").write_text(json.dumps({"from_assembly": {"func_00100000": "<disc>"}}))
            allow = Path(tmp) / "allow.tsv"
            allow.write_text("func_V1_L05_0037D6E8\tfunc_L15_00435780\tx\ngame_PH_G1\tfunc_L15_00435800\tx\n"
                             "func_00100000\tfunc_L15_00435780\tx\n")
            self.assertEqual(self.run_main(gen, allow)[0], 0)
            # A row whose call is gone in both builds is stale.
            allow.write_text(allow.read_text() + "func_00100000\tfunc_L15_00435800\tx\n")
            status, text = self.run_main(gen, allow)
            self.assertEqual(status, 1)
            self.assertIn("func_00100000 from func_L15_00435800 is no longer called", text)

    def test_direct_calls_to_level_hooks(self):
        # A level hook is a real, empty function: only --game's "level_hooks" shows a direct call.
        with tempfile.TemporaryDirectory() as tmp:
            gen = Path(tmp)
            (gen / "stubs.c").write_text("")
            (gen / "aim.c").write_text(
                "int func_0026F5A8(int a0)\n{\n    return 0;\n}\n"
                "int func_002FEF98(void)\n{\n    return func_0026F5A8(1);\n}\n"
                "int func_00310108(void)\n{\n"
                "    return ((int (*)(int))openrac_hook_in_copy(1u, 2u, 0, 3u, 0x0026F5A8u, 0u))(1);\n}\n")
            game = gen / "hostgen.json"
            game.write_text(json.dumps({"level_hooks": ["func_0026F5A8"]}))
            allow = gen / "allow.tsv"
            self.assertEqual(self.run_main(gen, allow)[0], 0)
            status, text = self.run_main(gen, allow, "--game", str(game))
            self.assertEqual(status, 1)
            self.assertIn("func_002FEF98 calls func_0026F5A8, a level hook, straight (aim.c)", text)
            self.assertIn("1 call(s) not allowed", text)
            allow.write_text("func_0026F5A8\tfunc_002FEF98\tas on the disc\n")
            self.assertEqual(self.run_main(gen, allow, "--game", str(game))[0], 0)


if __name__ == "__main__":
    unittest.main()
