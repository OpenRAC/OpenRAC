#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Writes a game's host C from its decompilation: translator/hostgen.py, whose words are in README.md."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from translator import hostgen  # noqa: E402

if __name__ == "__main__":
    sys.exit(hostgen.main())
