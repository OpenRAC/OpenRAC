#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
The launcher's releases on OpenRAC's Forgejo, for CI (.crow/).

  forge_release.py draft TAG [--title T] [--notes-file F]
  forge_release.py upload TAG FILE...
  forge_release.py stage TAG SYSTEM SHA VERSION FILE...
  forge_release.py staged TAG SHA --systems A,B
  forge_release.py promote TAG FINAL SHA CHANNEL --systems A,B
  forge_release.py publish TAG [--sha SHA] [--prerelease] [--channel C] [--title T] [--notes-file F]
  forge_release.py channel CHANNEL TAG [--title T]
  forge_release.py prune CHANNEL
  forge_release.py rollback CHANNEL
  forge_release.py state TAG
  forge_release.py list PATTERN
  forge_release.py notes TAG
  forge_release.py assets TAG
  forge_release.py file TAG NAME DEST
  forge_release.py files TAG DIR NAME...

Two kinds of release. A version's release (launcher-dev-X.Y.Z-dev.N, launcher-vX.Y.Z) holds a
build's files and its latest.json, and never changes once published. A channel's release
(launcher-dev-develop, launcher-stable) holds only latest.json, the file launchers read: CHANNEL
copies it from a version's release, so publishing and going back are one file swap. Only rollback
moves a channel to an older version: a run again of an old release stops instead.

draft makes the draft TAG when there is none. upload puts each FILE on the draft TAG. stage puts a
dev build's files on the staging draft TAG (STAGING_NOTE); staged prints their version when SHA's
builds of every system are there and nothing else. promote checks the same and publishes the
draft as FINAL, tagged on SHA, a version's release of CHANNEL. publish makes a draft public (a
stable one), its tag on SHA. Forgejo makes these tags when it publishes: a bare tag of that name
would clash with the release. channel points CHANNEL at the version's release TAG. prune deletes
CHANNEL's old versions (KEEP). rollback points CHANNEL at the version before the one it names.
state prints none, draft or published; list prints the tag and state of each release whose tag
matches PATTERN (shell-style). file downloads one file, files several into DIR (exit 3
when one is missing).

The server comes from CI_FORGE_URL, else https://git.openrac.dev; the repository from
FORGE_RELEASE_REPO, else OpenRAC/OpenRAC; the token from FORGEJO_REPO_TOKEN. Standard library
only. Network failures are tried again (ci_retry.py).
"""

import argparse
import fnmatch
import hashlib
import json
import os
from pathlib import Path
import re
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request

import ci_retry

SERVER = (os.environ.get("CI_FORGE_URL") or "https://git.openrac.dev").rstrip("/")
REPO = os.environ.get("FORGE_RELEASE_REPO") or "OpenRAC/OpenRAC"
# Seconds a new draft waits before it looks for one another build made at the same moment.
SETTLE = float(os.environ.get("FORGE_RELEASE_SETTLE") or 1)
# Forgejo's largest page.
PAGE = 50
# The versions of a channel that stay: the newest and the one before it, to go back to.
KEEP = 2
# The only file of a published release that is ever deleted: a channel's latest.json, swapped
# for the new one.
CHANNEL_FILES = ("latest.json", "latest.json.part")
# A channel's tag: launcher-stable or launcher-dev-<branch>; a version's: launcher-vX.Y.Z or
# launcher-dev-X.Y.Z-dev.N.
CHANNEL_TAG = re.compile(r"launcher-stable|launcher-dev-[A-Za-z][A-Za-z0-9-]*")
VERSION_TAG = re.compile(r"launcher-v(\d+\.\d+\.\d+)|launcher-dev-(\d+\.\d+\.\d+-dev\.\d+)")
CHANNEL_NOTE = "The launcher's update channel: latest.json names the build to update to."
# Where a version's release says its channel (prune and rollback read it).
CHANNEL_LINE = re.compile(r"^Channel: (\S+)$", re.MULTILINE)


class ForgeError(Exception):
    pass


def call(method, path, body=None, data=None, headers=None, ok_missing=False, raw=False):
    """One API call: its JSON answer, or bytes with RAW. None for 404 with OK_MISSING."""
    headers = dict(headers or {})
    token = os.environ.get("FORGEJO_REPO_TOKEN")
    if token:
        headers["Authorization"] = f"token {token}"
    if body is not None:
        data = json.dumps(body).encode()
        headers["Content-Type"] = "application/json"
    url = path if path.startswith(("https://", "http://")) else f"{SERVER}/api/v1/{path}"

    def attempt():
        if hasattr(data, "seek"):
            data.seek(0)  # a file sent again from its start
        with urllib.request.urlopen(urllib.request.Request(url, data=data, method=method, headers=headers),
                                    timeout=1800) as answer:
            return answer.read()

    try:
        text = ci_retry.call(f"{method} {url.split('?')[0]}", attempt, idempotent=method != "POST")
    except urllib.error.HTTPError as error:
        if error.code == 404 and ok_missing:
            return None
        raise ForgeError(f"{method} {url}: HTTP {error.code} {error.read().decode(errors='replace')[:300]}") from None
    if raw:
        return text
    return json.loads(text) if text.strip() else None


def repo(*parts):
    return "/".join([f"repos/{REPO}", *(urllib.parse.quote(str(part), safe="") for part in parts)])


def releases():
    """Every release, drafts too, newest first."""
    found, page = [], 1
    while True:
        batch = call("GET", f"{repo('releases')}?limit={PAGE}&page={page}")
        found += batch
        if len(batch) < PAGE:
            return found
        page += 1


def drafts(tag):
    """Every release of TAG, oldest first (two builds may make a draft at once)."""
    return sorted((r for r in releases() if r["tag_name"] == tag), key=lambda r: r["id"])


def find(tag):
    return next(iter(drafts(tag)), None)


def assets_of(release):
    return call("GET", repo("releases", release["id"], "assets"))


def notes(args):
    return Path(args.notes_file).read_text(encoding="utf-8") if getattr(args, "notes_file", None) else None


def remove(release, asset, why, channel=False):
    """The only way a file is deleted. Only from a draft, or a channel's latest.json (CHANNEL); only
    the very file that was looked at (same id and name, asked again just now). Returns False when it
    is gone already."""
    fresh = call("GET", repo("releases", release["id"]))
    if fresh["tag_name"] != release["tag_name"]:
        raise ForgeError(f"not deleting {asset['name']}: the release is {fresh['tag_name']} now, not {release['tag_name']}")
    if not fresh["draft"] and not (channel and asset["name"] in CHANNEL_FILES):
        raise ForgeError(f"not deleting {asset['name']}: {fresh['tag_name']} is published")
    now = next((a for a in assets_of(fresh) if a["id"] == asset["id"]), None)
    if now is None:
        return False
    if now["name"] != asset["name"]:
        raise ForgeError(f"not deleting {asset['name']}: that file is {now['name']} now")
    call("DELETE", repo("releases", release["id"], "assets", asset["id"]), ok_missing=True)
    print(f"{fresh['tag_name']}: deleted {asset['name']} ({why})")
    return True


def draft(tag, title=None, body=""):
    """The draft TAG, made when there is none; the oldest when two builds made one at once."""
    have = drafts(tag)
    if not have:
        made = call("POST", repo("releases"), body={"tag_name": tag, "name": title or tag, "body": body, "draft": True})
        time.sleep(SETTLE)
        have = drafts(tag)
        if have[0]["id"] != made["id"]:
            # Another build made one at the same moment: the oldest stays, this one goes. Only a
            # draft just made here and still empty, so nothing can be lost.
            fresh = call("GET", repo("releases", made["id"]))
            if fresh["draft"] and fresh["tag_name"] == tag and not assets_of(fresh):
                call("DELETE", repo("releases", made["id"]), ok_missing=True)
        else:
            print(f"made the draft {tag}")
    if not have[0]["draft"]:
        raise ForgeError(f"{tag} is published: its files are not changed")
    return have[0]


class Progress:
    """A file read for an upload that prints each tenth sent, and the speed at the end."""

    def __init__(self, stream, name, size):
        self.stream, self.name, self.size = stream, name, size
        self.sent = self.shown = 0
        self.started = time.monotonic()

    def read(self, count=-1):
        chunk = self.stream.read(count)
        self.sent += len(chunk)
        tenth = self.sent * 10 // max(self.size, 1)
        if tenth > self.shown and self.size >= 10 << 20:
            self.shown = tenth
            took = max(time.monotonic() - self.started, 0.001)
            print(f"{self.name}: {tenth * 10}% of {self.size >> 20} MB, {self.sent / took / (1 << 20):.1f} MB/s",
                  flush=True)
        return chunk

    def seek(self, offset, whence=0):
        # A retry sends the file again from its start.
        self.sent = self.shown = 0
        self.started = time.monotonic()
        return self.stream.seek(offset, whence)


def put(release, path, name=None, channel=False):
    """Uploads PATH under a passing name, then swaps it in for the file of its name: a re-run
    replaces its own file, and a channel's latest.json is missing for a moment only."""
    name = name or path.name.replace(" ", ".")
    passing = f"{name}.part"
    for asset in assets_of(release):
        if asset["name"] == passing:
            remove(release, asset, "left by an upload that stopped", channel)
    size = path.stat().st_size
    with path.open("rb") as stream:
        new = call("POST", f"{repo('releases', release['id'], 'assets')}?{urllib.parse.urlencode({'name': passing})}",
                   data=Progress(stream, name, size),
                   headers={"Content-Type": "application/octet-stream", "Content-Length": str(size)})
    for asset in assets_of(release):
        if asset["name"] == name:
            remove(release, asset, "replaced by the new upload", channel)
    call("PATCH", repo("releases", release["id"], "assets", new["id"]), body={"name": name})
    print(f"{release['tag_name']}: {name}")


def upload(args):
    # The oldest, as draft keeps: a second one made at the same moment is about to go.
    release = find(args.tag) or sys.exit(f"no release {args.tag}")
    # Players may have its files already: a published release is never changed.
    if not release["draft"]:
        raise ForgeError(f"{args.tag} is published: its files are not changed")
    for name in args.files:
        put(release, Path(name))


def make_tag(tag, sha):
    """The tag TAG on SHA, made when there is none. A tag on another commit stops."""
    there = call("GET", repo("tags", tag), ok_missing=True)
    if there is None:
        call("POST", repo("tags"), body={"tag_name": tag, "target": sha})
        print(f"tagged {sha[:9]} as {tag}")
    elif there["commit"]["sha"] != sha:
        raise ForgeError(f"{tag} is on {there['commit']['sha'][:9]} already, not on {sha[:9]}")


def tag_for_release(tag, sha):
    """Readies TAG for a draft that publishes onto it on SHA: Forgejo makes the tag itself then,
    and a bare tag of that name (left by a stopped run) would clash with the release, so it goes.
    A tag on another commit stops."""
    there = call("GET", repo("tags", tag), ok_missing=True)
    if there is None:
        return
    if there["commit"]["sha"] != sha:
        raise ForgeError(f"{tag} is on {there['commit']['sha'][:9]} already, not on {sha[:9]}")
    if find(tag) is None:
        call("DELETE", repo("tags", tag))
        print(f"removed the bare tag {tag}: publishing makes it again")


def with_channel(text, channel):
    """Release notes that say their channel on their last line."""
    text = CHANNEL_LINE.sub("", text or "").rstrip()
    return f"{text}\n\nChannel: {channel}".lstrip()


def publish(args):
    release = find(args.tag) or sys.exit(f"no release {args.tag}")
    edit = {"draft": False, "prerelease": bool(args.prerelease)}
    if args.sha:
        tag_for_release(args.tag, args.sha)
        edit["target_commitish"] = args.sha
    if args.title:
        edit["name"] = args.title
    body = notes(args)
    if args.channel:
        body = with_channel(body if body is not None else release.get("body"), args.channel)
    if body is not None:
        edit["body"] = body
    call("PATCH", repo("releases", release["id"]), body=edit)
    print(f"published {args.tag}")


def read(asset):
    """A small file's bytes."""
    return call("GET", asset["browser_download_url"], raw=True)


def download(tag, files):
    """Each (name, dest) of FILES from the release TAG. 3 when one is missing."""
    release = find(tag)
    by_name = {asset["name"]: asset for asset in (assets_of(release) if release else [])}
    if any(name not in by_name for name, _ in files):
        return 3
    token = os.environ.get("FORGEJO_REPO_TOKEN")
    for name, dest in files:
        def attempt(asset=by_name[name], dest=dest):
            headers = {"Authorization": f"token {token}"} if token else {}
            request = urllib.request.Request(asset["browser_download_url"], headers=headers)
            with urllib.request.urlopen(request, timeout=1800) as answer, open(dest, "wb") as out:
                while chunk := answer.read(1 << 20):
                    out.write(chunk)
        ci_retry.call(f"download {name}", attempt, idempotent=True)
    return 0


def manifest_of(release):
    """The latest.json of RELEASE, or None."""
    asset = next((a for a in assets_of(release) if a["name"] == "latest.json"), None)
    return json.loads(read(asset)) if asset else None


def tag_version(tag):
    match = VERSION_TAG.fullmatch(tag)
    return (match.group(1) or match.group(2)) if match else None


def version_parts(version):
    """X.Y.Z or X.Y.Z-dev.N as numbers to compare."""
    core, _, dev = version.partition("-dev.")
    return tuple(int(part) for part in core.split(".")), int(dev or 0)


def channel(args, back=False):
    """CHANNEL's latest.json becomes the one of the published version's release TAG. Never an
    older version than the one it names, but for BACK (rollback)."""
    if not CHANNEL_TAG.fullmatch(args.channel):
        raise ForgeError(f"{args.channel} is not a channel's tag (launcher-stable, launcher-dev-<branch>)")
    source = find(args.tag)
    if source is None or source["draft"] or not tag_version(args.tag):
        raise ForgeError(f"{args.tag} is not a published version's release")
    manifest = manifest_of(source)
    if manifest is None or manifest.get("version") != tag_version(args.tag):
        raise ForgeError(f"{args.tag}'s latest.json is not {tag_version(args.tag)}'s")
    release = find(args.channel)
    live = (manifest_of(release) or {}).get("version") if release else None
    if live and not back and version_parts(manifest["version"]) < version_parts(live):
        raise ForgeError(f"{args.channel} names {live}, newer than {manifest['version']}: not going back")
    if release is None:
        # A new channel's tag goes on the version's commit; it never moves after (nothing reads it).
        if call("GET", repo("tags", args.channel), ok_missing=True) is None:
            make_tag(args.channel, call("GET", repo("tags", args.tag))["commit"]["sha"])
        release = call("POST", repo("releases"), body={
            "tag_name": args.channel, "name": args.title or args.channel, "body": CHANNEL_NOTE,
            "prerelease": args.channel != "launcher-stable"})
    if release["draft"]:
        raise ForgeError(f"there is a draft {args.channel}: delete it by hand")
    with tempfile.TemporaryDirectory() as work:
        path = Path(work) / "latest.json"
        path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        put(release, path, channel=True)
    # The launcher's fallback check reads a channel's version from its title, "vX (branch)".
    change = {}
    if args.title and release["name"] != args.title:
        change["name"] = args.title
    if (release.get("body") or "") != CHANNEL_NOTE:
        change["body"] = CHANNEL_NOTE
    if change:
        call("PATCH", repo("releases", release["id"]), body=change)
    print(f"{args.channel} now names {manifest['version']}")


# A dev release's staging: the builds of every system put their files on one draft (TAG), which
# dev-publish checks and publishes as the version's release. One draft however many runs
# fail. Each system's list of files (SYSTEM.json: commit, version, size and SHA-256 of each file)
# sits on a second draft, TAG.meta, so the files to publish are only the build's. A file is only
# ever deleted from these drafts, and only a file its own system put there.
STAGING_NOTE = "The files of a dev release that is not published yet (CI's staging). Never published under this name."
META_NOTE = "Which build put each file on the staging draft (CI). Never published."


def meta_tag(tag):
    return f"{tag}.meta"


def dev_number(version):
    number = version.rpartition("-dev.")[2]
    return int(number) if number.isdigit() else -1


def manifests(meta):
    """Each system's list of files on the meta draft, by system."""
    found = {}
    for asset in assets_of(meta):
        if asset["name"].endswith(".json"):
            found[asset["name"].removesuffix(".json")] = json.loads(read(asset))
    return found


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        while chunk := stream.read(1 << 20):
            digest.update(chunk)
    return digest.hexdigest()


def stage(args):
    paths = [Path(f) for f in args.files]
    names = [path.name.replace(" ", ".") for path in paths]
    if len(set(names)) != len(names):
        raise ForgeError(f"two files share a name: {' '.join(names)}")
    reserved = [n for n in names if n in CHANNEL_FILES or n.endswith(".part")]
    if reserved:
        raise ForgeError(f"names the staging keeps for itself: {' '.join(reserved)}")
    release = draft(args.tag, body=STAGING_NOTE)
    meta = draft(meta_tag(args.tag), body=META_NOTE)
    lists = {system: m for system, m in manifests(meta).items() if m.get("release") == release["id"]}
    mine = lists.pop(args.system, None)
    if mine and dev_number(mine["version"]) > dev_number(args.version):
        raise ForgeError(f"{args.tag} has {args.system} {mine['version']}, newer than {args.version}: not going back")
    theirs = {name: system for system, m in lists.items() for name in m["files"]}
    clash = [f"{name} ({theirs[name]})" for name in names if name in theirs]
    if clash:
        raise ForgeError(f"other systems' files have these names: {' '.join(clash)}")

    for path, name in zip(paths, names):
        put(release, path, name)
    # This system's files from an earlier run that this run does not make (a name with the old
    # build number). Never another system's, never a file this run just put there.
    left = [n for n in (mine or {}).get("files", {}) if n not in names and n not in theirs]
    for asset in assets_of(release):
        if asset["name"] in left or asset["name"].removesuffix(".part") in left:
            remove(release, asset, f"an earlier {args.system} build's, not made by this one")

    files = {name: {"size": path.stat().st_size, "sha256": sha256(path)} for path, name in zip(paths, names)}
    listed = {"release": release["id"], "tag": args.tag, "system": args.system, "sha": args.sha,
              "version": args.version, "files": files}
    with tempfile.TemporaryDirectory() as work:
        path = Path(work) / f"{args.system}.json"
        path.write_text(json.dumps(listed, indent=1) + "\n", encoding="utf-8")
        put(meta, path)


def check_staging(tag, sha, systems):
    """The staging draft and the version its files are, when every file is one that this commit's
    builds of SYSTEMS put there, whole, and nothing else is on it (latest.json aside). Else a
    ForgeError that names each problem."""
    found = drafts(tag)
    if len(found) != 1 or not found[0]["draft"]:
        raise ForgeError(f"want one draft {tag}, found {len(found)}{'' if not found or found[0]['draft'] else ' (published)'}")
    release = found[0]
    metas = drafts(meta_tag(tag))
    if len(metas) != 1:
        raise ForgeError(f"want one draft {meta_tag(tag)}, found {len(metas)}")
    lists = manifests(metas[0])
    problems, expected, versions = [], {}, set()
    for system in systems:
        listed = lists.get(system)
        if listed is None:
            problems.append(f"no files from {system}")
        elif listed.get("release") != release["id"] or listed.get("tag") != tag:
            problems.append(f"{system}'s list is of another staging draft")
        elif listed.get("sha") != sha:
            problems.append(f"{system} was built from {str(listed.get('sha'))[:9]}, not {sha[:9]}")
        else:
            versions.add(listed["version"])
            expected.update(listed["files"])
    if len(versions) > 1:
        problems.append(f"the systems were built as different versions: {' '.join(sorted(versions))}")
    have = {}
    for asset in assets_of(release):
        if asset["name"] == "latest.json":
            continue
        have[asset["name"]] = asset
        want = expected.get(asset["name"])
        if want is None:
            problems.append(f"{asset['name']} is not from this commit's builds")
        elif asset["size"] != want["size"]:
            problems.append(f"{asset['name']} is not whole")
    problems += [f"{name} is missing" for name in expected if name not in have]
    if problems:
        raise ForgeError(f"{tag} is not ready: " + "; ".join(problems))
    return release, versions.pop()


def promote(args):
    """The staging draft becomes the version's release FINAL, tagged on SHA, of CHANNEL."""
    if not CHANNEL_TAG.fullmatch(args.channel):
        raise ForgeError(f"{args.channel} is not a channel's tag (launcher-stable, launcher-dev-<branch>)")
    release, version = check_staging(args.tag, args.sha, args.systems.split(","))
    if args.final != f"launcher-dev-{version}":
        raise ForgeError(f"{args.final} is not the tag of {version}")
    manifest = manifest_of(release)
    if (manifest or {}).get("version") != version:
        raise ForgeError(f"{args.tag}'s latest.json is not {version}'s")
    if find(args.final) is not None:
        raise ForgeError(f"there is a release {args.final} already")
    tag_for_release(args.final, args.sha)
    call("PATCH", repo("releases", release["id"]), body={
        "tag_name": args.final, "target_commitish": args.sha,
        "name": f"v{version}", "draft": False, "prerelease": True,
        "body": with_channel(f"Development build {version}, commit {args.sha}.", args.channel)})
    print(f"published {args.tag} as {args.final}")


def version_key(tag):
    return version_parts(tag_version(tag))


def versions_of(channel_tag, found):
    """The published version releases of a channel, newest first."""
    mine = [r for r in found if not r["draft"] and tag_version(r["tag_name"])
            and CHANNEL_LINE.search(r.get("body") or "")
            and CHANNEL_LINE.search(r["body"]).group(1) == channel_tag]
    return sorted(mine, key=lambda r: version_key(r["tag_name"]), reverse=True)


def named_tags(manifest):
    """The tags of this repository's releases whose files MANIFEST names."""
    here = re.compile(re.escape(f"{SERVER}/{REPO}/releases/download/") + r"([^/]+)/", re.IGNORECASE)
    urls = [entry.get("url", "") for entry in (manifest.get("platforms") or {}).values()]
    return {m.group(1) for m in map(here.match, urls) if m}


def prune(args):
    """Deletes CHANNEL's version releases but the KEEP newest. Never one that a channel or a
    stable draft (its source dev build) still names. A deleted release keeps its git tag."""
    found = releases()
    named = set()
    for release in found:
        if not release["draft"] and CHANNEL_TAG.fullmatch(release["tag_name"]):
            named |= named_tags(manifest_of(release) or {})
        words = (release.get("body") or "").split()
        if release["draft"] and words[:1] == ["source"] and len(words) >= 3:
            named.add(f"launcher-dev-{words[2]}")
    for old in versions_of(args.channel, found)[KEEP:]:
        if old["tag_name"] in named:
            print(f"keeping {old['tag_name']}: a manifest names it")
            continue
        fresh = call("GET", repo("releases", old["id"]))
        if fresh["tag_name"] != old["tag_name"] or fresh["draft"] or not versions_of(args.channel, [fresh]):
            raise ForgeError(f"not deleting {old['tag_name']}: it changed since it was looked at")
        count = len(assets_of(fresh))
        call("DELETE", repo("releases", fresh["id"]), ok_missing=True)
        print(f"deleted the release {fresh['tag_name']} ({count} files); its tag stays")


def rollback(args):
    """CHANNEL goes back to the version before the one it names now."""
    release = find(args.channel)
    now = (manifest_of(release) or {}).get("version") if release else None
    if now is None:
        raise ForgeError(f"{args.channel} names no version")
    older = [r for r in versions_of(args.channel, releases()) if tag_version(r["tag_name"]) != now
             and version_key(r["tag_name"]) < version_parts(now)]
    if not older:
        raise ForgeError(f"{args.channel} has no version before {now} to go back to")
    back = older[0]["tag_name"]
    title = (release["name"] or "").replace(now, tag_version(back)) or None
    channel(argparse.Namespace(channel=args.channel, tag=back, title=title), back=True)
    print(f"{args.channel} went back from {now} to {tag_version(back)}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    commands = parser.add_subparsers(dest="command", required=True)
    p = commands.add_parser("draft")
    p.add_argument("tag")
    p.add_argument("--title")
    p.add_argument("--notes-file")
    p = commands.add_parser("upload")
    p.add_argument("tag")
    p.add_argument("files", nargs="+")
    p = commands.add_parser("stage")
    for name in ("tag", "system", "sha", "version"):
        p.add_argument(name)
    p.add_argument("files", nargs="+")
    p = commands.add_parser("staged")
    p.add_argument("tag")
    p.add_argument("sha")
    p.add_argument("--systems", required=True)
    p = commands.add_parser("promote")
    for name in ("tag", "final", "sha", "channel"):
        p.add_argument(name)
    p.add_argument("--systems", required=True)
    p = commands.add_parser("publish")
    p.add_argument("tag")
    p.add_argument("--sha", help="the commit its tag goes on, when Forgejo makes the tag")
    p.add_argument("--prerelease", action="store_true")
    p.add_argument("--channel")
    p.add_argument("--title")
    p.add_argument("--notes-file")
    p = commands.add_parser("channel")
    p.add_argument("channel")
    p.add_argument("tag")
    p.add_argument("--title")
    for name in ("prune", "rollback"):
        commands.add_parser(name).add_argument("channel")
    for name in ("state", "assets", "notes"):
        commands.add_parser(name).add_argument("tag")
    commands.add_parser("list").add_argument("pattern")
    p = commands.add_parser("file")
    for name in ("tag", "name", "dest"):
        p.add_argument(name)
    p = commands.add_parser("files")
    p.add_argument("tag")
    p.add_argument("dir")
    p.add_argument("names", nargs="+")
    args = parser.parse_args()
    try:
        if args.command == "draft":
            draft(args.tag, args.title, notes(args) or "")
        elif args.command == "upload":
            upload(args)
        elif args.command == "stage":
            stage(args)
        elif args.command == "staged":
            print(check_staging(args.tag, args.sha, args.systems.split(","))[1])
        elif args.command == "promote":
            promote(args)
        elif args.command == "publish":
            publish(args)
        elif args.command == "channel":
            channel(args)
        elif args.command == "prune":
            prune(args)
        elif args.command == "rollback":
            rollback(args)
        elif args.command == "state":
            found = find(args.tag)
            print("none" if found is None else "draft" if found["draft"] else "published")
        elif args.command == "notes":
            print((find(args.tag) or sys.exit(f"no release {args.tag}"))["body"] or "")
        elif args.command == "list":
            for release in releases():
                if fnmatch.fnmatchcase(release["tag_name"], args.pattern):
                    print(release["tag_name"], "draft" if release["draft"] else "published")
        elif args.command == "assets":
            release = find(args.tag)
            for asset in assets_of(release) if release else []:
                print(asset["name"])
        elif args.command == "file":
            return download(args.tag, [(args.name, args.dest)])
        elif args.command == "files":
            return download(args.tag, [(name, os.path.join(args.dir, name)) for name in args.names])
    except ForgeError as error:
        print(f"forge_release.py: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
