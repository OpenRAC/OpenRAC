# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""CI preparation isolation and a real metadata-only CMake restore: unittest discover -s tools."""

import copy
import contextlib
import glob
import importlib.util
import io
import ntpath
import os
from pathlib import Path
import posixpath
import re
import shutil
import subprocess
import tempfile
import tarfile
import unittest
from unittest import mock

import ci_cache


ROOT = Path(__file__).resolve().parents[1]


def cache_settings(step):
    """Compare action settings without a following step's explanatory comment."""
    return step.split("      with:\n")[1].split("    #")[0].rstrip()


@unittest.skipUnless(shutil.which("cmake") and shutil.which("ninja"), "CMake and Ninja required")
class DependencySourceRestore(unittest.TestCase):
    def test_restored_source_bypasses_fetch_and_missing_source_still_downloads(self):
        """Fresh configure can use a source-only cache with no FetchContent build state."""
        module = ROOT / "port/cmake/CiDependencySources.cmake"
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            build = root / "build"
            restored = build / "_deps/restored-src"
            restored.mkdir(parents=True)
            (restored / "CMakeLists.txt").write_text("add_library(restored INTERFACE)\n")
            payload = root / "CMakeLists.payload"
            payload.write_text("add_library(missing INTERFACE)\n")
            archive = root / "dependency.tar"
            with tarfile.open(archive, "w") as stream:
                stream.add(payload, arcname="CMakeLists.txt")
            (root / "CMakeLists.txt").write_text(f'''
cmake_minimum_required(VERSION 3.24)
project(SourceRestore NONE)
include("{module.as_posix()}")
include(FetchContent)
FetchContent_Declare(restored URL "{(root / 'unavailable.tar').as_posix()}")
FetchContent_Declare(missing URL "{archive.as_posix()}")
FetchContent_MakeAvailable(restored missing)
if(NOT TARGET restored OR NOT TARGET missing)
  message(FATAL_ERROR "Both cached and uncached sources are required")
endif()
''', encoding="utf-8")
            for _ in range(2):
                result = subprocess.run(
                    ["cmake", "-G", "Ninja", "-S", str(root), "-B", str(build)],
                    capture_output=True, text=True,
                )
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertFalse((build / "_deps/restored-subbuild").exists())
            self.assertTrue((build / "_deps/missing-src/CMakeLists.txt").is_file())
            cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
            self.assertNotIn("FETCHCONTENT_SOURCE_DIR_RESTORED:PATH=", cache)


def action_steps(name):
    """The steps of .github/actions/NAME/action.yml."""
    return re.split(r"(?m)^    - ", (ROOT / ".github/actions" / name / "action.yml").read_text())


def cache_paths(step, preset):
    """A cache step's path block, with the preset spelled as SAVE_PRESET does in both actions."""
    block = step.split("        path: |\n")[1].split("        key:")[0]
    return block.replace("${{ inputs.preset }}", preset).replace("${{ env.OPENRAC_PBC_PRESET }}", preset)


# Pull requests and tags never write; a merge queue hands its caches on to develop
# (.github/actions/cache-out).
WRITERS_ONLY = 'if [ "$EVENT" = pull_request ] || [ "$REF_TYPE" = tag ]'


def load_handoff():
    """The hand-off script as a module."""
    spec = importlib.util.spec_from_file_location("handoff", ROOT / ".github/actions/cache-out/handoff.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class CachePolicy(unittest.TestCase):
    def test_every_compiler_cache_restore_has_its_save(self):
        """Each job that restores the compiler cache ends with the step that may save it."""
        for name, count in (("checks.yml", 3), ("launcher.yml", 1), ("ios.yml", 1)):
            text = (ROOT / ".github/workflows" / name).read_text()
            self.assertEqual(count, len(re.findall(r"uses: ./.github/actions/compiler-cache\n", text)), name)
            self.assertEqual(count, text.count("uses: ./.github/actions/compiler-cache/save"), name)
            self.assertNotIn("uses: hendrikmuhs/ccache-action@", text, name)
        text = (ROOT / ".github/workflows/checks.yml").read_text()
        self.assertIn("CCACHE_COMPILERCHECK: content", text)
        self.assertEqual(text.count("uses: ./.github/actions/port-build-cache\n"),
                         text.count("uses: ./.github/actions/port-build-cache/save"))

    def test_compiler_cache_only_restores_and_its_save_needs_new_objects(self):
        """Pull requests and the merge queue never write; a push writes only what it compiled."""
        steps = action_steps("compiler-cache")
        text = "".join(steps)
        self.assertNotIn("uses: actions/cache@", text)
        setup = next(step for step in steps if "uses: hendrikmuhs/ccache-action@" in step)
        self.assertIn('save: "false"', setup)
        self.assertIn('restore: "false"', setup)
        # Archives restore before setup so cached ccache.conf cannot override current job limits.
        self.assertLess(text.index("uses: actions/cache/restore@"), text.index("uses: hendrikmuhs/ccache-action@"))
        key = "ccache-${{ inputs.key }}-success-${{ github.run_id }}-${{ github.run_attempt }}"
        self.assertEqual(2, text.count(key))
        prefixes = text.split("restore-keys: |\n")[1]
        self.assertLess(prefixes.index("inputs.key }}-success-"), prefixes.rindex("inputs.key }}-"))
        save = "".join(action_steps("compiler-cache/save"))
        self.assertIn(WRITERS_ONLY, save)
        self.assertIn("st_mtime > since", save)
        self.assertIn("openrac-ccache-mark", text)
        self.assertIn("key: ${{ env.OPENRAC_CCACHE_SAVE_KEY }}", save)
        self.assertIn("path: ${{ env.OPENRAC_CCACHE_SAVE_DIR }}", save)

    def test_every_queue_hand_off_saves_what_a_push_saves(self):
        """develop's queue hands on each cache under the key and paths a push saves it with."""
        for name in ("compiler-cache/save", "port-build-cache/save"):
            steps = action_steps(name)
            saves = [step for step in steps if "uses: actions/cache/save@" in step]
            outs = [step for step in steps if "uses: ./.github/actions/cache-out" in step]
            self.assertEqual(len(saves), len(outs), name)
            for save, out in zip(saves, outs):
                self.assertIn("github.event_name != 'merge_group'", save)
                self.assertIn("github.event_name == 'merge_group'", out)
                self.assertEqual(save.split("with:")[1].replace("continue-on-error: true", "").split(),
                                 out.split("with:")[1].split(), name)

    def test_workflow_hand_offs_match_their_restores(self):
        """checks.yml's own hand-offs use the key and paths its restore steps use."""
        text = (ROOT / ".github/workflows/checks.yml").read_text()
        for marker, restore_id in (("ms-playwright", "browser-cache"), ("openrac-enhanced-apt", "enhanced-apt"),
                                   ("shader_package/.cache", "shader-cache")):
            outs = [step for step in re.split(r"(?m)^      - ", text)
                    if "uses: ./.github/actions/cache-out" in step and marker in step]
            self.assertEqual(1, len(outs), marker)
            self.assertIn("github.event_name == 'merge_group'", outs[0])
            restore = next(step for step in re.split(r"(?m)^      - ", text)
                           if (f"id: {restore_id}\n" in step or step.startswith(f"id: {restore_id}\n"))
                           and "actions/cache/restore@" in step)
            path = re.search(r"path: (.+)", outs[0]).group(1)
            self.assertIn(f"path: {path}\n", restore, marker)
            key = re.search(r"key: (.+)", outs[0]).group(1)
            self.assertTrue(key in restore or f"steps.{restore_id}.outputs.cache-primary-key" in key, marker)

    def test_launcher_caches_are_restored_and_handed_on_like_a_push_saves_them(self):
        """launcher.yml restores its own caches; the end of the job saves each one on a branch and
        hands it on in a queue, under the restore's key and paths, and never writes in a queue."""
        text = (ROOT / ".github/workflows/launcher.yml").read_text()
        steps = re.split(r"(?m)^      - ", text)
        self.assertNotIn("uses: actions/cache@", text)
        self.assertNotIn("cache: gradle", text)
        for restore_id in ("port-cache", "apt-cache", "gradle-cache"):
            restore = next(step for step in steps if step.startswith(f"id: {restore_id}\n"))
            self.assertIn("uses: actions/cache/restore@", restore)
            outputs = f"steps.{restore_id}.outputs"
            saves = [step for step in steps if "actions/cache/save@" in step and outputs in step]
            outs = [step for step in steps if "uses: ./.github/actions/cache-out" in step and outputs in step]
            self.assertEqual(1, len(saves), restore_id)
            self.assertEqual(1, len(outs), restore_id)
            self.assertIn("github.event_name != 'merge_group'", saves[0])
            self.assertIn("github.ref_type != 'tag'", saves[0])
            self.assertIn("github.event_name == 'merge_group'", outs[0])
            for step in (saves[0], outs[0]):
                self.assertIn(f"key: ${{{{ {outputs}.cache-primary-key }}}}", step)
                path = step.split("path:")[1].split("key:")[0].strip()
                restore_path = restore.split("path:")[1].split("key:")[0].strip()
                self.assertTrue(path == restore_path or (path.startswith("*") and
                                                         restore_path.startswith("&" + path[1:])), restore_id)

    def test_every_queue_starts_the_hand_off_on_develop(self):
        """master's queue hands its caches on too: its runs start cache_handoff on develop, even
        after a failure, and cache-out packs on every system."""
        for name in ("checks.yml", "launcher.yml"):
            job = (ROOT / ".github/workflows" / name).read_text().split("\n  hand_off:\n")[1]
            self.assertIn("if: always() && github.event_name == 'merge_group'", job, name)
            self.assertIn("actions: write", job, name)
            self.assertIn('gh workflow run cache-handoff.yml --ref develop -f run="$GITHUB_RUN_ID"', job, name)
        out = (ROOT / ".github/actions/cache-out/action.yml").read_text()
        self.assertIn("if: github.event_name == 'merge_group'\n", out)
        self.assertNotIn("runner.os == 'Linux'", out)
        handoff = (ROOT / ".github/workflows/cache-handoff.yml").read_text()
        self.assertIn("workflow_dispatch:", handoff)
        self.assertIn("runs-on: ${{ matrix.runner }}", handoff)
        self.assertIn("handoff.py prune", handoff)

    def test_hand_off_saves_on_the_packing_system_and_keeps_one_copy(self):
        """An artifact is saved on its own system; a family keeps only its newest copy."""
        handoff = load_handoff()
        self.assertEqual("windows-latest", handoff.runner("cache-Windows-X64-ccache-x-1"))
        self.assertEqual("ubuntu-24.04-arm", handoff.runner("cache-Linux-ARM64-ccache-x-1"))
        self.assertEqual("macos-latest", handoff.runner("cache-macOS-ARM64-port-macos-habc"))
        self.assertEqual("ubuntu-26.04", handoff.runner("cache-ccache-checks-port-enhanced-success-1-1-abc"))
        self.assertEqual([{"artifact": "cache-Linux-X64-a", "runner": "ubuntu-26.04"}],
                         handoff.plan(["cache-Linux-X64-a", "cache-Linux-X64-a"]))
        family = handoff.family
        self.assertEqual("ccache-linux-game-success-", family("ccache-linux-game-success-47529331044-2"))
        self.assertNotEqual(family("ccache-checks-port-windows-success-1-1"),
                            family("ccache-checks-port-windows-rac3-ntsc-success-1-1"))
        self.assertEqual("port-linux-h", family("port-linux-h" + "0a" * 32))
        self.assertEqual("port-linux-arm64-h", family("port-linux-arm64-h" + "0a" * 32))
        self.assertEqual("hostgen-v2-v-release-Linux-X64-fp-", family("hostgen-v2-v-release-Linux-X64-fp-" + "1f" * 20))
        for exact in ("port-sources-v1-ubuntu-release-Linux-X64-" + "0a" * 32, "apt-linux-ubuntu-22.04-llvm19",
                      "mesa-ubuntu-release-X64-cpu-hash"):
            self.assertIsNone(family(exact), exact)
        caches = [
            {"id": 1, "key": "ccache-a-success-1-1", "created_at": "2026-12-01T00:00:00Z"},
            {"id": 2, "key": "ccache-a-success-2-1", "created_at": "2026-12-02T00:00:00Z"},
            {"id": 3, "key": "ccache-a-success-3-1", "created_at": "2026-12-03T00:00:00Z"},
            {"id": 4, "key": "ccache-a-b-success-1-1", "created_at": "2026-11-01T00:00:00Z"},
        ]
        self.assertEqual([1], handoff.older(caches, "ccache-a-success-2-1"))
        self.assertEqual([], handoff.older(caches, "ccache-a-success-9-1"))

    def test_installer_cargo_cache_is_handed_on(self):
        """The installers' Cargo cache uses a key of our own (rust-cache's cannot be handed on):
        restored by launcher-toolchain, saved or handed on by launcher-toolchain/save, same paths."""
        restore = next(step for step in action_steps("launcher-toolchain") if "id: cargo-handed-on" in step)
        rust_cache = next(step for step in action_steps("launcher-toolchain") if "Swatinem/rust-cache@" in step)
        self.assertIn("if: inputs.hand-on != 'true'", rust_cache)
        paths = restore.split("path: |\n")[1].split("        key:")[0].split()
        save = action_steps("launcher-toolchain/save")
        writes = [step for step in save if "actions/cache/save@" in step or "./.github/actions/cache-out" in step]
        self.assertEqual(2, len(writes))
        for step in writes:
            self.assertEqual(paths, step.split("path: |\n")[1].split("        key:")[0].split())
            self.assertIn("key: ${{ env.OPENRAC_CARGO_SAVE_KEY }}", step)
        self.assertIn('[ "$REF_TYPE" = tag ]', "".join(save))
        launcher = (ROOT / ".github/workflows/launcher.yml").read_text()
        self.assertIn('hand-on: "true"', launcher)
        self.assertIn("uses: ./.github/actions/launcher-toolchain/save", launcher)
        self.assertEqual("cargo-v1-linux-Linux-X64-rustc_1.92.0_-",
                         load_handoff().family("cargo-v1-linux-Linux-X64-rustc_1.92.0_-" + "ab" * 32))

    def test_cargo_hand_off_builds_with_the_launcher_jobs_key(self):
        """rust-cache keys hash the toolchain inputs and some variables: cache_handoff's launcher
        job must match checks.yml's Linux launcher job in both."""
        checks = (ROOT / ".github/workflows/checks.yml").read_text()
        handoff = (ROOT / ".github/workflows/cache-handoff.yml").read_text()
        hashed = re.compile(r"(?m)^  ((?:CARGO|CC|CFLAGS|CXX|CMAKE|RUST)\w*): (.+)$")
        top = checks.split("\njobs:")[0]
        job = handoff.split("  launcher_cache:")[1]
        self.assertEqual(sorted(hashed.findall(top)),
                         sorted((name, value) for name, value in
                                re.findall(r"(?m)^      ((?:CARGO|CC|CFLAGS|CXX|CMAKE|RUST)\w*): (.+)$", job)))
        self.assertIn("cache-key: checks-launcher-${{ matrix.system == 'Windows' && 'windows-latest' || 'ubuntu-26.04' }}",
                      checks)
        self.assertIn("cache-key: checks-launcher-ubuntu-26.04", job)
        launcher = checks.split("\n  launcher:\n")[1].split("\n  launcher_gate:")[0]
        self.assertIn("runs-on: ${{ matrix.system == 'Windows' && 'windows-latest' || 'ubuntu-26.04' }}", launcher)
        self.assertIn("runs-on: ubuntu-26.04", job)
        for line in ("components: clippy", "cargo test -p openrac-launcher-core",
                     "cargo clippy --workspace --all-targets -- -D warnings", "yarn build"):
            self.assertIn(line, launcher)
            self.assertIn(line, job)

    def test_hand_off_round_trip(self):
        """pack keeps what the paths match (globs, "!" exclusions, "~"); unpack puts it back."""
        handoff = ROOT / ".github/actions/cache-out/handoff.py"
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            work, home = root / "work", root / "home"
            for path in ("build/a/keep.txt", "build/a/sub/deep.txt", "build/a/skip.o", "build/b/other.txt"):
                (work / path).parent.mkdir(parents=True, exist_ok=True)
                (work / path).write_text(path)
            (home / ".cache/tool").mkdir(parents=True)
            (home / ".cache/tool/bin").write_text("tool")
            out, outputs = root / "out", root / "outputs"
            key = "k" * 300
            paths = "build/a\n!build/**/*.o\n~/.cache/tool"
            env = {**os.environ, "KEY": key, "PATHS": paths, "HOME": str(home), "GITHUB_OUTPUT": str(outputs)}
            subprocess.run(["python3", str(handoff), "pack", str(out)], cwd=work, env=env, check=True,
                           capture_output=True)
            name = re.search(r"name=(.+)", outputs.read_text()).group(1)
            self.assertLess(len(name), 180)
            shutil.rmtree(work / "build")
            shutil.rmtree(home / ".cache")
            outputs.unlink()
            subprocess.run(["python3", str(handoff), "unpack", str(out / name), "1"], cwd=root, env=env,
                           check=True, capture_output=True)
            self.assertEqual("build/a/sub/deep.txt", (work / "build/a/sub/deep.txt").read_text())
            self.assertTrue((work / "build/a/keep.txt").exists())
            self.assertFalse((work / "build/a/skip.o").exists())
            self.assertFalse((work / "build/b").exists())
            self.assertEqual("tool", (home / ".cache/tool/bin").read_text())
            text = outputs.read_text()
            self.assertIn(key, text)
            self.assertIn(paths, text)

    def test_compiler_cache_paths_match_existing_archive_versions(self):
        """Windows and POSIX path spelling must match ccache-action's cacheDir implementation."""
        text = (ROOT / ".github/actions/compiler-cache/action.yml").read_text()
        windows, unix = re.search(
            r"format\(runner.os == 'Windows' && '([^']+)' \|\| '([^']+)', github.workspace\)", text
        ).groups()
        for template, workspace, join in ((windows, r"D:\a\OpenRAC\OpenRAC", ntpath.join),
                                          (unix, "/home/runner/work/OpenRAC/OpenRAC", posixpath.join)):
            self.assertEqual(join(workspace, ".ccache"), template.format(workspace))
        self.assertIn("env.CCACHE_DIR ||", text)

    def check_restore_and_save(self, marker):
        """The restore step with MARKER and its save write the same paths."""
        restore = next(step for step in action_steps("port-build-cache") if marker in step)
        save = next(step for step in action_steps("port-build-cache/save")
                    if "uses: actions/cache/save@" in step and cache_paths(step, "x") == cache_paths(restore, "x"))
        self.assertIn("uses: actions/cache/restore@", restore)
        self.assertIn(WRITERS_ONLY, "".join(action_steps("port-build-cache/save")))
        return restore, save

    def test_preparation_restore_and_save_use_identical_isolated_keys(self):
        """PRs restore the same preparation as branch builds; only pushes save it."""
        restore, save = self.check_restore_and_save("key: prep-v3-")
        self.assertIn("outputs.fingerprint", restore)
        self.assertIn(".github/workflows/checks.yml", restore)
        self.assertNotIn("games/*/gen", restore)
        self.assertNotIn("/_deps/", restore)
        self.assertIn("key: ${{ env.OPENRAC_PBC_PREP_KEY }}", save)

    def test_dependency_source_key_covers_the_pins(self):
        """A workflow edit keeps sources reusable while a dependency declaration changes the key."""
        restore, save = self.check_restore_and_save("key: port-sources-v1-")
        self.assertIn("/_deps/*-src", restore)
        for unrelated in ("CMakeCache.txt", "-subbuild", "checks.yml", "outputs.fingerprint",
                          "restore-keys:"):
            self.assertNotIn(unrelated, restore)
        for cmake in (ROOT / "port").glob("cmake/*.cmake"):
            if re.search(r"(?im)^\s*FetchContent_Declare\(", cmake.read_text(encoding="utf-8")):
                self.assertIn(cmake.relative_to(ROOT).as_posix(), restore)
        self.assertIn("key: ${{ env.OPENRAC_PBC_SOURCES_KEY }}", save)

    def test_hostgen_restore_is_independent_and_always_validated(self):
        """Only generated text is restored, without a Ninja stamp that could bypass validation, and
        a save happens only when the games' input digests differ from what was restored."""
        restore, save = self.check_restore_and_save("key: hostgen-v2-")
        self.assertIn("!port/build/${{ inputs.preset }}/games/*/gen/hostgen.stamp", restore)
        self.assertIn("!port/build/${{ inputs.preset }}/games/*/gen/prep", restore)
        self.assertIn("port/build/${{ inputs.preset }}/games/*/gen/**/*", restore)
        self.assertIn("outputs.hostgen_fingerprint", restore)
        self.assertNotIn("outputs.fingerprint", restore)
        self.assertNotIn("CMakeCache.txt", restore)
        self.assertIn("inputs.hostgen == 'true'", restore)
        self.assertIn("restore-keys:", restore)
        self.assertIn("key: ${{ steps.plan.outputs.hostgen_key }}", save)
        plan = "".join(action_steps("port-build-cache/save"))
        self.assertIn("-name inputs.sha256", plan)
        self.assertIn('"$key" != "$OPENRAC_PBC_HOSTGEN_MATCHED"', plan)

    def test_hostgen_archive_cannot_recurse_into_excluded_output(self):
        """A cached parent directory must not smuggle excluded stamps or prepared sources into tar."""
        step = next(step for step in action_steps("port-build-cache") if "key: hostgen-v2-" in step)
        patterns = [line.strip() for line in cache_paths(step, "release").splitlines()]
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            gen = root / "port/build/release/games/game/gen"
            for name in ("inputs.sha256", "src/unit.c", "hostgen.stamp", "prep/src/unit.c"):
                file = gen / name
                file.parent.mkdir(parents=True, exist_ok=True)
                file.write_text(name)
            included, excluded = set(), set()
            for pattern in patterns:
                negative = pattern.startswith("!")
                matches = {Path(path).resolve() for path in glob.glob(
                    str(root / pattern.lstrip("!")), recursive=True)}
                (excluded if negative else included).update(matches)
            archive = root / "payload.tar"
            # actions/cache passes matched directories to tar, which recursively adds their children.
            with tarfile.open(archive, "w") as stream:
                for path in sorted(included - excluded):
                    stream.add(path, arcname=path.relative_to(root).as_posix())
            with tarfile.open(archive) as stream:
                names = stream.getnames()
            self.assertIn("port/build/release/games/game/gen/inputs.sha256", names)
            self.assertIn("port/build/release/games/game/gen/src/unit.c", names)
            self.assertFalse(any("prep" in Path(name).parts for name in names), names)
            self.assertFalse(any(Path(name).name == "hostgen.stamp" for name in names), names)

    def test_other_caches_are_read_only_off_pushes(self):
        """Rust, Yarn, Mesa, Playwright and LLVM snapshots of a PR or a queue group would be private."""
        text = (ROOT / ".github/actions/launcher-toolchain/action.yml").read_text()
        self.assertIn("save-if: ${{ github.event_name != 'pull_request' && github.event_name != 'merge_group' }}", text)
        for name in ("yarn-cache", "mesa-cache", "clang-windows"):
            steps = action_steps(name)
            write = next(step for step in steps if "uses: actions/cache@" in step)
            read = next(step for step in steps if "uses: actions/cache/restore@" in step)
            self.assertIn("github.event_name != 'pull_request' && github.event_name != 'merge_group'", write, name)
            self.assertIn("github.event_name == 'pull_request' || github.event_name == 'merge_group'", read, name)
            self.assertEqual(cache_settings(write), cache_settings(read), name)


@unittest.skipUnless(shutil.which("ccache") and shutil.which("clang"), "ccache and Clang required")
@unittest.skipIf(os.name == "nt", "The compiler timestamp fixture uses a POSIX executable")
@unittest.skipIf(os.environ.get("OPENRAC_CCACHE_SHIM"), "CI could not install ccache; a stand-in is on PATH")
class CompilerRestore(unittest.TestCase):
    def test_compiler_reinstallation_reuses_objects_but_replacement_does_not(self):
        """Content identity hits across mtime changes and misses when compiler bytes change."""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            compiler, source, obj = root / "compiler", root / "source.c", root / "source.o"
            compiler.write_text('#!/bin/sh\nexec "' + shutil.which("clang") + '" "$@"\n')
            compiler.chmod(0o755)
            source.write_text("int result(void) { return 42; }\n")
            env = {key: value for key, value in os.environ.items() if not key.startswith("CCACHE_")}
            env.update(CCACHE_DIR=str(root / "cache"), CCACHE_CONFIGPATH=str(root / "ccache.conf"),
                       CCACHE_COMPILERCHECK="content", CCACHE_LOGFILE=str(root / "ccache.log"))
            command = ["ccache", str(compiler), "-c", str(source), "-o", str(obj)]
            def compile_result():
                """Return this compilation's cache result without cumulative counters."""
                (root / "ccache.log").unlink(missing_ok=True)
                subprocess.run(command, env=env, check=True, capture_output=True)
                return (root / "ccache.log").read_text()
            self.assertIn("Result: cache_miss", compile_result())
            original = obj.read_bytes()
            changed_time = compiler.stat().st_mtime_ns + 10_000_000_000
            os.utime(compiler, ns=(changed_time, changed_time))
            obj.unlink()
            self.assertIn("Result: direct_cache_hit", compile_result())
            self.assertEqual(original, obj.read_bytes())
            compiler.write_text(compiler.read_text() + "# Compiler replacement\n")
            self.assertIn("Result: cache_miss", compile_result())


class Identity(unittest.TestCase):
    def test_cpu_and_runner_changes_leave_hostgen_identity_unchanged(self):
        """A native configure miss must not discard valid fixed-target MIPS translation."""
        with mock.patch("ci_cache.tool_identity", return_value={"sha256": "compiler"}), \
                mock.patch("ci_cache.system_packages", return_value=["compiler-runtime=1"]), \
                mock.patch("ci_cache.Path.read_text", return_value="flags\t: sse2 avx\n"), \
                mock.patch("ci_cache.platform.release", return_value="kernel-one"), \
                mock.patch.dict(os.environ, {"OPENRAC_CLANG": "/tools/clang", "ImageVersion": "one"}):
            generated = ci_cache.fingerprint(ci_cache.hostgen_identity())
            configured = ci_cache.fingerprint(ci_cache.installed_identity())
            with mock.patch("ci_cache.platform.release", return_value="kernel-two"), \
                    mock.patch("ci_cache.Path.read_text", return_value="flags\t: sse2 avx avx2\n"), \
                    mock.patch.dict(os.environ, {"ImageVersion": "two", "PROCESSOR_IDENTIFIER": "other CPU"}):
                self.assertEqual(generated, ci_cache.fingerprint(ci_cache.hostgen_identity()))
                self.assertNotEqual(configured, ci_cache.fingerprint(ci_cache.installed_identity()))

    def test_hostgen_identity_retains_its_compiler_and_platform_boundaries(self):
        """CPU-independent reuse must still isolate changed tools, Python, paths and platforms."""
        with mock.patch("ci_cache.tool_identity", return_value={"sha256": "compiler"}), \
                mock.patch("ci_cache.system_packages", return_value=["compiler-runtime=1"]), \
                mock.patch.dict(os.environ, {"OPENRAC_CLANG": "/tools/clang"}):
            first = ci_cache.fingerprint(ci_cache.hostgen_identity())
            for target, value in (("tool_identity", {"sha256": "replacement"}),
                                  ("Path.cwd", Path("/other-workspace")),
                                  ("platform.system", "other OS"), ("platform.machine", "other arch")):
                with mock.patch("ci_cache." + target, return_value=value):
                    self.assertNotEqual(first, ci_cache.fingerprint(ci_cache.hostgen_identity()), target)
            with mock.patch("ci_cache.sys.version", "other Python"):
                self.assertNotEqual(first, ci_cache.fingerprint(ci_cache.hostgen_identity()))
            if os.name != "nt":
                with mock.patch("ci_cache.system_packages", return_value=["compiler-runtime=2"]):
                    self.assertNotEqual(first, ci_cache.fingerprint(ci_cache.hostgen_identity()))

    def test_configure_identity_failure_does_not_disable_hostgen_reuse(self):
        """Hostgen can restore safely even if native CPU/configure identity is unavailable."""
        with tempfile.TemporaryDirectory() as temporary:
            out = Path(temporary) / "outputs"
            identity = {"clang": "known", "workspace": "known"}
            with mock.patch.dict(os.environ, {"GITHUB_OUTPUT": str(out)}), \
                    mock.patch("ci_cache.installed_identity", side_effect=RuntimeError("no CPU metadata")), \
                    mock.patch("ci_cache.hostgen_identity", return_value=identity), \
                    contextlib.redirect_stdout(io.StringIO()):
                ci_cache.main()
            self.assertEqual("hostgen_fingerprint=" + ci_cache.fingerprint(identity) + "\n", out.read_text())

    def test_environment_changes_invalidate_configure_results(self):
        identity = {"workspace": "/work", "tools": [{"path": "/clang", "sha256": "a"}],
                    "python": {"path": "/python", "version": "3.12"},
                    "environment": {"ImageVersion": "1"}, "packages": ["sdk=1"]}
        original = ci_cache.fingerprint(identity)
        self.assertEqual(original, ci_cache.fingerprint(dict(reversed(list(identity.items())))))
        for field, changed in (("workspace", "/other"), ("tools", [{"path": "/clang", "sha256": "b"}]),
                               ("python", {"path": "/python", "version": "3.13"}),
                               ("environment", {"ImageVersion": "2"}), ("packages", ["sdk=2"])):
            variant = copy.deepcopy(identity)
            variant[field] = changed
            self.assertNotEqual(original, ci_cache.fingerprint(variant), field)

    def test_compiler_replacement_changes_identity_even_with_same_version(self):
        with tempfile.TemporaryDirectory() as temporary:
            program = Path(temporary) / "compiler"
            program.write_bytes(b"first compiler")
            with mock.patch("ci_cache.shutil.which", return_value=str(program)), \
                    mock.patch("ci_cache.output", return_value="same advertised version"):
                first = ci_cache.tool_identity("compiler")
                # Each job is a new process; simulate replacing a tool before the next job.
                ci_cache.file_digest.cache_clear()
                program.write_bytes(b"changed compiler")
                self.assertNotEqual(first, ci_cache.tool_identity("compiler"))
            ci_cache.file_digest.cache_clear()

    def test_missing_tool_fails_before_restore(self):
        with mock.patch("ci_cache.shutil.which", return_value=None):
            with self.assertRaisesRegex(RuntimeError, "not found"):
                ci_cache.tool_identity("missing")

    def test_missing_identity_leaves_cache_disabled(self):
        with tempfile.TemporaryDirectory() as temporary:
            out = Path(temporary) / "outputs"
            with mock.patch.dict(os.environ, {"GITHUB_OUTPUT": str(out)}), \
                    mock.patch("ci_cache.installed_identity", side_effect=RuntimeError("no SDK identity")), \
                    mock.patch("ci_cache.hostgen_identity", side_effect=RuntimeError("no compiler identity")), \
                    contextlib.redirect_stdout(io.StringIO()) as log:
                ci_cache.main()
            self.assertIn("Skipping CI preparation cache", log.getvalue())
            self.assertFalse(out.exists())

    def test_runner_changes_affect_collected_identity(self):
        with mock.patch("ci_cache.tool_identity", return_value={"version": "same compiler"}), \
                mock.patch("ci_cache.system_packages", return_value=["sdk=1"]), \
                mock.patch("ci_cache.Path.read_text", return_value="flags\t: sse2 avx\n"), \
                mock.patch.dict(os.environ, {"OPENRAC_CLANG": "/tools/clang", "ImageVersion": "one"}):
            first = ci_cache.fingerprint(ci_cache.installed_identity())
            with mock.patch.dict(os.environ, {"ImageVersion": "two"}):
                self.assertNotEqual(first, ci_cache.fingerprint(ci_cache.installed_identity()))
            with mock.patch("ci_cache.Path.cwd", return_value=Path("/another-workspace")):
                self.assertNotEqual(first, ci_cache.fingerprint(ci_cache.installed_identity()))


@unittest.skipUnless(shutil.which("cmake") and shutil.which("ninja") and shutil.which("clang"),
                     "CMake, Ninja and Clang required")
@unittest.skipIf(os.name == "nt" and not os.environ.get("INCLUDE"),
                 "Configure the Windows compiler environment before running the CMake fixture")
class ConfigureRestore(unittest.TestCase):
    def test_metadata_reuses_probes_but_rebuilds_changed_sources(self):
        """Restore no objects/Ninja files; retain a probe and build/test the updated program."""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source, build, saved = root / "source", root / "build", root / "saved"
            source.mkdir()
            (source / "CMakeLists.txt").write_text('''cmake_minimum_required(VERSION 3.24)
project(CacheRestore C)
include(CheckCSourceCompiles)
check_c_source_compiles("int main(void) { return 0; }" WORKING_COMPILER)
if(NOT WORKING_COMPILER)
  message(FATAL_ERROR "Compiler probe failed")
endif()
enable_testing()
add_executable(probe main.c)
add_test(NAME actual_program COMMAND probe)
''')
            (source / "main.c").write_text("int main(void) { return 1; }\n")
            configure = ["cmake", "-S", str(source), "-B", str(build), "-G", "Ninja",
                         "-DCMAKE_C_COMPILER=" + shutil.which("clang")]
            run = lambda command: subprocess.run(command, capture_output=True, text=True, check=True)
            first = run(configure)
            self.assertIn("Performing Test WORKING_COMPILER", first.stdout)
            run(["cmake", "--build", str(build)])
            saved.mkdir()
            shutil.copy2(build / "CMakeCache.txt", saved / "CMakeCache.txt")
            # The action restores only CMake's versioned compiler metadata, not target directories.
            for directory in (build / "CMakeFiles").glob("[0-9]*"):
                shutil.copytree(directory, saved / "CMakeFiles" / directory.name,
                                ignore=shutil.ignore_patterns("*.o", "*.obj", "*.pdb"))
            self.assertEqual(build.resolve().parent, root.resolve())
            shutil.rmtree(build)
            shutil.copytree(saved, build)
            self.assertFalse((build / "build.ninja").exists())
            self.assertFalse(list(build.glob("probe*")))
            self.assertFalse(list(build.rglob("*.o")))
            self.assertFalse(list(build.rglob("*.obj")))
            (source / "main.c").write_text("int main(void) { return 0; }\n")
            second = run(configure)
            self.assertNotIn("Performing Test WORKING_COMPILER", second.stdout)
            rebuilt = run(["cmake", "--build", str(build)])
            self.assertIn("main.c", rebuilt.stdout)
            run(["ctest", "--test-dir", str(build), "--output-on-failure", "--no-tests=error"])


if __name__ == "__main__":
    unittest.main()
