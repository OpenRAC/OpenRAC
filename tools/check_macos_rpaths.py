#!/usr/bin/env python3
"""
Checks that every macOS program and library in a folder finds its libraries on
another Mac, not only on the machine that built it.

  python3 tools/check_macos_rpaths.py FOLDER

A library named @rpath/<name> must be found through a search path relative to
the file (@loader_path or @executable_path). A search path that is a full path
points into the build machine and does not count. A library named by a full
path must be part of macOS (/usr/lib or /System). Needs otool (Xcode's tools).
Prints each problem and exits with 1 if there is any.
"""
import argparse
import subprocess
import sys
from pathlib import Path

# The first four bytes of a Mach-O file: 32 and 64 bit, both byte orders, and universal files.
MACHO_MAGIC = {
    bytes.fromhex("feedface"), bytes.fromhex("cefaedfe"),
    bytes.fromhex("feedfacf"), bytes.fromhex("cffaedfe"),
    bytes.fromhex("cafebabe"),
}
SYSTEM_PREFIXES = ("/usr/lib/", "/System/")


def is_macho(path: Path) -> bool:
    """True for a Mach-O program or library."""
    with path.open("rb") as f:
        return f.read(4) in MACHO_MAGIC


def load_commands(otool_output: str) -> tuple[list[str], list[str]]:
    """The search paths (LC_RPATH) and the libraries (LC_LOAD_DYLIB and kin) in `otool -l` output."""
    rpaths, libraries = [], []
    command = None
    for line in otool_output.splitlines():
        words = line.split()
        # Each load command starts with "cmd NAME"; its "path" or "name" line follows.
        if words[:1] == ["cmd"] and len(words) > 1:
            command = words[1]
        elif words[:1] == ["path"] and command == "LC_RPATH":
            rpaths.append(words[1])
        elif words[:1] == ["name"] and command in {"LC_LOAD_DYLIB", "LC_LOAD_WEAK_DYLIB", "LC_REEXPORT_DYLIB"}:
            libraries.append(words[1])
    return rpaths, libraries


def problems(path: Path, rpaths: list[str], libraries: list[str]) -> list[str]:
    """What another Mac could not find for the file at `path`."""
    # @executable_path is taken as the file's folder: right for a program, the usual case here.
    folders = [path.parent / rpath.split("/", 1)[1] if "/" in rpath else path.parent
               for rpath in rpaths if rpath.startswith(("@loader_path", "@executable_path"))]
    found = []
    for library in libraries:
        # A library macOS carries, or one beside the program's own folder.
        if library.startswith(SYSTEM_PREFIXES) or library.startswith(("@loader_path/", "@executable_path/")):
            continue
        if library.startswith("@rpath/"):
            name = library.removeprefix("@rpath/")
            if not any((folder / name).exists() for folder in folders):
                found.append(f"{path}: {library} is in none of its relative search paths {rpaths}")
        else:
            found.append(f"{path}: {library} is a full path outside macOS")
    return found


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=Path)
    args = parser.parse_args()
    found = []
    checked = 0
    for path in sorted(args.folder.rglob("*")):
        # Links are checked through the file they name.
        if path.is_symlink() or not path.is_file() or not is_macho(path):
            continue
        output = subprocess.run(["otool", "-l", str(path)], check=True, capture_output=True, text=True).stdout
        found += problems(path, *load_commands(output))
        checked += 1
    # A folder with no Mach-O file means the wrong folder was named.
    if not checked:
        found.append(f"{args.folder} holds no macOS program or library")
    print("\n".join(found) or f"{checked} macOS files find their libraries")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
