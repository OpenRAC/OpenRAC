# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""menus.py's reading of the menu log and its verdicts (no game needed).

    python3 -m unittest discover -s port/tools/game_checks/rac3 -p test_menus.py
"""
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
