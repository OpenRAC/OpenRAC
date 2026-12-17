#!/usr/bin/env python3
"""Generates Tauri v2 latest.json updater manifest from release build artifacts."""

import argparse
import datetime
import json
import os
from typing import Any, Dict, Optional


def _is_arm(name: str) -> bool:
    return "aarch64" in name or "arm64" in name


def _linux_installer(name: str) -> str:
    if ".deb" in name:
        return "deb"
    if ".rpm" in name:
        return "rpm"
    if "appimage" in name:
        return "appimage"
    if name.endswith(".tar.gz") or ".tar.gz" in name:
        return "appimage"
    return "appimage"


def _windows_installer(name: str) -> str:
    if ".msi" in name or "msi" in name:
        return "msi"
    return "nsis"


def generate_manifest(
    artifacts_dir: str,
    tag: str,
    repo: str = "OpenRAC/OpenRAC",
    notes: str = "",
    pub_date: Optional[str] = None,
    version: Optional[str] = None,
    commit: Optional[str] = None,
    server: str = "https://git.openrac.dev",
) -> Dict[str, Any]:
    # A release's version is its tag's; a development build's (the rolling launcher-dev-* release
    # of a branch) is given, since its tag stays the same from build to build.
    clean_version = version or tag.removeprefix("launcher-v").removeprefix("v")
    if not pub_date:
        pub_date = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")

    platforms: Dict[str, Dict[str, str]] = {}

    for root, _, files in os.walk(artifacts_dir):
        for f in sorted(files):
            if not f.endswith(".sig"):
                continue
            base = f[:-4]
            sig_path = os.path.join(root, f)
            with open(sig_path, "r", encoding="utf-8") as s:
                sig_content = s.read().strip()

            # Release files keep no spaces: the upload makes them dots (forge_release.py).
            archive_file = base.replace(" ", ".")
            asset_url = f"{server.rstrip('/')}/{repo}/releases/download/{tag}/{archive_file}"

            rel = os.path.relpath(sig_path, artifacts_dir).lower()
            name = f.lower()

            # The Android launcher's APK: its own updater reads this entry (launcher/core/src/update.rs).
            if name.endswith(".apk.sig"):
                platforms["android-aarch64"] = {"signature": sig_content, "url": asset_url}
            elif "darwin" in rel or "macos" in rel or ".dmg" in rel or ".app.tar.gz" in rel or "macos" in name or "darwin" in name:
                platforms["darwin-aarch64-app"] = {"signature": sig_content, "url": asset_url}
                platforms["darwin-x86_64-app"] = {"signature": sig_content, "url": asset_url}
            elif "windows" in rel or ".exe" in rel or ".msi" in rel or "nsis" in rel or "setup" in rel or "windows" in name or ".exe" in name or ".msi" in name:
                arch = "aarch64" if _is_arm(rel + name) else "x86_64"
                installer = _windows_installer(rel + name)
                platforms[f"windows-{arch}-{installer}"] = {"signature": sig_content, "url": asset_url}
            else:
                installer = _linux_installer(rel + name)
                platforms[f"linux-x86_64-{installer}"] = {"signature": sig_content, "url": asset_url}

    manifest = {
        "version": clean_version,
        "notes": notes or f"OpenRAC Launcher release {clean_version}",
        "pub_date": pub_date,
        "platforms": platforms,
    }
    # A dev build's commit, which the launcher shows in place of the build number.
    if commit:
        manifest["commit"] = commit
    return manifest


def main():
    parser = argparse.ArgumentParser(description="Generate Tauri v2 latest.json for OpenRAC Launcher")
    parser.add_argument("artifacts_dir", help="Directory containing release artifacts and .sig files")
    parser.add_argument("--tag", required=True, help="The release's tag (e.g. launcher-v0.5.0)")
    parser.add_argument("--repo", default="OpenRAC/OpenRAC", help="The repository (default: OpenRAC/OpenRAC)")
    parser.add_argument("--server", default="https://git.openrac.dev",
                        help="The server of the releases (default: https://git.openrac.dev)")
    parser.add_argument("--notes", default="", help="Release notes")
    parser.add_argument("--version", default=None, help="The launcher's version, when the tag does not say it")
    parser.add_argument("--commit", default=None, help="A dev build's short commit hash, shown by the launcher")
    parser.add_argument("--output", default="latest.json", help="Output path (default: latest.json)")
    args = parser.parse_args()

    manifest = generate_manifest(args.artifacts_dir, args.tag, args.repo, args.notes, version=args.version,
                                 commit=args.commit, server=args.server)
    with open(args.output, "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2)
    print(f"Wrote updater manifest with {len(manifest['platforms'])} platform(s) to {args.output}")


if __name__ == "__main__":
    main()
