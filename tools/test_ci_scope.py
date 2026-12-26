# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Check the conservative pull request build gate."""

from pathlib import Path
import subprocess
import io
import unittest
from unittest.mock import patch

from ci_scope import carried, decomp_games, main, plan, programs, pushed_paths


PROGRAMS = {"rac1-pal": False, "rac1-ntsc": False, "rac1-pal1": True, "rac2-ntsc": False,
            "rac2-pal": True, "rac3-ntsc": False}
SHARED = ["common", "rac1-ntsc", "rac1-pal", "rac2-ntsc", "rac3-ntsc"]


class PlanTest(unittest.TestCase):
    def check(self, paths, **expected):
        result = plan(paths, PROGRAMS)
        for key, value in expected.items():
            self.assertEqual(result[key], value, (paths, key))

    def test_a_push_or_an_unclear_diff_runs_everything(self):
        self.check(None, launcher=True, pages=True, port=True, enhanced=True,
                   port_parts=["common", *sorted(PROGRAMS)])
        for paths in ([".crow/port-linux.yaml"], ["tools/ci_scope.py", "README.md"]):
            # Every check but the games' builds, which only a dev release or a manual run makes.
            self.check(paths, launcher=True, pages=True, port=True, enhanced=True, port_parts=["common"])

    def test_documentation_runs_no_build(self):
        self.check(["docs/SOURCES.md"], docs_only=True, launcher=False, port=False, port_parts=[])
        self.check(["README.md"], docs_only=False, launcher=False, port=False, port_parts=[])

    def test_markdown_anywhere_runs_no_build(self):
        for path in ("docs/CODING_CONVENTIONS.md", "port/polaris/enhanced/lighting/README.md",
                     "sdk/docs/hooks.md", "launcher/release-notes/1.0.0.md", "extractor/MODDING.md"):
            self.check([path], launcher=False, pages=False, port=False, enhanced=False,
                       port_parts=[])

    def test_a_removed_page_checks_as_before(self):
        # The launcher's test wants every page actions.json links to exist.
        result = plan(["extractor/MODDING.md"], PROGRAMS, removed={"extractor/MODDING.md"})
        self.assertTrue(result["launcher"])
        result = plan(["port/polaris/core/README.md"], PROGRAMS, removed={"port/polaris/core/README.md"})
        self.assertEqual(result["port_parts"], ["common"])

    def test_the_launcher_alone_skips_the_port(self):
        self.check(["launcher/src/App.svelte"], launcher=True, pages=True, port=False,
                   enhanced=False, port_parts=[])
        self.check(["launcher/core/src/lib.rs"], launcher=True, pages=True, port_parts=[])

    def test_a_games_own_folder_or_decomp_builds_nothing_until_the_night(self):
        for path in ("port/game/rac2-ntsc/host/x.c", "port/game/rac1-pal1/libraries.tsv",
                     "port/game/rac1/host/hand.c", "games/rac2/src/x.c"):
            self.check([path], port=False, enhanced=False, port_parts=[])
        self.check(["games/rac2/game.json"], launcher=True, port=False, port_parts=[])

    def test_shared_code_builds_the_shared_part(self):
        for path in ("port/polaris/core/frame.cpp", "port/game/common/main.cpp", "tools/build_port.py",
                     "extractor/mobys.py", "port/runtime/guest.cpp"):
            self.check([path], port=True, enhanced=True, port_parts=["common"])

    def test_a_game_folder_the_shared_tests_compile_also_runs_them(self):
        result = plan(["port/game/rac1-pal/host/destinations.c"], PROGRAMS, {"rac1-pal"})
        self.assertEqual(result["port_parts"], ["common"])
        self.assertTrue(result["enhanced"])

    def test_files_the_other_side_reads(self):
        # The port's build reads the launcher's icons and version; the launcher reads the port's
        # bindings and differences; the native env test reads DEBUGGING.md.
        self.check(["launcher/src-tauri/tauri.conf.json"], launcher=True, port=True, port_parts=["common"])
        self.check(["port/platform/bindings.cpp"], launcher=True, pages=True, port_parts=["common"])
        self.check(["port/game/rac2-ntsc/differences.json"], launcher=True, pages=True, port_parts=[])
        self.check(["docs/port/DEBUGGING.md"], docs_only=False, launcher=False, port=True,
                   port_parts=["common"])
        self.check(["games/rac1/game.json"], launcher=True, pages=True)

    def test_a_full_run_builds_every_program(self):
        known = programs(Path(__file__).resolve().parents[1])
        self.assertTrue({"rac2-ntsc", "rac2-pal", "rac2-ntsc2", "rac1-pal1", "rac3-pal"}
                        <= set(plan(None, known)["port_parts"]))

    def test_the_shared_game_folders_are_found_in_the_checkout(self):
        from pathlib import Path
        from ci_scope import shared_game_dirs
        self.assertIn("rac1-pal", shared_game_dirs(Path(__file__).resolve().parent.parent))


class WindowsAndLauncherTest(unittest.TestCase):
    def test_windows_builds_with_everything(self):
        self.assertFalse(plan(["port/polaris/core/frame.cpp"], PROGRAMS)["windows"])
        self.assertTrue(plan(["port/polaris/core/frame.cpp"], PROGRAMS)["enhanced"])
        self.assertTrue(plan(None, PROGRAMS)["windows"])

    def test_up_your_arsenal_builds_on_windows_when_it_changes(self):
        self.assertEqual(plan(None, PROGRAMS)["windows_parts"], ["rac1-pal", "rac2-pal", "rac3-pal", "rac3-ntsc"])
        for path in ("port/game/rac3-pal/host/mp_net.c", "port/game/rac3-ntsc/tables/x.tsv",
                     "port/game/rac3/parity.tsv", "games/rac3/decomp"):
            result = plan([path], PROGRAMS)
            self.assertEqual(result["windows_parts"], ["rac3-pal", "rac3-ntsc"], path)
            self.assertTrue(result["windows"], path)
        for path in ("port/game/rac3-pal/README.md", "port/game/rac1-pal/host/x.c", "port/game/common/lib/x.c",
                     "port/polaris/core/frame.cpp", "docs/port/HDR.md", "launcher/src/App.svelte"):
            result = plan([path], PROGRAMS)
            self.assertEqual(result["windows_parts"], [], path)
            self.assertFalse(result["windows"], path)

    def test_going_commando_builds_on_windows_when_it_changes(self):
        for path in ("port/game/rac2-pal/host/x.c", "port/game/rac2-ntsc2/libraries.tsv", "games/rac2/decomp"):
            self.assertEqual(plan([path], PROGRAMS)["windows_parts"], ["rac2-pal"], path)
        # What every game's Windows build reads builds them all.
        for path in ("port/trespasser/translator/mips/asmc.py", "port/cmake/Games.cmake", "tools/build_port.py",
                     "tools/openrac_common/proc.py", ".crow/scripts/lib.sh", ".crow/port-windows.yaml"):
            self.assertEqual(plan([path], PROGRAMS)["windows_parts"], ["rac2-pal", "rac3-pal", "rac3-ntsc"], path)

    def test_the_launcher_on_windows_runs_with_everything(self):
        self.assertEqual(plan(["launcher/core/src/lib.rs"], PROGRAMS)["launcher_systems"], ["Linux"])
        self.assertEqual(plan(None, PROGRAMS)["launcher_systems"], ["Linux", "Windows"])
        self.assertEqual(plan(["port/polaris/core/frame.cpp"], PROGRAMS)["launcher_systems"], [])
        self.assertTrue(plan(["tools/bundle_standalone.py"], PROGRAMS)["launcher"])

    def test_everything_builds_every_part(self):
        result = plan(None, PROGRAMS)
        self.assertEqual(result["port_parts"], ["common", *sorted(PROGRAMS)])
        self.assertTrue(result["windows"] and result["enhanced"])

    def test_the_checkouts_releases(self):
        found = carried(Path(__file__).resolve().parents[1])
        self.assertTrue({"rac2-pal", "rac2-ntsc2", "rac1-pal1", "rac1-jp"} <= found)
        self.assertNotIn("rac2-ntsc", found)

    def test_the_command_line(self):
        with patch("sys.stdout", new_callable=io.StringIO) as out:
            self.assertEqual(main([]), 0)
        self.assertIn('windows_parts=["rac1-pal", "rac2-pal", "rac3-pal", "rac3-ntsc"]', out.getvalue())
        with patch("ci_scope.subprocess.check_output", return_value=b"docs/x.md\0") as git, \
                patch("sys.stdout", new_callable=io.StringIO) as out:
            self.assertEqual(main(["--since", "base"]), 0)
            self.assertIn("base", git.call_args.args[0])
        self.assertIn("docs_only=true", out.getvalue())
        with patch("ci_scope.subprocess.check_output", return_value=b"games/rac2/x.c\0"), \
                patch("sys.stdout", new_callable=io.StringIO) as out:
            main(["decomp-games", "--since", "base"])
        self.assertEqual(out.getvalue(), 'games=["rac2"]\n')

    def test_decomp_tool_checks_follow_their_game(self):
        self.assertEqual(decomp_games(None), ["rac1", "rac2", "rac4", "rac5", "rac6"])
        self.assertEqual(decomp_games(["games/rac2/decomp-patches/0001-x.patch", "port/a.cpp"]), ["rac2"])
        self.assertEqual(decomp_games(["launcher/src/App.svelte"]), [])
        self.assertEqual(decomp_games([".crow/lint-repo.yaml"]), ["rac1", "rac2", "rac4", "rac5", "rac6"])


class SdkTest(unittest.TestCase):
    def test_sdk_checks_when_a_change_touches_it(self):
        self.assertTrue(plan(None, PROGRAMS)["sdk"])
        for path in ("sdk/include/openrac/openrac_mod.h", "docs/port/MODS.md", ".crow/sdk-build.yaml",
                     "port/game/common/mod_api/x.cpp", "port/game/rac2/host/play.c", ".crow/scripts/ci.sh"):
            self.assertTrue(plan([path], PROGRAMS)["sdk"], path)
        for path in ("port/polaris/core/frame.cpp", "launcher/src/App.svelte", "docs/port/HDR.md"):
            self.assertFalse(plan([path], PROGRAMS)["sdk"], path)


class PushedPathsTest(unittest.TestCase):
    def test_a_push_is_scoped_by_its_diff(self):
        with patch("ci_scope.subprocess.check_output", return_value=b"port/a.cpp\0docs/x.md\0") as output:
            self.assertEqual(pushed_paths("before"), ["port/a.cpp", "docs/x.md"])
            self.assertIn("before", output.call_args.args[0])
        with patch("ci_scope.subprocess.check_output", side_effect=subprocess.CalledProcessError(1, "git")):
            self.assertIsNone(pushed_paths("before"))
        with patch("ci_scope.subprocess.check_output", return_value=b""):
            self.assertIsNone(pushed_paths("before"))
