# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Read rac3-decomp's multiplayer sources with their PAL address keys.

Use address_view around the reads and look up each original relative path
in the returned dictionary. The exporter writes only files it changes.
"""
from __future__ import annotations

import subprocess
import sys
import tempfile
from collections.abc import Iterator
from contextlib import contextmanager
from pathlib import Path


@contextmanager
def address_view(source: Path, game: str = "rac3") -> Iterator[dict[str, Path]]:
    """Recover the exact spellings of MP symbols before release mapping.

    Unlike rac1's macro aliases, these identifiers also occur in assembler
    strings and block markers. Only the decomp knows which spellings belong
    to mp_core and which caller suffixes to keep. Older pins use keys already.
    """
    exporter = source / "tools/rename.py"
    if game != "rac3" or not exporter.is_file():
        yield {}
        return
    with tempfile.TemporaryDirectory(prefix="rac3-addresses-") as directory:
        # Keep the checkout read-only, including Python's bytecode cache.
        subprocess.run([sys.executable, "-B", str(exporter), "--address-view", directory],
                       check=True, stdout=subprocess.DEVNULL)
        root = Path(directory)
        yield {p.relative_to(root).as_posix(): p for p in root.rglob("*") if p.is_file()}
