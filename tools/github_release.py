#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
The launcher's releases on GitHub, for CI (.crow/): signed in as OpenRAC's GitHub App, whose
token lasts one job. The files live on GitHub; Forgejo keeps none of them.

  github_release.py draft TAG [--title T] [--notes-file F]
  github_release.py upload TAG FILE...
  github_release.py publish TAG [--latest | --prerelease] [--title T] [--notes-file F]
  github_release.py state TAG
  github_release.py list PATTERN
  github_release.py notes TAG
  github_release.py assets TAG
  github_release.py file TAG NAME DEST
  github_release.py channel TAG FILE [--title T]
  github_release.py wait-tag TAG SHA [--minutes N]

draft makes the draft release TAG when there is none. upload puts each FILE on the draft TAG, in
place of one of the same name (never on a published release). publish makes it public: --latest the release players get, --prerelease a
dev build. state prints none, draft or published; list prints the tag and state of each release whose tag
matches PATTERN (shell-style). notes prints a release's text. file downloads one file (exit 3 when it is
missing). channel puts FILE (latest.json) on the release TAG that a channel's launchers read,
made public as a prerelease when it is new. wait-tag waits until GitHub has TAG on SHA (the
push mirror brings it from Forgejo).

The App comes from GITHUB_APP_ID and GITHUB_APP_KEY (its private key, PEM); the repository from
GITHUB_RELEASE_REPO, else OpenRAC/OpenRAC. The App needs Contents: write on it. A draft has no
tag. Its tag comes from Forgejo through the push mirror, which deletes any tag Forgejo lacks: push
the tag to Forgejo, wait-tag, then publish. Needs openssl to sign the App's token. Standard
library only.
"""

import argparse
import base64
import fnmatch
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request

API = os.environ.get("GITHUB_API_URL") or "https://api.github.com"


class _NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None


NO_REDIRECT = urllib.request.build_opener(_NoRedirect)
REPO = os.environ.get("GITHUB_RELEASE_REPO") or "OpenRAC/OpenRAC"


class GitHubError(Exception):
    pass


def b64(data: bytes) -> str:
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode()


def app_jwt(app_id: str, key: str) -> str:
    """The App's own token (RS256), signed by openssl: the standard library has no RSA."""
    now = int(time.time())
    head = b64(json.dumps({"alg": "RS256", "typ": "JWT"}).encode())
    body = b64(json.dumps({"iat": now - 60, "exp": now + 540, "iss": app_id}).encode())
    with tempfile.NamedTemporaryFile("w", suffix=".pem", delete=False) as f:
        f.write(key.strip() + "\n")
        pem = f.name
    try:
        signed = subprocess.run(["openssl", "dgst", "-sha256", "-sign", pem],
                                input=f"{head}.{body}".encode(), capture_output=True, check=True).stdout
    finally:
        os.unlink(pem)
    return f"{head}.{body}.{b64(signed)}"


def call(method, url, token, body=None, data=None, headers=None, ok_missing=False):
    headers = {"Authorization": f"Bearer {token}", "Accept": "application/vnd.github+json",
               "X-GitHub-Api-Version": "2022-11-28", **(headers or {})}
    if body is not None:
        data = json.dumps(body).encode()
        headers["Content-Type"] = "application/json"
    if not url.startswith(("https://", "http://")):
        url = f"{API}/{url}"
    try:
        with urllib.request.urlopen(urllib.request.Request(url, data=data, method=method, headers=headers),
                                    timeout=1800) as answer:
            text = answer.read()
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
    installation = call("GET", f"repos/{REPO}/installation", jwt)
    return call("POST", f"app/installations/{installation['id']}/access_tokens", jwt)["token"]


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


def draft(args, auth):
    if find(args.tag, auth) is not None:
        return
    body = {"tag_name": args.tag, "name": args.title or args.tag, "body": notes(args) or "", "draft": True}
    made = call("POST", f"repos/{REPO}/releases", auth, body=body)
    # Another build made one at the same moment: the oldest stays, this empty one goes.
    first = drafts(args.tag, auth)[0]
    if first["id"] != made["id"]:
        call("DELETE", f"repos/{REPO}/releases/{made['id']}", auth)
    else:
        print(f"made the draft {args.tag}")


def put(release, path, auth):
    """Uploads PATH under a passing name, then swaps it in for the file of its name: a re-run
    replaces its own file, and a channel's latest.json is missing for a moment only."""
    name = path.name.replace(" ", ".")  # GitHub keeps a name's spaces as dots.
    passing = f"{name}.part"
    for asset in release.get("assets") or []:
        if asset["name"] == passing:
            call("DELETE", f"repos/{REPO}/releases/assets/{asset['id']}", auth)
    url = release["upload_url"].split("{")[0] + "?" + urllib.parse.urlencode({"name": passing})
    with path.open("rb") as stream:
        new = call("POST", url, auth, data=stream, headers={"Content-Type": "application/octet-stream",
                                                            "Content-Length": str(path.stat().st_size)})
    for asset in release.get("assets") or []:
        if asset["name"] == name:
            call("DELETE", f"repos/{REPO}/releases/assets/{asset['id']}", auth)
    call("PATCH", f"repos/{REPO}/releases/assets/{new['id']}", auth, body={"name": name})
    print(f"{release['tag_name']}: {name}")


def upload(args, auth):
    release = find(args.tag, auth) or sys.exit(f"no release {args.tag}")
    # Players may have its files already: a published release is never changed.
    if not release["draft"]:
        sys.exit(f"{args.tag} is published: its files are not changed")
    for name in args.files:
        put(release, Path(name), auth)
        release = find(args.tag, auth)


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


def download(args, auth):
    release = find(args.tag, auth)
    for asset in (release or {}).get("assets") or []:
        if asset["name"] == args.name:
            # The API sends the file's storage address, which refuses a second sign-in: it is
            # fetched without the token.
            request = urllib.request.Request(asset["url"], headers={
                "Authorization": f"Bearer {auth}", "Accept": "application/octet-stream"})
            try:
                with NO_REDIRECT.open(request, timeout=60) as answer:
                    where = asset["url"]
            except urllib.error.HTTPError as error:
                if error.code not in (301, 302, 303, 307, 308):
                    raise GitHubError(f"GET {asset['url']}: HTTP {error.code}") from None
                where = error.headers["Location"]
            request = urllib.request.Request(where) if where != asset["url"] else request
            with urllib.request.urlopen(request, timeout=1800) as answer, open(args.dest, "wb") as out:
                while chunk := answer.read(1 << 20):
                    out.write(chunk)
            return 0
    return 3


def channel(args, auth):
    release = find(args.tag, auth)
    if release is None:
        call("POST", f"repos/{REPO}/releases", auth, body={
            "tag_name": args.tag, "name": args.title or args.tag, "prerelease": True, "make_latest": "false",
            "body": "The launcher's update channel: latest.json names the build to update to."})
        release = find(args.tag, auth)
    put(release, Path(args.file), auth)
    # The launcher's browser check reads a channel's version from its title, "vX (branch)".
    if args.title and release["name"] != args.title:
        call("PATCH", f"repos/{REPO}/releases/{release['id']}", auth, body={"name": args.title})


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
        time.sleep(20)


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
        auth = token()
        if args.command == "draft":
            draft(args, auth)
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
            for asset in (find(args.tag, auth) or {}).get("assets") or []:
                print(asset["name"])
        elif args.command == "file":
            return download(args, auth)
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
