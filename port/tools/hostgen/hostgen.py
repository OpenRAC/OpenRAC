#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""The old place of port/trespasser/translate.py, for branches that still name it."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "trespasser"))
from translator import hostgen  # noqa: E402

if __name__ == "__main__":
    sys.exit(hostgen.main())
