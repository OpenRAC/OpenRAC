#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Check that the game carries out every command the online menus can send.

    python3 port/tests/test_rac3_front_commands.py
"""
from __future__ import annotations

from pathlib import Path
import re
import unittest

PORT = Path(__file__).resolve().parents[1]
CONTRACT = PORT / "mpui/front/contract.h"
HOST = PORT / "game/rac3-pal/host"
COMMAND = re.compile(r"\bOPENRAC_FRONT_DO_[A-Z_]+\b")


class FrontCommands(unittest.TestCase):
    def test_every_command_is_carried_out(self):
        """The made-up data of the menus' demonstration does not count as the game."""
        sent = set(COMMAND.findall(CONTRACT.read_text())) - {"OPENRAC_FRONT_DO_NOTHING"}
        taken = set()
        for source in HOST.glob("mp_front*.c"):
            if source.name != "mp_front_demo.c":
                taken |= set(COMMAND.findall(source.read_text()))
        self.assertTrue(sent)
        self.assertEqual(sorted(sent - taken), [])


if __name__ == "__main__":
    unittest.main()
