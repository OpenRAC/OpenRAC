# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""forge_release.py against a small fake of Forgejo's API: drafts, staging, versions, channels."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import urllib.parse

TOOL = Path(__file__).with_name("forge_release.py")
PREFIX = ["api", "v1", "repos", "OpenRAC", "OpenRAC"]


class FakeForgejo:
    """Releases, assets and tags in memory, as Forgejo's API answers them."""

    def __init__(self):
        self.releases, self.assets, self.tags, self.next_id = [], {}, {}, 1
        # Tags made by POST tags: Forgejo keeps a row for them that a release of that name clashes with.
        self.bare = set()
        self.busy = 0
        self.server = ThreadingHTTPServer(("127.0.0.1", 0), self.handler())
        self.url = f"http://127.0.0.1:{self.server.server_port}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def new_id(self):
        self.next_id += 1
        return self.next_id

    def asset_json(self, asset):
        return {"id": asset["id"], "name": asset["name"], "size": len(asset["data"]),
                "browser_download_url": f"{self.url}/attachments/{asset['id']}"}

    def release_json(self, release):
        return {**release, "assets": [self.asset_json(a) for a in self.assets.values() if a["release"] == release["id"]]}

    def release(self, number):
        return next((r for r in self.releases if r["id"] == number), None)

    def by_tag(self, tag):
        return [r for r in self.releases if r["tag_name"] == tag]

    def names(self, release):
        return sorted(a["name"] for a in self.assets.values() if a["release"] == release["id"])

    def add(self, tag, body="", files=(), draft=False, sha="f" * 40):
        """A release as an earlier run left it."""
        release = {"id": self.new_id(), "tag_name": tag, "name": tag, "body": body, "draft": draft, "prerelease": True}
        self.releases.append(release)
        if not draft:
            self.tags.setdefault(tag, sha)
        for name, data in files:
            asset = {"id": self.new_id(), "name": name, "release": release["id"], "data": data}
            self.assets[asset["id"]] = asset
        return release

    def handler(self):
        fake = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def answer(self, code, body=None, data=None):
                data = json.dumps(body).encode() if body is not None else (data or b"")
                self.send_response(code)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

            def body(self):
                return self.rfile.read(int(self.headers.get("Content-Length") or 0))

            def route(self):
                url = urllib.parse.urlparse(self.path)
                parts = [urllib.parse.unquote(p) for p in url.path.strip("/").split("/")]
                if parts[:5] == PREFIX:
                    return parts[5:], urllib.parse.parse_qs(url.query)
                return parts, None

            def do_GET(self):
                parts, query = self.route()
                if fake.busy:  # a server that fails now and then
                    fake.busy -= 1
                    return self.answer(502)
                if parts[:1] == ["attachments"]:
                    return self.answer(200, data=fake.assets[int(parts[1])]["data"])
                if parts == ["releases"]:
                    limit, page = int(query["limit"][0]), int(query["page"][0])
                    shown = list(reversed(fake.releases))[(page - 1) * limit:page * limit]
                    return self.answer(200, [fake.release_json(r) for r in shown])
                if parts[0] == "releases":
                    release = fake.release(int(parts[1]))
                    if release is None:
                        return self.answer(404)
                    if len(parts) == 3:
                        return self.answer(200, fake.release_json(release)["assets"])
                    return self.answer(200, fake.release_json(release))
                if parts[0] == "tags" and parts[1] in fake.tags:
                    return self.answer(200, {"name": parts[1], "commit": {"sha": fake.tags[parts[1]]}})
                self.answer(404)

            def do_POST(self):
                parts, query = self.route()
                if parts == ["releases"]:
                    body = json.loads(self.body())
                    release = {"id": fake.new_id(), "tag_name": body["tag_name"], "name": body.get("name"),
                               "body": body.get("body", ""), "draft": body.get("draft", False),
                               "prerelease": body.get("prerelease", False)}
                    if not release["draft"]:
                        fake.tags.setdefault(release["tag_name"], body.get("target_commitish", "default-branch"))
                    # Forgejo turns a bare tag's row into the release.
                    fake.bare.discard(release["tag_name"])
                    fake.releases.append(release)
                    return self.answer(201, fake.release_json(release))
                if parts[0] == "releases" and parts[2] == "assets":
                    name = query["name"][0]
                    release = int(parts[1])
                    if any(a["name"] == name and a["release"] == release for a in fake.assets.values()):
                        return self.answer(422)
                    asset = {"id": fake.new_id(), "name": name, "release": release, "data": self.body()}
                    fake.assets[asset["id"]] = asset
                    return self.answer(201, fake.asset_json(asset))
                if parts == ["tags"]:
                    body = json.loads(self.body())
                    if body["tag_name"] in fake.tags:
                        return self.answer(409)
                    fake.tags[body["tag_name"]] = body["target"]
                    fake.bare.add(body["tag_name"])
                    return self.answer(201, {"name": body["tag_name"]})
                self.answer(404)

            def do_PATCH(self):
                parts, _ = self.route()
                body = json.loads(self.body())
                if len(parts) == 4:
                    fake.assets[int(parts[3])]["name"] = body["name"]
                    return self.answer(201, {})
                release = fake.release(int(parts[1]))
                if body.get("tag_name", release["tag_name"]) in fake.bare:
                    return self.answer(500, {"message": "unique constraint violation"})
                release.update({k: v for k, v in body.items() if k in ("draft", "prerelease", "name", "tag_name", "body")})
                if not release["draft"]:
                    fake.tags.setdefault(release["tag_name"], body.get("target_commitish", "default-branch"))
                self.answer(200, fake.release_json(release))

            def do_DELETE(self):
                parts, _ = self.route()
                if len(parts) == 4:
                    del fake.assets[int(parts[3])]
                elif parts[0] == "tags":
                    del fake.tags[parts[1]]
                    fake.bare.discard(parts[1])
                else:
                    # Forgejo keeps a deleted release's tag.
                    fake.releases = [r for r in fake.releases if r["id"] != int(parts[1])]
                    fake.assets = {i: a for i, a in fake.assets.items() if a["release"] != int(parts[1])}
                self.answer(204)

        return Handler


class TestForgeRelease(unittest.TestCase):
    SHA = "a" * 40
    SYSTEMS = "android,linux,macos,windows"

    def setUp(self):
        self.forge = FakeForgejo()
        self.addCleanup(self.forge.server.server_close)
        self.addCleanup(self.forge.server.shutdown)
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)

    def run_tool(self, *args):
        env = {**os.environ, "CI_FORGE_URL": self.forge.url, "FORGEJO_REPO_TOKEN": "t",
               "FORGE_RELEASE_SETTLE": "0", "CI_RETRY_WAIT": "0.01"}
        env.pop("FORGE_RELEASE_REPO", None)
        return subprocess.run([sys.executable, str(TOOL), *args], env=env, capture_output=True, text=True)

    def ok(self, *args):
        result = self.run_tool(*args)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout

    def file(self, name, text):
        path = Path(self.dir.name) / name
        path.write_text(text)
        return str(path)

    def manifest(self, version, tag):
        url = f"{self.forge.url}/OpenRAC/OpenRAC/releases/download/{tag}/a.exe"
        return json.dumps({"version": version, "platforms": {"windows-x86_64-nsis": {"url": url, "signature": "s"}}})

    def version(self, version, channel="launcher-dev-develop"):
        """A published version's release of CHANNEL, as promote leaves it."""
        tag = f"launcher-dev-{version}" if "-dev." in version else f"launcher-v{version}"
        return self.forge.add(tag, f"Build.\n\nChannel: {channel}",
                              [("a.exe", b"x"), ("latest.json", self.manifest(version, tag).encode())])

    def channel_names(self, channel="launcher-dev-develop"):
        (release,) = self.forge.by_tag(channel)
        asset = next(a for a in self.forge.assets.values() if a["release"] == release["id"])
        return json.loads(asset["data"])["version"]

    def test_a_release_from_draft_to_published(self):
        self.assertEqual(self.ok("state", "launcher-v1.0.0").strip(), "none")
        self.ok("draft", "launcher-v1.0.0")
        self.ok("draft", "launcher-v1.0.0")
        self.assertEqual(len(self.forge.releases), 1, "a second draft call makes no second draft")
        self.ok("upload", "launcher-v1.0.0", self.file("a.deb", "one"))
        self.ok("upload", "launcher-v1.0.0", self.file("a.deb", "two"))
        self.assertEqual(self.ok("assets", "launcher-v1.0.0").split(), ["a.deb"])
        dest = Path(self.dir.name) / "got"
        self.ok("file", "launcher-v1.0.0", "a.deb", str(dest))
        self.assertEqual(dest.read_text(), "two")
        self.assertEqual(self.run_tool("file", "launcher-v1.0.0", "none", str(dest)).returncode, 3)
        self.ok("upload", "launcher-v1.0.0", self.file("a.deb.sig", "sig"))
        got = Path(self.dir.name) / "many"
        got.mkdir()
        self.ok("files", "launcher-v1.0.0", str(got), "a.deb", "a.deb.sig")
        self.assertEqual([(f.name, f.read_text()) for f in sorted(got.iterdir())], [("a.deb", "two"), ("a.deb.sig", "sig")])
        notes = self.file("notes.md", "Notes.")
        self.ok("publish", "launcher-v1.0.0", "--sha", self.SHA, "--channel", "launcher-stable", "--title", "v1.0.0", "--notes-file", notes)
        self.assertEqual(self.ok("state", "launcher-v1.0.0").strip(), "published")
        self.assertEqual(self.forge.releases[0]["body"], "Notes.\n\nChannel: launcher-stable")
        self.assertFalse(self.forge.releases[0]["prerelease"])
        self.assertEqual(self.forge.tags["launcher-v1.0.0"], self.SHA)
        late = self.run_tool("upload", "launcher-v1.0.0", self.file("a.deb", "three"))
        self.assertNotEqual(late.returncode, 0, "a published release keeps its files")
        self.assertIn("is published", late.stderr)

    def test_a_tag_on_another_commit_stops(self):
        self.ok("draft", "launcher-v1.0.0", "--title", "v1.0.0")
        self.forge.tags["launcher-v1.0.0"] = "b" * 40
        result = self.run_tool("publish", "launcher-v1.0.0", "--sha", self.SHA)
        self.assertIn("is on bbbbbbbbb already", result.stderr)
        self.assertEqual(self.ok("state", "launcher-v1.0.0").strip(), "draft")

    def test_a_busy_forgejo_is_asked_again(self):
        self.forge.busy = 2
        self.assertEqual(self.ok("state", "x").strip(), "none")

    # The dev release (stage, staged, promote, channel).
    def stage(self, system, names, version="1.2.1-dev.100", sha=SHA, tag="launcher-staging"):
        files = [self.file(name, f"{system} {version} {name}") for name in names]
        return self.run_tool("stage", tag, system, sha, version, *files)

    def stage_all(self, version="1.2.1-dev.100", sha=SHA):
        for system, names in (("android", [f"OpenRAC.Launcher_{version}_android-arm64.apk"]),
                              ("linux", ["OpenRAC.Launcher_1.2.1_amd64.AppImage", "openrac-games-linux.tar.zst"]),
                              ("macos", ["OpenRAC.Launcher_1.2.1_universal.dmg"]),
                              ("windows", ["OpenRAC.Launcher_1.2.1_x64-setup.exe"])):
            result = self.stage(system, names, version, sha)
            self.assertEqual(result.returncode, 0, result.stderr)

    def promote(self, version="1.2.1-dev.100", sha=SHA, final=None, channel="launcher-dev-develop"):
        tag = final or f"launcher-dev-{version}"
        self.ok("upload", "launcher-staging", self.file("latest.json", self.manifest(version, tag)))
        return self.run_tool("promote", "launcher-staging", tag, sha, channel, "--systems", self.SYSTEMS)

    def test_staging_to_a_version_and_the_channel(self):
        self.stage_all()
        self.assertEqual(self.ok("staged", "launcher-staging", self.SHA, "--systems", self.SYSTEMS).strip(), "1.2.1-dev.100")
        result = self.promote()
        self.assertEqual(result.returncode, 0, result.stderr)
        (release,) = self.forge.by_tag("launcher-dev-1.2.1-dev.100")
        self.assertFalse(release["draft"])
        self.assertEqual(release["name"], "v1.2.1-dev.100")
        self.assertIn("Channel: launcher-dev-develop", release["body"])
        self.assertEqual(self.forge.tags["launcher-dev-1.2.1-dev.100"], self.SHA)
        self.assertIn("latest.json", self.forge.names(release))
        self.assertEqual(self.forge.by_tag("launcher-staging"), [])
        self.ok("channel", "launcher-dev-develop", "launcher-dev-1.2.1-dev.100", "--title", "v1.2.1-dev.100 (develop)")
        (channel,) = self.forge.by_tag("launcher-dev-develop")
        self.assertEqual(self.forge.names(channel), ["latest.json"])
        self.assertEqual(self.channel_names(), "1.2.1-dev.100")
        self.assertEqual(channel["name"], "v1.2.1-dev.100 (develop)")
        self.assertEqual(self.forge.tags["launcher-dev-develop"], self.SHA, "a new channel's tag is on the version's commit")
        # The next build: a new staging draft, the old version untouched, the channel's file swapped.
        kept = {i: a["data"] for i, a in self.forge.assets.items() if a["release"] == release["id"]}
        self.stage_all("1.2.1-dev.200", "b" * 40)
        self.assertEqual(self.promote("1.2.1-dev.200", "b" * 40).returncode, 0)
        self.assertEqual({i: a["data"] for i, a in self.forge.assets.items() if a["release"] == release["id"]}, kept)
        self.ok("channel", "launcher-dev-develop", "launcher-dev-1.2.1-dev.200", "--title", "v1.2.1-dev.200 (develop)")
        self.assertEqual(self.channel_names(), "1.2.1-dev.200")
        self.assertEqual(self.forge.names(self.forge.by_tag("launcher-dev-develop")[0]), ["latest.json"])
        # Going back is the same swap.
        self.ok("rollback", "launcher-dev-develop")
        self.assertEqual(self.channel_names(), "1.2.1-dev.100")
        self.assertEqual(self.forge.by_tag("launcher-dev-develop")[0]["name"], "v1.2.1-dev.100 (develop)")
        self.assertIn("no version before", self.run_tool("rollback", "launcher-dev-develop").stderr)

    def test_promote_after_a_run_that_stopped_after_tagging(self):
        self.stage_all()
        self.forge.tags["launcher-dev-1.2.1-dev.100"] = self.SHA
        self.forge.bare.add("launcher-dev-1.2.1-dev.100")
        result = self.promote()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(self.forge.by_tag("launcher-dev-1.2.1-dev.100")[0]["draft"])
        self.assertEqual(self.forge.tags["launcher-dev-1.2.1-dev.100"], self.SHA)

    def test_promote_refuses_what_is_not_ready(self):
        for system, names in (("android", ["a.apk"]), ("linux", ["a.AppImage"]), ("macos", ["a.dmg"])):
            self.assertEqual(self.stage(system, names).returncode, 0)
        self.assertIn("no files from windows", self.promote().stderr)
        self.assertEqual(self.stage("windows", ["a.exe"]).returncode, 0)
        self.assertIn("is not the tag of 1.2.1-dev.100", self.promote(final="launcher-dev-1.2.1-dev.101").stderr)
        self.assertIn("is not a channel's tag", self.promote(channel="launcher-dev-1.2.1-dev.1").stderr)
        self.forge.tags["launcher-dev-1.2.1-dev.100"] = "c" * 40
        self.assertIn("is on ccccccccc already", self.promote().stderr)
        self.assertTrue(self.forge.by_tag("launcher-staging")[0]["draft"], "the draft stays for a run again")
        asset = next(a for a in self.forge.assets.values() if a["name"] == "a.dmg")
        asset["data"] = b"cut"
        self.assertIn("a.dmg is not whole", self.promote().stderr)

    def test_a_new_run_replaces_only_its_own_systems_files(self):
        self.stage_all()
        (staging,) = self.forge.by_tag("launcher-staging")
        android = [n for n in self.forge.names(staging) if "android" in n]
        self.assertEqual(self.stage("linux", ["b.AppImage"], "1.2.1-dev.150", "c" * 40).returncode, 0)
        names = self.forge.names(staging)
        self.assertNotIn("OpenRAC.Launcher_1.2.1_amd64.AppImage", names, "the old build's file goes")
        self.assertIn("b.AppImage", names)
        self.assertEqual([n for n in names if "android" in n], android, "another system's files stay")
        self.assertIn("not going back", self.stage("linux", ["b.AppImage"], "1.2.1-dev.149").stderr)
        self.assertIn("(linux)", self.stage("windows", ["b.AppImage"]).stderr)

    def test_a_channel_takes_only_a_published_version(self):
        self.forge.add("launcher-dev-1.0.0-dev.1", "Channel: launcher-dev-develop", draft=True)
        result = self.run_tool("channel", "launcher-dev-develop", "launcher-dev-1.0.0-dev.1")
        self.assertIn("is not a published version's release", result.stderr)
        self.forge.add("launcher-dev-1.0.0-dev.2", "Channel: launcher-dev-develop",
                       [("latest.json", self.manifest("1.0.0-dev.3", "x").encode())])
        result = self.run_tool("channel", "launcher-dev-develop", "launcher-dev-1.0.0-dev.2")
        self.assertIn("latest.json is not 1.0.0-dev.2's", result.stderr)
        self.assertEqual(self.forge.by_tag("launcher-dev-develop"), [])

    def test_a_channel_never_goes_back_but_by_rollback(self):
        for version in ("1.2.0", "1.3.0"):
            self.version(version, channel="launcher-stable")
        self.ok("channel", "launcher-stable", "launcher-v1.3.0", "--title", "v1.3.0")
        result = self.run_tool("channel", "launcher-stable", "launcher-v1.2.0", "--title", "v1.2.0")
        self.assertIn("names 1.3.0, newer than 1.2.0", result.stderr)
        self.assertEqual(self.channel_names("launcher-stable"), "1.3.0")
        self.ok("channel", "launcher-stable", "launcher-v1.3.0", "--title", "v1.3.0")
        self.ok("rollback", "launcher-stable")
        self.assertEqual(self.channel_names("launcher-stable"), "1.2.0")
        self.assertEqual(self.forge.by_tag("launcher-stable")[0]["name"], "v1.2.0")

    def test_prune_keeps_the_newest_two_and_every_named_one(self):
        for number in (10, 20, 30, 40, 50):
            self.version(f"1.2.1-dev.{number}")
        self.version("1.2.1-dev.5", channel="launcher-dev-feature-x")
        self.ok("channel", "launcher-dev-develop", "launcher-dev-1.2.1-dev.40")
        # A stable draft is made from 20.
        self.forge.add("launcher-v1.3.0", "source abc 1.2.1-dev.20", draft=True)
        self.ok("prune", "launcher-dev-develop")
        left = sorted(r["tag_name"] for r in self.forge.releases)
        self.assertEqual(left, ["launcher-dev-1.2.1-dev.20", "launcher-dev-1.2.1-dev.40",
                                "launcher-dev-1.2.1-dev.5", "launcher-dev-1.2.1-dev.50", "launcher-dev-develop",
                                "launcher-v1.3.0"])
        self.assertIn("launcher-dev-1.2.1-dev.30", self.forge.tags, "the tag stays")
        # Stable versions: by version, not by date.
        for version in ("1.10.0", "1.9.0", "1.2.0"):
            self.version(version, channel="launcher-stable")
        self.ok("prune", "launcher-stable")
        self.assertEqual(sorted(r["tag_name"] for r in self.forge.releases if r["tag_name"].startswith("launcher-v1.")),
                         ["launcher-v1.10.0", "launcher-v1.3.0", "launcher-v1.9.0"])


if __name__ == "__main__":
    unittest.main()
