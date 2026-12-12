"""Output safety: new directories under assets/ or build/, published whole."""

import io
import json
import os
from pathlib import Path
import pickle
import sys
import tempfile
import unittest
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor
from unittest import mock

import extract
from extract import ROOT, output_path, publish, worker_pool
from formats import FormatError


class OutputTests(unittest.TestCase):
    def test_output_must_be_new_and_ignored(self):
        with self.assertRaises(FormatError):
            output_path(ROOT / "docs" / "extracted")
        with self.assertRaises(FormatError):
            output_path(ROOT / "assets" / ".." / "extracted")
        (ROOT / "build").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "build") as temp:
            with self.assertRaises(FormatError):
                output_path(Path(temp))
            escape = Path(temp) / "escape"
            escape.symlink_to(ROOT / "docs", target_is_directory=True)
            with self.assertRaises(FormatError):
                output_path(escape / "extracted")

    def test_publish_is_all_or_nothing(self):
        (ROOT / "build").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "build") as temp:
            dest = Path(temp) / "out"

            def fail(directory):
                (directory / "partial").write_text("x")
                raise FormatError("stop")

            with self.assertRaises(FormatError):
                publish(dest, fail)
            self.assertEqual(list(Path(temp).iterdir()), [])
            publish(dest, lambda directory: (directory / "done").write_text("x"))
            self.assertEqual([p.name for p in dest.iterdir()], ["done"])


class PortSelectionTests(unittest.TestCase):
    def test_deadlocked_always_exports_front_end_and_loading_scene_once(self):
        def write_level(iso, number, out, lod):
            directory = out / f"level_{number:02d}"
            directory.mkdir()
            (directory / "manifest.json").write_text(json.dumps({"level": number}), encoding="utf-8")
            return {"level": number, "mesh_instances": 0, "triangles": 0, "textures": 0}

        for requested, expected in (([1], [0, 1]), ([0, 1], [0, 1]), ([0], [0])):
            with (
                self.subTest(requested=requested),
                tempfile.TemporaryDirectory() as temp,
                mock.patch.object(extract, "worker_pool", side_effect=ThreadPoolExecutor),
                mock.patch.object(extract, "export_port_wad_level", side_effect=write_level) as export,
                mock.patch.object(
                    extract, "export_port_wad_loading",
                    side_effect=lambda iso, out, lod: write_level(iso, 97, out, lod),
                ) as loading,
                mock.patch.object(sys, "stdout", io.StringIO()),
                mock.patch.object(extract.progress_line, "say"),
            ):
                out = Path(temp)
                extract.port(Path("synthetic.iso"), {}, requested, 0, 1, out, "rac4")
                self.assertEqual([call.args[1] for call in export.call_args_list], expected)
                loading.assert_called_once_with(Path("synthetic.iso"), out, 0)
                manifests = sorted(out.glob("level_*/manifest.json"))
                self.assertEqual([json.loads(p.read_text(encoding="utf-8"))["level"] for p in manifests], [*expected, 97])


class PoolTests(unittest.TestCase):
    def test_jobs_leave_threads_free_unless_told(self):
        with mock.patch.dict(os.environ, {}, clear=False), mock.patch("os.cpu_count", return_value=8):
            os.environ.pop("OPENRAC_EXTRACT_JOBS", None)
            self.assertEqual(extract.default_jobs(), 6)
            for given, jobs in (("all", 8), ("3", 3), ("0", 6), ("many", 6)):
                os.environ["OPENRAC_EXTRACT_JOBS"] = given
                self.assertEqual(extract.default_jobs(), jobs, given)

    def test_level_exports_lower_their_priority(self):
        for command, lowered in (("port", True), ("survey", False)):
            args = [command, "missing.iso"] + (["build/out"] if command != "survey" else [])
            with mock.patch.object(sys, "argv", ["extract.py", *args]), \
                    mock.patch.object(extract.background, "lower_priority") as lower, \
                    mock.patch.object(extract, "Disc", side_effect=FileNotFoundError("missing.iso")), \
                    mock.patch.object(sys, "stderr", io.StringIO()), self.assertRaises(SystemExit):
                extract.main()
            self.assertEqual(lower.called, lowered, command)

    def test_processes_where_python_has_them(self):
        with worker_pool(2) as pool:
            self.assertIsInstance(pool, ProcessPoolExecutor)

    def test_ios_exports_without_child_processes(self):
        from concurrent.futures import ThreadPoolExecutor
        with mock.patch.object(sys, "platform", "ios"):
            with worker_pool(8) as pool:
                self.assertIsInstance(pool, ThreadPoolExecutor)
                self.assertEqual(pool.submit(sum, [1, 2, 3]).result(), 6)

    def test_processes_of_their_own_without_sem_open(self):
        # Android's CPython: building a process pool fails for want of sem_open.
        lacking = mock.Mock(side_effect=NotImplementedError("This platform lacks sem_open"))
        with mock.patch.object(extract, "ProcessPoolExecutor", lacking):
            with worker_pool(8) as pool:
                self.assertIsInstance(pool, extract.SubprocessPool)
                # Only the level exports run there.
                with self.assertRaises(RuntimeError):
                    pool.submit(sum, [1, 2]).result()

    def test_every_submitted_export_may_run_in_its_own_process(self):
        # Android uses SubprocessPool, which runs only WORKER_FUNCTIONS.
        import ast
        tree = ast.parse(Path(extract.__file__).read_text())
        submitted = {call.args[0].id for call in ast.walk(tree)
                     if isinstance(call, ast.Call) and isinstance(call.func, ast.Attribute)
                     and call.func.attr == "submit" and isinstance(call.func.value, ast.Name)
                     and call.func.value.id == "pool"}
        self.assertIn("export_port_wad_flight", submitted)
        self.assertEqual(submitted - set(extract.WORKER_FUNCTIONS), set())

    def test_a_worker_runs_one_export_and_pickles_its_result(self):
        stdin = io.TextIOWrapper(io.BytesIO(pickle.dumps(("export_port_title", ("disc.iso",), {"lod": 1}))))
        stdout = io.TextIOWrapper(io.BytesIO())

        def export(iso, lod):
            print("progress that must not reach the result")
            return {"level": 99, "iso": iso, "lod": lod}

        with mock.patch.object(extract, "export_port_title", export), mock.patch.object(sys, "stdin", stdin), \
                mock.patch.object(sys, "stdout", stdout), mock.patch.object(sys, "stderr", io.StringIO()):
            extract.worker()
        self.assertEqual(pickle.loads(stdout.buffer.getvalue()), {"level": 99, "iso": "disc.iso", "lod": 1})


if __name__ == "__main__":
    unittest.main()


class AdoptFlatExportTests(unittest.TestCase):
    """Levels extracted before each version had its own folder move into it, once."""

    def flat(self, root: Path, version: str) -> Path:
        parent = root / "port"
        for name in ("level_00", "level_99"):
            (parent / name).mkdir(parents=True)
            (parent / name / "manifest.json").write_text(json.dumps({"format": 3, "version": version}))
        (parent / "verified-3.json").write_text("{}")
        return parent

    def test_moves_the_same_versions_levels_and_stamps(self):
        from extract import adopt_flat_export
        with tempfile.TemporaryDirectory() as tmp:
            parent = self.flat(Path(tmp), "pal")
            self.assertTrue(adopt_flat_export(parent / "pal", "pal"))
            self.assertEqual(sorted(p.name for p in (parent / "pal").iterdir()),
                             ["level_00", "level_99", "verified-3.json"])
            self.assertEqual(sorted(p.name for p in parent.iterdir()), ["pal"])
            self.assertFalse(adopt_flat_export(parent / "pal", "pal"))  # once

    def test_leaves_another_versions_levels(self):
        from extract import adopt_flat_export
        with tempfile.TemporaryDirectory() as tmp:
            parent = self.flat(Path(tmp), "pal")
            self.assertFalse(adopt_flat_export(parent / "ntsc", "ntsc"))
            self.assertFalse((parent / "ntsc").exists())
            self.assertTrue((parent / "level_99").is_dir())

    def test_moves_godot_projects_and_packed_levels_of_pal_only(self):
        from extract import adopt_flat_export
        with tempfile.TemporaryDirectory() as tmp:
            levels = Path(tmp) / "levels"
            (levels / "level_00").mkdir(parents=True)
            (levels / "level_00" / "project.godot").write_text("edited")
            self.assertFalse(adopt_flat_export(levels / "ntsc", "ntsc", "godot"))
            self.assertTrue(adopt_flat_export(levels / "pal", "pal", "godot"))
            self.assertEqual((levels / "pal" / "level_00" / "project.godot").read_text(), "edited")
            packed = Path(tmp) / "packed"
            (packed / "level_03").mkdir(parents=True)
            (packed / "level_03" / "gameplay_pal.wad").write_bytes(b"x")
            (packed / "patches.tsv").write_text("")
            self.assertTrue(adopt_flat_export(packed / "pal", "pal", "packed"))
            self.assertEqual(sorted(p.name for p in (packed / "pal").iterdir()), ["level_03", "patches.tsv"])


class PortExportTests(unittest.TestCase):
    """The launcher exports the game's levels into its own data folder again and again."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.data = Path(self.temp.name)

    def tearDown(self):
        self.temp.cleanup()

    def test_port_twice_and_after_a_format_bump(self):
        dest = self.data / "port" / "pal"

        def export(fmt):
            def write(out: Path) -> None:
                (out / "level_00").mkdir()
                (out / "level_00" / "manifest.json").write_text(json.dumps({"format": fmt}))
            return write

        for fmt in (2, 3, 3):
            extract.ours(output_path(dest, True, replace=True), "port")
            publish(dest, export(fmt), True, replace=True)
            self.assertEqual(json.loads((dest / "level_00" / "manifest.json").read_text())["format"], fmt)

    def test_a_folder_that_is_not_an_export_is_refused(self):
        dest = self.data / "port"
        dest.mkdir()
        (dest / "notes.txt").write_text("mine")
        with self.assertRaisesRegex(FormatError, "choose another folder"):
            extract.ours(dest, "port")
        godot = self.data / "levels" / "level_00"
        godot.mkdir(parents=True)
        (godot / "project.godot").write_text("config_version=5\n")
        with self.assertRaisesRegex(FormatError, "OpenRAC Editor's level projects"):
            extract.ours(godot.parent, "port")


class LauncherStampTests(unittest.TestCase):
    def test_the_launcher_looks_for_the_stamp_each_game_writes(self):
        import re
        from port import levels_format
        actions = (ROOT / "launcher" / "actions.json").read_text(encoding="utf-8")
        stamps = set(re.findall(r"assets/port/(rac\d)/\w+/levels-(\d+)\.json", actions))
        self.assertTrue(stamps)
        for game, written in stamps:
            with self.subTest(game):
                self.assertEqual(int(written), levels_format(game))
