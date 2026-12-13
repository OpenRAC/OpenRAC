#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
The checks and the notes of a stable release (.crow/stable-release.yaml). A stable release is the
dev release the players have, with the launcher built again for version X.Y.Z.

  python3 tools/stable_release.py check VERSION [--allow-skip]
  python3 tools/stable_release.py notes VERSION COMMIT PREVIOUS_TAG RUN_NUMBER --output FILE

check stops (exit 1, with the reason) unless VERSION is X.Y.Z, at most 255.255.65535 (an MSI's
limit), newer than every launcher-v tag of the checkout and the next patch, minor or major of the
latest (--allow-skip lets it jump further). It prints the previous release's tag.

notes writes the release's text: launcher/release-notes/VERSION.md at the commit when it exists,
else the commits since PREVIOUS_TAG grouped by kind; then where the build comes from.

Needs git with every tag.
"""

import argparse
import re
import subprocess
import sys

VERSION = re.compile(r"^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$")
TAG = re.compile(r"^launcher-v(\d+)\.(\d+)\.(\d+)$")
# An MSI's ProductVersion: major and minor up to 255, the build up to 65535.
LIMITS = (255, 255, 65535)
KINDS = {"feat": "New", "fix": "Fixes", "perf": "Performance"}


class Stop(Exception):
    """A check that failed: the reason, for the person who started the release."""


def run(*cmd: str) -> str:
    done = subprocess.run(cmd, capture_output=True, text=True)
    if done.returncode != 0:
        raise Stop(f"{' '.join(cmd)}: {done.stderr.strip() or done.stdout.strip()}")
    return done.stdout


def parse(version: str) -> tuple[int, int, int]:
    match = VERSION.match(version)
    if not match:
        raise Stop(f"'{version}' is not a version: give X.Y.Z, for example 1.3.0 (no v, no -rc)")
    parts = tuple(int(p) for p in match.groups())
    if any(p > limit for p, limit in zip(parts, LIMITS)):
        raise Stop(f"{version} is past {'.'.join(map(str, LIMITS))}, the most an MSI installer takes")
    return parts


def released(tags: list[str]) -> list[tuple[int, int, int]]:
    return sorted(tuple(int(p) for p in m.groups()) for m in map(TAG.match, tags) if m)


def check_version(version: str, tags: list[str], allow_skip: bool) -> str:
    """The latest released tag before VERSION ("" for the first release)."""
    new = parse(version)
    done = released(tags)
    if not done:
        return ""
    latest = done[-1]
    shown = ".".join(map(str, latest))
    if new in done:
        raise Stop(f"launcher-v{version} is released already")
    if new < latest:
        raise Stop(f"{version} is older than the latest release {shown}")
    major, minor, patch = latest
    nexts = {(major, minor, patch + 1), (major, minor + 1, 0), (major + 1, 0, 0)}
    if new not in nexts and not allow_skip:
        options = ", ".join(".".join(map(str, n)) for n in sorted(nexts))
        raise Stop(f"{version} skips versions after {shown} (next is one of {options}); "
                   "set ALLOW_SKIP=true if that is meant")
    return f"launcher-v{shown}"


def notes_text(version: str, subjects: list[str]) -> str:
    groups: dict[str, list[str]] = {"New": [], "Fixes": [], "Performance": [], "Other": []}
    for subject in subjects:
        kind = re.match(r"(\w+)(\([^)]*\))?!?:", subject)
        groups[KINDS.get(kind.group(1) if kind else "", "Other")].append(subject)
    out = [f"OpenRAC Launcher {version}.", ""]
    for title, items in groups.items():
        if items:
            out += [f"## {title}", ""] + [f"- {item}" for item in items] + [""]
    return "\n".join(out)


def notes(args: argparse.Namespace) -> None:
    written = subprocess.run(["git", "show", f"{args.commit}:launcher/release-notes/{args.version}.md"],
                             capture_output=True, text=True)
    if written.returncode == 0:
        text = written.stdout.rstrip() + "\n"
    else:
        # The first release has no earlier tag: its last 200 commits.
        span = [f"{args.previous}..{args.commit}"] if args.previous else ["-n", "200", args.commit]
        subjects = run("git", "log", "--no-merges", "--format=%s", *span).splitlines()
        text = notes_text(args.version, subjects)
    text += (f"\n---\n\nThe games of dev build {args.run_number} (the same files), "
             f"with the launcher built for {args.version}, from {args.commit}.\n")
    with open(args.output, "w", encoding="utf-8") as f:
        f.write(text)
    print(text)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("check")
    p.add_argument("version")
    p.add_argument("--allow-skip", action="store_true")
    p = sub.add_parser("notes")
    for name in ("version", "commit", "previous", "run_number"):
        p.add_argument(name)
    p.add_argument("--output", required=True)
    args = parser.parse_args()
    try:
        if args.command == "check":
            print(check_version(args.version, run("git", "tag", "--list", "launcher-v*").split(), args.allow_skip))
        else:
            notes(args)
    except Stop as stop:
        print(stop, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
