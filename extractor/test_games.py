"""The game/format table and what the shared readers do with each game's values.

Synthetic records only: the fixtures of the readers' own tests, laid out as the later games
lay them out (games.py says where); no disc data.
"""

import json
import math
from pathlib import Path
import struct
import unittest

from formats import FormatError
import games
from games import RAC1, RAC2, RAC3, RAC4
from levelwrite import problem_summary
from level import unswizzle
from moby_anim import bind_pose
from mobys import moby_instances
from shrubs import shrub_instances
from sky import sky
from ties import MULTIPASS_COLOUR, REFLECTION_SLOT, tie_instances, tie_mesh
import wads
import test_moby_anim
import test_sky
import test_ties

ROOT = Path(__file__).resolve().parents[1]


class TableTests(unittest.TestCase):
    def test_ratchet_and_clank_keeps_the_values_the_readers_had(self):
        self.assertEqual((RAC1.ties, RAC1.shrubs, RAC1.mobys, RAC1.tie_record), (0x34, 0x3c, 0x44, 0xe0))
        self.assertEqual((RAC1.moby.size, RAC1.moby.layout), (0x78, "<7if4i3f3f2if4i3i2i"))
        self.assertEqual((RAC1.tie_header.packet_count, RAC1.tie_header.texture_count, RAC1.tie_header.ad_gifs,
                          RAC1.tie_header.normals), (0x20, 0x23, 0x2c, 0x0c))
        self.assertTrue(RAC1.tie_ambient and RAC1.gadgets and RAC1.ratchet_sequences and RAC1.moby_glow)
        self.assertTrue(RAC1.lighting and RAC1.class_names and RAC1.packable)
        self.assertFalse(RAC1.lenient or RAC1.stash or RAC1.compact_vertex_table or RAC1.swizzled_textures)

    def test_later_games_are_early_access(self):
        for fmt in (RAC2, RAC3, RAC4):
            with self.subTest(fmt.game):
                self.assertTrue(fmt.lenient and fmt.stash and fmt.compact_vertex_table)
                self.assertFalse(fmt.packable or fmt.lighting or fmt.class_names or fmt.gadgets)
                self.assertEqual(fmt.tie_record, 0x60)
        self.assertEqual((RAC2.moby.size, RAC3.moby.size, RAC4.moby.size), (0x88, 0x88, 0x70))
        self.assertEqual((RAC4.ties, RAC4.shrubs, RAC4.mobys), (0x08, 0x14, 0x30))
        self.assertTrue(RAC4.swizzled_textures and RAC4.skeleton_3x4 and not RAC4.ratchet_sequences)

    def test_going_commando_lights_its_terrain_and_shrubs(self):
        # Its terrain and shrubs are lit at level load as Ratchet & Clank's (checked byte for byte
        # against the console's memory in levels 0, 3, 4 and 22), by its own (cos, sin) table.
        self.assertTrue(RAC2.world_lighting and not RAC2.lighting)
        self.assertFalse(RAC1.world_lighting or RAC4.world_lighting)
        # Up Your Arsenal's are lit the same way (its PatchTfragVertexLighting and shrub lighting
        # are Going Commando's instructions), by the table in each level's own program.
        self.assertTrue(RAC3.world_lighting and not RAC3.lighting)
        self.assertEqual(wads.RAC2_NTSC.normal_table, 0x238F00)
        # Where func_002F0468 forms it in the PAL and v2.00 executables.
        self.assertEqual((wads.RAC2_PAL.normal_table, wads.RAC2_NTSC2.normal_table), (0x238F00, 0x238E80))
        self.assertEqual((wads.RAC3_NTSC.normal_table, wads.RAC4_NTSC.normal_table), (0, 0))

    def test_records_lay_out_their_fields(self):
        for record in (games.RAC1_MOBY, games.GC_MOBY, games.UYA_MOBY, games.DL_MOBY):
            with self.subTest(size=record.size):
                self.assertEqual(struct.calcsize(record.layout), record.size)
                self.assertEqual(record.fields[0], "size")
                for name in ("class_id", "spawn_id", "group", "pvar_index", "x", "rz", "scale", "r", "b"):
                    self.assertIn(name, record.fields)
                self.assertTrue(set(record.usual) <= set(record.fields))
        with self.assertRaises(ValueError):
            games.MobyRecord(0x10, "<4i", ("size",))

    def test_level_names_and_versions(self):
        self.assertEqual(RAC1.level_name(0), "Veldin")
        self.assertEqual(RAC2.level_name(30), "Insomniac Museum")
        self.assertEqual(RAC3.level_name(1), "Veldin")
        self.assertEqual(RAC4.level_name(42), "Catacrom Graveyard (multiplayer)")
        self.assertEqual(RAC4.level_name(99), "Level 99")
        self.assertTrue(games.known("rac1", "pal") and games.known("rac3", "ntsc") and games.known("rac3", "pal"))
        self.assertTrue(all(games.known("rac2", v) for v in ("ntsc", "pal", "ntsc2")))
        self.assertTrue(games.known("rac4", "ntsc") and games.known("rac4", "pal"))
        self.assertFalse(games.known("rac4", "jp") or games.known("rac9", "ntsc"))
        self.assertEqual(games.title("rac4"), "Ratchet: Deadlocked")
        self.assertEqual(games.of(object()), RAC1)

    def test_game_json_agrees(self):
        for game, versions in games.VERSIONS.items():
            catalogue = json.loads((ROOT / "games" / game / "game.json").read_text())
            # Every version but those only recognised for extraction (no source, no port).
            mapped = [name for name, entry in catalogue["versions"].items()
                      if entry.get("source") or "port" in entry]
            self.assertEqual(sorted(mapped), sorted(versions), game)
        for version in wads.VERSIONS:
            catalogue = json.loads((ROOT / "games" / version.game / "game.json").read_text())
            entry = catalogue["versions"][version.key]
            self.assertEqual((entry["serial"], entry["boot"]["size"], entry["boot"]["sha1"]),
                             (version.executable, version.executable_size, version.executable_sha1))
            self.assertEqual(catalogue["title"], games.FORMATS[version.game].title)


class SwizzleTests(unittest.TestCase):
    def test_both_directions_are_one_permutation_and_its_inverse(self):
        for width, height in ((32, 4), (64, 8), (128, 32)):
            with self.subTest(size=(width, height)):
                pixels = bytes(i * 7 % 256 for i in range(width * height))
                rows = unswizzle(pixels, width)
                self.assertEqual(sorted(rows), sorted(pixels))
                self.assertEqual(unswizzle(rows, width, inverse=True), pixels)

    def test_the_first_bytes_of_a_block(self):
        # Stored bytes 0..3 spread four columns apart, the odd ones two rows down; byte 16, the
        # next run, is turned by one place (Wrench's map_pixel_index_rac4, worked by hand for a
        # 32-wide texture).
        stored = bytearray(32 * 4)
        for i in (0, 1, 2, 3, 16):
            stored[i] = 10 + i
        rows = unswizzle(bytes(stored), 32)
        self.assertEqual(rows[0], 10)
        self.assertEqual([rows.index(v) for v in (11, 12, 13, 26)], [2 * 32 + 4, 8, 2 * 32 + 12, 4])


def gc_tie(winding: int = 0, game=RAC2) -> bytearray:
    """test_ties' tie, with the class header laid out as Going Commando's on: packet count at
    0x0c, texture count at 0x0f, AD GIF records' offset at 0x1c."""
    data = test_ties.fixture()
    count, textures, gifs = data[0x20], data[0x23], struct.unpack_from("<I", data, 0x2c)[0]
    data[0x20], data[0x23] = 0, 0
    struct.pack_into("<I", data, 0x2c, 0)
    data[0x0c], data[0x0f] = count, textures
    struct.pack_into("<I", data, 0x1c, gifs)
    data[0xaf] = winding  # The first strip's last byte.
    # Packet byte 10 is the packet's vertex (colour) count from Going Commando on.
    table, = struct.unpack_from("<I", data, 0)
    for p in range(count):
        entry = table + 16 * p
        start = table + struct.unpack_from("<I", data, entry)[0]
        dinky = data[start + 0x28]
        fat = (data[entry + 9] * 16 - (dinky - 4) * 8) // 24
        data[entry + 10] = (dinky - 4) // 2 + fat
    return data


# A multipass block's normals: +x, +y, -x, +z and -y, x and y in 11 bits each and z in 10.
PACKED_NORMALS = (0x3ff, 0x3ff << 11, 0x401, 0x1ff << 22, 0x401 << 11)


class ReaderTests(unittest.TestCase):
    def test_tie_normals_follow_the_colour_remap_in_packet_order(self):
        data = gc_tie()
        records = len(data)
        struct.pack_into("<I", data, 0x34, records)
        struct.pack_into("<H", data, 0x38, 3)
        struct.pack_into("<H", data, 0x2a, 24)
        for normal_code in (0, 64, 64 << 8):
            data += struct.pack("<3hH", 0, 0, 0, normal_code)
        data += bytes([3]) + bytes(31)  # One 48-byte remap chunk.
        data += struct.pack("<8H", 4, 4, 4, 0, 0, 0, 2, 0)
        data += struct.pack("<HH", 2 << 2, 2 << 2)  # Slot 2 (+Z) at vertex 2.
        data += struct.pack("<I", 1 << 14)  # Equal +X and +Y at vertex 0.
        data += struct.pack("<I", (1 << 14) | (1 << 2))  # Three +Y, one +X at vertex 1.
        data += bytes(20)

        for fmt in (RAC2, RAC3):
            with self.subTest(game=fmt.game):
                mesh = tie_mesh(data, test_ties.REMAP, "tie", fmt)
                self.assertEqual(mesh.light_slots, [1, 2, 0, 1, 3, 4])
                expected = [(1 / math.sqrt(10), 3 / math.sqrt(10), 0), (0, 0, 1),
                            (1 / math.sqrt(2), 1 / math.sqrt(2), 0)]
                for index, normal in enumerate(expected):
                    for value, component in zip(mesh.normals[index], normal):
                        self.assertAlmostEqual(value, component)
                self.assertEqual(mesh.normals[3], mesh.normals[0])
                self.assertEqual(mesh.normals[4:], [(0, 0, 0)] * 2)

    def test_tie_class_header_and_winding_flag(self):
        rac1 = tie_mesh(test_ties.fixture(), test_ties.REMAP, "tie")
        rac2 = tie_mesh(gc_tie(), test_ties.REMAP, "tie", RAC2)
        self.assertEqual((rac2.positions, rac2.faces), (rac1.positions, rac1.faces))
        # Going Commando: a vertex's place in its class's colour run, each packet's vertices in
        # their own order after the packets before (a vertex written twice keeps its one place).
        self.assertEqual(sorted(set(rac2.light_slots)), list(range(len(set(rac2.light_slots)))))
        # Up Your Arsenal: the same colour run (its PatchTieVertexLighting is Going Commando's);
        # Deadlocked's ties take one slot.
        self.assertEqual(tie_mesh(gc_tie(), test_ties.REMAP, "tie", RAC3).light_slots, rac2.light_slots)
        self.assertEqual(set(tie_mesh(gc_tie(), test_ties.REMAP, "tie", RAC4).light_slots), {0})
        with self.assertRaises(Exception):
            tie_mesh(gc_tie(winding=32), test_ties.REMAP, "tie", RAC2)  # Going Commando: 0 or 1 only.
        turned = tie_mesh(gc_tie(winding=32), test_ties.REMAP, "tie", RAC3)
        self.assertEqual(turned.faces[("tie", 7)], [(2, 1, 0)])

    def test_tie_multipass_covers_its_shaders_faces(self):
        # Going Commando's second pass (packet byte 0xb): shader 1's faces drawn again with
        # material 1, which blends 0xA8 (Cs x FIX 0x80), so they show it, with the pass's normals and
        # its unlit colour. Shader 2's pass (material 0) blends as the GS reads 0: not drawn.
        data = gc_tie()
        struct.pack_into("<IIB", data, 0x120 + 80 + 64, 0xA8, 0x80, 0x42)
        block = len(data)
        data[0x74], data[0x7b], data[0x7e], data[0x7f] = 2, (block - 0x80) // 16, 1, 2
        data += struct.pack("<4I", 80, 0, 0, 0) + bytes((255, 255, 255, 128)) + bytes(12)
        data += struct.pack("<4I", 4, 1, 0, 0)
        data += struct.pack("<5I", *PACKED_NORMALS) + bytes(12)
        mesh = tie_mesh(data, test_ties.REMAP, "tie", RAC2)
        self.assertEqual(mesh.faces, {("tie", 8, 0, True): [(0, 1, 2), (3, 4, 5)]})
        self.assertEqual(mesh.normals[:3], [(0.0, 1.0, 0.0), (-1.0, 0.0, 0.0), (1.0, 0.0, 0.0)])
        self.assertEqual(mesh.light_slots[:3], [REFLECTION_SLOT] * 3)
        self.assertEqual(mesh.colours, [MULTIPASS_COLOUR] * 3 + [(1.0, 1.0, 1.0, 1.0)] * 3)
        # A kind (byte 0xe) without bit 0 holds STs, mapped by a table not read here: left out.
        data[0x7e] = 4
        self.assertIsNone(tie_mesh(data, test_ties.REMAP, "tie", RAC2).colours)
        data[0x7e] = 1
        struct.pack_into("<I", data, block + 0x20, 3)
        with self.assertRaisesRegex(FormatError, "multipass"):
            tie_mesh(data, test_ties.REMAP, "tie", RAC2)

    def test_tie_multipass_adds_its_faces_over_the_shaders(self):
        # Shader 2's pass is material 0, which blends 0x68 with FIX 0x66 (Cs x FIX + Cd): its faces
        # stay, and copies of them with the pass's material, normals and colour are added over them.
        data = gc_tie()
        struct.pack_into("<IIB", data, 0x120 + 64, 0x68, 0x66, 0x42)
        block = len(data)
        data[0x74], data[0x7b], data[0x7e], data[0x7f] = 2, (block - 0x80) // 16, 1, 2
        data += struct.pack("<4I", 160, 0, 0, 0) + bytes((255, 255, 255, 128)) + bytes(12)
        data += struct.pack("<4I", 4, 1, 0, 0)
        data += struct.pack("<5I", *PACKED_NORMALS) + bytes(12)
        # Shader 1's pass names no material of this class: refused.
        with self.assertRaisesRegex(FormatError, "material source"):
            tie_mesh(data, test_ties.REMAP, "tie", RAC2)
        struct.pack_into("<I", data, block, 0)
        mesh = tie_mesh(data, test_ties.REMAP, "tie", RAC2)
        self.assertEqual(mesh.faces, {("tie", 7, 0, False, 0x66): [(3, 4, 5), (9, 10, 11)],
                                      ("tie", 7): [(0, 1, 2)], ("tie", 8): [(6, 7, 8)]})
        self.assertEqual(mesh.positions[9:], mesh.positions[6:9])
        self.assertEqual(mesh.normals[9:], [(0.0, 1.0, 0.0), (0.0, 0.0, 1.0), (0.0, -1.0, 0.0)])
        self.assertEqual(mesh.light_slots[9:], [REFLECTION_SLOT] * 3)
        self.assertEqual(mesh.colours[9:], [MULTIPASS_COLOUR] * 3)

    def test_tie_and_shrub_instances_of_the_later_games(self):
        data = bytearray(0x40 + 0x60 + 0x70 + 0x20)
        struct.pack_into("<I", data, RAC2.ties, 0x40)
        struct.pack_into("<I", data, 0x40, 1)
        struct.pack_into("<4i", data, 0x50, 42, 140, 0, 3)
        struct.pack_into("<16f", data, 0x60, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 5, 6, 7, 0.01)
        struct.pack_into("<2i", data, 0x50 + 0x50, 9, 1234)
        tie, = tie_instances(bytes(data), {42}, RAC2)
        self.assertEqual((tie["directional_lights"], tie["uid"], tie["ambient"]), (9, 1234, None))
        problems = []
        self.assertEqual(tie_instances(bytes(data), {43}, RAC2, problems), [])
        self.assertEqual(len(problems), 1)
        shrubs = bytearray(0x100)
        struct.pack_into("<I", shrubs, RAC4.shrubs, 0x20)
        struct.pack_into("<I", shrubs, 0x20, 1)
        struct.pack_into("<if", shrubs, 0x30, 8, 50.0)
        struct.pack_into("<16f", shrubs, 0x40, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0.01)
        shrub, = shrub_instances(bytes(shrubs), {8}, RAC4)
        self.assertEqual((shrub["class_id"], shrub["draw_distance"]), (8, 50.0))

    def test_moby_records_of_each_game(self):
        for fmt in (RAC2, RAC3, RAC4):
            with self.subTest(fmt.game):
                record = fmt.moby
                values = {name: 0 for name in record.fields}
                values.update(record.usual)
                values.update(size=record.size, class_id=500, spawn_id=7, group=-1, pvar_index=3, scale=2.0,
                              x=1.0, y=2.0, z=3.0, r=10, g=20, b=30, bolts=5)
                packed = struct.pack(record.layout, *(values[name] for name in record.fields))
                gameplay = bytearray(0x100) + struct.pack("<i12x", 1) + packed
                struct.pack_into("<I", gameplay, fmt.mobys, 0x100)
                moby, = moby_instances(bytes(gameplay), fmt)
                self.assertEqual((moby["class_id"], moby["scale"], moby["matrix"][12:15]), (500, 2.0, [1.0, 2.0, 3.0]))
                self.assertEqual(moby["fields"], {"spawn_id": 7, "group": -1, "pvar_index": 3,
                                                  "colour": [10, 20, 30], "bolts": 5})

    def test_sky_shell_header_of_up_your_arsenal_and_deadlocked(self):
        data = test_sky.fixture()
        struct.pack_into("<hh", data, 0x80, 1, 0)  # Two s16 then the shell's rotation.
        struct.pack_into("<3h", data, 0x84, 101, 200, 300)
        self.assertEqual(len(sky(bytes(data), RAC3).shells[0].faces[("sky", 0)]), 1)
        with self.assertRaises(Exception):
            sky(bytes(data))  # Read as two s32, the odd rotation makes the shell untextured.

    def test_deadlocked_skeleton_rows(self):
        data = bytearray(test_moby_anim.fixture())
        expected = bind_pose(bytes(data), 2, 0x100, 0x180)
        # The same matrices as three rows of four floats, translation in the fourth column.
        for j in range(2):
            rows = [struct.unpack_from("<4f", data, 0x100 + j * 64 + r * 16) for r in range(4)]
            packed = b"".join(struct.pack("<4f", *rows[r][:3], rows[3][r]) for r in range(3))
            data[0x300 + j * 48:0x300 + (j + 1) * 48] = packed
        # Parents by number: 0x7f for none, joint 0 with bit 7 set (Wrench's recover_moby_joints).
        struct.pack_into("<I", data, 0x18c, 0x7f)
        struct.pack_into("<I", data, 0x19c, 0x80)
        joints, rest = bind_pose(bytes(data), 2, 0x300, 0x180, three_rows=True)
        self.assertEqual(rest, expected[1])
        for mine, theirs in zip(joints, expected[0]):
            self.assertEqual(mine.parent, theirs.parent)
            for a, b in zip(mine.translation + mine.rotation, theirs.translation + theirs.rotation):
                self.assertAlmostEqual(a, b, 5)


class WriterTests(unittest.TestCase):
    def test_problems_are_summed_up_per_class(self):
        lines = ["tie class 9: not extracted (bad)", "tie instance 3: left out with its class 9",
                 "tie instance 4: left out with its class 9", "moby class 2: animations left out (x)"]
        self.assertEqual(problem_summary(lines), ["tie class 9: not extracted (bad)",
                                                  "moby class 2: animations left out (x)",
                                                  "tie class 9: 2 instance(s) left out with it"])


if __name__ == "__main__":
    unittest.main()
