#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
Makes the pipeline seed the Vulkan backend builds in (polaris/backends/vulkan/pipelines/pipeline_seed.h).

  seed.py merge OUT MANIFEST...   merge the manifests of runs into one seed file
  seed.py show FILE               print a manifest's or seed's key count and program count

A run saves its manifest beside its pipeline cache (vulkan_pipelines_*.bin.manifest in the cache
folder). The seed is the same format: every key the runs drew with, each once, of age 0. The
backend leaves out at start whatever key another device's targets made, so runs of several
devices can go into one seed. Exits 1 when a file is not a manifest of this format.
"""
import argparse
import struct
import sys
from pathlib import Path

# The envelope (common/cache_file.cpp): magic, data length, FNV-1a 64 of the data.
MAGIC = b"ORVKPMAN"
ENVELOPE = struct.Struct("<8sQQ")
# The manifest's data (pipeline_cache_file.cpp): format, key size and count, then each entry as
# its program (64 bits), its age (32 bits) and its key's bytes.
FORMAT = 3
HEADER = struct.Struct("<III")
ENTRY = struct.Struct("<QI")
# The age of an older seed's key that the run made and never drew with (kSeedMadeAge).
SEED_MADE_AGE = 0xFFFFFFFF
FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3


def fnv1a(data: bytes) -> int:
    """The envelope's 64-bit FNV-1a hash."""
    value = FNV_OFFSET
    for byte in data:
        value = ((value ^ byte) * FNV_PRIME) & 0xFFFFFFFFFFFFFFFF
    return value


def read(path: Path) -> tuple[int, list[tuple[int, int, bytes]]]:
    """A manifest's key size and its entries (program, age, key); ValueError when it is not one."""
    try:
        raw = path.read_bytes()
    except OSError as error:
        raise ValueError(f"{path}: {error.strerror}") from error
    if len(raw) < ENVELOPE.size:
        raise ValueError(f"{path}: too short for a manifest")
    magic, length, digest = ENVELOPE.unpack_from(raw)
    data = raw[ENVELOPE.size:]
    if magic != MAGIC or length != len(data) or digest != fnv1a(data):
        raise ValueError(f"{path}: not a whole pipeline manifest")
    if len(data) < HEADER.size:
        raise ValueError(f"{path}: no manifest header")
    fmt, key_bytes, count = HEADER.unpack_from(data)
    entry_bytes = ENTRY.size + key_bytes
    if fmt != FORMAT or len(data) != HEADER.size + count * entry_bytes:
        raise ValueError(f"{path}: manifest format {fmt}, this tool reads {FORMAT}")
    entries = []
    for at in range(HEADER.size, len(data), entry_bytes):
        program, age = ENTRY.unpack_from(data, at)
        entries.append((program, age, data[at + ENTRY.size:at + entry_bytes]))
    return key_bytes, entries


def write(path: Path, key_bytes: int, entries: list[tuple[int, int, bytes]]) -> None:
    """Saves `entries` as a manifest file."""
    data = HEADER.pack(FORMAT, key_bytes, len(entries)) + b"".join(
        ENTRY.pack(program, age) + key for program, age, key in entries)
    path.write_bytes(ENVELOPE.pack(MAGIC, len(data), fnv1a(data)) + data)


def merge(inputs: list[Path]) -> tuple[int, list[tuple[int, int, bytes]]]:
    """Every key `inputs` drew with once, in the order first seen, of age 0."""
    key_bytes, seen, merged = None, set(), []
    for path in inputs:
        size, entries = read(path)
        if key_bytes is not None and size != key_bytes:
            raise ValueError(f"{path}: keys of {size} bytes, the others' are {key_bytes}")
        key_bytes = size
        for program, age, key in entries:
            if age != SEED_MADE_AGE and (program, key) not in seen:
                seen.add((program, key))
                merged.append((program, 0, key))
    if key_bytes is None:
        raise ValueError("no manifest given")
    return key_bytes, merged


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    merging = commands.add_parser("merge", help="merge run manifests into a seed")
    merging.add_argument("out", type=Path)
    merging.add_argument("inputs", type=Path, nargs="+")
    showing = commands.add_parser("show", help="count a manifest's keys and programs")
    showing.add_argument("file", type=Path)
    args = parser.parse_args(argv)
    try:
        if args.command == "merge":
            key_bytes, entries = merge(args.inputs)
            write(args.out, key_bytes, entries)
        else:
            key_bytes, entries = read(args.file)
        programs = len({program for program, _, _ in entries})
        print(f"{len(entries)} keys of {key_bytes} bytes, {programs} programs")
    except ValueError as error:
        print(f"pipeline_seed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
