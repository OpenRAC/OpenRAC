"""Overrides packs (overrides.py): checking, adding from folders and zips, the
order and state file, and stacking them for the port's --mods. Synthetic files."""

import io
import json
import struct
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
import tempfile
import unittest
import zipfile

import overrides
from port import levels_format
from formats import png
from gltf import Gltf
from mesh import Mesh


def rgb_png(width: int, height: int, rgb) -> bytes:
    return png(width, height, 2, bytes(rgb) * (width * height))


def glb(joint_name: str = "joint_000") -> bytes:
    gltf = Gltf()
    mesh = Mesh("m", [(0, 0, 0), (1, 0, 0), (0, 1, 0)], [(0, 0)] * 3, normals=[(0, 0, 1)] * 3,
                skins=[((0, 256),)] * 3)
    mesh.add_face(("moby", 1), (0, 1, 2))
    index = gltf.mesh(mesh, {("moby", 1): gltf.material("moby_0001", "../textures/moby_0001.png")})
    joint = gltf.node(joint_name)
    gltf.node("m", index, skin=gltf.skin([joint], [[1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]]))
    return gltf.glb()


def terrain_glb(grid: int) -> bytes:
    """A terrain.glb as the import writes it: a GRID x GRID mesh of one fragment, lit by its colours."""
    gltf = Gltf()
    mesh = Mesh("Terrain_000", normals=[], colours=[])
    for j in range(grid):
        for i in range(grid):
            mesh.positions.append((i, j, 0.0))
            mesh.uvs.append((i / grid, j / grid))
            mesh.normals.append((0.0, 0.0, 1.0))
            mesh.colours.append((1.0, 1.0, 1.0, 1.0))
    for j in range(grid - 1):
        for i in range(grid - 1):
            a = j * grid + i
            mesh.add_face(("terrain", 0), (a, a + 1, a + grid))
            mesh.add_face(("terrain", 0), (a + 1, a + grid + 1, a + grid))
    gltf.node("Terrain_000", gltf.mesh(mesh, {("terrain", 0): gltf.material("terrain_0000",
                                                                             "textures/terrain_0000.png")}))
    return gltf.glb()


def write_pack(root: Path, name: str, files: dict, **fields) -> Path:
    manifest = {"format": 1, "game": "rac1", "version": "pal", "name": name, "author": "someone", **fields}
    root.mkdir(parents=True)
    (root / overrides.MANIFEST).write_text(json.dumps(manifest))
    for rel, data in files.items():
        (root / rel).parent.mkdir(parents=True, exist_ok=True)
        (root / rel).write_bytes(data)
    return root


def levels(root: Path, version: str = "pal", game: str = "rac1") -> Path:
    """A levels folder the stack is for: one level of GAME's from VERSION's disc, with nothing in it."""
    (root / "level_00").mkdir(parents=True)
    (root / "level_00/manifest.json").write_text(json.dumps(
        {"format": levels_format(game), "game": game, "version": version, "level": 0,
         "classes": {"moby": {}, "tie": {}, "shrub": {}}, "textures": []}))
    return root


def run(*argv) -> tuple[int, str]:
    with redirect_stdout(io.StringIO()) as out, redirect_stderr(io.StringIO()):
        code = overrides.main([str(a) for a in argv])
    return code, out.getvalue()


class PackTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.into = self.root / "overrides"

    def tearDown(self):
        self.tmp.cleanup()

    def test_check_lists_used_ignored_and_problems(self):
        pack = write_pack(self.root / "hd", "HD textures", {
            "level_00/textures/moby_0001.png": rgb_png(8, 8, (1, 2, 3)),
            "level_00/mobys/moby_0.glb": glb(),
            "level_03/mobys/moby_7.glb": glb("Bone"),
            "level_00/textures/broken.png": b"not a png",
            "README.md": b"hello", "notes/other.bin": b"?"})
        manifest, used, ignored, problems = overrides.check(pack)
        self.assertEqual(manifest["name"], "HD textures")
        self.assertEqual(used, ["level_00/mobys/moby_0.glb", "level_00/textures/moby_0001.png"])
        self.assertEqual(ignored, ["notes/other.bin"])
        self.assertEqual(len(problems), 2)
        self.assertTrue(any("joint_NNN" in p for p in problems))
        self.assertEqual(overrides.describe(used),
                         {"level_00": {"models": ["moby_0"], "textures": ["moby_0001"]}})

    def test_editor_props_and_skins_are_used(self):
        # The editor packs spinning props and moby skins beside the placements; a skin keeps its
        # own skeleton's names.
        asset = "0123456789abcdef01234567"
        pack = write_pack(self.root / "map", "Map", {
            "level_11/animated.json": b'{"format": 1, "objects": []}',
            f"level_11/animated/{asset}/model.glb": glb(),
            f"level_11/animated/{asset}/textures/static_{asset}.png": rgb_png(2, 2, (1, 2, 3)),
            "level_11/skins.json": b'{"format": 1, "skins": []}',
            f"level_11/skins/{asset}/model.glb": glb("Bone"),
            "level_11/animated/not-a-hash/model.glb": glb()})
        _, used, ignored, problems = overrides.check(pack)
        self.assertEqual(used, ["level_11/animated.json", f"level_11/animated/{asset}/model.glb",
                                f"level_11/animated/{asset}/textures/static_{asset}.png",
                                "level_11/skins.json", f"level_11/skins/{asset}/model.glb"])
        self.assertEqual(ignored, ["level_11/animated/not-a-hash/model.glb"])
        self.assertEqual(problems, [])

    def test_models_of_levels_before_the_metal_packets_are_flagged(self):
        for made, flagged in ((1, True), (2, False), (overrides.LEVELS_FORMAT, False)):
            pack = write_pack(self.root / f"made-{made}", "Old", {"level_00/mobys/moby_0.glb": glb()},
                              levels_format=made)
            problems = overrides.check(pack)[3]
            self.assertEqual(any("levels of format" in p for p in problems), flagged, made)

    def test_wrong_game_or_nothing_inside_is_refused(self):
        # Deadlocked is read from its NTSC-U and PAL discs, not a Japanese one; a game OpenRAC does
        # not know at all.
        for game, version in (("rac4", "jp"), ("rac9", "ntsc")):
            other = write_pack(self.root / f"{game}-{version}", "Other", {"level_00/textures/a.png": rgb_png(2, 2, (0, 0, 0))},
                               game=game, version=version)
            with self.assertRaisesRegex(overrides.PackError, "not a pack for a game OpenRAC reads"):
                overrides.check(other)
        empty = write_pack(self.root / "empty", "Empty", {"README.txt": b"x"})
        with self.assertRaisesRegex(overrides.PackError, "replaces nothing"):
            overrides.check(empty)
        with self.assertRaisesRegex(overrides.PackError, "not an overrides pack"):
            overrides.check(self.root)

    def test_zip_with_a_top_folder_and_zip_slip(self):
        archive = self.root / "pack.zip"
        with zipfile.ZipFile(archive, "w") as z:
            z.writestr("Cool Pack/" + overrides.MANIFEST,
                       json.dumps({"format": 1, "game": "rac1", "version": "pal", "name": "Cool"}))
            z.writestr("Cool Pack/level_01/textures/tie_0002.png", rgb_png(4, 4, (5, 5, 5)))
        new, ignored, problems = overrides.add(archive, self.into)
        self.assertEqual((new, ignored, problems), ("cool", [], []))
        self.assertTrue((self.into / "packs/cool/level_01/textures/tie_0002.png").is_file())
        bad = self.root / "bad.zip"
        with zipfile.ZipFile(bad, "w") as z:
            z.writestr(overrides.MANIFEST, json.dumps({"format": 1, "game": "rac1", "version": "pal", "name": "x"}))
            z.writestr("../evil.png", b"x")
        with self.assertRaisesRegex(overrides.PackError, "outside its folder"):
            overrides.add(bad, self.into)

    def test_order_state_and_remove(self):
        for name in ("One", "Two", "Three"):
            overrides.add(write_pack(self.root / name, name, {"level_00/textures/x.png": rgb_png(2, 2, (1, 1, 1))}),
                          self.into)
        self.assertEqual(run("move", "three", "first", "--into", self.into)[0], 0)
        self.assertEqual(run("disable", "one", "--into", self.into)[0], 0)
        state = overrides.load_state(self.into)
        self.assertEqual(state["packs"], [{"id": "three", "enabled": True}, {"id": "one", "enabled": False},
                                          {"id": "two", "enabled": True}])
        self.assertEqual(run("remove", "two", "--into", self.into)[0], 0)
        self.assertFalse((self.into / "packs/two").exists())
        self.assertEqual([p["id"] for p in overrides.load_state(self.into)["packs"]], ["three", "one"])
        self.assertEqual(run("enable", "nope", "--into", self.into)[0], 1)
        # A second pack of the same name gets an id of its own.
        new, _, _ = overrides.add(write_pack(self.root / "again", "One", {"level_00/textures/x.png":
                                                                          rgb_png(2, 2, (1, 1, 1))}), self.into)
        self.assertEqual(new, "one-2")

    def test_stack_layers_packed_levels_and_packs_in_order(self):
        packed = self.root / "packed"
        (packed / "level_02").mkdir(parents=True)
        (packed / "level_02/gameplay_pal.wad").write_bytes(b"packed")
        (packed / "level_02/placements.json").write_text("{}")
        (packed / "patches.tsv").write_text("# header\n100\t4\tlevel_02/gameplay_pal.wad\n")
        (packed / "changes.txt").write_text("not for the port\n")
        red, blue = rgb_png(2, 2, (255, 0, 0)), rgb_png(4, 4, (0, 0, 255))
        overrides.add(write_pack(self.root / "a", "Red", {"level_00/textures/x.png": red,
                                                          "level_00/mobys/moby_0.glb": glb()}), self.into)
        overrides.add(write_pack(self.root / "b", "Blue", {"level_00/textures/x.png": blue}), self.into)
        overrides.add(write_pack(self.root / "c", "Off", {"level_00/textures/y.png": blue}), self.into)
        run("disable", "off", "--into", self.into)
        out = self.root / "mods"
        pal = levels(self.root / "levels")
        code, text = run("stack", "--into", self.into, "--out", out, "--packed", packed, "--levels", pal)
        self.assertEqual(code, 0, text)
        self.assertEqual((out / "level_00/textures/x.png").read_bytes(), blue)  # the later pack wins
        self.assertTrue((out / "level_00/mobys/moby_0.glb").is_file())
        self.assertFalse((out / "level_00/textures/y.png").exists())
        self.assertFalse((out / "changes.txt").exists())
        self.assertEqual((out / "level_02/gameplay_pal.wad").read_bytes(), b"packed")
        self.assertIn("100\t4\tlevel_02/gameplay_pal.wad", (out / "patches.tsv").read_text())
        summary = json.loads((out / "stack.json").read_text())
        self.assertEqual([layer["id"] for layer in summary["layers"]], ["packed", "red", "blue"])
        self.assertTrue(any("Blue wins over red" in note for note in summary["notes"]))
        # Stacked again: replaced whole; a folder it did not make is refused.
        run("disable", "blue", "--into", self.into)
        overrides.stack(self.into, out, packed)
        self.assertEqual((out / "level_00/textures/x.png").read_bytes(), red)
        stranger = self.root / "stranger"
        stranger.mkdir()
        with self.assertRaisesRegex(overrides.PackError, "not made by this tool"):
            overrides.stack(self.into, stranger)
        # A folder per disc: the stack made before them, straight in mods/, is made again in mods/pal.
        overrides.stack(self.into, out / "pal", packed, pal)
        self.assertEqual(sorted(p.name for p in out.iterdir()), ["pal"])
        self.assertEqual((out / "pal/level_00/textures/x.png").read_bytes(), red)

    def test_a_layer_says_whether_it_changes_the_game_and_holds_the_same_on_either_disc(self):
        packed = self.root / "packed"
        (packed / "level_00").mkdir(parents=True)
        (packed / "level_00" / "gameplay_pal.wad").write_bytes(b"wad")
        (packed / "packed.json").write_text('{"version": "pal"}')
        summary = overrides.stack(None, self.root / "mods", packed)
        layer = summary["layers"][0]
        self.assertEqual((layer["id"], layer["gameplay"]), ("packed", True))
        self.assertEqual(len(layer["digest"]), 64)
        (packed / "level_00" / "gameplay_pal.wad").write_bytes(b"wa2")
        other = overrides.stack(None, self.root / "mods2", packed)["layers"][0]
        self.assertNotEqual(layer["digest"], other["digest"])
        # A picture alone changes nothing a party shares, and its number stays out of the file.
        (packed / "level_00" / "gameplay_pal.wad").unlink()
        (packed / "level_00" / "textures").mkdir()
        (packed / "level_00" / "textures" / "x.png").write_bytes(b"p")
        looks = overrides.stack(None, self.root / "mods3", packed)["layers"][0]
        self.assertEqual(looks["gameplay"], False)
        self.assertNotIn("digest", looks)

    def test_packed_levels_of_the_other_disc_are_left_out(self):
        packed = self.root / "packed"
        (packed / "level_02").mkdir(parents=True)
        (packed / "level_02/gameplay_ntsc.wad").write_bytes(b"packed")
        (packed / "patches.tsv").write_text("100\t4\tlevel_02/gameplay_ntsc.wad\n")
        (packed / overrides.PACKED).write_text(json.dumps({"game": "rac1", "version": "ntsc"}))
        summary = overrides.stack(None, self.root / "mods", packed, levels(self.root / "levels"))
        self.assertEqual(summary["files"], {})
        self.assertEqual(summary["skipped"]["packed"], ["level_02/gameplay_ntsc.wad", "patches.tsv"])
        self.assertTrue(any("pack them again" in n for n in summary["notes"]))
        summary = overrides.stack(None, self.root / "mods-us", packed, levels(self.root / "us", "ntsc"))
        self.assertEqual(summary["files"], {"level_02/gameplay_ntsc.wad": "packed"})

    def test_packed_levels_of_a_newer_format_are_refused(self):
        packed = self.root / "packed"
        (packed / "level_02").mkdir(parents=True)
        (packed / overrides.PACKED).write_text(json.dumps({"format": overrides.PACKED_FORMAT + 1, "game": "rac1",
                                                           "version": "ntsc"}))
        with self.assertRaisesRegex(overrides.PackError, "newer OpenRAC Editor"):
            overrides.stack(None, self.root / "mods", packed, levels(self.root / "us", "ntsc"))

    def test_later_games_packs_hold_textures_and_models(self):
        pack = write_pack(self.root / "gc", "GC textures", {
            "level_01/textures/moby_0001.png": rgb_png(8, 8, (1, 2, 3)),
            "level_01/mobys/moby_500.glb": glb(),
            "level_01/placements.json": b"{}"}, game="rac2", version="ntsc")
        manifest, used, ignored, problems = overrides.check(pack)
        self.assertEqual(used, ["level_01/mobys/moby_500.glb", "level_01/textures/moby_0001.png"])
        self.assertEqual(ignored, ["level_01/placements.json"])
        self.assertTrue(any("not packed back yet" in p for p in problems))

    def test_going_commando_packs_for_every_disc(self):
        red = rgb_png(2, 2, (255, 0, 0))
        for version in ("ntsc", "pal", "ntsc2"):
            into = self.root / f"into-{version}"
            overrides.add(write_pack(self.root / f"gc-{version}", "Going", {"level_00/textures/x.png": red},
                                     game="rac2", version=version), into)
            summary = overrides.stack(into, self.root / f"mods-{version}", None,
                                      levels(self.root / f"gc-levels-{version}", version, "rac2"))
            self.assertEqual(summary["files"], {"level_00/textures/x.png": "going"}, version)

    def test_going_commando_and_up_your_arsenal_packs_change_sounds_and_deadlocked_does_not_yet(self):
        import io, wave
        buffer = io.BytesIO()
        with wave.open(buffer, "wb") as out:
            out.setnchannels(1)
            out.setsampwidth(2)
            out.setframerate(22050)
            out.writeframes(b"\x00\x01" * 2205)
        sound = {"audio/0123456789abcdef.wav": buffer.getvalue()}
        gc = write_pack(self.root / "gc-voices", "AI voices", sound, game="rac2", version="ntsc")
        manifest, used, ignored, problems = overrides.check(gc)
        self.assertEqual((used, ignored, problems), (["audio/0123456789abcdef.wav"], [], []))
        overrides.add(gc, self.into)
        summary = overrides.stack(self.into, self.root / "mods-gc", None, levels(self.root / "gc-levels", "ntsc", "rac2"))
        self.assertEqual(summary["files"], {"audio/0123456789abcdef.wav": "ai-voices"})
        self.assertTrue((self.root / "mods-gc" / "audio" / "0123456789abcdef.wav").is_file())
        uya = write_pack(self.root / "uya", "UYA voices", sound, game="rac3", version="ntsc")
        self.assertEqual(overrides.check(uya)[1:], (["audio/0123456789abcdef.wav"], [], []))
        deadlocked = write_pack(self.root / "dl", "DL voices", sound, game="rac4", version="ntsc")
        with self.assertRaisesRegex(overrides.PackError, "replaces nothing"):
            overrides.check(deadlocked)

    def test_a_pack_goes_to_its_own_game_s_levels_only(self):
        red = rgb_png(2, 2, (255, 0, 0))
        overrides.add(write_pack(self.root / "gc", "Going", {"level_00/textures/x.png": red},
                                 game="rac2", version="ntsc"), self.into)
        overrides.add(write_pack(self.root / "rc", "First", {"level_00/textures/y.png": red}), self.into)
        summary = overrides.stack(self.into, self.root / "mods-gc", None,
                                  levels(self.root / "gc-levels", "ntsc", "rac2"))
        self.assertEqual(summary["files"], {"level_00/textures/x.png": "going"})
        self.assertEqual(summary["skipped"]["first"], ["level_00/textures/y.png"])
        self.assertTrue(any("is a pack for Ratchet & Clank, not for Ratchet & Clank: Going Commando" in n
                            for n in summary["notes"]))
        summary = overrides.stack(self.into, self.root / "mods-rc", None, levels(self.root / "rc-levels"))
        self.assertEqual(summary["files"], {"level_00/textures/y.png": "first"})

    def test_terrain_is_checked_described_and_stacked_later_wins(self):
        coarse, dense = terrain_glb(2), terrain_glb(5)
        a = write_pack(self.root / "a", "Coarse", {"level_00/terrain.glb": coarse})
        manifest, used, ignored, problems = overrides.check(a)
        self.assertEqual((used, ignored, problems), (["level_00/terrain.glb"], [], []))
        self.assertEqual(overrides.describe(used), {"level_00": {"models": ["terrain"]}})
        skinned = write_pack(self.root / "skinned", "Skinned", {"level_00/terrain.glb": glb(),
                                                                "level_00/textures/x.png": rgb_png(2, 2, (0, 0, 0))})
        self.assertTrue(any("terrain has no bones" in p for p in overrides.check(skinned)[3]))
        overrides.add(a, self.into)
        overrides.add(write_pack(self.root / "b", "Dense", {"level_00/terrain.glb": dense}), self.into)
        summary = overrides.stack(self.into, self.root / "mods", None, levels(self.root / "levels"))
        self.assertEqual(summary["files"], {"level_00/terrain.glb": "dense"})
        self.assertEqual((self.root / "mods/level_00/terrain.glb").read_bytes(), dense)
        self.assertTrue(any("Dense wins over coarse" in note for note in summary["notes"]))
        # The later games' packs may hold a terrain as they hold models.
        gc = write_pack(self.root / "gc", "GC ground", {"level_01/terrain.glb": dense}, game="rac2", version="ntsc")
        self.assertEqual(overrides.check(gc)[1], ["level_01/terrain.glb"])

    def test_stack_with_nothing_still_writes_an_empty_list(self):
        out = self.root / "mods"
        overrides.stack(None, out, None)
        self.assertTrue((out / "patches.tsv").read_text().startswith("#"))

    def test_virtual_sector_ranges_have_no_1024_entry_ceiling(self):
        packed = self.root / "packed"
        rows = [f"{0x10000000 + i}\t1\tlevel_00/gameplay_pal.wad" for i in range(1025)]
        write_pack(packed, "Large sector map", {
            "level_00/gameplay_pal.wad": bytes(2048),
            "virtual.tsv": ("\n".join(rows) + "\n").encode()})
        (packed / overrides.PACKED).write_text(json.dumps({"game": "rac1", "version": "pal"}))
        _, used, _, problems = overrides.check(packed)
        self.assertIn("virtual.tsv", used)
        self.assertEqual(problems, [])
        out = self.root / "mods"
        overrides.stack(None, out, packed)
        mapped = [line for line in (out / "virtual.tsv").read_text().splitlines() if line and not line.startswith("#")]
        self.assertEqual(len(mapped), 1025)

    def test_fixed_core_layer_supersedes_expanded_data_and_restores_header(self):
        packed = self.root / "packed"
        packed.mkdir()
        (packed / overrides.PACKED).write_text(json.dumps({"game": "rac1", "version": "pal"}))
        header = bytearray(0x2434)
        struct.pack_into("<II", header, 8, 0x10000000, 2)
        (packed / "level_00").mkdir()
        (packed / "level_00/header_pal.bin").write_bytes(header)
        (packed / "level_00/data_pal.bin").write_bytes(bytes(4096))
        (packed / "patches.tsv").write_text("10\t5\tlevel_00/header_pal.bin\n")
        (packed / "virtual.tsv").write_text(
            f"{0x10000000}\t2\tlevel_00/data_pal.bin\t0\t0\t100\t5\n")
        later = write_pack(self.root / "fixed", "Fixed collision", {
            "level_00/core_pal.bin": bytes(2048),
            "patches.tsv": b"100\t1\tlevel_00/core_pal.bin\n"})
        overrides.add(later, self.into)
        out = self.root / "mods"
        overrides.stack(self.into, out, packed)
        self.assertEqual((out / "virtual.tsv").read_text().splitlines()[1:], [])
        self.assertEqual((out / "patches.tsv").read_text().splitlines()[1:],
                         ["100\t1\tlevel_00/core_pal.bin"])
        self.assertFalse((out / "level_00/header_pal.bin").exists())

    def test_independent_expanded_levels_are_rebased_to_distinct_stack_ranges(self):
        packed = self.root / "packed"
        packed.mkdir()
        (packed / overrides.PACKED).write_text(json.dumps({"game": "rac1", "version": "pal"}))
        (packed / "level_00").mkdir()
        (packed / "level_00/header_pal.bin").write_bytes(bytes(0x2434))
        (packed / "level_00/data_pal.bin").write_bytes(bytes(4096))
        (packed / "patches.tsv").write_text("10\t5\tlevel_00/header_pal.bin\n")
        (packed / "virtual.tsv").write_text(
            f"{0x10000000}\t2\tlevel_00/data_pal.bin\t0\t0\t100\t5\n")
        later = write_pack(self.root / "other-level", "Another expanded level", {
            "level_01/header_pal.bin": bytes(0x2434),
            "level_01/data_pal.bin": bytes(4096),
            "patches.tsv": b"20\t5\tlevel_01/header_pal.bin\n",
            "virtual.tsv": f"{0x10000000}\t2\tlevel_01/data_pal.bin\t1\t0\t200\t5\n".encode()})
        overrides.add(later, self.into)
        out = self.root / "mods"
        overrides.stack(self.into, out, packed)
        rows = [line.split("\t") for line in (out / "virtual.tsv").read_text().splitlines()
                if line and not line.startswith("#")]
        self.assertEqual([int(row[0]) for row in rows], [0x10000000, 0x10000002])
        for level, first in ((0, 0x10000000), (1, 0x10000002)):
            header = (out / f"level_{level:02}/header_pal.bin").read_bytes()
            self.assertEqual(struct.unpack_from("<II", header, 8), (first, 2))

    def test_zip_command_round_trips(self):
        overrides.add(write_pack(self.root / "p", "Share me", {"level_00/textures/x.png": rgb_png(2, 2, (3, 3, 3))}),
                      self.into)
        archive = self.root / "share.zip"
        self.assertEqual(run("zip", "share-me", archive, "--into", self.into)[0], 0)
        manifest, used, _, _ = overrides.check(archive)
        self.assertEqual((manifest["name"], used), ("Share me", ["level_00/textures/x.png"]))


if __name__ == "__main__":
    unittest.main()


class PreviewTests(unittest.TestCase):
    """A modder's textures shown in OpenRAC Editor's level projects, and taken back out."""

    def test_preview_and_undo(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            textures = root / "projects" / "level_03" / "levels" / "level_03" / "textures"
            textures.mkdir(parents=True)
            (textures / "terrain_0001.png").write_bytes(b"small")
            (textures / "moby_0002.png").write_bytes(b"kept")
            mods = root / "mods" / "level_03" / "textures"
            mods.mkdir(parents=True)
            (mods / "terrain_0001.png").write_bytes(b"four times larger")
            (mods / "moby_ovr_abc.png").write_bytes(b"a model's own picture")
            counts = overrides.preview(root / "mods", root / "projects")
            self.assertEqual((counts["shown"], counts["left_out"]), (1, 1))
            self.assertEqual((textures / "terrain_0001.png").read_bytes(), b"four times larger")
            self.assertEqual((textures / ".originals" / "terrain_0001.png").read_bytes(), b"small")
            # Shown again (another pack on top): the extractor's original stays the one kept.
            (mods / "terrain_0001.png").write_bytes(b"newer")
            overrides.preview(root / "mods", root / "projects")
            self.assertEqual((textures / ".originals" / "terrain_0001.png").read_bytes(), b"small")
            counts = overrides.preview(None, root / "projects", undo=True)
            self.assertEqual(counts["restored"], 1)
            self.assertEqual((textures / "terrain_0001.png").read_bytes(), b"small")
            self.assertEqual((textures / "moby_0002.png").read_bytes(), b"kept")
            self.assertFalse((textures / ".originals").exists())
