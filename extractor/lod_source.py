"""Source fingerprints shared by the optional authored LOD exports."""

from pathlib import Path


def file_hash(path: Path) -> str:
    """Match the runtime's FNV-1a mesh fingerprint in scene/lod_source.h."""
    value = 14695981039346656037
    for byte in path.read_bytes():
        value = ((value ^ byte) * 1099511628211) & 0xffffffffffffffff
    return f"{value:016x}"
