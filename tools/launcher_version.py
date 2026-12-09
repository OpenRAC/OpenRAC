#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
Sets the launcher's version in the four files that carry it, in the checkout only (a stable
release builds with it and commits nothing: .github/workflows/launcher.yml).

  python3 tools/launcher_version.py X.Y.Z

The files: launcher/package.json, launcher/src-tauri/tauri.conf.json, launcher/Cargo.toml
([workspace.package]) and launcher/Cargo.lock (the workspace's own packages). Cargo's version is
the one the launcher reports to the games and to servers (CARGO_PKG_VERSION). Standard library
only.
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LAUNCHER = ROOT / "launcher"
VERSION = re.compile(r"^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$")
# The workspace's own packages in Cargo.lock (launcher/Cargo.toml, members).
PACKAGES = ("openrac-launcher", "openrac-launcher-core", "openrac-launcher-ios")


def replace(path: Path, pattern: str, value: str, count: int) -> None:
    text = path.read_text(encoding="utf-8")
    new, found = re.subn(pattern, lambda m: m.group(1) + value + m.group(2), text, flags=re.MULTILINE)
    if found != count:
        raise SystemExit(f"{path}: expected {count} version lines, found {found}")
    path.write_text(new, encoding="utf-8")


def set_version(version: str, root: Path = LAUNCHER) -> None:
    if not VERSION.match(version):
        raise SystemExit(f"{version} is not X.Y.Z")
    for name in ("package.json", "src-tauri/tauri.conf.json"):
        replace(root / name, r'^(  "version": ")[^"]*(",)$', version, 1)
    replace(root / "Cargo.toml", r'(\[workspace\.package\]\nversion = ")[^"]*(")', version, 1)
    names = "|".join(re.escape(p) for p in PACKAGES)
    replace(root / "Cargo.lock", rf'(^name = "(?:{names})"\nversion = ")[^"]*(")', version, len(PACKAGES))
    print(f"launcher version {version}")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    set_version(sys.argv[1])
