# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""menus.py's reading of the menu log and its verdicts (no game needed).

    python3 -m unittest discover -s port/tools/game_checks/rac3 -p test_menus.py
"""
import argparse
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
            self.assertEqual([s.mp["popup"] for s in local.steps if s.name in ("weapons", "advanced options")],
                             [0x28, 0x0D])
            self.assertTrue(routes["mp-pair-guest"].fixture)
            self.assertNotEqual(routes["mp-pair-host"].profile, routes["mp-pair-guest"].profile)
            for route in routes.values():
                menus.press_spec(route)
                if route.profile:
                    self.assertLessEqual(len(route.profile), 15)
            host = routes["mp-start"]
            self.assertEqual([s.mp["screen"] for s in host.steps if "screen" in s.mp][-3:],
                             [0x0C, 0x21, 0x21])
            self.assertTrue(any(s.mp.get("phase") == 2 and s.press == "start" for s in host.steps))
            join = routes["mp-join"]
            self.assertTrue(any(s.mp.get("focus") == 23 for s in join.steps))
            self.assertTrue(any(s.mp.get("popup") == 0x27 and s.same_ready for s in join.steps))
            picker = [s.mp for s in join.steps
                      if s.name in ("local player", "step choice", "undo choice", "close player")]
            self.assertEqual([(p["screen"], p["popup"], p["modal"]) for p in picker],
                             [(0x21, 0x22, 0)] * 3 + [(0x21, -1, 0)])
            self.assertEqual(picker[-1]["focus"], 15)

    def test_online_fixtures_and_paired_countdown(self):
        for version in menus.TICKS:
            routes = {r.name: menus.for_version(r, version) for r in menus.routes(version)}

            def frames(name):
                return {s.name: (at, check) for s, at, check in menus.press_spec(routes[name])[1]}

            host, guest = frames("mp-pair-host"), frames("mp-pair-guest")
            self.assertLess(host["host staging"][1], guest["search city"][0])
            self.assertLess(guest["join game"][1], host["deny premature START"][0])
            self.assertLess(host["deny premature START"][1], guest["ready"][0])
            self.assertLess(guest["open player during START"][1], host["start countdown"][0])
            self.assertLess(host["start countdown"][1], guest["guest match loaded"][1])
            split = routes["mp-split-join"]
            self.assertIn(":2000:4", menus.press_spec(split, 2)[0])
            self.assertEqual(split.steps[-1].mp["ready"], 2)
            for name in ("mp-custom", "mp-city-game"):
                self.assertTrue(routes[name].fixture)
                self.assertEqual(routes[name].steps[-1].mp["screen"], 0x10)
                self.assertEqual(routes[name].steps[-3].mp["popup"], 0x27)
            self.assertEqual(routes["mp-quit"].steps[-1].mp["screen"], 0x15)
            self.assertEqual(routes["mp-abort"].steps[-1].mp["screen"], 0x19)

    def test_every_fixture_route_names_what_the_walker_raises_for_it(self):
        routes = {r.name: r for r in menus.routes()}
        known = set(menus.HOOKS) | menus.SERVED | {"companion"}
        for name in ("mp-custom", "mp-news", "mp-split-host", "mp-split-join", "mp-players"):
            self.assertTrue(routes[name].fixture)
            self.assertTrue(routes[name].needs, name)
            self.assertLessEqual(set(routes[name].needs), known)
        self.assertEqual(set(routes["mp-custom"].needs), {"game", "ui"})
        self.assertEqual(routes["mp-players"].needs, ("buddies",))
        self.assertEqual(routes["mp-news"].needs, ("news",))
        # Only the host that stays listed is not raised by the walker: it is the walker's companion.
        host = menus.companion_route(menus.routes())
        self.assertEqual(host.name, menus.COMPANION)
        self.assertGreater(host.steps[-1].wait, 10 ** 5)
        self.assertEqual(host.steps[-1].mp["players"], 1)
        rules = menus.RULES_UI["screens"][0]["items"]
        self.assertIn({"kind": "button", "label": "RULES", "action": "open:rules"}, rules)
        self.assertEqual(menus.RULES_UI["screens"][1]["id"], "rules")

    def test_the_hooks_reach_the_game_only_for_the_routes_that_need_them(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            seen = {}
            for name in ("mp-players", "mp-news", "mp-hub"):
                route = next(r for r in menus.routes() if r.name == name)
                with mock.patch.object(menus.subprocess, "run") as run:
                    run.return_value.returncode = 0
                    menus.run_route(route, root / "app", root, root, 100, server="localhost:7177",
                                    data_home=root / "home")
                seen[name] = run.call_args.kwargs["env"]
        self.assertIn("Rivet", seen["mp-players"]["OPENRAC_RAC3_MP_BUDDIES"])
        self.assertNotIn("OPENRAC_RAC3_MP_NEWS", seen["mp-players"])
        self.assertEqual(seen["mp-news"]["OPENRAC_RAC3_MP_NEWS"], "1")
        self.assertNotIn("OPENRAC_RAC3_MP_BUDDIES", seen["mp-news"])
        self.assertNotIn("OPENRAC_RAC3_MP_NEWS", seen["mp-hub"])
        self.assertEqual(seen["mp-hub"]["XDG_DATA_HOME"], str(root / "home"))

    def test_servers_of_one_walk_get_distinct_loopback_ports(self):
        ports = [menus.free_port_block() for _ in range(3)]
        self.assertEqual(len(set(ports)), 3)
        menus.PORTS_TAKEN.difference_update(ports)

    def test_a_server_jar_makes_the_fixture_routes_run_by_default(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            jar = root / "server.jar"
            jar.touch()
            ran = []

            def group(routes, key, args, extra, out):
                ran.append((key, [r.name for r in routes]))
                return [{"route": r.name, "steps": []} for r in routes]

            args = ["menus.py", "--exe", "app", "--data", temp, "--out", str(root / "out"), "--jobs", "2",
                    "--server-jar", str(jar)]
            with mock.patch("sys.argv", args), mock.patch.object(menus, "run_group", side_effect=group), \
                    mock.patch.object(menus, "run_route", side_effect=lambda r, *a, **k: {"route": r.name, "steps": []}), \
                    mock.patch.object(menus, "report", return_value=True), \
                    mock.patch.object(Path, "read_text", return_value=""), mock.patch("builtins.print"):
                self.assertEqual(menus.main(), 0)
        groups = dict(ran)
        for name in ("mp-custom", "mp-split-join", "mp-city-game"):
            self.assertEqual(groups[name], [name])
        self.assertIn("mp-split-host", groups["plain"])
        self.assertIn("mp-hub", groups["plain"])
        self.assertNotIn("mp-fixture-host", groups["plain"])
        self.assertNotIn("mp-pair-host", groups["plain"])

    def test_a_fixture_that_cannot_be_raised_fails_its_route_and_not_the_walk(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            args = argparse.Namespace(server_jar=root / "server.jar", java="java", version="pal", jobs=1,
                                      exe=root / "app", data=root, timeout=1)
            route = next(r for r in menus.routes() if r.name == "mp-split-host")
            results = menus.run_group([route], "plain", args, (), root)
            self.assertEqual(results[0]["route"], "mp-split-host")
            self.assertIn(".env.defaults", results[0]["steps"][0]["problems"][0])
            self.assertFalse(menus.report(results, root))

    def test_menu_markers_are_state_and_cannot_pass_as_text(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "menu.log"
            path.write_text("42\tscreen=0\t-1,-1|@mp screen=33 popup=39 focus=5 modal=0 ready=1"
                            "\t10,20|RULES\n43\t-1,-1|@mp map=50\n")
            frames = menus.read_log(path)
        self.assertEqual(frames[42]["texts"], [("10,20", "RULES")])
        self.assertEqual(frames[43]["texts"], [])
        state = frames[42]["state"]
        self.assertEqual(state["screen"], "0")
        step = menus.Step("rules", "circle", mp={"screen": 33, "popup": 39}, same_ready=True)
        self.assertFalse(menus.mp_problems(step, state, state))
        self.assertTrue(menus.mp_problems(step, dict(state, mp_popup="-1"), state))
        self.assertTrue(menus.mp_problems(step, dict(state, mp_ready="2"), state))
        self.assertTrue(menus.mp_problems(step, {}, {}))
        loaded = menus.Step("map", mp={"map": -1})
        self.assertFalse(menus.mp_problems(loaded, frames[43]["state"], {}))
        self.assertTrue(menus.mp_problems(loaded, state, {}))

    def test_online_is_explicit_and_local_and_the_runner_scrubs_other_inputs(self):
        for address in ("example.org:7177", "localhost:0", "127.0.0.1:65536", "127.0.0.1", "localhost:01:1"):
            with self.assertRaises(argparse.ArgumentTypeError):
                menus.local_server(address)
        with tempfile.TemporaryDirectory() as temp, mock.patch.dict(menus.os.environ, {
                "OPENRAC_SERVER": "outside:7177", "OPENRAC_PRESS2": "1:1:1",
                "OPENRAC_RAC3_MP_UI_MOCK": "24", "OPENRAC_RAC3_PROFILE": "unexpected"}):
            root = Path(temp).resolve()
            for name in ("mp-local", "mp-start"):
                route = next(r for r in menus.routes() if r.name == name)
                with mock.patch.object(menus.subprocess, "run") as run:
                    run.return_value.returncode = 0
                    menus.run_route(route, root / "app", root, root, 100, server="localhost:7177")
                env = run.call_args.kwargs["env"]
                self.assertNotIn("OPENRAC_RAC3_MP_UI_MOCK", env)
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
                        "--only", "multiplayer", "--asm-part", str(library)]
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
                self.assertEqual(Path(cmd[cmd.index("--controls") + 1]), root / version / "multiplayer" / "controls")


if __name__ == "__main__":
    unittest.main()
