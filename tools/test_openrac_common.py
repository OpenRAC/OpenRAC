# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""tools/openrac_common on synthetic data only, never a real disc:
python3 -m unittest discover -s tools

Two kinds of test. Each helper's own behaviour, with expected values from its documentation
(ECMA-119 for the image, hashlib for the digests). And characterisation: the existing copy each
helper was written from runs on the same synthetic input as the helper, and both must give the
same result, so a caller moved onto the package later behaves as it did. Those copies are
imported from where they live today (sdk/tools, and what tools/ keeps: openrac.checksums,
fcheck_gate.fcheck_commit); once their callers have moved and a copy is gone, its comparison
goes with it, as the copies in tools/, port/tools, the probe tools and the editor's disc reader
already went (hostgen's readers keep their characterisation in
port/trespasser/tests/test_tables.py; the editor's reader, now on iso9660, keeps its stricter
checks' tests in extractor/test_disc.py).
"""
import contextlib
import hashlib
import io
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from openrac_common import background, digest, files, games, iso9660, paths, proc, resources, tables

ROOT = Path(__file__).resolve().parent.parent

# The existing copies' folder goes after tools/ on the path, so a tools/ module of the same name
# would be the one imported.
for folder in ("sdk/tools",):
    if str(ROOT / folder) not in sys.path:
        sys.path.append(str(ROOT / folder))

import fcheck_gate  # noqa: E402
import gen_binding  # noqa: E402  sdk/tools
import openrac  # noqa: E402

SECTOR = iso9660.SECTOR


# ---- A synthetic ISO 9660 image ----

def record(name: bytes, lba: int, size: int, directory: bool = False) -> bytes:
    """One directory record (ECMA-119 9.1): its length, extent and size both-endian, its flags
    and its name, padded to an even length."""
    length = 33 + len(name) + (1 - len(name) % 2)
    out = bytearray(length)
    out[0] = length
    struct.pack_into("<I", out, 2, lba)
    struct.pack_into(">I", out, 6, lba)
    struct.pack_into("<I", out, 10, size)
    struct.pack_into(">I", out, 14, size)
    out[25] = iso9660.FLAG_DIRECTORY if directory else 0
    out[32] = len(name)
    out[33:33 + len(name)] = name
    return bytes(out)


class ImageBuilder:
    """Lays out a tree of {name: bytes or a nested dict} as an ISO 9660 image: the volume
    descriptor at sector 16, then files and directories after it, a directory's records packed
    into sectors without crossing one, as the format requires."""

    def __init__(self):
        self.sectors: dict[int, bytes] = {}
        self.next_lba = 18

    def allocate(self, size: int) -> int:
        lba = self.next_lba
        self.next_lba += max(1, (size + SECTOR - 1) // SECTOR)
        return lba

    def directory(self, tree: dict, parent: int | None) -> tuple[int, int]:
        """Places TREE's files and subdirectories, then TREE itself; (its sector, its size)."""
        children = []
        for name, item in tree.items():
            if isinstance(item, dict):
                children.append((name.encode(), item, True))
            else:
                lba = self.allocate(len(item))
                self.sectors[lba] = item
                children.append((name.encode() + b";1", (lba, len(item)), False))
        # A directory's sectors are known only after its records are; reserve its place by size.
        names = [b"\0", b"\1"] + [name for name, _item, _is_dir in children]
        sectors_needed = self.sectors_for([record(n, 0, 0) for n in names])
        lba = self.allocate(sectors_needed * SECTOR)
        size = sectors_needed * SECTOR
        records = [record(b"\0", lba, size, True), record(b"\1", parent or lba, size, True)]
        for name, item, is_dir in children:
            if is_dir:
                records.append(record(name, *self.directory(item, lba), True))
            else:
                records.append(record(name, *item))
        self.sectors[lba] = self.pack(records)
        return lba, size

    @staticmethod
    def sectors_for(records: list[bytes]) -> int:
        return len(ImageBuilder.pack(records)) // SECTOR

    @staticmethod
    def pack(records: list[bytes]) -> bytes:
        """RECORDS in sectors, zero-padded where the next would cross a sector boundary."""
        out = bytearray()
        for item in records:
            if len(out) % SECTOR + len(item) > SECTOR:
                out += bytes(SECTOR - len(out) % SECTOR)
            out += item
        return bytes(out) + bytes(-len(out) % SECTOR)

    def build(self, tree: dict) -> bytes:
        root_lba, root_size = self.directory(tree, None)
        image = bytearray(self.next_lba * SECTOR)
        pvd = bytearray(SECTOR)
        pvd[0:7] = b"\x01CD001\x01"
        struct.pack_into("<H", pvd, 128, SECTOR)
        struct.pack_into(">H", pvd, 130, SECTOR)
        pvd[156:156 + 34] = record(b"\0", root_lba, root_size, True)
        image[16 * SECTOR:17 * SECTOR] = pvd
        image[17 * SECTOR] = 0xFF  # the set terminator (ECMA-119 8.3)
        for lba, data in self.sectors.items():
            image[lba * SECTOR:lba * SECTOR + len(data)] = data
        return bytes(image)


def build_image(tree: dict) -> bytes:
    return ImageBuilder().build(tree)


CNF = b"BOOT2 = cdrom0:\\SCES_999.99;1\r\nVER = 1.00\r\nVMODE = PAL\r\n"
BOOT = b"\x7fELF" + bytes(range(256)) * 20

# Enough files in the root that its records fill more than one sector.
MANY = {f"FILE{n:03d}.BIN": bytes([n]) * (n + 1) for n in range(60)}

TREE = {
    "SYSTEM.CNF": CNF,
    "SCES_999.99": BOOT,
    "DATA": {"LEVEL0.WAD": b"level zero", "SUB": {"DEEP.BIN": b"deep"}, "EMPTY": {}},
    **MANY,
}


class TempDir(unittest.TestCase):
    """A test with a fresh temporary folder in self.dir."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, name: str, data: bytes | str) -> Path:
        path = self.dir / name
        path.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(data, str):
            path.write_text(data, encoding="utf-8")
        else:
            path.write_bytes(data)
        return path


# ---- paths ----

class PathsTests(TempDir):
    def test_finds_this_checkout_from_the_package_and_from_a_script(self):
        self.assertEqual(paths.repo_root(), ROOT)
        self.assertEqual(paths.repo_root(__file__), ROOT)
        self.assertEqual(paths.repo_root(ROOT), ROOT)

    def test_matches_the_hand_written_roots(self):
        # tools/*.py and port/tools take theirs from repo_root; this one is still written by hand.
        self.assertEqual(paths.repo_root(gen_binding.__file__), gen_binding.ROOT)

    def test_a_checkout_needs_games_and_contributing_md(self):
        (self.dir / "a/games").mkdir(parents=True)
        (self.dir / "a/b/c").mkdir(parents=True)
        with self.assertRaises(FileNotFoundError):
            paths.repo_root(self.dir / "a/b/c")
        (self.dir / "a/CONTRIBUTING.md").write_text("")
        self.assertEqual(paths.repo_root(self.dir / "a/b/c"), (self.dir / "a").resolve())

    def test_the_launchers_bundled_copy_is_a_root(self):
        (self.dir / "bundle/games").mkdir(parents=True)
        (self.dir / "bundle/tools").mkdir()
        (self.dir / "bundle/STANDALONE").write_text("")
        self.assertEqual(paths.repo_root(self.dir / "bundle/tools/openrac.py"), (self.dir / "bundle").resolve())

    def test_contributing_md_without_games_is_not_a_root(self):
        (self.dir / "x/y").mkdir(parents=True)
        (self.dir / "x/CONTRIBUTING.md").write_text("")
        with self.assertRaises(FileNotFoundError):
            paths.repo_root(self.dir / "x/y")


# The folders whose scripts reach the package through paths.BOOTSTRAP (sdk/tools joins them when it
# moves onto it). NAMES_CHECKED are those whose modules must not share a name with one of tools/:
# the editor imports nothing of tools/ but the package, and its port.py keeps its name beside
# tools/port.py because a script's own folder comes before tools/ on the path
# (test_the_editor_runs_from_the_launchers_bundled_copy).
BOOTSTRAPPED = ("port/tools", "port/polaris/enhanced/tools/baker", "extractor")
NAMES_CHECKED = ("port/tools", "port/polaris/enhanced/tools/baker")


class BootstrapTests(TempDir):
    """paths.BOOTSTRAP, the line a script outside tools/ runs to find the package, in both kinds
    of root, and the scripts that write it."""

    def layout(self, name: str, marker: str) -> Path:
        """A synthetic root NAME holding games/, MARKER and a copy of the package, with a script
        where the probe tools are that bootstraps and prints its package's and its root's place."""
        top = self.dir / name
        (top / "games").mkdir(parents=True)
        (top / marker).write_text("")
        shutil.copytree(ROOT / paths.PACKAGE_DIR, top / paths.PACKAGE_DIR,
                        ignore=shutil.ignore_patterns("__pycache__"))
        script = top / "port/polaris/enhanced/tools/baker/probe.py"
        script.parent.mkdir(parents=True)
        script.write_text("import sys\nfrom pathlib import Path\n" + paths.BOOTSTRAP + "\n"
                          "from openrac_common import paths\n"
                          "print(Path(paths.__file__).parent)\nprint(paths.repo_root(__file__))\n")
        return top

    def run_script(self, top: Path) -> list[Path]:
        done = subprocess.run([sys.executable, "-E", str(top / "port/polaris/enhanced/tools/baker/probe.py")],
                              cwd=self.dir, capture_output=True, text=True)
        self.assertEqual(done.returncode, 0, done.stderr)
        return [Path(line) for line in done.stdout.splitlines()]

    def test_finds_the_package_in_a_checkout(self):
        top = self.layout("checkout", paths.CHECKOUT_MARKER).resolve()
        self.assertEqual(self.run_script(top), [top / paths.PACKAGE_DIR, top])

    def test_finds_the_package_in_the_launchers_bundled_copy(self):
        # The copy has no CONTRIBUTING.md: the bootstrap finds it by the package, repo_root by STANDALONE.
        top = self.layout("bundle", paths.STANDALONE_MARKER).resolve()
        self.assertFalse((top / paths.CHECKOUT_MARKER).exists())
        self.assertEqual(self.run_script(top), [top / paths.PACKAGE_DIR, top])

    def test_the_editor_runs_from_the_launchers_bundled_copy(self):
        # The copy carries extractor/ beside tools/ (openrac_common and port.py among them) and
        # games/*/game.json, without CONTRIBUTING.md (tools/bundle_standalone.py). Every module of the
        # editor imports there, takes the package from the copy, and its own port.py comes first.
        top = self.layout("bundle", paths.STANDALONE_MARKER).resolve()
        shutil.copytree(ROOT / "extractor", top / "extractor", ignore=shutil.ignore_patterns("__pycache__"))
        shutil.copy(ROOT / "tools/port.py", top / "tools/port.py")
        for manifest in (ROOT / "games").glob("*/game.json"):
            (top / "games" / manifest.parent.name).mkdir()
            shutil.copy(manifest, top / "games" / manifest.parent.name / "game.json")
        script = top / "extractor/probe.py"
        script.write_text(
            "import importlib\nfrom pathlib import Path\n"
            "here = Path(__file__).parent\n"
            "for name in sorted(p.stem for p in here.glob('*.py') if p.stem != 'probe'):\n"
            "    importlib.import_module(name)\n"
            "import assets, disc, port, util\n"
            "print(Path(util.games.__file__).parent)\nprint(Path(assets.digest.__file__).parent)\n"
            "print(Path(port.__file__))\nprint(disc.PAL.executable)\n")
        done = subprocess.run([sys.executable, "-E", str(script)], cwd=self.dir, capture_output=True, text=True)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(done.stdout.splitlines(), [str(top / paths.PACKAGE_DIR), str(top / paths.PACKAGE_DIR),
                                                    str(top / "extractor/port.py"),
                                                    games.load("rac1")["versions"]["pal"]["boot"]["file"]])

    def test_the_documented_line_is_the_constant(self):
        self.assertIn(paths.BOOTSTRAP, paths.__doc__)
        self.assertIn(paths.BOOTSTRAP, (ROOT / paths.PACKAGE_DIR / "README.md").read_text(encoding="utf-8"))

    def test_no_module_there_is_named_as_one_of_tools(self):
        # A module of tools/ beside one of the same name elsewhere is imported by whichever folder
        # comes first on the path: hostgen's test assembler, named mips.py like tools/mips.py that
        # versionmap imports, was one (now tests/assembler.py).
        ours = {script.stem for script in (ROOT / "tools").glob("*.py")}
        for folder in NAMES_CHECKED:
            for script in sorted((ROOT / folder).rglob("*.py")):
                self.assertNotIn(script.stem, ours, script.relative_to(ROOT))

    def test_every_script_outside_tools_that_imports_the_package_bootstraps_so(self):
        for folder in BOOTSTRAPPED:
            for script in sorted((ROOT / folder).rglob("*.py")):
                text = script.read_text(encoding="utf-8")
                if "from openrac_common import" in text or "import openrac_common" in text:
                    self.assertIn(paths.BOOTSTRAP, text, script.relative_to(ROOT))


# ---- games ----

RAC8 = {"id": "rac8", "title": "Eight", "versions": {
    "pal": {"serial": "SCES_888.88", "region": "PAL", "dir": "games/rac8", "source": {"name": "x"},
            "xmap": {"code": []}},
    "ntsc": {"serial": "SCUS_888.88", "region": "NTSC-U"},
}}
RAC9 = {"id": "rac9", "title": "Nine", "versions": {
    "ntsc": {"serial": "SCUS_999.99", "region": "NTSC-U", "source": {"name": "y"}},
}}


class GamesTests(TempDir):
    def setUp(self):
        super().setUp()
        (self.dir / "CONTRIBUTING.md").write_text("")
        # rac9 is written first: the order comes from the names, not from the file system.
        for game in (RAC9, RAC8):
            self.write(f"games/{game['id']}/game.json", json.dumps(game))
        self.games_dir = self.dir / "games"

    def test_loads_one_manifest(self):
        self.assertEqual(games.load("rac9", self.dir), RAC9)
        with self.assertRaises(FileNotFoundError):
            games.load("rac7", self.dir)

    def test_every_version_in_game_order(self):
        self.assertEqual([(g["id"], name) for g, name, _v in games.versions(self.dir)],
                         [("rac8", "pal"), ("rac8", "ntsc"), ("rac9", "ntsc")])

    def test_shipped_lists_the_versions_a_system_carries(self):
        eight, nine = json.loads(json.dumps(RAC8)), json.loads(json.dumps(RAC9))
        eight["versions"]["ntsc"]["ship"] = ["windows", "linux"]
        nine["versions"]["ntsc"]["ship"] = ["windows", "android"]
        for game in (eight, nine):
            self.write(f"games/{game['id']}/game.json", json.dumps(game))
        self.assertEqual(games.shipped("windows", self.dir), ["rac8-ntsc", "rac9-ntsc"])
        self.assertEqual(games.shipped("android", self.dir), ["rac9-ntsc"])
        self.assertEqual(games.shipped(None, self.dir), ["rac8-ntsc", "rac9-ntsc"])
        with self.assertRaises(ValueError):
            games.shipped("ios", self.dir)

    def test_version_dir_takes_dir_or_the_default(self):
        self.assertEqual(games.version_dir(RAC8, "pal"), "games/rac8")
        self.assertEqual(games.version_dir(RAC8, "ntsc"), "games/rac8/ntsc")

    def test_source_variable_is_the_game_and_version_in_capitals(self):
        self.assertEqual(games.source_variable("rac1", "pal"), "OPENRAC_SOURCE_RAC1_PAL")

    def test_source_checkout_is_the_variable_else_the_submodule(self):
        with mock.patch.dict(os.environ, {"OPENRAC_SOURCE_RAC8_PAL": "/elsewhere"}):
            self.assertEqual(games.source_checkout("rac8", "pal", self.dir), Path("/elsewhere"))
        # Not set, and set but empty, both give the version's own directory (its submodule).
        with mock.patch.dict(os.environ, {"OPENRAC_SOURCE_RAC8_PAL": ""}):
            self.assertEqual(games.source_checkout("rac8", "pal", self.dir), self.dir / "games/rac8")
            del os.environ["OPENRAC_SOURCE_RAC8_PAL"]
            self.assertEqual(games.source_checkout("rac8", "pal", self.dir), self.dir / "games/rac8")
        self.assertIsNone(games.source_checkout("rac8", "ntsc", self.dir))

    def test_a_shared_source_is_the_checkout_of_the_version_it_shares(self):
        manifest = self.dir / "games/rac9/game.json"
        data = json.loads(manifest.read_text())
        data["versions"]["pal"] = {"serial": "SCES_999.99", "source": {"shared": "ntsc"}}
        manifest.write_text(json.dumps(data))
        with mock.patch.dict(os.environ, {"OPENRAC_SOURCE_RAC9_NTSC": "", "OPENRAC_SOURCE_RAC9_PAL": "/ignored"}):
            self.assertEqual(games.source_checkout("rac9", "pal", self.dir), self.dir / "games/rac9/ntsc")
        with mock.patch.dict(os.environ, {"OPENRAC_SOURCE_RAC9_NTSC": "/mine"}):
            self.assertEqual(games.source_checkout("rac9", "pal", self.dir), Path("/mine"))

    def test_source_checkout_is_none_without_a_source_even_with_the_variable(self):
        with mock.patch.dict(os.environ, {"OPENRAC_SOURCE_RAC8_NTSC": "/elsewhere"}):
            self.assertIsNone(games.source_checkout("rac8", "ntsc", self.dir))

    def test_source_checkout_of_an_unknown_game_or_version_raises(self):
        with self.assertRaises(FileNotFoundError):
            games.source_checkout("rac7", "pal", self.dir)
        with self.assertRaises(KeyError):
            games.source_checkout("rac9", "pal", self.dir)


# ---- tables ----

# A table with every convention and quirk: the comment header, a comment line inside the rows,
# an indented "#" (data), blank and whitespace-only lines, spaces in cells, short and long rows.
LIBRARIES = (
    "# The library table.\n"
    "#\n"
    "# symbol\tlibrary\tname\tport\tnotes\tsignature (optional)\n"
    "func_00100000\tlibc\tstrlen\thost\t\tsize_t strlen(const char *s)\n"
    "\n"
    "func_00100010\tlibc\t memcpy \thost\tthe shared one\n"
    "   \n"
    "func_00100020\tgame\tTween\thook\n"
    "# a comment between rows\n"
    "func_00100030\tgame\tWrapped\twrap\tnote\n"
    "  # indented\tis\tdata\thost\n"
    "func_00100040\tgame\tHooked\t hook \n"
    "short\trow\n"
    "func_00100050\tgame\tLong\tskip\tn\tsig\textra\n"
)
LIBRARY_API = (
    "# name\tlibrary\tsignature\n"
    "strlen\tlibc\tsize_t strlen(const char *)\n"
    "memcpy\tlibc\tvoid *memcpy(void *, const void *, size_t)\n"
    "lonely\n"
)
# no_c.tsv's columns (port/trespasser/translator/checks/no_c.py, COLUMNS).
NO_C_COLUMNS = ["name", "class", "kind", "c", "reachable", "evidence"]
NO_C = (
    "# a comment\n"
    "name\tclass\tkind\tc\treachable\tevidence\n"
    "func_a\ta\tpadding\tnone\tnothing\tby hand: kept\n"
    "func_b\tc\tcode\tnone\tcalled\tthe assembly\n"
    "func_c\tb\thost\tnone\tnothing\tby hand: also kept\textra\n"
    "func_d\ta\tpadding\tnone\tnothing\tby hand: short\n"
)


class TablesTests(TempDir):
    def setUp(self):
        super().setUp()
        self.libraries = self.write("libraries.tsv", LIBRARIES)
        self.api = self.write("api.tsv", LIBRARY_API)
        self.no_c = self.write("no_c.tsv", NO_C)

    def test_rows_keep_their_cells_as_written(self):
        rows = tables.read_tsv(self.libraries)
        self.assertEqual(rows[1], ["func_00100010", "libc", " memcpy ", "host", "the shared one"])
        self.assertIn(["  # indented", "is", "data", "host"], rows)
        self.assertEqual(len(rows), 8)

    def test_strip_and_columns(self):
        rows = tables.read_tsv(self.libraries, ["symbol", "library", "name", "port"], strip=True)
        self.assertEqual(rows[1], {"symbol": "func_00100010", "library": "libc", "name": "memcpy", "port": "host"})
        self.assertEqual(rows[6], {"symbol": "short", "library": "row", "name": "", "port": ""})

    def test_an_uncommented_header_line_is_skipped_with_columns(self):
        rows = tables.read_tsv(self.no_c, NO_C_COLUMNS)
        self.assertEqual([r["name"] for r in rows], ["func_a", "func_b", "func_c", "func_d"])
        self.assertEqual(tables.read_tsv(self.no_c)[0][0], "name")

    def test_a_missing_table_is_empty_unless_required(self):
        self.assertEqual(tables.read_tsv(self.dir / "none.tsv"), [])
        self.assertEqual(tables.header(self.dir / "none.tsv"), [])
        with self.assertRaises(FileNotFoundError):
            tables.read_tsv(self.dir / "none.tsv", required=True)

    def test_header_reads_the_comment_line_with_tabs(self):
        self.assertEqual(tables.header(self.libraries),
                         ["symbol", "library", "name", "port", "notes", "signature (optional)"])
        self.assertEqual(tables.header(self.no_c), [])

    def test_matches_gen_binding_hook_rows(self):
        path = ROOT / "port" / "game" / "rac8-pal" / "libraries.tsv"
        expected = gen_binding.hook_rows("rac8", ["pal"], {path: LIBRARIES})
        rows = tables.read_tsv(self.libraries, ["symbol", "library", "name", "port"], strip=True)
        have: dict[str, set[str]] = {}
        for r in rows:
            if r["port"] == "hook":
                have.setdefault(r["name"], set()).add(r["symbol"])
        self.assertEqual({"pal": have}, expected)

    def test_reads_the_headers_of_this_checkouts_libraries(self):
        for path in sorted((ROOT / "port" / "game").glob("*/libraries.tsv")):
            with self.subTest(path=str(path.relative_to(ROOT))):
                self.assertEqual(tables.header(path)[:3], ["symbol", "library", "name"]
                                 if path.parent.name != "common" else ["name", "library", "signature"])


# ---- digest ----

class DigestTests(TempDir):
    def setUp(self):
        super().setUp()
        # Past one block, and not a multiple of it, so the last short block counts.
        self.data = hashlib.sha256(b"seed").digest() * (3 * digest.BLOCK_BYTES // 32 + 5)
        self.path = self.write("blob.bin", self.data)

    def test_digests_are_hashlibs(self):
        self.assertEqual(digest.sha1(self.path), hashlib.sha1(self.data).hexdigest())
        self.assertEqual(digest.sha256(self.path), hashlib.sha256(self.data).hexdigest())
        self.assertEqual(digest.file_digest(self.path, "md5"), hashlib.md5(self.data).hexdigest())

    def test_an_empty_file(self):
        empty = self.write("empty", b"")
        self.assertEqual(digest.sha1(empty), hashlib.sha1(b"").hexdigest())

    def test_matches_the_existing_copies(self):
        full = openrac.checksums(self.path, True)
        self.assertEqual((digest.sha1(self.path), digest.sha256(self.path), digest.file_digest(self.path, "md5")),
                         (full["sha1"], full["sha256"], full["md5"]))


# ---- files ----

class FilesTests(TempDir):
    def setUp(self):
        super().setUp()
        self.source = self.write("source.bin", b"contents")
        os.utime(self.source, (1_000_000_000, 1_000_000_000))

    def test_links_where_it_can(self):
        dest = self.dir / "linked.bin"
        self.assertEqual(files.link_or_copy(self.source, dest), "linked")
        self.assertEqual(dest.stat().st_ino, self.source.stat().st_ino)

    def test_copies_when_the_link_fails(self):
        with mock.patch("os.link", side_effect=OSError("cross-device link")):
            self.assertEqual(files.link_or_copy(self.source, self.dir / "kept.bin"), "copied")
            self.assertEqual(files.link_or_copy(self.source, self.dir / "plain.bin", keep_metadata=False), "copied")
        self.assertEqual((self.dir / "kept.bin").read_bytes(), b"contents")
        self.assertEqual((self.dir / "kept.bin").stat().st_mtime, 1_000_000_000)
        self.assertNotEqual((self.dir / "plain.bin").stat().st_mtime, 1_000_000_000)

    def test_symlinks_when_asked_and_no_hard_link_can_be_made(self):
        with mock.patch("os.link", side_effect=PermissionError("no hard links")):
            dest = self.dir / "image.iso"
            self.assertEqual(files.link_or_copy(self.source, dest, symlink=True), "symlinked")
        self.assertTrue(dest.is_symlink())
        self.assertTrue(os.path.isabs(os.readlink(dest)))
        self.assertEqual(dest.read_bytes(), b"contents")

    def test_link_identical_links_alike_files_and_keeps_the_rest(self):
        a = self.write("a/mobys/m.glb", b"model")
        b = self.write("b/mobys/m.glb", b"model")
        c = self.write("c/mobys/m.glb", b"other")
        self.assertEqual(files.link_identical([a, b, c]), 5)
        self.assertEqual(b.stat().st_ino, a.stat().st_ino)
        self.assertNotEqual(c.stat().st_ino, a.stat().st_ino)
        self.assertEqual([p.name for p in self.dir.rglob(".*.link")], [])
        self.assertEqual(files.link_identical([a, b, c]), 0, "already linked")

    def test_link_identical_makes_relative_symlinks_without_hard_links(self):
        a = self.write("a/textures/t.png", b"texture")
        b = self.write("b/textures/t.png", b"texture")
        with mock.patch("os.link", side_effect=PermissionError("no hard links")):
            self.assertEqual(files.link_identical([a, b]), 7)
        self.assertTrue(b.is_symlink())
        self.assertEqual(os.readlink(b), os.path.join("..", "..", "a", "textures", "t.png"))
        # The folder moves as a whole (a publish's rename): the link still finds its file.
        os.rename(self.dir / "b", self.dir / "moved")
        self.assertEqual((self.dir / "moved/textures/t.png").read_bytes(), b"texture")
        self.assertEqual(files.link_identical([a, self.dir / "moved/textures/t.png"]), 0)

    def test_link_identical_keeps_a_copy_when_no_link_can_be_made(self):
        a = self.write("a.bin", b"same")
        b = self.write("b.bin", b"same")
        with mock.patch("os.link", side_effect=OSError("no")), mock.patch("os.symlink", side_effect=OSError("no")):
            self.assertEqual(files.link_identical([a, b]), 0)
        self.assertEqual(b.read_bytes(), b"same")
        self.assertFalse(b.is_symlink())

    def test_copy_tree_keeps_what_keep_accepts(self):
        for name in ("a.py", "test_a.py", "sub/b.py", "sub/c.tsv", "sub/__pycache__/b.pyc", "deep/er/d.py"):
            self.write(f"src/{name}", name)
        keep = lambda rel: not rel.name.startswith("test_") and rel.suffix in (".py", ".pyc", ".tsv")  # noqa: E731
        files.copy_tree(self.dir / "src", self.dir / "ours", keep)
        copied = sorted((p.relative_to(self.dir / "ours").as_posix(), p.read_bytes())
                        for p in (self.dir / "ours").rglob("*") if p.is_file())
        self.assertEqual(copied, [(name, name.encode()) for name in ("a.py", "deep/er/d.py", "sub/b.py", "sub/c.tsv")])


class MoveTests(unittest.TestCase):
    """Atomic moves tolerate only Windows locks, without hiding lasting failures."""

    def locked(self, code):
        error = PermissionError("locked")
        error.winerror = code
        return error

    def test_transient_windows_locks_retry_the_same_operation(self):
        for move, operation in ((files.rename, "rename"), (files.replace, "replace")):
            for code in (5, 32, 33):
                with self.subTest(move=operation, code=code):
                    with mock.patch.object(files.os, operation, side_effect=[self.locked(code), None]) as call:
                        with mock.patch.object(files.time, "sleep") as sleep:
                            move("staged", "published")
                    self.assertEqual(call.call_args_list, [mock.call("staged", "published")] * 2)
                    sleep.assert_called_once_with(0.01)

    def test_persistent_lock_has_a_bounded_retry_budget(self):
        error = self.locked(32)
        with mock.patch.object(files.os, "rename", side_effect=error) as call:
            with mock.patch.object(files.time, "sleep") as sleep:
                with self.assertRaises(PermissionError) as caught:
                    files.rename("staged", "published")
        self.assertIs(caught.exception, error)
        self.assertEqual(call.call_count, 13)
        self.assertAlmostEqual(sum(args[0][0] for args in sleep.call_args_list), 2.06)

    def test_other_errors_are_reported_without_waiting(self):
        errors = [PermissionError("POSIX permissions"), FileNotFoundError("missing"),
                  FileExistsError("exists"), self.locked(17)]
        for error in errors:
            for operation in ("rename", "replace"):
                with self.subTest(error=error, operation=operation):
                    with mock.patch.object(files.os, operation, side_effect=error) as call:
                        with mock.patch.object(files.time, "sleep") as sleep:
                            with self.assertRaises(type(error)) as caught:
                                getattr(files, operation)("staged", "published")
                    self.assertIs(caught.exception, error)
                    call.assert_called_once()
                    sleep.assert_not_called()

    @unittest.skipUnless(os.name == "nt", "Windows sharing modes")
    def test_windows_reader_releases_a_directory_rename(self):
        self.check_windows_reader(files.rename, directory=True)

    @unittest.skipUnless(os.name == "nt", "Windows sharing modes")
    def test_windows_reader_releases_a_file_replacement(self):
        self.check_windows_reader(files.replace, directory=False)

    @unittest.skipUnless(os.name == "nt", "Windows sharing modes")
    def test_windows_persistent_reader_preserves_both_files(self):
        with tempfile.TemporaryDirectory() as temporary:
            source, dest = Path(temporary) / "staged", Path(temporary) / "published"
            source.write_text("new")
            dest.write_text("original")
            with dest.open("rb") as reader:
                with mock.patch.object(files.time, "sleep"):
                    with self.assertRaises(PermissionError):
                        files.replace(source, dest)
                self.assertEqual(reader.read(), b"original")
            self.assertEqual(source.read_text(), "new")
            self.assertEqual(dest.read_text(), "original")

    def check_windows_reader(self, move, directory):
        """Python's Windows file reader holds a real handle without delete sharing."""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source, dest = root / "staged", root / "published"
            if directory:
                source.mkdir()
                held = source / "contents.txt"
            else:
                source.write_text("new")
                held = dest
            held.write_text("original")
            with held.open("rb") as reader:
                with mock.patch.object(files.time, "sleep", side_effect=lambda _delay: reader.close()) as sleep:
                    move(source, dest)
            sleep.assert_called_once_with(0.01)
            self.assertFalse(source.exists())
            result = dest / "contents.txt" if directory else dest
            self.assertEqual(result.read_text(), "original" if directory else "new")


# ---- proc ----

class ProcTests(TempDir):
    def test_run_echoes_the_command_as_strings(self):
        # As tools/build_android.py's own run did before it moved onto this.
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            proc.run([Path(sys.executable), "-c", "pass"], cwd=self.dir, echo=True)
        self.assertEqual(out.getvalue(), f"+ {sys.executable} -c pass\n")

    def test_run_checks_the_exit_status(self):
        with self.assertRaises(subprocess.CalledProcessError):
            proc.run([sys.executable, "-c", "raise SystemExit(3)"])
        self.assertEqual(proc.run([sys.executable, "-c", "raise SystemExit(3)"], check=False).returncode, 3)

    def test_run_captures_text_and_replaces_bad_bytes(self):
        done = proc.run([sys.executable, "-c", "import sys; sys.stdout.buffer.write(b'ok \\xff')"], capture=True)
        self.assertEqual(done.stdout, "ok \ufffd")

    def test_brief_lines_keep_errors_and_shorten_compiles(self):
        lines = ["-- The C compiler identification is Clang", "[1/100] Building C object a.o",
                 "[5/100] Building CXX object b.o", "[11/100] hostgen: rac2-pal", "x.c:1:2: error: e",
                 "FAILED: a.o", "[100/100] Linking CXX executable openrac"]
        self.assertEqual(list(proc.brief_lines(lines)), [
            "[  1%] 1/100 steps", "[11/100] hostgen: rac2-pal", "x.c:1:2: error: e", "FAILED: a.o",
            "[100/100] Linking CXX executable openrac", "(1 CMake status lines left out: OPENRAC_BUILD_LOG=brief)"])

    def test_run_brief_only_under_the_variable(self):
        code = "print('-- status'); print('[1/2] Building C object a.o'); print('kept'); raise SystemExit(2)"
        out = io.StringIO()
        with mock.patch.dict(os.environ, {"OPENRAC_BUILD_LOG": "brief"}), contextlib.redirect_stdout(out):
            done = proc.run([sys.executable, "-c", code], check=False, brief=True)
        self.assertEqual(done.returncode, 2)
        self.assertEqual(out.getvalue().splitlines(),
                         ["[ 50%] 1/2 steps", "kept", "(1 CMake status lines left out: OPENRAC_BUILD_LOG=brief)"])
        with mock.patch.dict(os.environ, {"OPENRAC_BUILD_LOG": "brief"}), contextlib.redirect_stdout(io.StringIO()), \
                self.assertRaises(subprocess.CalledProcessError):
            proc.run([sys.executable, "-c", code], brief=True)

    @unittest.skipUnless(shutil.which("git"), "git is not installed")
    def test_git_reads_and_fcheck_gates_commit(self):
        repo = self.dir / "repo"
        repo.mkdir()
        # The setup ignores the user's git configuration (signing, hooks); the reads under test do not.
        env = dict(os.environ, GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1",
                   GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@example.com",
                   GIT_COMMITTER_NAME="t", GIT_COMMITTER_EMAIL="t@example.com")
        subprocess.run(["git", "init", "-q", str(repo)], check=True, env=env)
        (repo / "tools").mkdir()
        (repo / "tools/fcheck.py").write_bytes(b"x = 1\n")
        subprocess.run(["git", "-C", str(repo), "add", "."], check=True, env=env)
        subprocess.run(["git", "-C", str(repo), "commit", "-q", "-m", "one"], check=True, env=env)

        self.assertEqual(len(proc.git(repo, "rev-parse", "HEAD")), 40)
        self.assertEqual(proc.git(repo, "show", "HEAD:tools/fcheck.py", binary=True), b"x = 1\n")
        with self.assertRaises(subprocess.CalledProcessError):
            proc.git(repo, "rev-parse", "no-such-ref")

        # fcheck_gate's own git does not check, and an unknown ref gives nothing.
        (repo / "tools/fcheck.py").write_bytes(b"x = 2\n")
        dirty = proc.git(repo, "status", "--porcelain", "--", "tools/fcheck.py", check=False)
        ours = proc.git(repo, "rev-parse", "--short=8", "HEAD", check=False) + ("+dirty" if dirty else "")
        self.assertEqual(ours, fcheck_gate.fcheck_commit(repo))
        self.assertTrue(ours.endswith("+dirty"))
        self.assertEqual(proc.git(repo, "rev-parse", "--verify", "-q", "no-such-ref", check=False), "")


# ---- iso9660 ----

class IsoTests(TempDir):
    def setUp(self):
        super().setUp()
        self.image = self.write("any name.iso", build_image(TREE))

    def test_lists_every_file_with_its_path(self):
        listed = iso9660.files(self.image)
        names = [path for path, _lba, _size in listed]
        self.assertEqual(names[:2], ["SYSTEM.CNF", "SCES_999.99"])
        self.assertIn("DATA/SUB/DEEP.BIN", names)
        self.assertEqual(len(listed), 2 + 2 + len(MANY))
        with open(self.image, "rb") as f:
            for path, lba, size in listed:
                f.seek(lba * SECTOR)
                expected = TREE[path] if "/" not in path else {"DATA/LEVEL0.WAD": b"level zero",
                                                               "DATA/SUB/DEEP.BIN": b"deep"}[path]
                self.assertEqual(f.read(size), expected)

    def test_the_root_spans_two_sectors(self):
        with open(self.image, "rb") as f:
            self.assertGreater(iso9660.root_directory(f)[1], SECTOR)

    def test_finds_reads_and_names_the_boot(self):
        self.assertEqual(iso9660.boot_serial(self.image), "SCES_999.99")
        self.assertEqual(iso9660.read(self.image, "SCES_999.99"), BOOT)
        self.assertEqual(iso9660.read(self.image, "data/sub/deep.bin"), b"deep")
        with self.assertRaises(FileNotFoundError):
            iso9660.read(self.image, "NOPE.BIN")

    def test_parse_boot2(self):
        self.assertEqual(iso9660.parse_boot2("BOOT2 = cdrom0:\\SCUS_971.99;1\nVER = 1.00"), "SCUS_971.99")
        self.assertEqual(iso9660.parse_boot2("BOOT2=cdrom0:\\DIR\\SLES_123.45;1"), "SLES_123.45")
        self.assertIsNone(iso9660.parse_boot2("BOOT = cdrom:\\PSX.EXE;1"))

    def test_no_ps2_disc(self):
        blank = self.write("blank.iso", bytes(20 * SECTOR))
        no_cnf = self.write("no_cnf.iso", build_image({"README.TXT": b"hello"}))
        no_boot2 = self.write("no_boot2.iso", build_image({"SYSTEM.CNF": b"VER = 1.00\r\n"}))
        for image in (blank, no_cnf, no_boot2):
            with self.subTest(image=image.name):
                self.assertIsNone(iso9660.boot_serial(image))
        with self.assertRaises(iso9660.IsoError) as caught:
            iso9660.files(blank)
        self.assertEqual(caught.exception.detail, "")

    def test_refuses_what_it_cannot_trust(self):
        cases = {
            "space.iso": ({"A B.BIN": b"x"}, "a file name OpenRAC will not write: 'A B.BIN'"),
            "dots.iso": ({"..": {}}, "a file name OpenRAC will not write: '..'"),
            "deep.iso": (self.nested(iso9660.MAX_DEPTH + 1), "directories nested too deep"),
        }
        for name, (tree, detail) in cases.items():
            with self.subTest(image=name):
                image = self.write(name, build_image(tree))
                with self.assertRaises(iso9660.IsoError) as caught:
                    iso9660.files(image)
                self.assertEqual(caught.exception.detail, detail)
        deepest = self.write("deepest.iso", build_image(self.nested(iso9660.MAX_DEPTH)))
        self.assertEqual(iso9660.files(deepest)[0][0], "D/" * iso9660.MAX_DEPTH + "F.BIN")

    @staticmethod
    def nested(levels: int) -> dict:
        """A file LEVELS directories down: D/D/.../F.BIN."""
        tree: dict = {"F.BIN": b"f"}
        for _ in range(levels):
            tree = {"D": tree}
        return tree

    def test_a_damaged_root_is_refused(self):
        image = bytearray(self.image.read_bytes())
        struct.pack_into("<I", image, 16 * SECTOR + 156 + 10, (iso9660.MAX_ROOT_SECTORS + 1) * SECTOR)
        damaged = self.write("damaged.iso", bytes(image))
        with self.assertRaises(iso9660.IsoError) as caught:
            iso9660.files(damaged)
        self.assertEqual(caught.exception.detail, "the root directory is damaged")

    def test_a_record_cut_short_is_refused(self):
        # The root's own and parent records are 34 bytes each; end the root 20 bytes into the third.
        image = bytearray(self.image.read_bytes())
        struct.pack_into("<I", image, 16 * SECTOR + 156 + 10, 2 * 34 + 20)
        cut = self.write("cut.iso", bytes(image))
        for read in (iso9660.files, iso9660.boot_serial):
            with self.subTest(read=read.__name__), self.assertRaises(iso9660.IsoError) as caught:
                read(cut)
            self.assertEqual(caught.exception.detail, "a directory record is cut short")

    def test_a_record_running_past_the_directory_is_refused(self):
        # End the root after the third record's fixed fields (34 bytes) but before its full length.
        image = bytearray(self.image.read_bytes())
        root_lba = struct.unpack_from("<I", image, 16 * SECTOR + 156 + 2)[0]
        third = root_lba * SECTOR + 2 * 34
        self.assertGreater(image[third], iso9660.RECORD_NAME + 1)
        struct.pack_into("<I", image, 16 * SECTOR + 156 + 10, 2 * 34 + iso9660.RECORD_NAME + 1)
        cut = self.write("past_dir.iso", bytes(image))
        with self.assertRaises(iso9660.IsoError) as caught:
            iso9660.files(cut)
        self.assertEqual(caught.exception.detail, "a directory record is cut short")

    def test_a_record_shorter_than_its_header_is_refused(self):
        image = bytearray(self.image.read_bytes())
        root_lba = struct.unpack_from("<I", image, 16 * SECTOR + 156 + 2)[0]
        image[root_lba * SECTOR + 2 * 34] = 10
        short = self.write("short_rec.iso", bytes(image))
        with self.assertRaises(iso9660.IsoError) as caught:
            iso9660.files(short)
        self.assertEqual(caught.exception.detail, "a directory record is cut short")

    def test_a_record_whose_name_runs_past_its_length_is_refused(self):
        image = bytearray(self.image.read_bytes())
        root_lba = struct.unpack_from("<I", image, 16 * SECTOR + 156 + 2)[0]
        third = root_lba * SECTOR + 2 * 34
        image[third + iso9660.RECORD_NAME_LENGTH] = image[third]
        bad_name = self.write("bad_name.iso", bytes(image))
        with self.assertRaises(iso9660.IsoError) as caught:
            iso9660.files(bad_name)
        self.assertEqual(caught.exception.detail, "a directory record is cut short")


class BackgroundTests(unittest.TestCase):
    """lower_priority never touches the test runner's own priority: both system calls are mocked
    (WinDLL created where ctypes has none), and each test names the platform it takes."""

    def lower(self, platform: str, wanted: str | None) -> tuple[bool, mock.Mock, mock.Mock]:
        env = {k: v for k, v in os.environ.items() if k != "OPENRAC_PRIORITY"}
        if wanted is not None:
            env["OPENRAC_PRIORITY"] = wanted
        with mock.patch.dict(os.environ, env, clear=True), \
                mock.patch.object(background.sys, "platform", platform), \
                mock.patch("ctypes.WinDLL", create=True) as windll, \
                mock.patch.object(background.os, "nice", create=True) as nice:
            windll.return_value.SetPriorityClass.return_value = 1
            return background.lower_priority(), windll, nice

    def test_lowers_by_default(self):
        lowered, windll, _ = self.lower("win32", None)
        self.assertTrue(lowered)
        set_class = windll.return_value.SetPriorityClass
        set_class.assert_called_once()
        self.assertEqual(set_class.call_args.args[1], 0x00004000)  # BELOW_NORMAL_PRIORITY_CLASS
        lowered, _, nice = self.lower("linux", None)
        self.assertTrue(lowered)
        nice.assert_called_once_with(10)

    def test_normal_keeps_the_priority(self):
        for platform in ("win32", "linux"):
            for wanted in ("normal", " Normal ", "NORMAL"):
                with self.subTest(platform=platform, wanted=wanted):
                    lowered, windll, nice = self.lower(platform, wanted)
                    self.assertFalse(lowered)
                    windll.assert_not_called()
                    nice.assert_not_called()

    def test_other_values_still_lower(self):
        for wanted in ("", "high", "0", "below"):
            with self.subTest(wanted=wanted):
                lowered, _, nice = self.lower("linux", wanted)
                self.assertTrue(lowered)
                nice.assert_called_once_with(10)


class ResourcesTests(TempDir):
    """resources.py on made-up /proc and /sys trees: a container's limit, no limit, CPU quotas,
    and the job counts a small and a big machine get."""

    MEMINFO = "MemTotal:       65536000 kB\nMemAvailable:   61440000 kB\n"

    def env(self, **values):
        env = {k: v for k, v in os.environ.items() if k not in ("OPENRAC_BUILD_MEMORY_MB", "OPENRAC_BUILD_JOBS")}
        env.update(values)
        return mock.patch.dict(os.environ, env, clear=True)

    def linux(self):
        return mock.patch.object(resources.sys, "platform", "linux")

    def test_cgroup_v2_limit_wins_over_the_hosts_memory(self):
        self.write("proc/meminfo", self.MEMINFO)  # the host: 60 GB free
        self.write("proc/self/cgroup", "0::/crow/step\n")
        self.write("sys/fs/cgroup/crow/step/memory.max", str(16 << 30))
        self.write("sys/fs/cgroup/crow/step/memory.current", str(5 << 30))
        self.write("sys/fs/cgroup/crow/step/memory.stat", f"anon 1\ninactive_file {1 << 30}\n")
        with self.env(), self.linux():
            self.assertEqual(resources.memory_mb(self.dir), 12 << 10)

    def test_no_limit_uses_mem_available(self):
        self.write("proc/meminfo", self.MEMINFO)
        self.write("proc/self/cgroup", "0::/\n")
        self.write("sys/fs/cgroup/memory.max", "max")
        self.write("sys/fs/cgroup/memory.current", "123")
        with self.env(), self.linux():
            self.assertEqual(resources.memory_mb(self.dir), 60000)

    def test_cgroup_v1_inside_a_container(self):
        self.write("proc/meminfo", self.MEMINFO)
        self.write("proc/self/cgroup", "4:memory:/docker/abc\n3:cpu,cpuacct:/docker/abc\n")
        self.write("sys/fs/cgroup/memory/memory.limit_in_bytes", str(8 << 30))
        self.write("sys/fs/cgroup/memory/memory.usage_in_bytes", str(2 << 30))
        self.write("sys/fs/cgroup/memory/memory.stat", "total_inactive_file 0\n")
        with self.env(), self.linux():
            self.assertEqual(resources.memory_mb(self.dir), 6 << 10)
        # v1 with no limit shows a number near 2^63.
        self.write("sys/fs/cgroup/memory/memory.limit_in_bytes", "9223372036854771712")
        with self.env(), self.linux():
            self.assertEqual(resources.memory_mb(self.dir), 60000)

    def test_the_variable_caps_the_memory(self):
        self.write("proc/meminfo", self.MEMINFO)
        with self.env(OPENRAC_BUILD_MEMORY_MB="20000"), self.linux():
            self.assertEqual(resources.memory_mb(self.dir), 20000)

    def test_cpu_quota(self):
        self.write("sys/fs/cgroup/cpu.max", "400000 100000")
        self.assertEqual(resources.cgroup_cpus(self.dir), 4)
        self.write("sys/fs/cgroup/cpu.max", "max 100000")
        self.assertIsNone(resources.cgroup_cpus(self.dir))
        (self.dir / "sys/fs/cgroup/cpu.max").unlink()
        self.write("sys/fs/cgroup/cpu/cpu.cfs_quota_us", "250000")
        self.write("sys/fs/cgroup/cpu/cpu.cfs_period_us", "100000")
        self.assertEqual(resources.cgroup_cpus(self.dir), 3)
        self.write("sys/fs/cgroup/cpu/cpu.cfs_quota_us", "-1")
        self.assertIsNone(resources.cgroup_cpus(self.dir))

    def test_plans_fit_the_memory(self):
        with self.env():
            # The PC that ran out: 32 GB, 32 threads.
            plan = resources.plan(memory=31000, cpus=32)
            workers = resources.hostgen_workers(plan.hostgen, plan.compile * 512, memory=31000, cpus=32)
            worst = (plan.hostgen * (resources.HOSTGEN_MAIN_MB + workers * resources.HOSTGEN_WORKER_MB)
                     + plan.compile * 320)
            self.assertLessEqual(worst, 31000 - resources.RESERVE_MB)
            self.assertGreaterEqual(plan.hostgen * workers, 8)
            # A 4-thread, 16 GB box keeps every thread busy.
            plan = resources.plan(memory=15000, cpus=4)
            self.assertEqual(plan.compile, 4)
            self.assertEqual(resources.hostgen_workers(plan.hostgen, 4 * 512, memory=15000, cpus=4), 4)
            # 4 GB: one of each, never zero.
            small = resources.plan(memory=4000, cpus=8)
            self.assertEqual((small.hostgen, small.compile, small.link), (1, 1, 1))
            self.assertGreaterEqual(small.lto, 1)
            self.assertEqual(resources.hostgen_workers(1, 0, memory=1000, cpus=8), 1)
            # A disc's translation needs 12 GB a run.
            self.assertEqual(resources.plan(memory=60000, cpus=16, disc=True).hostgen, 2)
        with self.env(OPENRAC_BUILD_JOBS="2"):
            self.assertEqual(resources.plan(memory=64000, cpus=32).compile, 2)

    def test_plan_command(self):
        out = subprocess.run([sys.executable, str(ROOT / "tools/openrac_common/resources.py"), "plan"],
                             capture_output=True, text=True, check=True).stdout
        self.assertRegex(out, r"^hostgen=\d+ compile=\d+ link=\d+ lto=\d+ memory=\d+ cpus=\d+$")


if __name__ == "__main__":
    unittest.main()
