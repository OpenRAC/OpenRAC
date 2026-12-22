#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors

"""Exercise the original texture cache without a game disc or GPU."""

import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path


def write_png(path, rgba):
    def chunk(kind, data):
        return (struct.pack(">I", len(data)) + kind + data
                + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF))

    size = 64
    header = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    pixels = zlib.compress((b"\x00" + bytes(rgba) * size) * size)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
                     + chunk(b"IDAT", pixels) + chunk(b"IEND", b""))


def main(baker):
    with tempfile.TemporaryDirectory(prefix="openrac-original-textures-") as temporary:
        root = Path(temporary)
        level = root / "level"
        textures = level / "textures"
        output = root / "output"
        textures.mkdir(parents=True)
        write_png(textures / "opaque.png", (80, 130, 204, 255))
        write_png(textures / "duplicate.png", (80, 130, 204, 255))
        write_png(textures / "translucent.png", (80, 130, 204, 128))

        command = [baker, "--bake-original-textures", str(level), str(output)]
        subprocess.run(command, check=True)
        files = list((output / "original-textures-v1").glob("*.bin"))
        # Opaque duplicate images share one cache entry; translucent images keep their texels.
        assert len(files) == 1, files
        expected = sum(((max(1, 64 >> mip) + 3) // 4) ** 2 * 16 for mip in range(7))
        original = files[0].read_bytes()
        assert len(original) == expected

        # A partial entry must be rejected and regenerated atomically on the next bake.
        files[0].write_bytes(original[:-1])
        subprocess.run(command, check=True)
        assert files[0].read_bytes() == original


if __name__ == "__main__":
    main(sys.argv[1])
