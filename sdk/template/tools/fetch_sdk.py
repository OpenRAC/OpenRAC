#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 the OpenRAC contributors
"""The OpenRAC mod SDK that sdk.lock pins, into .sdk/.

    python3 tools/fetch_sdk.py [--from PATH]
    python3 tools/fetch_sdk.py --update [VERSION]

An SDK release is the git tag sdk-v<version> of OpenRAC. sdk.lock pins its commit. This script
fetches only the sdk/ folder of that commit, from the first of sdk.lock's git addresses that has it
(any clone of OpenRAC works; --from tries a local clone first), and puts it in
.sdk/openrac-mod-sdk-<version>/, which CMakeLists.txt finds. git checks every file against the
commit. Prints the SDK's folder. Needs git; otherwise stdlib only.

--update pins the newest stable release (X.Y.0), or VERSION, in sdk.lock. A lock with no commit yet
(a new copy of a template) pins its own version on the first fetch, or the newest stable one when
it says "dev". Commit sdk.lock after that.

An older sdk.lock that pins an archive (url and sha256) still works: the archive is downloaded (or
taken with --from ZIP) and checked against the sha256. --update moves such a lock to a commit.

This file is the SDK's (template/tools/fetch_sdk.py); copy it again when it changes.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
# Where the releases are, first choice first. Any clone of OpenRAC can be added.
GIT = ["https://git.openrac.dev/OpenRAC/OpenRAC.git", "https://github.com/OpenRAC/OpenRAC.git"]
ABOUT = ("The OpenRAC mod SDK this mod builds against: the release tag sdk-v<version>, pinned by its "
         "commit. tools/fetch_sdk.py fetches its sdk/ folder from the first address that has it into "
         ".sdk/; --update pins a newer release (commit sdk.lock then).")
TAG = re.compile(r"refs/tags/sdk-v(\d+)\.(\d+)\.(\d+)(\^\{\})?")


def say(text: str) -> None:
    print(f"fetch_sdk: {text}", file=sys.stderr)


def git(*args: str | Path) -> subprocess.CompletedProcess:
    try:
        return subprocess.run(["git", *map(str, args)], capture_output=True, text=True,
                              env=dict(os.environ, GIT_TERMINAL_PROMPT="0"))
    except FileNotFoundError:
        raise SystemExit("fetch_sdk: needs git (https://git-scm.com) on PATH") from None


def last_line(out: subprocess.CompletedProcess) -> str:
    return (out.stderr.strip().splitlines() or ["no answer"])[-1]


def remove(path: Path) -> None:
    """Delete a folder, git's read-only files too (Windows refuses those otherwise)."""
    def retry(func, name, _exc) -> None:
        os.chmod(name, stat.S_IWRITE)
        func(name)
    if path.exists():
        shutil.rmtree(path, **({"onexc": retry} if sys.version_info >= (3, 12) else {"onerror": retry}))


def releases(url: str) -> dict[tuple[int, int, int], str] | None:
    """Each sdk-v tag's version and commit at URL, or None when URL does not answer."""
    out = git("ls-remote", "--tags", url, "refs/tags/sdk-v*")
    if out.returncode != 0:
        say(f"{url}: {last_line(out)}")
        return None
    tags: dict[tuple[int, int, int], str] = {}
    for line in out.stdout.splitlines():
        sha, _, ref = line.partition("\t")
        m = TAG.fullmatch(ref)
        if not m:
            continue
        key = (int(m.group(1)), int(m.group(2)), int(m.group(3)))
        # An annotated tag lists its own object, then the commit as <tag>^{}: the commit wins.
        if m.group(4) or key not in tags:
            tags[key] = sha
    return tags


def addresses(lock: dict) -> list[str] | None:
    """sdk.lock's git addresses, or the default ones when it lists none."""
    urls = lock.get("git") or GIT
    if not isinstance(urls, list) or not all(isinstance(u, str) and u for u in urls):
        say('sdk.lock\'s "git" must be a list of addresses')
        return None
    return urls


def update(lock: dict, want: str | None) -> int:
    """Pin the release WANT (X.Y.Z), else the newest stable one, in sdk.lock."""
    urls = addresses(lock)
    if urls is None:
        return 1
    for url in urls:
        tags = releases(url)
        if tags:
            break
    else:
        say("no address in sdk.lock listed any sdk-v release")
        return 1
    if want:
        m = re.fullmatch(r"(\d+)\.(\d+)\.(\d+)", want)
        key = tuple(int(x) for x in m.groups()) if m else None
        if key not in tags:
            say(f"{url} has no release sdk-v{want}")
            return 1
    else:
        stable = [v for v in tags if v[2] == 0]
        if not stable:
            say(f"{url} has no stable release (sdk-vX.Y.0)")
            return 1
        key = max(stable)
    version = ".".join(map(str, key))
    # An archive lock's url and sha256 go; any other key of the mod's own stays.
    extra = {k: v for k, v in lock.items() if k not in ("about", "version", "git", "commit", "url", "sha256")}
    lock.clear()
    lock.update({"about": ABOUT, "version": version, "git": urls, "commit": tags[key], **extra})
    (ROOT / "sdk.lock").write_text(json.dumps(lock, indent=2) + "\n")
    say(f"sdk.lock now pins sdk-v{version} ({tags[key]}); commit it")
    return 0


def fetch_git(lock: dict, local: Path | None) -> int:
    """The sdk/ folder of the pinned commit, into .sdk/openrac-mod-sdk-<version>/."""
    version, commit, urls = lock.get("version"), str(lock["commit"]).lower(), addresses(lock)
    if urls is None:
        return 1
    if not isinstance(version, str) or not re.fullmatch(r"\d+\.\d+\.\d+", version):
        say(f"sdk.lock's version {version!r} is not X.Y.Z")
        return 1
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        say(f"sdk.lock's commit {commit!r} is not a full git commit id")
        return 1
    top = f"openrac-mod-sdk-{version}"
    dest = ROOT / ".sdk"
    stamp = dest / f"{top}.commit"
    if (dest / top / "cmake").is_dir() and stamp.is_file() and stamp.read_text().strip() == commit:
        print(dest / top)
        return 0
    dest.mkdir(exist_ok=True)
    work = Path(tempfile.mkdtemp(dir=dest))
    try:
        # No template: the user's own hooks do not run here.
        git("init", "-q", "--template=", work)
        for url in ([str(local.resolve())] if local else []) + urls:
            git("-C", work, "remote", "remove", "origin")
            git("-C", work, "remote", "add", "origin", url)
            # Only that commit, and only the files sdk/ checks out (a blob-less fetch).
            got = git("-C", work, "fetch", "-q", "--depth", "1", "--filter=blob:none", "origin", commit)
            if got.returncode == 0:
                break
            say(f"{url}: {last_line(got)}")
        else:
            say(f"no address had the commit {commit}")
            return 1
        # Only sdk/, as the repository has it (no line-ending changes from the user's settings).
        done = git("-C", work, "-c", "core.autocrlf=false", "-c", "core.eol=lf",
                   "checkout", "-q", commit, "--", "sdk")
        if done.returncode != 0 or not (work / "sdk" / "cmake").is_dir():
            say(f"the commit {commit} has no SDK (sdk/cmake/)")
            return 1
        remove(dest / top)
        (work / "sdk").rename(dest / top)
    finally:
        remove(work)
    stamp.write_text(commit + "\n")
    print(dest / top)
    return 0


def fetch_archive(lock: dict, source: Path | None) -> int:
    """An older lock's archive (url, sha256), into .sdk/openrac-mod-sdk-<version>/."""
    version, want = lock["version"], (lock.get("sha256") or "").lower()
    if not lock.get("url"):
        say("sdk.lock pins no release: run python3 tools/fetch_sdk.py --update")
        return 1
    if not want:
        if source:
            say("sdk.lock has no sha256 to check a local archive against")
            return 1
        listed = urllib.request.urlopen(lock["url"] + ".sha256", timeout=60).read().decode().split()
        if not listed or len(listed[0]) != 64:
            say(f"{lock['url']}.sha256 gives no SHA-256")
            return 1
        want = listed[0].lower()
        lock["sha256"] = want
        (ROOT / "sdk.lock").write_text(json.dumps(lock, indent=2) + "\n")
        say(f"sdk.lock now pins {want}; commit it")
    top = f"openrac-mod-sdk-{version}"
    dest = ROOT / ".sdk"
    stamp = dest / f"{top}.sha256"
    if (dest / top / "cmake").is_dir() and stamp.is_file() and stamp.read_text().strip() == want:
        print(dest / top)
        return 0
    data = source.read_bytes() if source else urllib.request.urlopen(lock["url"], timeout=60).read()
    got = hashlib.sha256(data).hexdigest()
    if got != want:
        say(f"the SDK's SHA-256 is {got}, sdk.lock pins {want}")
        return 1
    dest.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest) as tmp:
        archive = Path(tmp) / f"{top}.zip"
        archive.write_bytes(data)
        with zipfile.ZipFile(archive) as z:
            for name in z.namelist():
                if name.startswith("/") or ".." in Path(name).parts or not name.startswith(top + "/"):
                    say(f"{name} is outside {top}/")
                    return 1
            z.extractall(tmp)
        shutil.rmtree(dest / top, ignore_errors=True)
        (Path(tmp) / top).rename(dest / top)
    stamp.write_text(want + "\n")
    print(dest / top)
    return 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--from", dest="source", type=Path,
                    help="a local clone of OpenRAC to try first (an older archive lock: a local "
                         "openrac-mod-sdk-<version>.zip)")
    ap.add_argument("--update", nargs="?", const="", metavar="VERSION",
                    help="pin the newest stable release, or VERSION, in sdk.lock")
    args = ap.parse_args(argv)
    lock = json.loads((ROOT / "sdk.lock").read_text())
    if args.update is not None:
        if update(lock, args.update or None):
            return 1
    elif "url" not in lock and not lock.get("commit"):
        say("sdk.lock pins no commit yet: pinning one")
        if update(lock, None if lock.get("version", "dev") == "dev" else lock["version"]):
            return 1
    if "commit" in lock:
        return fetch_git(lock, args.source)
    return fetch_archive(lock, args.source)


if __name__ == "__main__":
    sys.exit(main())
