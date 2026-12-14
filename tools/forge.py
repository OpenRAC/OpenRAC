#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
Git, tags and pull requests on OpenRAC's Forgejo, for CI (.crow/). Release files live on GitHub
(tools/github_release.py); Forgejo keeps none.

  forge.py git ARG...
  forge.py tag-move TAG SHA
  forge.py mirror-sync
  forge.py pr-open HEAD BASE TITLE [--body B]
  forge.py pr-find HEAD BASE
  forge.py pr-merge NUMBER [--style fast-forward-only]

git runs git signed in with the token (later Crow steps have no sign-in). Network failures are
tried again (ci_retry.py). tag-move points TAG at
SHA with a forced git push. mirror-sync asks Forgejo to run the push mirrors now (to GitHub);
without the right to, it says so and goes on, and the mirror runs on its own timer. pr-open makes
the pull request from HEAD to BASE, or updates its title and body; pr-find prints its number, or
nothing. pr-merge merges it; the default style moves BASE to the pull request's commit, which
needs "Fast-forward only" allowed in the repository's settings.

The server and repository come from CI_FORGE_URL and CI_REPO (Crow sets both), else
https://git.openrac.dev and OpenRAC/OpenRAC; the token from FORGEJO_REPO_TOKEN.
"""

import argparse
import base64
import json
import os
import sys
import urllib.error
import urllib.parse
import urllib.request

import ci_retry

SERVER = os.environ.get("CI_FORGE_URL") or "https://git.openrac.dev"
REPO = os.environ.get("CI_REPO") or "OpenRAC/OpenRAC"


class ForgeError(Exception):
    pass


def request(method, path, body=None, ok_missing=False):
    """The JSON answer of one API call (None for 404 with OK_MISSING, or an empty answer)."""
    url = f"{SERVER.rstrip('/')}/api/v1/{path}"
    headers = {}
    token = os.environ.get("FORGEJO_REPO_TOKEN")
    if token:
        headers["Authorization"] = f"token {token}"
    data = None
    if body is not None:
        data = json.dumps(body).encode()
        headers["Content-Type"] = "application/json"
    call = urllib.request.Request(url, data=data, method=method, headers=headers)

    def attempt():
        with urllib.request.urlopen(call, timeout=600) as answer:
            return answer.read()

    try:
        text = ci_retry.call(f"{method} {path}", attempt, idempotent=method != "POST")
    except urllib.error.HTTPError as error:
        if error.code == 404 and ok_missing:
            return None
        detail = error.read().decode(errors="replace")[:300]
        raise ForgeError(f"{method} {path}: HTTP {error.code} {detail}") from None
    return json.loads(text) if text.strip() else None


def repo_path(*parts):
    return "/".join([f"repos/{REPO}", *(urllib.parse.quote(str(part), safe="") for part in parts)])


def signed_git(arguments):
    """git with the token in an HTTP header, never in a URL or the config."""
    token = os.environ.get("FORGEJO_REPO_TOKEN")
    if not token:
        return ci_retry.git(["git", *arguments])
    header = "Authorization: Basic " + base64.b64encode(f"ci:{token}".encode()).decode()
    return ci_retry.git(["git", "-c", f"http.extraHeader={header}", *arguments])


def repo_url():
    return f"{SERVER.rstrip('/')}/{REPO}.git"


def tag_move(args):
    """Force TAG to SHA. Forgejo has no ref API that moves a tag, so this pushes it."""
    if signed_git(["push", "--force", repo_url(), f"{args.sha}:refs/tags/{args.tag}"]) != 0:
        raise ForgeError(f"could not move {args.tag}")


def mirror_sync():
    try:
        request("POST", repo_path("push_mirrors-sync"))
        print("asked Forgejo to run the push mirrors")
    except ForgeError as error:
        print(f"forge.py: the push mirrors were not started ({error}); they run on their own timer",
              file=sys.stderr)


def open_pull(base, head):
    """The open pull request from HEAD (a branch of this repository) to BASE, or None.
    Forgejo's pulls/BASE/HEAD gives the oldest one, often closed, so this lists the open ones."""
    page = 1
    while True:
        pulls = request("GET", repo_path("pulls") + f"?state=open&limit=50&page={page}") or []
        for pull in pulls:
            head_repo = (pull["head"].get("repo") or {}).get("full_name") or ""
            same_repo = head_repo.lower() == REPO.lower()
            if pull["base"]["ref"] == base and pull["head"]["ref"] == head and same_repo:
                return pull
        if len(pulls) < 50:
            return None
        page += 1


def pr_find(args):
    found = open_pull(args.base, args.head)
    if found:
        print(found["number"])


def pr_open(args):
    found = open_pull(args.base, args.head)
    if found:
        request("PATCH", repo_path("pulls", found["number"]), body={"title": args.title, "body": args.body or ""})
        print(found["number"])
        return
    made = request("POST", repo_path("pulls"), body={
        "head": args.head, "base": args.base, "title": args.title, "body": args.body or ""})
    print(made["number"])


def pr_merge(args):
    request("POST", repo_path("pulls", args.number, "merge"), body={"Do": args.style})


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    commands = parser.add_subparsers(dest="command", required=True)
    git = commands.add_parser("git")
    git.add_argument("arguments", nargs=argparse.REMAINDER)
    move = commands.add_parser("tag-move")
    move.add_argument("tag")
    move.add_argument("sha")
    commands.add_parser("mirror-sync")
    opened = commands.add_parser("pr-open")
    opened.add_argument("head")
    opened.add_argument("base")
    opened.add_argument("title")
    opened.add_argument("--body")
    found = commands.add_parser("pr-find")
    found.add_argument("head")
    found.add_argument("base")
    merge = commands.add_parser("pr-merge")
    merge.add_argument("number")
    merge.add_argument("--style", default="fast-forward-only")
    args = parser.parse_args()
    try:
        if args.command == "git":
            return signed_git(args.arguments)
        elif args.command == "tag-move":
            tag_move(args)
        elif args.command == "mirror-sync":
            mirror_sync()
        elif args.command == "pr-open":
            pr_open(args)
        elif args.command == "pr-find":
            pr_find(args)
        elif args.command == "pr-merge":
            pr_merge(args)
    except ForgeError as error:
        print(f"forge.py: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
