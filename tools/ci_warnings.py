# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""List the compiler warnings a CI build log has in OpenRAC's own files (.crow/scripts).

  ci_warnings.py LOG...           print them, grouped by file; exit 0
  ci_warnings.py --fail LOG...    the same, but exit 1 when there is one

It reads the warnings of Clang and GCC, MSVC, rustc, kotlinc and javac. A warning counts when its
file is one git tracks in this checkout. Dependencies (Cargo's registry, CMake's _deps) and
generated files are not tracked, so they are only counted on one line. Run it from the checkout.
"""

import argparse
from collections import defaultdict
import re
from pathlib import Path
import subprocess
import sys

# Terminal colours (rustc, Gradle) around the text.
COLOUR = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")
# Clang, GCC and javac: "path:line:col: warning: text" (col is optional).
GNU = re.compile(r"^(?P<path>(?:[A-Za-z]:)?[^:\s][^:]*):(?P<line>\d+):(?:(?P<col>\d+):)? warning: (?P<text>.*)$")
# MSVC and clang-cl: "path(line,col): warning C4100: text" (clang-cl has no code).
MSVC = re.compile(r"^(?P<path>.+?)\((?P<line>\d+)(?:,(?P<col>\d+))?\) ?: warning(?: (?P<code>\w+))?: (?P<text>.*)$")
# kotlinc: "w: file:///path:line:col text".
KOTLIN = re.compile(r"^w: (?:file://)?(?P<path>(?:[A-Za-z]:)?[^:]+):(?P<line>\d+):(?P<col>\d+) (?P<text>.*)$")
# rustc: "warning: text", then " --> path:line:col" a few lines below.
RUST = re.compile(r"^warning: (?P<text>.*)$")
RUST_AT = re.compile(r"^\s*--> (?P<path>.+?):(?P<line>\d+):(?P<col>\d+)$")


def warnings_in(lines):
    """(path, line, text) for each warning in LINES that names a file."""
    rust_text = None
    rust_left = 0
    for raw in lines:
        line = COLOUR.sub("", raw).rstrip("\r\n")
        found = GNU.match(line) or MSVC.match(line) or KOTLIN.match(line)
        if found:
            text = found.group("text")
            if found.groupdict().get("code"):
                text = f"{found.group('code')}: {text}"
            yield found.group("path"), int(found.group("line")), text.strip()
            rust_text = None
            continue
        rust = RUST.match(line)
        if rust:
            rust_text, rust_left = rust.group("text").strip(), 3
            continue
        at = RUST_AT.match(line) if rust_text else None
        if at:
            yield at.group("path"), int(at.group("line")), rust_text
            rust_text = None
        elif rust_left:
            rust_left -= 1
            if not rust_left:
                rust_text = None


def tracked_files(root):
    """The files git tracks in ROOT, as forward-slash paths."""
    names = subprocess.check_output(["git", "-C", str(root), "ls-files", "-z"]).decode().split("\0")
    return {name for name in names if name}


def own_path(path, root, tracked):
    """PATH as a tracked file of ROOT, or None. A relative path (Ninja's ../port/x.cpp, rustc's
    src-tauri/src/lib.rs) is matched by its end, if it ends exactly one tracked file."""
    path = path.replace("\\", "/")
    root_text = str(root).replace("\\", "/").rstrip("/") + "/"
    if path.lower().startswith(root_text.lower()):
        path = path[len(root_text):]
    elif path.startswith("/") or re.match(r"^[A-Za-z]:/", path):
        return None
    while path.startswith(("./", "../")):
        path = path.split("/", 1)[1]
    if path in tracked:
        return path
    ends = [name for name in tracked if name.endswith("/" + path)]
    return ends[0] if len(ends) == 1 else None


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--fail", action="store_true", help="exit 1 when OpenRAC's files have a warning")
    parser.add_argument("logs", nargs="*", type=Path)
    args = parser.parse_args()
    root = Path.cwd()
    tracked = tracked_files(root)
    own = defaultdict(set)
    other = set()
    for log in args.logs:
        with open(log, encoding="utf-8", errors="replace") as lines:
            for path, line, text in warnings_in(lines):
                name = own_path(path, root, tracked)
                if name is None:
                    other.add((path, line, text))
                else:
                    own[name].add((line, text))
    count = sum(len(found) for found in own.values())
    if count:
        print(f"{count} compiler warnings in OpenRAC's own files:")
        for name in sorted(own):
            for line, text in sorted(own[name]):
                print(f"  {name}:{line}: {text}")
    else:
        print("No compiler warnings in OpenRAC's own files.")
    if other:
        print(f"({len(other)} more in dependencies and generated files, not counted)")
    return 1 if args.fail and count else 0


if __name__ == "__main__":
    sys.exit(main())
