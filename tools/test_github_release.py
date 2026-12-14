# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""github_release.py against a small fake of GitHub's API: drafts, uploads, downloads, channels."""

import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import urllib.parse

TOOL = Path(__file__).with_name("github_release.py")


class FakeGitHub:
    """Releases, assets and tags in memory, as GitHub's REST API answers them."""

    def __init__(self):
        self.releases, self.assets, self.tags, self.next_id = [], {}, {}, 1
        self.race = None
        self.not_installed = False
        self.lag = 0
        self.busy = 0
        self.server = ThreadingHTTPServer(("127.0.0.1", 0), self.handler())
        self.url = f"http://127.0.0.1:{self.server.server_port}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def new_id(self):
        self.next_id += 1
        return self.next_id

    def release_json(self, release):
        return {**release, "assets": [self.asset_json(a) for a in self.assets.values() if a["release"] == release["id"]],
                "upload_url": f"{self.url}/uploads/{release['id']}{{?name,label}}"}

    def asset_json(self, asset):
        return {"id": asset["id"], "name": asset["name"], "url": f"{self.url}/assets/{asset['id']}",
                "size": len(asset["data"]), "state": "uploaded",
                "digest": f"sha256:{hashlib.sha256(asset['data']).hexdigest()}"}

    def release(self, number):
        return next(r for r in self.releases if r["id"] == number)

    def by_tag(self, tag):
        return [r for r in self.releases if r["tag_name"] == tag]

    def names(self, release):
        return sorted(a["name"] for a in self.assets.values() if a["release"] == release["id"])

    def handler(self):
        fake = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def answer(self, code, body=None, headers=None):
                data = json.dumps(body).encode() if body is not None else b""
                self.send_response(code)
                for key, value in (headers or {}).items():
                    self.send_header(key, value)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

            def body(self):
                return self.rfile.read(int(self.headers.get("Content-Length") or 0))

            def do_GET(self):
                url = urllib.parse.urlparse(self.path)
                parts = url.path.strip("/").split("/")
                if url.path.endswith("/installation"):
                    return self.answer(404) if fake.not_installed else self.answer(200, {"id": 7})
                if url.path == "/app":
                    return self.answer(200, {"id": 1, "slug": "openrac-bot"})
                if url.path == "/app/installations":
                    return self.answer(200, [{"account": {"login": "someone"}, "repository_selection": "selected"}])
                if fake.busy:  # a server that fails now and then
                    fake.busy -= 1
                    return self.answer(502)
                if parts[-1] == "releases":
                    shown = fake.releases
                    if fake.lag:  # GitHub's list is a moment behind a new release.
                        fake.lag -= 1
                        shown = shown[:-1]
                    return self.answer(200, [fake.release_json(r) for r in reversed(shown)])
                if parts[-2:] == ["releases", "latest"]:
                    shown = [r for r in fake.releases if not r["draft"] and not r["prerelease"]]
                    return self.answer(200, fake.release_json(shown[-1])) if shown else self.answer(404)
                if parts[-2] == "releases":
                    return self.answer(200, fake.release_json(fake.release(int(parts[-1]))))
                if parts[-1] == "assets" and parts[-3] == "releases":
                    return self.answer(200, fake.release_json(fake.release(int(parts[-2])))["assets"])
                if parts[:1] == ["assets"]:
                    asset = fake.assets[int(parts[1])]
                    if "Authorization" in self.headers and self.headers["Accept"] == "application/octet-stream":
                        return self.answer(302, headers={"Location": f"{fake.url}/storage/{asset['id']}"})
                    return self.answer(400)
                if parts[:1] == ["storage"]:
                    if "Authorization" in self.headers:
                        return self.answer(400)  # GitHub's storage refuses a second sign-in.
                    data = fake.assets[int(parts[1])]["data"]
                    self.send_response(200)
                    self.send_header("Content-Length", str(len(data)))
                    self.end_headers()
                    return self.wfile.write(data)
                if "git/ref/tags" in url.path:
                    sha = fake.tags.get(parts[-1])
                    return self.answer(200, {"object": {"type": "commit", "sha": sha}}) if sha else self.answer(404)
                self.answer(404)

            def do_POST(self):
                url = urllib.parse.urlparse(self.path)
                parts = url.path.strip("/").split("/")
                if url.path.endswith("access_tokens"):
                    return self.answer(201, {"token": "t"})
                if parts[-1] == "releases":
                    body = json.loads(self.body())
                    if fake.race == body["tag_name"]:
                        fake.race = None
                        fake.releases.append({"id": fake.new_id(), "tag_name": body["tag_name"], "body": "",
                                              "name": "the other build's", "draft": True, "prerelease": False})
                    release = {"id": fake.new_id(), "tag_name": body["tag_name"], "name": body.get("name"),
                               "body": body.get("body", ""), "draft": body.get("draft", False),
                               "prerelease": body.get("prerelease", False)}
                    fake.releases.append(release)
                    return self.answer(201, fake.release_json(release))
                if parts[:1] == ["uploads"]:
                    name = urllib.parse.parse_qs(url.query)["name"][0]
                    release = int(parts[1])
                    if any(a["name"] == name and a["release"] == release for a in fake.assets.values()):
                        return self.answer(422)
                    asset = {"id": fake.new_id(), "name": name, "release": release, "data": self.body()}
                    fake.assets[asset["id"]] = asset
                    return self.answer(201, fake.asset_json(asset))
                self.answer(404)

            def do_PATCH(self):
                parts = urllib.parse.urlparse(self.path).path.strip("/").split("/")
                body = json.loads(self.body())
                if parts[-2] == "assets":
                    fake.assets[int(parts[-1])]["name"] = body["name"]
                    return self.answer(200, {})
                release = next(r for r in fake.releases if r["id"] == int(parts[-1]))
                release.update({k: v for k, v in body.items() if k in ("draft", "prerelease", "name", "tag_name", "body")})
                self.answer(200, fake.release_json(release))

            def do_DELETE(self):
                parts = urllib.parse.urlparse(self.path).path.strip("/").split("/")
                if parts[-2] == "assets":
                    del fake.assets[int(parts[-1])]
                else:
                    fake.releases = [r for r in fake.releases if r["id"] != int(parts[-1])]
                    fake.assets = {i: a for i, a in fake.assets.items() if a["release"] != int(parts[-1])}
                self.answer(204)

        return Handler


@unittest.skipUnless(shutil.which("openssl"), "needs openssl")
class TestGitHubRelease(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        key = Path(cls.dir.name) / "app.pem"
        subprocess.run(["openssl", "genrsa", "-out", str(key), "2048"], check=True, capture_output=True)
        cls.key = key.read_text()

    @classmethod
    def tearDownClass(cls):
        cls.dir.cleanup()

    def setUp(self):
        self.github = FakeGitHub()
        self.addCleanup(self.github.server.server_close)
        self.addCleanup(self.github.server.shutdown)

    def run_tool(self, *args):
        env = {**os.environ, "GITHUB_API_URL": self.github.url, "GITHUB_APP_ID": "1", "GITHUB_APP_KEY": self.key,
               "GITHUB_RELEASE_SETTLE": "0.01", "CI_RETRY_WAIT": "0.01"}
        return subprocess.run([sys.executable, str(TOOL), *args], env=env, capture_output=True, text=True)

    def file(self, name, text):
        path = Path(self.dir.name) / name
        path.write_text(text)
        return str(path)

    def test_a_release_from_draft_to_published(self):
        self.assertEqual(self.run_tool("state", "launcher-v1.0.0").stdout.strip(), "none")
        self.assertEqual(self.run_tool("draft", "launcher-v1.0.0").returncode, 0)
        self.assertEqual(self.run_tool("draft", "launcher-v1.0.0").returncode, 0)
        self.assertEqual(len(self.github.releases), 1, "a second draft call makes no second draft")
        self.assertEqual(self.run_tool("upload", "launcher-v1.0.0", self.file("a.deb", "one")).returncode, 0)
        # A re-run replaces its file.
        self.assertEqual(self.run_tool("upload", "launcher-v1.0.0", self.file("a.deb", "two")).returncode, 0)
        self.assertEqual(self.run_tool("assets", "launcher-v1.0.0").stdout.split(), ["a.deb"])
        dest = Path(self.dir.name) / "got"
        self.assertEqual(self.run_tool("file", "launcher-v1.0.0", "a.deb", str(dest)).returncode, 0)
        self.assertEqual(dest.read_text(), "two")
        self.assertEqual(self.run_tool("file", "launcher-v1.0.0", "none", str(dest)).returncode, 3)
        self.run_tool("upload", "launcher-v1.0.0", self.file("a.deb.sig", "sig"))
        got = Path(self.dir.name) / "many"
        got.mkdir()
        self.assertEqual(self.run_tool("files", "launcher-v1.0.0", str(got), "a.deb", "a.deb.sig").returncode, 0)
        self.assertEqual([(f.name, f.read_text()) for f in sorted(got.iterdir())], [("a.deb", "two"), ("a.deb.sig", "sig")])
        self.assertEqual(self.run_tool("files", "launcher-v1.0.0", str(got), "a.deb", "none").returncode, 3)
        self.assertEqual(self.run_tool("state", "launcher-v1.0.0").stdout.strip(), "draft")
        self.assertEqual(self.run_tool("publish", "launcher-v1.0.0", "--latest").returncode, 0)
        self.assertEqual(self.run_tool("state", "launcher-v1.0.0").stdout.strip(), "published")
        late = self.run_tool("upload", "launcher-v1.0.0", self.file("a.deb", "three"))
        self.assertNotEqual(late.returncode, 0, "a published release keeps its files")
        self.run_tool("file", "launcher-v1.0.0", "a.deb", str(dest))
        self.assertEqual(dest.read_text(), "two")

    def test_two_builds_drafting_at_once_keep_one_draft(self):
        # Another build makes its draft between this build's look and its own: the oldest stays.
        self.github.race = "launcher-v2.0.0"
        self.assertEqual(self.run_tool("draft", "launcher-v2.0.0").returncode, 0)
        self.assertEqual([r["name"] for r in self.github.releases], ["the other build's"])

    def test_a_new_draft_listed_late_is_still_used(self):
        self.github.lag = 2
        result = self.stage("linux", ["a.AppImage"])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(len(self.github.by_tag("launcher-staging")), 1)
        self.assertEqual(self.github.names(self.staging()), ["a.AppImage"])

    def test_a_busy_github_is_asked_again(self):
        self.github.busy = 2
        result = self.stage("linux", ["a.AppImage"])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("HTTP 502; again in", result.stderr)
        self.assertEqual(self.github.names(self.staging()), ["a.AppImage"])

    def test_a_channel_gets_its_manifest_and_title(self):
        manifest = self.file("latest.json", '{"version": "1.0.1-dev.5"}')
        self.assertEqual(self.run_tool("channel", "launcher-dev-develop", manifest, "--title", "v1.0.1-dev.5 (develop)").returncode, 0)
        self.assertEqual(self.run_tool("channel", "launcher-dev-develop", manifest, "--title", "v1.0.1-dev.6 (develop)").returncode, 0)
        release = self.github.releases[0]
        self.assertTrue(release["prerelease"])
        self.assertEqual(release["name"], "v1.0.1-dev.6 (develop)")
        self.assertEqual(self.run_tool("assets", "launcher-dev-develop").stdout.split(), ["latest.json"])

    # The dev release's staging (stage, staged, promote).
    SHA = "a" * 40
    SYSTEMS = "android,linux,macos,windows"

    def stage(self, system, names, version="1.2.1-dev.100", sha=SHA, tag="launcher-staging", text=None):
        files = [self.file(name, text or f"{system} {version} {name}") for name in names]
        return self.run_tool("stage", tag, system, sha, version, *files)

    def stage_all(self, version="1.2.1-dev.100", sha=SHA):
        number = version.rpartition(".")[2]
        for system, names in (("android", [f"OpenRAC.Launcher_{version}_android-arm64.apk"]),
                              ("linux", ["OpenRAC.Launcher_1.2.1_amd64.AppImage", f"OpenRAC.Launcher-1.2.1-{number}.x86_64.rpm"]),
                              ("macos", ["OpenRAC.Launcher_1.2.1_universal.dmg"]),
                              ("windows", ["OpenRAC.Launcher_1.2.1_x64-setup.exe"])):
            result = self.stage(system, names, version, sha)
            self.assertEqual(result.returncode, 0, result.stderr)

    def staging(self, tag="launcher-staging"):
        (release,) = self.github.by_tag(tag)
        return release

    def promote(self, version="1.2.1-dev.100", sha=SHA):
        manifest = self.file("latest.json", json.dumps({"version": version}))
        self.assertEqual(self.run_tool("upload", "launcher-staging", manifest).returncode, 0)
        return self.run_tool("promote", "launcher-staging", "launcher-dev-develop", sha, "--systems", self.SYSTEMS,
                             "--title", f"v{version} (develop)")

    def old_channel(self, version="1.2.1-dev.50", prerelease=True):
        """A published channel release with a file and a latest.json, as the last publish left it."""
        release = {"id": self.github.new_id(), "tag_name": "launcher-dev-develop", "name": "old",
                   "body": "", "draft": False, "prerelease": prerelease}
        self.github.releases.insert(0, release)
        for name, data in (("old.exe", b"x"), ("latest.json", json.dumps({"version": version}).encode())):
            asset = {"id": self.github.new_id(), "name": name, "release": release["id"], "data": data}
            self.github.assets[asset["id"]] = asset
        return release

    def test_staging_to_published_and_the_next_run(self):
        self.stage_all()
        staged = self.run_tool("staged", "launcher-staging", self.SHA, "--systems", self.SYSTEMS)
        self.assertEqual(staged.stdout.strip(), "1.2.1-dev.100", staged.stderr)
        files = self.github.names(self.staging())
        old = self.old_channel()
        result = self.promote()
        self.assertEqual(result.returncode, 0, result.stderr)
        (release,) = self.github.by_tag("launcher-dev-develop")
        self.assertNotEqual(release["id"], old["id"], "the old channel release went")
        self.assertNotIn("old.exe", [a["name"] for a in self.github.assets.values()])
        self.assertFalse(release["draft"])
        self.assertTrue(release["prerelease"])
        self.assertEqual(release["name"], "v1.2.1-dev.100 (develop)")
        self.assertEqual(self.github.names(release), sorted(files + ["latest.json"]))
        self.assertEqual(self.github.by_tag("launcher-staging"), [])
        self.assertTrue(self.github.by_tag("launcher-staging.meta")[0]["draft"])
        # The next run makes a new staging draft and never touches the published release.
        kept = {i: a["data"] for i, a in self.github.assets.items() if a["release"] == release["id"]}
        self.stage_all("1.2.1-dev.200", "b" * 40)
        self.assertEqual({i: a["data"] for i, a in self.github.assets.items() if a["release"] == release["id"]}, kept)
        self.assertIn("OpenRAC.Launcher-1.2.1-200.x86_64.rpm", self.github.names(self.staging()))
        stale = self.run_tool("staged", "launcher-staging", self.SHA, "--systems", self.SYSTEMS)
        self.assertNotEqual(stale.returncode, 0, "the old commit's lists do not count for the new draft")

    def test_a_new_run_replaces_only_its_own_systems_files(self):
        self.stage_all()
        android = [n for n in self.github.names(self.staging()) if "android" in n]
        self.assertEqual(self.stage("linux", ["OpenRAC.Launcher_1.2.1_amd64.AppImage", "OpenRAC.Launcher-1.2.1-150.x86_64.rpm"],
                                    "1.2.1-dev.150", "c" * 40).returncode, 0)
        names = self.github.names(self.staging())
        self.assertNotIn("OpenRAC.Launcher-1.2.1-100.x86_64.rpm", names, "the old build's rpm goes")
        self.assertIn("OpenRAC.Launcher-1.2.1-150.x86_64.rpm", names)
        self.assertEqual([n for n in names if "android" in n], android, "another system's files stay")
        # Half a run: staged names the systems still on the old commit, and publishes nothing.
        staged = self.run_tool("staged", "launcher-staging", "c" * 40, "--systems", self.SYSTEMS)
        self.assertNotEqual(staged.returncode, 0)
        self.assertIn("android was built from aaaaaaaaa", staged.stderr)

    def test_an_older_build_does_not_go_over_a_newer(self):
        self.assertEqual(self.stage("linux", ["a.AppImage"], "1.2.1-dev.300").returncode, 0)
        before = dict(self.github.assets)
        result = self.stage("linux", ["a.AppImage"], "1.2.1-dev.299", text="older")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("not going back", result.stderr)
        self.assertEqual(self.github.assets, before)

    def test_another_systems_file_is_never_replaced(self):
        self.assertEqual(self.stage("linux", ["same.tar"]).returncode, 0)
        before = dict(self.github.assets)
        result = self.stage("windows", ["same.tar"])
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("same.tar (linux)", result.stderr)
        self.assertEqual(self.github.assets, before)

    def test_a_file_from_elsewhere_stops_the_publish_and_stays(self):
        self.stage_all()
        self.assertEqual(self.run_tool("upload", "launcher-staging", self.file("by-hand.zip", "x")).returncode, 0)
        self.stage_all()  # a run again does not delete it either
        self.assertIn("by-hand.zip", self.github.names(self.staging()))
        result = self.promote()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("by-hand.zip is not from this commit's builds", result.stderr)
        self.assertTrue(self.staging()["draft"])

    def test_a_broken_or_missing_file_stops_the_publish(self):
        self.stage_all()
        asset = next(a for a in self.github.assets.values() if a["name"].endswith(".dmg"))
        asset["data"] = b"cut"
        result = self.promote()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(".dmg is not whole", result.stderr)
        del self.github.assets[asset["id"]]
        result = self.promote()
        self.assertIn(".dmg is missing", result.stderr)
        self.assertTrue(self.staging()["draft"])

    def test_a_missing_system_or_wrong_manifest_stops_the_publish(self):
        for system, names in (("android", ["a.apk"]), ("linux", ["a.AppImage"]), ("macos", ["a.dmg"])):
            self.assertEqual(self.stage(system, names).returncode, 0)
        result = self.promote()
        self.assertIn("no files from windows", result.stderr)
        self.assertEqual(self.stage("windows", ["a.exe"]).returncode, 0)
        result = self.promote(version="1.2.1-dev.101")
        self.assertIn("latest.json is not 1.2.1-dev.100's", result.stderr)
        self.assertTrue(self.staging()["draft"])

    def test_a_draft_of_the_channel_is_left_for_a_person(self):
        self.stage_all()
        self.assertEqual(self.run_tool("draft", "launcher-dev-develop").returncode, 0)
        result = self.promote()
        self.assertIn("delete it by hand", result.stderr)
        self.assertTrue(self.staging()["draft"])
        self.assertEqual(len(self.github.by_tag("launcher-dev-develop")), 1)

    def test_the_old_channel_release_goes_only_when_safe(self):
        self.stage_all()
        cases = (("1.2.1-dev.100", True, "not older than 1.2.1-dev.100"),  # the same build
                 ("1.2.1-dev.300", True, "not older than"),  # a newer build
                 ("1.2.1", True, "not a dev build"),
                 ("1.2.1-dev.50", False, "not the channel's published prerelease"))  # a stable one
        for version, prerelease, error in cases:
            old = self.old_channel(version, prerelease)
            result = self.promote()
            self.assertNotEqual(result.returncode, 0, version)
            self.assertIn(error, result.stderr)
            self.assertIn(old, self.github.releases, "it stays")
            self.assertTrue(self.staging()["draft"])
            self.github.releases.remove(old)
        # Only a channel's tag, never a version's.
        result = self.run_tool("promote", "launcher-staging", "launcher-dev-1.2.1-dev.100", self.SHA,
                               "--systems", self.SYSTEMS)
        self.assertIn("is not a channel's tag", result.stderr)
        result = self.run_tool("promote", "launcher-staging", "launcher-v1.2.1", self.SHA, "--systems", self.SYSTEMS)
        self.assertIn("is not a channel's tag", result.stderr)
        # No channel release yet: the draft just becomes it.
        self.assertEqual(self.promote().returncode, 0)
        self.assertEqual(len(self.github.by_tag("launcher-dev-develop")), 1)

    def test_a_published_release_is_never_staged_on(self):
        self.github.releases.append({"id": self.github.new_id(), "tag_name": "launcher-staging", "name": "x",
                                     "body": "", "draft": False, "prerelease": True})
        result = self.stage("linux", ["a.AppImage"])
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("is published", result.stderr)
        self.assertEqual(self.github.assets, {})

    def test_delete_only_from_a_draft_or_a_channels_manifest(self):
        sys.path.insert(0, str(TOOL.parent))
        import github_release
        self.addCleanup(sys.path.remove, str(TOOL.parent))
        self.assertEqual(self.run_tool("draft", "launcher-v3.0.0").returncode, 0)
        self.assertEqual(self.run_tool("upload", "launcher-v3.0.0", self.file("a.deb", "one")).returncode, 0)
        self.assertEqual(self.run_tool("upload", "launcher-v3.0.0", self.file("latest.json", "{}")).returncode, 0)
        self.assertEqual(self.run_tool("publish", "launcher-v3.0.0", "--latest").returncode, 0)
        release = self.github.release_json(self.github.by_tag("launcher-v3.0.0")[0])
        deb, manifest = min(release["assets"], key=lambda a: a["name"]), release["assets"][-1]
        github_release.API = self.github.url
        with self.assertRaisesRegex(github_release.GitHubError, "is published"):
            github_release.remove(release, deb, "test", "t")
        self.assertIn("a.deb", self.github.names(release))
        with self.assertRaisesRegex(github_release.GitHubError, "is published"):
            github_release.remove(release, manifest, "test", "t")
        self.assertTrue(github_release.remove(release, manifest, "test", "t", channel=True), "a channel's latest.json may go")
        self.assertFalse(github_release.remove(release, manifest, "test", "t", channel=True), "a file gone already is left")
        self.github.releases[-1]["draft"] = True
        with self.assertRaisesRegex(github_release.GitHubError, "that file is a.deb now"):
            github_release.remove(release, {**deb, "name": "other.deb"}, "test", "t")
        self.assertIn("a.deb", self.github.names(release))

    def test_branch_staging_is_its_own(self):
        self.stage_all()
        self.assertEqual(self.stage("linux", ["a.AppImage"], tag="launcher-staging-branch-feat-x").returncode, 0)
        self.assertEqual(self.run_tool("staged", "launcher-staging", self.SHA, "--systems", self.SYSTEMS).returncode, 0)

    def test_wait_tag(self):
        self.github.tags["sdk-v1.0.0"] = "abc"
        self.assertEqual(self.run_tool("wait-tag", "sdk-v1.0.0", "abc").returncode, 0)
        late = self.run_tool("wait-tag", "sdk-v1.0.0", "def", "--minutes", "0")
        self.assertEqual(late.returncode, 1)
        self.assertIn("push mirror", late.stderr)

    def test_a_key_pasted_on_one_line_still_signs(self):
        sys.path.insert(0, str(TOOL.parent))
        self.addCleanup(sys.path.remove, str(TOOL.parent))
        import base64
        import github_release
        for key in (self.key, self.key.replace("\n", "\r\n"), self.key.replace("\n", "\\n"),
                    self.key.replace("\n", " "), base64.b64encode(self.key.encode()).decode()):
            self.assertEqual(github_release.app_jwt("1", key).count("."), 2)
        with self.assertRaisesRegex(github_release.GitHubError, "no BEGIN line"):
            github_release.app_jwt("1", "not a key")
        with self.assertRaisesRegex(github_release.GitHubError, "openssl could not sign"):
            github_release.app_jwt("1", "-----BEGIN PRIVATE KEY-----\nQUJD\n-----END PRIVATE KEY-----")

    def test_an_app_not_installed_says_where_it_is(self):
        self.github.not_installed = True
        result = self.run_tool("state", "x")
        self.assertEqual(result.returncode, 1)
        self.assertIn("openrac-bot (id 1) is not installed on OpenRAC/OpenRAC; it is installed on: someone (selected", result.stderr)

    def test_no_app_no_call(self):
        env = {k: v for k, v in os.environ.items() if not k.startswith("GITHUB_APP")}
        result = subprocess.run([sys.executable, str(TOOL), "state", "x"], env={**env, "GITHUB_API_URL": self.github.url},
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 1)
        self.assertIn("github_app_id", result.stderr)


if __name__ == "__main__":
    unittest.main()
