# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""github_release.py against a small fake of GitHub's API: drafts, uploads, downloads, channels."""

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
        return {"id": asset["id"], "name": asset["name"], "url": f"{self.url}/assets/{asset['id']}"}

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
                    return self.answer(200, {"id": 7})
                if parts[-1] == "releases":
                    return self.answer(200, [fake.release_json(r) for r in reversed(fake.releases)])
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
                        fake.releases.append({"id": fake.new_id(), "tag_name": body["tag_name"],
                                              "name": "the other build's", "draft": True, "prerelease": False})
                    release = {"id": fake.new_id(), "tag_name": body["tag_name"], "name": body.get("name"),
                               "draft": body.get("draft", False), "prerelease": body.get("prerelease", False)}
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
                release.update({k: v for k, v in body.items() if k in ("draft", "prerelease", "name")})
                self.answer(200, fake.release_json(release))

            def do_DELETE(self):
                parts = urllib.parse.urlparse(self.path).path.strip("/").split("/")
                if parts[-2] == "assets":
                    del fake.assets[int(parts[-1])]
                else:
                    fake.releases = [r for r in fake.releases if r["id"] != int(parts[-1])]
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
        env = {**os.environ, "GITHUB_API_URL": self.github.url, "GITHUB_APP_ID": "1", "GITHUB_APP_KEY": self.key}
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

    def test_a_channel_gets_its_manifest_and_title(self):
        manifest = self.file("latest.json", '{"version": "1.0.1-dev.5"}')
        self.assertEqual(self.run_tool("channel", "launcher-dev-develop", manifest, "--title", "v1.0.1-dev.5 (develop)").returncode, 0)
        self.assertEqual(self.run_tool("channel", "launcher-dev-develop", manifest, "--title", "v1.0.1-dev.6 (develop)").returncode, 0)
        release = self.github.releases[0]
        self.assertTrue(release["prerelease"])
        self.assertEqual(release["name"], "v1.0.1-dev.6 (develop)")
        self.assertEqual(self.run_tool("assets", "launcher-dev-develop").stdout.split(), ["latest.json"])

    def test_wait_tag(self):
        self.github.tags["sdk-v1.0.0"] = "abc"
        self.assertEqual(self.run_tool("wait-tag", "sdk-v1.0.0", "abc").returncode, 0)
        late = self.run_tool("wait-tag", "sdk-v1.0.0", "def", "--minutes", "0")
        self.assertEqual(late.returncode, 1)
        self.assertIn("push mirror", late.stderr)

    def test_no_app_no_call(self):
        env = {k: v for k, v in os.environ.items() if not k.startswith("GITHUB_APP")}
        result = subprocess.run([sys.executable, str(TOOL), "state", "x"], env={**env, "GITHUB_API_URL": self.github.url},
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 1)
        self.assertIn("github_app_id", result.stderr)


if __name__ == "__main__":
    unittest.main()
