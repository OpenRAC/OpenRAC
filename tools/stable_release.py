#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
The checks and the notes of a stable release (.github/workflows/stable-release.yml). A stable
release is the dev release the players have, with the launcher built again for version X.Y.Z.

  python3 tools/stable_release.py preflight VERSION [--dev-run ID] [--allow-skip]
  python3 tools/stable_release.py notes VERSION COMMIT PREVIOUS_TAG RUN_NUMBER --output FILE

preflight stops (exit 1, with the reason) unless every check passes:
  - VERSION is X.Y.Z, at most 255.255.65535 (an MSI's limit), newer than every launcher-v tag
    and the next patch, minor or major of the latest (--allow-skip lets it jump further);
  - no tag launcher-vVERSION and no published release of it (a draft is made again);
  - the dev release: by default the one on launcher-dev-develop, whose tag and latest.json must
    name the same green run of master's queue (a tag left behind by a failed move does not);
    --dev-run takes another green run of master's queue;
  - its commit is on master, and its run still has the games of all five systems
    (openrac-copy-<system>, kept 30 days).
It writes sha, run_id, run_number and previous to GITHUB_OUTPUT, and what develop has beyond the
dev release to the run's summary.

notes writes the release's text: launcher/release-notes/VERSION.md at the commit when it exists,
else the commits since PREVIOUS_TAG grouped by kind; then where the build comes from.

Needs git (a full clone: every tag and branch) and gh (GH_TOKEN, GH_REPO).
"""

import argparse
import json
import os
import re
import subprocess
import sys

VERSION = re.compile(r"^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$")
TAG = re.compile(r"^launcher-v(\d+)\.(\d+)\.(\d+)$")
# An MSI's ProductVersion: major and minor up to 255, the build up to 65535.
LIMITS = (255, 255, 65535)
DEV_CHANNEL = "launcher-dev-develop"
SYSTEMS = ("windows", "linux", "linux-arm64", "macos", "android")
KINDS = {"feat": "New", "fix": "Fixes", "perf": "Performance"}


class Stop(Exception):
    """A check that failed: the reason, for the person who started the release."""


def run(*cmd: str) -> str:
    done = subprocess.run(cmd, capture_output=True, text=True)
    if done.returncode != 0:
        raise Stop(f"{' '.join(cmd)}: {done.stderr.strip() or done.stdout.strip()}")
    return done.stdout


def gh_api(path: str) -> dict:
    return json.loads(run("gh", "api", path))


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
                   "tick allow_skip if that is meant")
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


def dev_run(repo: str, run_id: str | None) -> dict:
    """The dev release's run of launcher.yml in master's queue: given, or the channel's."""
    if run_id:
        found = gh_api(f"repos/{repo}/actions/runs/{run_id}")
    else:
        manifest = json.loads(run("gh", "release", "download", DEV_CHANNEL, "-p", "latest.json", "-O", "-"))
        number = re.search(r"-dev\.(\d+)$", manifest.get("version", ""))
        if not number:
            raise Stop(f"{DEV_CHANNEL}'s latest.json has no -dev.<run> version: {manifest.get('version')}")
        tagged = subprocess.run(["git", "rev-parse", "--verify", "-q", f"refs/tags/{DEV_CHANNEL}^{{commit}}"],
                                capture_output=True, text=True).stdout.strip()
        if not tagged:
            raise Stop(f"there is no {DEV_CHANNEL} tag: make a dev release first")
        runs = gh_api(f"repos/{repo}/actions/workflows/launcher.yml/runs"
                      f"?event=merge_group&head_sha={tagged}&per_page=20")["workflow_runs"]
        found = next((r for r in runs if str(r["run_number"]) == number.group(1)), None)
        if found is None:
            raise Stop(f"{DEV_CHANNEL} is half updated: its latest.json is run {number.group(1)}, its tag "
                       f"{tagged[:10]} is another run's (a tag move that failed). Run dev_release again")
    if not found["path"].startswith(".github/workflows/launcher.yml") or found["event"] != "merge_group":
        raise Stop(f"run {found['id']} is not launcher.yml in master's merge queue")
    if found["conclusion"] != "success":
        raise Stop(f"run {found['id']} ({found['html_url']}) is {found['status']} {found['conclusion']}: "
                   "a stable release takes only a green dev release")
    return found


def missing_games(artifacts: list[dict]) -> list[str]:
    have = {a["name"] for a in artifacts if not a.get("expired")}
    return [s for s in SYSTEMS if f"openrac-copy-{s}" not in have]


def preflight(args: argparse.Namespace) -> None:
    repo = os.environ["GH_REPO"]
    # The checkout (fetch-depth 0) has every tag and branch.
    tags = run("git", "tag", "--list", "launcher-v*").split()
    previous = check_version(args.version, tags, args.allow_skip)
    tag = f"launcher-v{args.version}"
    state = subprocess.run(["gh", "release", "view", tag, "--json", "isDraft", "-q", ".isDraft"],
                           capture_output=True, text=True)
    if state.returncode == 0 and state.stdout.strip() == "false":
        raise Stop(f"the release {tag} is published already")
    if state.returncode == 0:
        print(f"::notice::{tag} has a draft from an earlier run: it is made again")

    found = dev_run(repo, args.dev_run)
    sha = found["head_sha"]
    if subprocess.run(["git", "merge-base", "--is-ancestor", sha, "origin/master"]).returncode != 0:
        raise Stop(f"the dev release's commit {sha[:10]} is not on master (its queue entry was removed)")
    artifacts = gh_api(f"repos/{repo}/actions/runs/{found['id']}/artifacts?per_page=100")["artifacts"]
    missing = missing_games(artifacts)
    if missing:
        raise Stop(f"run {found['id']} no longer has the games of {', '.join(missing)} (kept 30 days, "
                   "and none before this pipeline existed): run dev_release, then this again")

    ahead = run("git", "rev-list", "--count", f"{sha}..origin/develop").strip()
    workflows = subprocess.run(["git", "diff", "--quiet", sha, "HEAD", "--", ".github", "launcher/scripts"])
    summary = [f"Stable {args.version}: dev release run {found['run_number']} at {sha[:10]} "
               f"({found['html_url']}).", f"develop has {ahead} commits that wait for the next dev release."]
    if workflows.returncode != 0:
        summary.append("The workflows changed since that commit: the launcher builds with this run's "
                       "launcher.yml and that commit's actions.")
    print("\n".join(summary))
    with open(os.environ.get("GITHUB_STEP_SUMMARY", os.devnull), "a", encoding="utf-8") as f:
        f.write("\n\n".join(summary) + "\n")
    with open(os.environ.get("GITHUB_OUTPUT", os.devnull), "a", encoding="utf-8") as f:
        f.write(f"sha={sha}\nrun_id={found['id']}\nrun_number={found['run_number']}\nprevious={previous}\n")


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
    text += (f"\n---\n\nThe games of dev release run {args.run_number} (the same files), "
             f"with the launcher built for {args.version}, from {args.commit}.\n")
    with open(args.output, "w", encoding="utf-8") as f:
        f.write(text)
    print(text)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("preflight")
    p.add_argument("version")
    p.add_argument("--dev-run", default="")
    p.add_argument("--allow-skip", action="store_true")
    p = sub.add_parser("notes")
    for name in ("version", "commit", "previous", "run_number"):
        p.add_argument(name)
    p.add_argument("--output", required=True)
    args = parser.parse_args()
    try:
        preflight(args) if args.command == "preflight" else notes(args)
    except Stop as stop:
        print(f"::error::{stop}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
