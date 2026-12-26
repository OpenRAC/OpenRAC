# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""menus.py's reading of the menu log and its verdicts (no game needed).

    python3 -m unittest discover -s port/tools/game_checks/rac3 -p test_menus.py
"""
import argparse
import base64
import hashlib
import re
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import menus


class ReadLogTest(unittest.TestCase):
    def test_each_frame_has_its_state_and_its_texts_with_their_places(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "menu.log"
            path.write_text("120\tpage=main\trow=0\t40,80|NEW GAME\t40,96|OPTIONS\n"
                            "not a frame\n"
                            "150\tpage=options\n")
            log = menus.read_log(path)
            self.assertEqual(menus.read_log(Path(temp) / "missing.log"), {})
        self.assertEqual(log[120], {"state": {"page": "main", "row": "0"},
                                    "texts": [("40,80", "NEW GAME"), ("40,96", "OPTIONS")]})
        self.assertEqual(log[150], {"state": {"page": "options"}, "texts": []})
        self.assertEqual(sorted(log), [120, 150])


class MultiplayerTest(unittest.TestCase):
    def test_both_discs_keep_profiles_checks_and_independent_pad_schedules(self):
        for version in menus.TICKS:
            routes = {r.name: menus.for_version(r, version) for r in menus.routes(version)}
            local = routes["mp-local"]
            one, timeline = menus.press_spec(local)
            two, other = menus.press_spec(local, 2)
            self.assertEqual(timeline, other)
            self.assertEqual(local.profile, "")
            for step, at, check in timeline:
                if step.press:
                    entry = f"{at}:{menus.BUTTONS[step.press]:x}:{step.hold}"
                    self.assertIn(entry, (two if step.pad == 2 else one).split(","))
                    self.assertNotIn(entry, (one if step.pad == 2 else two).split(","))
                    self.assertGreater(check - at, step.hold)
            self.assertIn(":2000:4", two)
            self.assertIn(":1000:4", two)
            self.assertEqual([s.mp["locals"] for s in local.steps if s.press == "circle" and "locals" in s.mp],
                             [1, 2, 2])
            # Local play shows the port's CREATE GAME (4) and STAGING (6).
            self.assertEqual({s.mp["front"] for s in local.steps if "front" in s.mp}, {4, 6})
            for route in routes.values():
                menus.press_spec(route)
                if route.profile:
                    self.assertLessEqual(len(route.profile), 15)
            self.assertEqual(routes["mp-quit"].steps[-1].mp["screen"], 0x15)

    def test_the_way_online_logs_in_and_ends_at_the_online_menu(self):
        for version in menus.TICKS:
            online = [r for r in menus.routes(version) if r.profile]
            self.assertEqual([r.name for r in online], ["mp-hub", "mp-online"])
            self.assertEqual(online[0].steps[-1].name, "online play")
            self.assertEqual(online[0].steps[-1].mp, {"screen": 0x19, "popup": -1, "focus": 0})

    def test_the_walk_online_opens_every_screen_of_the_online_menu(self):
        """The numbers are the front end's own, and each screen is closed again."""
        contract = (Path(menus.__file__).resolve().parents[3] / "mpui/front/contract.h").read_text()
        listed = contract.split("enum openrac_front_screen_id {")[1].split("};")[0]
        number = {name: n for n, name in enumerate(re.findall(r"\bOPENRAC_FRONT_[A-Z_]+\b", listed))}
        opened = [s.mp["front"] for s in menus.front_screens() if s.press == "cross"]
        self.assertEqual(opened, [number[f"OPENRAC_FRONT_{name}"] for name in (
            "FIND", "CREATE", "LOBBY", "FRIENDS", "CLAN", "STATS", "SERVERS", "SETTINGS")])
        self.assertEqual(menus.front_screens()[-1].mp["front"], number["OPENRAC_FRONT_ONLINE"])

    def test_a_walkers_own_server_keeps_its_pins_out_of_the_players_data(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            route = next(r for r in menus.routes() if r.name == "mp-hub")
            with mock.patch.object(menus.subprocess, "run") as run:
                run.return_value.returncode = 0
                menus.run_route(route, root / "app", root, root, 100, server="localhost:7177",
                                data_home=root / "home")
            env = run.call_args.kwargs["env"]
            for name, folder in menus.own_data_home(root / "home").items():
                self.assertEqual(env[name], folder)

    def test_the_rules_of_a_walkers_server_are_accepted_by_the_games_own_file(self):
        def tlv(tag, *parts):
            body = b"".join(parts)
            return bytes([tag, len(body)]) + body

        spki = tlv(0x30, b"key")
        der = tlv(0x30, tlv(0x30, *[tlv(0x02, b"x")] * 5, spki), tlv(0x30))
        with tempfile.TemporaryDirectory() as temp:
            server = Path(temp) / "server"
            (server / "data/tls/server/public").mkdir(parents=True)
            (server / "data/tls/server/public/cert.pem").write_text(
                f"-----BEGIN CERTIFICATE-----\n{base64.b64encode(der).decode()}\n-----END CERTIFICATE-----\n")
            (server / ".env.defaults").write_text("# rules\nSERVER_RULES=Be kind.\nSERVER_PRIVACY=None.\n")
            menus.accept_rules(server, 7001, Path(temp) / "home")
            version, line = next((Path(temp) / "home").rglob("rac3-servers.txt")).read_text().splitlines()
        self.assertEqual(version, "1")
        self.assertEqual(line.split("\t"), [
            "127.0.0.1", "7001", "0", hashlib.sha256(spki).hexdigest(),
            hashlib.sha256(b"Be kind.\0None.").hexdigest(), "Menu walker"])

    def test_servers_of_one_walk_get_distinct_loopback_ports(self):
        ports = [menus.free_port_block() for _ in range(3)]
        self.assertEqual(len(set(ports)), 3)
        menus.PORTS_TAKEN.difference_update(ports)

    def test_a_server_jar_makes_the_online_route_run_by_default(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            jar = root / "server.jar"
            jar.touch()
            ran = {}

            def online(routes, args, extra, out):
                ran["online"] = [r.name for r in routes]
                return [{"route": r.name, "steps": []} for r in routes]

            def offline(route, *args, **kwargs):
                ran.setdefault("offline", []).append(route.name)
                return {"route": route.name, "steps": []}

            args = ["menus.py", "--exe", "app", "--data", temp, "--out", str(root / "out"), "--jobs", "2"]
            for given in ([], ["--server-jar", str(jar)]):
                ran.clear()
                with mock.patch("sys.argv", args + given), mock.patch.object(menus, "run_online", side_effect=online), \
                        mock.patch.object(menus, "run_route", side_effect=offline), \
                        mock.patch.object(menus, "report", return_value=True), \
                        mock.patch.object(Path, "read_text", return_value=""), mock.patch("builtins.print"):
                    self.assertEqual(menus.main(), 0)
                self.assertEqual(ran.get("online"), ["mp-hub", "mp-online"] if given else None)
                self.assertIn("mp-local", ran["offline"])
                self.assertNotIn("mp-hub", ran["offline"])
                self.assertNotIn("mp-results", ran["offline"])

    def test_a_server_that_cannot_be_raised_fails_its_route_and_not_the_walk(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            args = argparse.Namespace(server_jar=root / "server.jar", java="java", jobs=1, exe=root / "app",
                                      data=root, timeout=1, accept_rules=True)
            route = next(r for r in menus.routes() if r.name == "mp-hub")
            results = menus.run_online([route], args, (), root)
            self.assertEqual(results[0]["route"], "mp-hub")
            self.assertIn(".env.defaults", results[0]["steps"][0]["problems"][0])
            self.assertFalse(menus.report(results, root))

    def test_menu_markers_are_state_and_cannot_pass_as_text(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "menu.log"
            path.write_text("42\tscreen=0\t-1,-1|@mp screen=21 popup=40 focus=5 locals=1"
                            "\t10,20|RULES\n43\t-1,-1|@mp map=50\n")
            frames = menus.read_log(path)
        self.assertEqual(frames[42]["texts"], [("10,20", "RULES")])
        self.assertEqual(frames[43]["texts"], [])
        state = frames[42]["state"]
        self.assertEqual(state["screen"], "0")
        step = menus.Step("weapons", "cross", mp={"screen": 21, "popup": 40})
        self.assertFalse(menus.mp_problems(step, state))
        self.assertTrue(menus.mp_problems(step, dict(state, mp_popup="-1")))
        self.assertTrue(menus.mp_problems(step, {}))
        loaded = menus.Step("map", mp={"map": -1})
        self.assertFalse(menus.mp_problems(loaded, frames[43]["state"]))
        self.assertTrue(menus.mp_problems(loaded, state))

    def test_online_is_explicit_and_local_and_the_runner_scrubs_other_inputs(self):
        for address in ("example.org:7177", "localhost:0", "127.0.0.1:65536", "127.0.0.1", "localhost:01:1"):
            with self.assertRaises(argparse.ArgumentTypeError):
                menus.local_server(address)
        with tempfile.TemporaryDirectory() as temp, mock.patch.dict(menus.os.environ, {
                "OPENRAC_SERVER": "outside:7177", "OPENRAC_PRESS2": "1:1:1",
                "OPENRAC_RAC3_MP_SCREENS": "0", "OPENRAC_RAC3_PROFILE": "unexpected"}):
            root = Path(temp).resolve()
            for name in ("mp-local", "mp-hub"):
                route = next(r for r in menus.routes() if r.name == name)
                with mock.patch.object(menus.subprocess, "run") as run:
                    run.return_value.returncode = 0
                    menus.run_route(route, root / "app", root, root, 100, server="localhost:7177")
                env = run.call_args.kwargs["env"]
                self.assertEqual(env["OPENRAC_RAC3_MP_SCREENS"], "1")
                if name == "mp-local":
                    self.assertNotIn("OPENRAC_RAC3_PROFILE", env)
                    self.assertEqual(env["OPENRAC_SERVER"], "127.0.0.1:0")
                    self.assertIn(":2000:4", env["OPENRAC_PRESS2"])
                else:
                    self.assertNotIn("OPENRAC_PRESS2", env)
                    self.assertEqual(env["OPENRAC_SERVER"], "127.0.0.1:7177")
                    self.assertEqual(env["OPENRAC_RAC3_PROFILE"], route.profile)


class VerdictTest(unittest.TestCase):
    def test_a_dropped_fade_fails_even_when_the_menu_draws(self):
        placed = "frame recorder: command 0 Fill anchor 003f3090 at tag 5"
        dropped = "frame recorder: command 1 Fill anchor 005b3090 dropped: no tag reached"
        route = menus.Route("boot", [menus.Step("main", wait=1)], boot_wait=0)
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)

            def play(*args, stdout, **kwargs):
                (root / "boot/menu.log").write_text("1\tpage=main\t40,80|NEW GAME\n")
                print(message, file=stdout)
                return mock.Mock(returncode=0)

            for message, expected in [(placed, True), (placed + "\n" + dropped, False)]:
                with mock.patch.object(menus.subprocess, "run", side_effect=play):
                    result = menus.run_route(route, root / "game", root, root, 1)
                self.assertEqual(result["steps"][0]["problems"], [])
                self.assertEqual(menus.report([result], root), expected)

    def test_a_step_is_ok_without_problems_and_says_when_a_failure_is_known(self):
        self.assertEqual(menus.result({"problems": [], "known": ""}), "ok")
        self.assertEqual(menus.result({"problems": ["no change after up"], "known": ""}),
                         "FAIL: no change after up")
        self.assertEqual(menus.result({"problems": ["a", "b"], "known": "slow fade"}),
                         "FAIL (known, slow fade): a; b")

    def test_the_nearest_shot_is_the_one_at_the_frame_or_before_it(self):
        with tempfile.TemporaryDirectory() as temp:
            shots = Path(temp)
            (shots / "shot100.png").write_bytes(b"")
            self.assertEqual(menus.nearest_shot(shots, 105), shots / "shot100.png")
            self.assertEqual(menus.nearest_shot(shots, 100), shots / "shot100.png")
            self.assertIsNone(menus.nearest_shot(shots, 99))
            self.assertIsNone(menus.nearest_shot(shots, 100 + 2 * menus.SHOT_EVERY))


class InstalledMenusTest(unittest.TestCase):
    def test_packaged_game_uses_its_own_inputs_and_isolated_controls(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            library = root / "disc part.dll"
            library.touch()
            for version, mods in (("pal", False), ("ntsc", True)):
                args = ["menus.py", "--version", version, "--exe", "app", "--data", temp,
                        "--levels", str(root), "--out", str(root / version), "--jobs", "1",
                        "--only", "multiplayer", "--asm-part", str(library),
                        "--window-size", "1280x720", "--aspect", "16:9"]
                if mods:
                    args.extend(["--mods", str(root)])
                with mock.patch("sys.argv", args), mock.patch.object(menus.subprocess, "run") as run, \
                        mock.patch.object(menus, "report", return_value=True), \
                        mock.patch.object(Path, "read_text", return_value=""), mock.patch("builtins.print"):
                    run.return_value.returncode = 0
                    self.assertEqual(menus.main(), 0)
                cmd = run.call_args.args[0]
                self.assertEqual(cmd[cmd.index("--asm-part") + 1], str(library))
                self.assertEqual(cmd[cmd.index("--levels") + 1], str(root))
                self.assertEqual("--mods" in cmd, mods)
                self.assertEqual("--no-mods" in cmd, not mods)
                self.assertEqual(run.call_args.kwargs["env"]["OPENRAC_SERVER"], "127.0.0.1:0")
                settings = Path(cmd[cmd.index("--settings") + 1]).read_bytes().decode()
                self.assertEqual(settings, "window_size = 1280x720\naspect = 16:9\n")
                self.assertEqual(Path(cmd[cmd.index("--controls") + 1]), root / version / "multiplayer" / "controls")


if __name__ == "__main__":
    unittest.main()
