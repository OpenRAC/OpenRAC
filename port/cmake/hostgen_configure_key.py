# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""The part of a game's hostgen.json that configuring reads, as one file the build follows.

Configuring reads a few of hostgen.json's keys (port/cmake/*.cmake: id, source, asm dirs...) and
hostgen's listing of what it will write. The rest (signatures, skips, roots...) only hostgen
reads, and its own build rule already follows hostgen.json. So CMake does not follow hostgen.json
itself but this key: hostgen's listing plus the keys the cmake files read, written only when its
text changes. The build brings the key up to date before it checks whether to configure again
(a custom command with the key as its output), so an edit of a signature runs hostgen and the
compiles, not CMake.

The keys kept are found in the cmake files themselves (every `string(JSON ... "${var}" key ...)`):
a key a cmake file starts reading is kept without a change here.

Prints the listing (configuring reads it from there) unless --quiet.
"""
import argparse
import glob
import json
import os
import re
import subprocess
import sys

# string(JSON <out> [ERROR_VARIABLE <v>] GET|LENGTH|TYPE|MEMBER "${json}" key sub...
_READ = re.compile(r'string\(\s*JSON\s+\S+\s+(?:ERROR_VARIABLE\s+\S+\s+)?(?:GET|LENGTH|TYPE|MEMBER)\s+"\$\{\w+\}"([^)]*)\)')


def read_paths(cmake_dir):
    """Every literal key path the cmake files read: ("asm", "retail", "dump"), ("catalogues",)."""
    paths = set()
    for name in glob.glob(os.path.join(cmake_dir, "*.cmake")) + [os.path.join(cmake_dir, "..", "CMakeLists.txt")]:
        try:
            text = open(name, encoding="utf-8").read()
        except OSError:
            continue
        for m in _READ.finditer(text):
            path = []
            for token in m.group(1).split():
                token = token.strip('"')
                if not token or "${" in token or token.isdigit():
                    break
                path.append(token)
            if path:
                paths.add(tuple(path))
    return paths


def keep(value, paths):
    """`value` with only the keys some path reaches (a path that ends at a key keeps all of it)."""
    if not isinstance(value, dict):
        return value
    out = {}
    for key, sub in value.items():
        rest = {p[1:] for p in paths if p[0] == key}
        if not rest:
            continue
        out[key] = sub if () in rest else keep(sub, rest)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--python", default=sys.executable)
    ap.add_argument("--hostgen", required=True)
    ap.add_argument("--game", required=True)
    ap.add_argument("--source", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--key", required=True)
    ap.add_argument("--quiet", action="store_true")
    args = ap.parse_args()

    listing = subprocess.run([args.python, args.hostgen, "--game", args.game, "--source", args.source,
                              "--out", args.out, "--list"], stdout=subprocess.PIPE, check=False)
    if listing.returncode != 0:
        sys.stderr.write("hostgen --list failed\n")
        return listing.returncode
    with open(args.game, encoding="utf-8") as f:
        config = json.load(f)
    paths = read_paths(os.path.dirname(os.path.abspath(__file__)))
    # Python's stdout on Windows ends lines with CR LF: the listing is kept with LF only.
    names = listing.stdout.decode("utf-8").replace("\r\n", "\n")
    text = (names + "\n--- hostgen.json, the keys configuring reads ---\n"
            + json.dumps(keep(config, paths), indent=1, sort_keys=True) + "\n")
    old = None
    if os.path.exists(args.key):
        with open(args.key, encoding="utf-8", newline="") as f:
            old = f.read()
    if old != text:
        os.makedirs(os.path.dirname(os.path.abspath(args.key)), exist_ok=True)
        with open(args.key, "w", encoding="utf-8", newline="") as f:
            f.write(text)
    if not args.quiet:
        sys.stdout.flush()
        sys.stdout.buffer.write(names.encode("utf-8"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
