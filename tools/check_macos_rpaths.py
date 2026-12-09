#!/usr/bin/env python3
"""
Checks that every macOS program and library in a folder finds its libraries on
another Mac, not only on the machine that built it.

  python3 tools/check_macos_rpaths.py FOLDER

A library named @rpath/<name> must be found through a search path relative to
the file (@loader_path or @executable_path). A search path that is a full path
points into the build machine and does not count. A library named by a full
path must be part of macOS (/usr/lib or /System). The load commands are read
from the file itself: no Xcode tool is needed. Prints each problem and exits
with 1 if there is any.
"""
import argparse
import struct
import sys
from pathlib import Path

# The first four bytes of a Mach-O file: 32 and 64 bit, both byte orders, and universal files.
MACHO_MAGIC = {
    bytes.fromhex("feedface"), bytes.fromhex("cefaedfe"),
    bytes.fromhex("feedfacf"), bytes.fromhex("cffaedfe"),
    bytes.fromhex("cafebabe"), bytes.fromhex("cafebabf"),
}
SYSTEM_PREFIXES = ("/usr/lib/", "/System/")


def is_macho(path: Path) -> bool:
    """True for a Mach-O program or library."""
    with path.open("rb") as f:
        return f.read(4) in MACHO_MAGIC


# Load commands (mach-o/loader.h): a search path, and the kinds that name a library to load.
LC_RPATH = 0x8000001C
LIBRARY_COMMANDS = {
    0x0C,        # LC_LOAD_DYLIB
    0x80000018,  # LC_LOAD_WEAK_DYLIB
    0x8000001F,  # LC_REEXPORT_DYLIB
    0x20,        # LC_LAZY_LOAD_DYLIB
    0x80000023,  # LC_LOAD_UPWARD_DYLIB
}
# A universal file's header: big-endian, with 32 or 64 bit offsets for its slices.
FAT_MAGIC = {bytes.fromhex("cafebabe"): ">5I", bytes.fromhex("cafebabf"): ">2I2Q2I"}


def unpack(fmt: str, data: bytes, at: int) -> tuple:
    """struct.unpack_from, with a short file as a ValueError."""
    if at < 0 or at + struct.calcsize(fmt) > len(data):
        raise ValueError(f"cut short at byte {at}")
    return struct.unpack_from(fmt, data, at)


def c_string(data: bytes, at: int, end: int) -> str:
    """The zero-ended string at AT, inside a load command that ends at END."""
    if not at < end <= len(data):
        raise ValueError(f"a name at byte {at} is outside its load command")
    return data[at:end].split(b"\0", 1)[0].decode("utf-8", "replace")


def slice_commands(data: bytes, start: int) -> tuple[list[str], list[str]]:
    """The search paths and libraries of the single-architecture Mach-O at START in DATA."""
    magic = data[start:start + 4]
    order = ">" if magic in (bytes.fromhex("feedface"), bytes.fromhex("feedfacf")) else "<"
    header = 32 if magic in (bytes.fromhex("feedfacf"), bytes.fromhex("cffaedfe")) else 28
    count, size = unpack(order + "2I", data, start + 16)
    rpaths, libraries = [], []
    at, end = start + header, start + header + size
    for _ in range(count):
        command, length = unpack(order + "2I", data, at)
        if length < 8 or at + length > end:
            raise ValueError(f"load command at byte {at} has a bad size {length}")
        if command == LC_RPATH or command in LIBRARY_COMMANDS:
            (offset,) = unpack(order + "I", data, at + 8)
            name = c_string(data, at + offset, at + length)
            (rpaths if command == LC_RPATH else libraries).append(name)
        at += length
    return rpaths, libraries


def load_commands(data: bytes) -> tuple[list[str], list[str]]:
    """The search paths (LC_RPATH) and the libraries (LC_LOAD_DYLIB and kin) of a Mach-O file's
    bytes, over every slice of a universal file. A file that is not whole raises ValueError."""
    if data[:4] not in FAT_MAGIC:
        return slice_commands(data, 0)
    fmt = FAT_MAGIC[data[:4]]
    (count,) = unpack(">I", data, 4)
    rpaths, libraries = [], []
    for index in range(count):
        offset = unpack(fmt, data, 8 + index * struct.calcsize(fmt))[2]
        if data[offset:offset + 4] not in MACHO_MAGIC - set(FAT_MAGIC):
            raise ValueError(f"slice {index} at byte {offset} is not Mach-O")
        slice_rpaths, slice_libraries = slice_commands(data, offset)
        rpaths += [p for p in slice_rpaths if p not in rpaths]
        libraries += [name for name in slice_libraries if name not in libraries]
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
        try:
            found += problems(path, *load_commands(path.read_bytes()))
        except ValueError as error:
            found.append(f"{path}: not a whole Mach-O file: {error}")
        checked += 1
    # A folder with no Mach-O file means the wrong folder was named.
    if not checked:
        found.append(f"{args.folder} holds no macOS program or library")
    print("\n".join(found) or f"{checked} macOS files find their libraries")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
