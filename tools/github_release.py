#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
The launcher's releases on GitHub, for CI (.crow/): signed in as OpenRAC's GitHub App, whose
token lasts one job. The files live on GitHub; Forgejo keeps none of them.

  github_release.py draft TAG [--title T] [--notes-file F]
  github_release.py upload TAG FILE...
  github_release.py stage TAG SYSTEM SHA VERSION FILE...
  github_release.py staged TAG SHA --systems A,B
  github_release.py promote TAG FINAL SHA --systems A,B [--title T]
  github_release.py publish TAG [--latest | --prerelease] [--title T] [--notes-file F]
  github_release.py state TAG
  github_release.py list PATTERN
  github_release.py notes TAG
  github_release.py assets TAG
  github_release.py file TAG NAME DEST
  github_release.py files TAG DIR NAME...
  github_release.py channel TAG FILE [--title T]
  github_release.py wait-tag TAG SHA [--minutes N]

draft makes the draft release TAG when there is none. upload puts each FILE on the draft TAG, in
place of one of the same name (never on a published release). stage puts a dev build's files on
the staging draft TAG (see STAGING_NOTE below); staged prints the version on it when SHA's builds
of every system are there and nothing else; promote checks the same and publishes the draft under
the tag FINAL as a prerelease. publish makes a draft public: --latest the release players get, --prerelease a
dev build. state prints none, draft or published; list prints the tag and state of each release whose tag
matches PATTERN (shell-style). notes prints a release's text. file downloads one file (exit 3 when it is
missing); files downloads each NAME into DIR with one look-up (exit 3 when one is missing). channel puts FILE (latest.json) on the release TAG that a channel's launchers read,
made public as a prerelease when it is new. wait-tag waits until GitHub has TAG on SHA (the
push mirror brings it from Forgejo).

The App comes from GITHUB_APP_ID and GITHUB_APP_KEY (its private key, PEM); the repository from
GITHUB_RELEASE_REPO, else OpenRAC/OpenRAC. The App needs Contents: write on it. A draft has no
tag. Its tag comes from Forgejo through the push mirror, which deletes any tag Forgejo lacks: push
the tag to Forgejo, wait-tag, then publish. Needs openssl to sign the App's token. Standard
library only. Network failures are tried again (ci_retry.py).
"""

import argparse
import base64
import fnmatch
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request

import ci_retry

API = os.environ.get("GITHUB_API_URL") or "https://api.github.com"


class _NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None


NO_REDIRECT = urllib.request.build_opener(_NoRedirect)
REPO = os.environ.get("GITHUB_RELEASE_REPO") or "OpenRAC/OpenRAC"
# Seconds GitHub's release list may be behind a new release (the tests set 0).
SETTLE = float(os.environ.get("GITHUB_RELEASE_SETTLE") or 5)
# The only files of a published release that are ever deleted: a channel's latest.json, which
# channel replaces with the new one.
CHANNEL_FILES = ("latest.json", "latest.json.part")


class GitHubError(Exception):
    pass


def b64(data: bytes) -> str:
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode()


def pem_key(key: str) -> str:
    """The App's key as a PEM file wants it. A secret pasted into a one-line field can come with
    its line breaks as "\\n" or as spaces, or as the whole file in base64."""
    key = key.replace("\\n", "\n").replace("\r", "").strip()
    if "-----BEGIN" not in key:
        try:
            key = base64.b64decode("".join(key.split()), validate=True).decode().strip()
        except ValueError:
            raise GitHubError("github_app_key is not a PEM private key (no BEGIN line)") from None
    match = re.fullmatch(r"(-----BEGIN [A-Z ]+-----)\s*(.*?)\s*(-----END [A-Z ]+-----)", key, re.DOTALL)
    if match is None:
        raise GitHubError("github_app_key is not a PEM private key (no END line after the BEGIN line)")
    body = "".join(match.group(2).split())
    lines = [body[i:i + 64] for i in range(0, len(body), 64)]
    return "\n".join([match.group(1), *lines, match.group(3)]) + "\n"


def app_jwt(app_id: str, key: str) -> str:
    """The App's own token (RS256), signed by openssl: the standard library has no RSA."""
    now = int(time.time())
    head = b64(json.dumps({"alg": "RS256", "typ": "JWT"}).encode())
    # GitHub takes the App ID as a number (a string fails "must be an Integer"), or the Client ID.
    app_id = app_id.strip().strip("'\"").strip()
    issuer = int(app_id) if app_id.isdigit() else app_id
    body = b64(json.dumps({"iat": now - 60, "exp": now + 540, "iss": issuer}).encode())
    with tempfile.NamedTemporaryFile("w", suffix=".pem", delete=False) as f:
        f.write(pem_key(key))
        pem = f.name
    try:
        signed = subprocess.run(["openssl", "dgst", "-sha256", "-sign", pem],
                                input=f"{head}.{body}".encode(), capture_output=True, check=False)
    finally:
        os.unlink(pem)
    if signed.returncode != 0:
        # openssl's own words (they never hold the key): which part of the key it could not read.
        raise GitHubError(f"openssl could not sign with github_app_key: {signed.stderr.decode(errors='replace').strip()[:500]}")
    return f"{head}.{body}.{b64(signed.stdout)}"


def call(method, url, token, body=None, data=None, headers=None, ok_missing=False):
    headers = {"Authorization": f"Bearer {token}", "Accept": "application/vnd.github+json",
               "X-GitHub-Api-Version": "2022-11-28", **(headers or {})}
    if body is not None:
        data = json.dumps(body).encode()
        headers["Content-Type"] = "application/json"
    if not url.startswith(("https://", "http://")):
        url = f"{API}/{url}"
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
        raise GitHubError(f"{method} {url}: HTTP {error.code} {error.read().decode(errors='replace')[:300]}") from None
    return json.loads(text) if text.strip() else None


def token() -> str:
    app_id = os.environ.get("GITHUB_APP_ID")
    key = os.environ.get("GITHUB_APP_KEY")
    if not app_id or not key:
        raise GitHubError("GITHUB_APP_ID and GITHUB_APP_KEY are needed (the secrets github_app_id and github_app_key)")
    jwt = app_jwt(app_id, key)
    installation = call("GET", f"repos/{REPO}/installation", jwt, ok_missing=True)
    if installation is None:
        # Which App the secrets are and where it is installed: what to fix on GitHub.
        app = call("GET", "app", jwt)
        where = [i["account"]["login"] + (" (all repositories)" if i.get("repository_selection") == "all" else " (selected repositories)")
                 for i in call("GET", "app/installations", jwt)]
        raise GitHubError(f"the App {app['slug']} (id {app['id']}) is not installed on {REPO}; "
                          f"it is installed on: {', '.join(where) or 'nothing'}")
    return call("POST", f"app/installations/{installation['id']}/access_tokens", jwt)["token"]


class Token:
    """The installation token, made again before its hour runs out (a slow upload can take long)."""

    def __init__(self):
        self.value, self.made = token(), time.monotonic()

    def __str__(self):
        if time.monotonic() - self.made > 45 * 60:
            self.value, self.made = token(), time.monotonic()
        return self.value


def find(tag, auth):
    """The release of TAG, drafts too (GitHub's by-tag lookup skips drafts)."""
    page = 1
    while True:
        found = call("GET", f"repos/{REPO}/releases?per_page=100&page={page}", auth)
        for release in found:
            if release["tag_name"] == tag:
                return release
        if len(found) < 100:
            return None
        page += 1


def notes(args):
    return Path(args.notes_file).read_text(encoding="utf-8") if getattr(args, "notes_file", None) else None


def drafts(tag, auth):
    """Every release of TAG, oldest first (two builds may make a draft at once)."""
    found, page = [], 1
    while True:
        batch = call("GET", f"repos/{REPO}/releases?per_page=100&page={page}", auth)
        found += [r for r in batch if r["tag_name"] == tag]
        if len(batch) < 100:
            return sorted(found, key=lambda r: r["id"])
        page += 1


def assets_of(release, auth):
    """A release's files as GitHub has them now (a release's own list may be old or cut short)."""
    found, page = [], 1
    while True:
        batch = call("GET", f"repos/{REPO}/releases/{release['id']}/assets?per_page=100&page={page}", auth)
        found += batch
        if len(batch) < 100:
            return found
        page += 1


def remove(release, asset, why, auth, channel=False):
    """The only way a file is deleted. Only from a draft, or a channel's latest.json (CHANNEL); only
    the very file that was looked at (same id and name, asked again just now). Returns False when it
    is gone already."""
    fresh = call("GET", f"repos/{REPO}/releases/{release['id']}", auth)
    if fresh["tag_name"] != release["tag_name"]:
        raise GitHubError(f"not deleting {asset['name']}: the release is {fresh['tag_name']} now, not {release['tag_name']}")
    if not fresh["draft"] and not (channel and asset["name"] in CHANNEL_FILES):
        raise GitHubError(f"not deleting {asset['name']}: {fresh['tag_name']} is published")
    now = next((a for a in assets_of(fresh, auth) if a["id"] == asset["id"]), None)
    if now is None:
        return False
    if now["name"] != asset["name"]:
        raise GitHubError(f"not deleting {asset['name']}: that file is {now['name']} now")
    call("DELETE", f"repos/{REPO}/releases/assets/{asset['id']}", auth)
    print(f"{fresh['tag_name']}: deleted {asset['name']} ({why})")
    return True


def draft(tag, auth, title=None, body=""):
    """The draft TAG, made when there is none; the oldest when two builds made one at once."""
    have = drafts(tag, auth)
    if not have:
        made = call("POST", f"repos/{REPO}/releases", auth,
                    body={"tag_name": tag, "name": title or tag, "body": body, "draft": True})
        # GitHub's list shows a new release a few seconds late: wait for it, so that the oldest
        # of two drafts made at once is seen.
        for _ in range(15):
            have = drafts(tag, auth)
            if any(r["id"] == made["id"] for r in have):
                break
            time.sleep(SETTLE / 2)
        else:
            have = sorted([*have, made], key=lambda r: r["id"])
        # A draft another build made at the same moment can be just as late: look once more.
        time.sleep(SETTLE)
        have = sorted({r["id"]: r for r in [*have, *drafts(tag, auth)]}.values(), key=lambda r: r["id"])
        if have[0]["id"] != made["id"]:
            # Another build made one at the same moment: the oldest stays, this one goes. Only a
            # draft just made here and still empty, so nothing can be lost.
            fresh = call("GET", f"repos/{REPO}/releases/{made['id']}", auth)
            if fresh["draft"] and fresh["tag_name"] == tag and not assets_of(fresh, auth):
                call("DELETE", f"repos/{REPO}/releases/{made['id']}", auth)
        else:
            print(f"made the draft {tag}")
    if not have[0]["draft"]:
        raise GitHubError(f"{tag} is published: its files are not changed")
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


def put(release, path, auth, name=None, channel=False):
    """Uploads PATH under a passing name, then swaps it in for the file of its name: a re-run
    replaces its own file, and a channel's latest.json is missing for a moment only."""
    name = name or path.name.replace(" ", ".")  # GitHub keeps a name's spaces as dots.
    passing = f"{name}.part"
    for asset in assets_of(release, auth):
        if asset["name"] == passing:
            remove(release, asset, "left by an upload that stopped", auth, channel)
    url = release["upload_url"].split("{")[0] + "?" + urllib.parse.urlencode({"name": passing})
    size = path.stat().st_size
    with path.open("rb") as stream:
        new = call("POST", url, auth, data=Progress(stream, name, size),
                   headers={"Content-Type": "application/octet-stream", "Content-Length": str(size)})
    for asset in assets_of(release, auth):
        if asset["name"] == name:
            remove(release, asset, "replaced by the new upload", auth, channel)
    call("PATCH", f"repos/{REPO}/releases/assets/{new['id']}", auth, body={"name": name})
    print(f"{release['tag_name']}: {name}")


def upload(args, auth):
    # The oldest, as draft keeps: a second one made at the same moment is about to go.
    release = next(iter(drafts(args.tag, auth)), None) or sys.exit(f"no release {args.tag}")
    # Players may have its files already: a published release is never changed.
    if not release["draft"]:
        sys.exit(f"{args.tag} is published: its files are not changed")
    for name in args.files:
        put(release, Path(name), auth)


def publish(args, auth):
    release = find(args.tag, auth) or sys.exit(f"no release {args.tag}")
    edit = {"draft": False, "prerelease": bool(args.prerelease),
            "make_latest": "true" if args.latest else "false"}
    if args.title:
        edit["name"] = args.title
    if notes(args) is not None:
        edit["body"] = notes(args)
    call("PATCH", f"repos/{REPO}/releases/{release['id']}", auth, body=edit)
    print(f"published {args.tag}")


def fetch(asset, auth):
    """An open answer that reads a file's bytes."""
    # The API sends the file's storage address, which refuses a second sign-in: it is fetched
    # without the token.
    request = urllib.request.Request(asset["url"], headers={
        "Authorization": f"Bearer {auth}", "Accept": "application/octet-stream"})
    try:
        with NO_REDIRECT.open(request, timeout=60):
            where = asset["url"]
    except urllib.error.HTTPError as error:
        if error.code not in (301, 302, 303, 307, 308):
            raise GitHubError(f"GET {asset['url']}: HTTP {error.code}") from None
        where = error.headers["Location"]
    return urllib.request.urlopen(urllib.request.Request(where) if where != asset["url"] else request, timeout=1800)


def read(asset, auth):
    """A small file's bytes."""
    def attempt():
        with fetch(asset, auth) as answer:
            return answer.read()
    return ci_retry.call(f"download {asset['name']}", attempt, idempotent=True)


def download(tag, files, auth):
    """Each (name, dest) of FILES from the release TAG. 3 when one is missing."""
    release = find(tag, auth)
    by_name = {asset["name"]: asset for asset in (assets_of(release, auth) if release else [])}
    if any(name not in by_name for name, _ in files):
        return 3
    for name, dest in files:
        def attempt(asset=by_name[name], dest=dest):
            with fetch(asset, auth) as answer, open(dest, "wb") as out:
                while chunk := answer.read(1 << 20):
                    out.write(chunk)
        ci_retry.call(f"download {name}", attempt, idempotent=True)
    return 0


CHANNEL_NOTE = "The launcher's update channel: latest.json names the build to update to."


def channel(args, auth):
    release = find(args.tag, auth)
    if release is None:
        call("POST", f"repos/{REPO}/releases", auth, body={
            "tag_name": args.tag, "name": args.title or args.tag, "prerelease": True, "make_latest": "false",
            "body": CHANNEL_NOTE})
        release = find(args.tag, auth)
    put(release, Path(args.file), auth, channel=True)
    # The launcher's browser check reads a channel's version from its title, "vX (branch)". The
    # notes say what the release is (an old CI's named one commit).
    change = {}
    if args.title and release["name"] != args.title:
        change["name"] = args.title
    if (release.get("body") or "") != CHANNEL_NOTE:
        change["body"] = CHANNEL_NOTE
    if change:
        call("PATCH", f"repos/{REPO}/releases/{release['id']}", auth, body=change)


def wait_tag(args, auth):
    deadline = time.time() + args.minutes * 60
    while True:
        ref = call("GET", f"repos/{REPO}/git/ref/tags/{args.tag}", auth, ok_missing=True)
        sha = (ref or {}).get("object", {}).get("sha")
        if ref and ref["object"]["type"] == "tag":
            sha = call("GET", f"repos/{REPO}/git/tags/{sha}", auth)["object"]["sha"]
        if sha == args.sha:
            print(f"GitHub has {args.tag} on {sha}")
            return 0
        if time.time() > deadline:
            print(f"GitHub has {args.tag} on {sha or 'nothing'}, not on {args.sha}: is the push mirror on?",
                  file=sys.stderr)
            return 1
        time.sleep(5)


# A dev release's staging: the builds of every system put their files on one draft (TAG), which
# release-publish checks and publishes under the release's own tag. One draft however many runs
# fail. Each system's list of files (SYSTEM.json: commit, version, size and SHA-256 of each file)
# sits on a second draft, TAG.meta, so the files to publish are only the installers. A file is only
# ever deleted from these drafts, and only a file its own system put there.
STAGING_NOTE = "The files of a dev release that is not published yet (CI's staging). Never published under this name."
META_NOTE = "Which build put each file on the staging draft (CI). Never published."


def meta_tag(tag):
    return f"{tag}.meta"


def dev_number(version):
    number = version.rpartition("-dev.")[2]
    return int(number) if number.isdigit() else -1


def manifests(meta, auth):
    """Each system's list of files on the meta draft, by system."""
    found = {}
    for asset in assets_of(meta, auth):
        if asset["name"].endswith(".json"):
            found[asset["name"].removesuffix(".json")] = json.loads(read(asset, auth))
    return found


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        while chunk := stream.read(1 << 20):
            digest.update(chunk)
    return digest.hexdigest()


def stage(args, auth):
    paths = [Path(f) for f in args.files]
    names = [path.name.replace(" ", ".") for path in paths]
    if len(set(names)) != len(names):
        raise GitHubError(f"two files share a name: {' '.join(names)}")
    reserved = [n for n in names if n in CHANNEL_FILES or n.endswith(".part")]
    if reserved:
        raise GitHubError(f"names the staging keeps for itself: {' '.join(reserved)}")
    release = draft(args.tag, auth, body=STAGING_NOTE)
    meta = draft(meta_tag(args.tag), auth, body=META_NOTE)
    lists = {system: m for system, m in manifests(meta, auth).items() if m.get("release") == release["id"]}
    mine = lists.pop(args.system, None)
    if mine and dev_number(mine["version"]) > dev_number(args.version):
        raise GitHubError(f"{args.tag} has {args.system} {mine['version']}, newer than {args.version}: not going back")
    theirs = {name: system for system, m in lists.items() for name in m["files"]}
    clash = [f"{name} ({theirs[name]})" for name in names if name in theirs]
    if clash:
        raise GitHubError(f"other systems' files have these names: {' '.join(clash)}")

    for path, name in zip(paths, names):
        put(release, path, auth, name)
    # This system's files from an earlier run that this run does not make (a name with the old
    # build number). Never another system's, never a file this run just put there.
    left = [n for n in (mine or {}).get("files", {}) if n not in names and n not in theirs]
    for asset in assets_of(release, auth):
        if asset["name"] in left or asset["name"].removesuffix(".part") in left:
            remove(release, asset, f"an earlier {args.system} build's, not made by this one", auth)

    files = {name: {"size": path.stat().st_size, "sha256": sha256(path)} for path, name in zip(paths, names)}
    listed = {"release": release["id"], "tag": args.tag, "system": args.system, "sha": args.sha,
              "version": args.version, "files": files}
    with tempfile.TemporaryDirectory() as work:
        path = Path(work) / f"{args.system}.json"
        path.write_text(json.dumps(listed, indent=1) + "\n", encoding="utf-8")
        put(meta, path, auth)


def check_staging(tag, sha, systems, auth):
    """The staging draft and the version its files are, when every file is one that this commit's
    builds of SYSTEMS put there, whole, and nothing else is on it (latest.json aside). Else a
    GitHubError that names each problem."""
    found = drafts(tag, auth)
    if len(found) != 1 or not found[0]["draft"]:
        raise GitHubError(f"want one draft {tag}, found {len(found)}{'' if not found or found[0]['draft'] else ' (published)'}")
    release = found[0]
    metas = drafts(meta_tag(tag), auth)
    if len(metas) != 1:
        raise GitHubError(f"want one draft {meta_tag(tag)}, found {len(metas)}")
    lists = manifests(metas[0], auth)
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
    for asset in assets_of(release, auth):
        if asset["name"] == "latest.json":
            continue
        have[asset["name"]] = asset
        want = expected.get(asset["name"])
        if want is None:
            problems.append(f"{asset['name']} is not from this commit's builds")
        elif asset.get("state", "uploaded") != "uploaded" or asset["size"] != want["size"]:
            problems.append(f"{asset['name']} is not whole")
        elif asset.get("digest") and asset["digest"] != f"sha256:{want['sha256']}":
            problems.append(f"{asset['name']} is not the file its build made")
    problems += [f"{name} is missing" for name in expected if name not in have]
    if problems:
        raise GitHubError(f"{tag} is not ready: " + "; ".join(problems))
    return release, versions.pop()


def staged(args, auth):
    print(check_staging(args.tag, args.sha, args.systems.split(","), auth)[1])


# A channel's tag: launcher-dev-<branch>, never a version's (launcher-dev-1.2.1-dev.5, launcher-v1.2.1).
CHANNEL_TAG = re.compile(r"launcher-dev-[A-Za-z][A-Za-z0-9-]*")


def channel_version(release, auth):
    """The version the latest.json of RELEASE names, or None."""
    manifest = next((a for a in assets_of(release, auth) if a["name"] == "latest.json"), None)
    return json.loads(read(manifest, auth)).get("version") if manifest else None


def retire(old, staging, version, auth):
    """Deletes OLD, the channel's release that STAGING replaces: the only place a published release
    is deleted. Only a prerelease of the channel's own tag, not the repository's latest release, not
    the staging draft, and only one with an older build than VERSION. Asked again just before."""
    tag = old["tag_name"]
    if not CHANNEL_TAG.fullmatch(tag) or old["id"] == staging["id"]:
        raise GitHubError(f"not deleting {tag}: not a channel's release")
    fresh = call("GET", f"repos/{REPO}/releases/{old['id']}", auth)
    if fresh["tag_name"] != tag or fresh["draft"] or not fresh["prerelease"]:
        raise GitHubError(f"not deleting {tag}: it is not the channel's published prerelease now")
    latest = call("GET", f"repos/{REPO}/releases/latest", auth, ok_missing=True)
    if latest and latest["id"] == fresh["id"]:
        raise GitHubError(f"not deleting {tag}: it is the repository's latest release")
    have = channel_version(fresh, auth)
    if have is not None and dev_number(have) < 0:
        raise GitHubError(f"not deleting {tag}: its latest.json names {have}, not a dev build")
    if have is not None and dev_number(have) >= dev_number(version):
        raise GitHubError(f"not deleting {tag}: it has {have}, not older than {version}")
    count = len(assets_of(fresh, auth))
    # A retry after a lost answer finds it gone: not an error.
    call("DELETE", f"repos/{REPO}/releases/{fresh['id']}", auth, ok_missing=True)
    print(f"deleted the release {tag} of {have or 'no latest.json'} ({count} files), replaced by {version}")


def promote(args, auth):
    """The staging draft becomes the channel's one release: the channel's old release goes (retire),
    the draft takes the channel's tag and is published in one edit."""
    if not CHANNEL_TAG.fullmatch(args.channel):
        raise GitHubError(f"{args.channel} is not a channel's tag (launcher-dev-<branch>)")
    release, version = check_staging(args.tag, args.sha, args.systems.split(","), auth)
    if channel_version(release, auth) != version:
        raise GitHubError(f"{args.tag}'s latest.json is not {version}'s")
    for old in [r for r in drafts(args.channel, auth)]:
        if old["draft"]:
            raise GitHubError(f"there is a draft {args.channel}: delete it by hand")
        retire(old, release, version, auth)
    call("PATCH", f"repos/{REPO}/releases/{release['id']}", auth, body={
        "tag_name": args.channel, "name": args.title or args.channel, "body": CHANNEL_NOTE, "draft": False,
        "prerelease": True, "make_latest": "false"})
    print(f"published {args.tag} as {args.channel} ({version})")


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
    p.add_argument("tag")
    p.add_argument("channel")
    p.add_argument("sha")
    p.add_argument("--systems", required=True)
    p.add_argument("--title")
    p = commands.add_parser("publish")
    p.add_argument("tag")
    p.add_argument("--latest", action="store_true")
    p.add_argument("--prerelease", action="store_true")
    p.add_argument("--title")
    p.add_argument("--notes-file")
    for name in ("state", "assets"):
        commands.add_parser(name).add_argument("tag")
    commands.add_parser("list").add_argument("pattern")
    commands.add_parser("notes").add_argument("tag")
    p = commands.add_parser("file")
    for name in ("tag", "name", "dest"):
        p.add_argument(name)
    p = commands.add_parser("files")
    p.add_argument("tag")
    p.add_argument("dir")
    p.add_argument("names", nargs="+")
    p = commands.add_parser("channel")
    p.add_argument("tag")
    p.add_argument("file")
    p.add_argument("--title")
    p = commands.add_parser("wait-tag")
    p.add_argument("tag")
    p.add_argument("sha")
    p.add_argument("--minutes", type=int, default=20)
    args = parser.parse_args()
    try:
        auth = Token()
        if args.command == "draft":
            draft(args.tag, auth, args.title, notes(args) or "")
        elif args.command == "stage":
            stage(args, auth)
        elif args.command == "staged":
            staged(args, auth)
        elif args.command == "promote":
            promote(args, auth)
        elif args.command == "upload":
            upload(args, auth)
        elif args.command == "publish":
            publish(args, auth)
        elif args.command == "state":
            found = find(args.tag, auth)
            print("none" if found is None else "draft" if found["draft"] else "published")
        elif args.command == "notes":
            print((find(args.tag, auth) or sys.exit(f"no release {args.tag}"))["body"] or "")
        elif args.command == "list":
            page = 1
            while True:
                batch = call("GET", f"repos/{REPO}/releases?per_page=100&page={page}", auth)
                for release in batch:
                    if fnmatch.fnmatchcase(release["tag_name"], args.pattern):
                        print(release["tag_name"], "draft" if release["draft"] else "published")
                if len(batch) < 100:
                    break
                page += 1
        elif args.command == "assets":
            release = find(args.tag, auth)
            for asset in assets_of(release, auth) if release else []:
                print(asset["name"])
        elif args.command == "file":
            return download(args.tag, [(args.name, args.dest)], auth)
        elif args.command == "files":
            return download(args.tag, [(name, os.path.join(args.dir, name)) for name in args.names], auth)
        elif args.command == "channel":
            channel(args, auth)
        elif args.command == "wait-tag":
            return wait_tag(args, auth)
    except GitHubError as error:
        print(f"github_release.py: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
