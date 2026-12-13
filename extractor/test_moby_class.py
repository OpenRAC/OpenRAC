"""Synthetic moby class blobs, their GLB and class scene; no disc data."""

from dataclasses import replace
import struct
from types import SimpleNamespace
import unittest

from formats import FormatError, Texture
import games
from gltf import Gltf
from mesh import Mesh
from level import (BOT_TEXTURES, BOUND_STRIDE, CLANK_TEXTURE, ITEM_TEXTURES, SCENE_TEXTURES, SHIP_TEXTURE, bot_skin,
                   bound_slots, scene_classes)
from moby_class import (BANGLE_CLASSES, HEADER_SIZE, UNTEXTURED, bangle_classes, bangles, class_palettes,
                        moby_class, moby_classes)
from glb_check import attribute, read_glb


REMAP = bytes((5, 9)) + bytes((255,)) * 14
UP = (0, 64)  # Normal angles: azimuth 0, elevation a quarter turn (+z).


def command(code, immediate, data, count):
    return struct.pack("<I", code << 24 | count << 16 | immediate) + data + bytes(-len(data) % 4)


def vif(sts, header, indices, blocks=b""):
    """A packet's VIF list: texture coordinates, index stream, GS blocks."""
    stream = header + bytes(indices)
    stream += bytes(-len(stream) % 4)
    data = command(0x75, 0x80c2, b"".join(struct.pack("<2h", *st) for st in sts), len(sts))
    data += command(0x6e, 0x812d, stream, len(stream) // 4)
    if blocks:
        data += command(0x6c, 0x812d + len(stream) // 4, blocks, len(blocks) // 16)
    return data + bytes(-len(data) % 16)


def record(skin, position, normal=UP):
    return bytes(skin) + bytes(normal) + struct.pack("<3h", *position)


def table(transfers, counts, copies, records, ids, compact=False):
    """A RAC1 vertex table: header, transfers, duplicates, vertices, one
    epilogue record carrying the IDs and the RGBA multipliers. COMPACT: the
    later games' (games.Format.compact_vertex_table): a header of eight u16
    and no multipliers after the epilogue."""
    total = sum(counts) + len(copies)
    size = 0x10 if compact else 0x20
    body = bytes(t for pair in transfers for t in pair)
    at = size + len(body)
    at += 2 if at % 4 else 0
    at += 4 if at % 8 else 0
    body += bytes(at - size - len(body)) + struct.pack(f"<{len(copies)}H", *copies)
    body += bytes(-(size + len(body)) % 16)
    vertices = size + len(body)
    epilogue = bytes(4) + struct.pack("<6H", *(ids + [0] * (6 - len(ids))))
    multipliers = vertices + (len(records) + 1) * 16
    if compact:
        return struct.pack("<8H", len(transfers), *counts, len(copies), total, vertices, 0) + body + \
            b"".join(records) + epilogue, total
    data = struct.pack("<8I", len(transfers), *counts, len(copies), total, vertices, multipliers)
    data += body + b"".join(records) + epilogue + bytes([0x80] * (total * 4)) + bytes(-total * 4 % 16)
    return data, total


def entry(list_offset, list_data, table_offset, table_data, total):
    return struct.pack("<IHHIBBBB", list_offset, len(list_data) // 16, 0, table_offset, len(table_data) // 16,
                       (total * 6 + 15) // 16, (total + 3) // 4, total)


def fixture(texture=1, compact=False):
    """Two packets. The first switches to texture slot 1 and draws three
    triangles, the last through a duplicate vertex; the second inherits the
    texture, blends joints with matrix slots left by the first and copies
    one of the first packet's vertices out of the cache."""
    block = bytearray(64)
    struct.pack_into("<i", block, 0x20, texture)
    list0 = vif([(0, 0), (4096, 0), (0, 4096), (4096, 4096), (8192, 0)], bytes((0xfe, 4, 0x81, 0)),
                [0, 0x82, 3, 4, 5, 1, 1, 1, 0], bytes(block))
    single = (0, 0, 0, 0xf4, 0, 0, 0, 0)  # Joint 0 from VU0 address 0, nothing stored.
    table0, total0 = table([(0, 0)], (0, 0, 4), [11 << 7],
                           [record(single, p) for p in ((0, 0, 0), (1024, 0, 0), (0, 1024, 0), (1024, 1024, 0))],
                           [10, 11, 12, 13], compact)
    list1 = vif([(0, 0), (4096, 0), (0, 4096), (4096, 4096)], bytes((0xfe, 0, 0, 0)), [0x81, 0x82, 3, 4, 1, 1, 1, 0])
    two = (0, 5 << 1, 4, 8, 64, 192, 12, 16)      # Keep joint 5 at 12; blend 4 and 8 into 16.
    three = (0, 12, 0, 4, 100, 100, 56, 0xf4)     # Blend 0, 4 and 12.
    reuse = (0, 3 << 1, 16, 0xf4, 0, 0, 0, 0)     # Load the blend at 16.
    table1, total1 = table([(2, 4), (3, 8)], (1, 1, 1), [13 << 7],
                           [record(two, (2048, 0, 0)), record(three, (3072, 0, 0)), record(reuse, (2048, 1024, 0))],
                           [20, 21, 22], compact)
    data = bytearray(0x400)
    struct.pack_into("<i4B4B", data, 0, 0x50, 2, 0, 0, 2, 6, 6, 0xff, 0xff)
    struct.pack_into("<f", data, 0x24, 2.0)
    data[0x50:0x60] = entry(0x80, list0, 0x100, table0, total0)
    data[0x60:0x70] = entry(0x200, list1, 0x280, table1, total1)
    data[0x80:0x80 + len(list0)] = list0
    data[0x100:0x100 + len(table0)] = table0
    data[0x200:0x200 + len(list1)] = list1
    data[0x280:0x280 + len(table1)] = table1
    if compact:
        data[0xb] = 0  # Going Commando reads its compact tables only when this byte is clear.
    return data


class MobyClassTests(unittest.TestCase):
    def test_packets_duplicates_texture_carry_and_winding(self):
        moby = moby_class(fixture(), REMAP, "moby_42")
        self.assertEqual((moby.scale, moby.joint_count), (2.0, 6))
        mesh = moby.mesh
        self.assertEqual(mesh.positions, [(0, 0, 0), (1, 0, 0), (0, 1, 0), (1, 1, 0), (1, 0, 0),
                                          (2, 0, 0), (3, 0, 0), (2, 1, 0), (1, 1, 0)])
        self.assertEqual(mesh.uvs[4], (2, 0))
        for value, expected in zip(mesh.normals[0], (0, 0, 1)):
            self.assertAlmostEqual(value, expected)
        # Every face turns towards +z, the stored normals.
        self.assertEqual(mesh.faces, {("moby", 9): [(0, 1, 2), (3, 2, 1), (4, 3, 2), (5, 6, 7), (6, 7, 8)]})

    def test_skins_resolve_vu0_slots_across_packets(self):
        skins = moby_class(fixture(), REMAP, "moby").skins
        self.assertEqual(skins[:5], [((0, 256),)] * 5)
        self.assertEqual(skins[5:], [((2, 64), (3, 192)), ((0, 100), (2, 100), (5, 56)),
                                     ((2, 64), (3, 192)), ((0, 256),)])

    def test_untextured_and_meshless_classes(self):
        self.assertEqual(set(moby_class(fixture(texture=-1), REMAP, "moby").mesh.faces), {UNTEXTURED})
        data = fixture()
        struct.pack_into("<i", data, 0, 0)
        moby = moby_class(data, REMAP, "moby")
        self.assertIsNone(moby.mesh)
        self.assertEqual(moby.scale, 2.0)

    def test_reject_bad_textures_programs_and_vertices(self):
        for texture in (-2, 2, 16):  # Chrome, an empty slot, past the slots.
            with self.subTest(texture=texture), self.assertRaises(FormatError):
                moby_class(fixture(texture=texture), REMAP, "moby")
        cases = {
            0x24: struct.pack("<f", 0.0),          # Scale.
            0x80: struct.pack("<H", 0x80c3),      # Texture coordinate address.
            0xa5: bytes((2,)),                    # Flush trailer.
            0xa8: bytes((5,)),                    # An index after the trailer.
            0x128: struct.pack("<H", 14 << 7),    # Duplicate of an unwritten cache slot.
            0x11c: struct.pack("<I", 0x70),       # No epilogue record.
            0x2b0 + 2: bytes((20,)),              # Two-way vertex loads an unwritten VU0 slot.
            0x2b0 + 16 + 6: bytes((57,)),         # Three-way weights sum to 257.
            0x5d: bytes((9,)),                    # Packet entry sizes.
            0x114: struct.pack("<I", 6),          # Vertex table total disagrees with its counts.
        }
        for offset, value in cases.items():
            data = fixture()
            data[offset:offset + len(value)] = value
            with self.subTest(offset=hex(offset)), self.assertRaises(FormatError):
                moby_class(data, REMAP, "moby")
        data = fixture()
        data[0x08] = 5  # Joint 5 is past a joint count of 5.
        with self.assertRaisesRegex(FormatError, "joint"):
            moby_class(data, REMAP, "moby")


class LaterGameTests(unittest.TestCase):
    def test_compact_vertex_tables_read_as_the_first_game_s(self):
        rac1 = moby_class(fixture(), REMAP, "moby")
        for fmt in (games.RAC2, games.RAC3, games.RAC4):
            with self.subTest(fmt.game):
                later = moby_class(fixture(compact=True), REMAP, "moby", fmt=fmt)
                self.assertEqual((later.mesh.positions, later.mesh.faces, later.skins),
                                 (rac1.mesh.positions, rac1.mesh.faces, rac1.skins))
                self.assertIsNone(later.mesh.colours)  # No colour multipliers to read.
        # Going Commando: a class whose byte 0xb is set keeps the first game's tables.
        data = fixture()
        data[0xb] = 1
        self.assertEqual(moby_class(data, REMAP, "moby", fmt=games.RAC2).mesh.positions, rac1.mesh.positions)
        with self.assertRaises(FormatError):
            moby_class(fixture(), REMAP, "moby", fmt=games.RAC3)

    def test_an_empty_texture_slot_is_drawn_untextured(self):
        with self.assertRaises(FormatError):
            moby_class(fixture(texture=2), REMAP, "moby")
        moby = moby_class(fixture(texture=2, compact=True), REMAP, "moby", fmt=games.RAC3)
        self.assertEqual(set(moby.mesh.faces), {UNTEXTURED})

    def test_without_joints(self):
        moby = moby_class(fixture(compact=True), REMAP, "moby", fmt=games.RAC2, joints=False)
        self.assertIsNone(moby.skeleton)
        self.assertIsNone(moby.mesh.skins)

    def test_bangles_are_classes_of_their_own(self):
        # Going Commando: the bangle table at header byte 0x2c (in qwords), a word, then per bangle
        # the high LOD's first packet and count and the low LOD's. Bangle 0 has none; bangle 1 is
        # packet 0, the class's high LOD here, drawn on its own.
        data = fixture(compact=True)
        data[0x2c] = 0x30
        data[0x300:0x30c] = bytes((0, 1, 2, 0, 0, 0, 0, 0, 0, 1, 0, 0))
        self.assertEqual(bangles(bytes(data)), [(0, 0), (0, 1)])
        self.assertEqual(bangles(bytes(fixture(compact=True))), [])
        fmt = replace(games.RAC2, moby_animations=False)
        problems = []
        parts = bangle_classes(bytes(data), REMAP, 42, fmt, problems)
        self.assertEqual((list(parts), problems), ([BANGLE_CLASSES + 42 * 16 + 1], []))
        whole = moby_class(bytes(data), REMAP, "moby_42", fmt=fmt)
        self.assertEqual(parts[BANGLE_CLASSES + 42 * 16 + 1].mesh.positions[:4], whole.mesh.positions[:4])
        self.assertIsNone(parts[BANGLE_CLASSES + 42 * 16 + 1].metal)

    def test_palettes_are_textures_of_their_own(self):
        # Up Your Arsenal: header byte 0xb counts the textures (high nibble) and their palettes
        # (low); the CLUTs sit before the texture table (+0x20), each texture's own first.
        own, red = bytes(range(256)) * 4, bytes((0x80, 0, 0, 0x80)) * 256
        data = bytearray(HEADER_SIZE + 16 + 2 * 1024 + 16)
        data[0xb] = 0x12
        struct.pack_into("<i", data, 0x20, HEADER_SIZE + 16 + 2 * 1024)
        data[HEADER_SIZE + 16:HEADER_SIZE + 16 + 1024] = own
        data[HEADER_SIZE + 16 + 1024:HEADER_SIZE + 16 + 2048] = red
        level = SimpleNamespace(textures={("moby", 5): Texture(2, 2, bytes(4), own)})
        self.assertEqual(class_palettes(level, bytes(data), REMAP), {1: {5: Texture(2, 2, bytes(4), red)}})
        data[0xb] = 0x11  # One palette: nothing else to draw it with.
        self.assertEqual(class_palettes(level, bytes(data), REMAP), {})


class BoundTextureTests(unittest.TestCase):
    """Classes whose pictures the game binds at load: Going Commando by an empty slot (the ship's
    parts), Up Your Arsenal by the class table entry's word +8 (1 the ship's, 2 Clank's)."""

    class Level:
        def __init__(self, game, entries):
            self.game, self.entries = game, entries
            self.textures = {("moby", SHIP_TEXTURE): None, ("moby", CLANK_TEXTURE): None}
            self.hero_mesh, self.wrench_meshes, self.hero_looks, self.items = None, [], [], {}
            self.ship_bodies, self.problems, self.scene_classes = [], [], {}

        def table(self, at, size):
            return self.entries if at == 0x18 else []

        def block(self, start):
            return bytes(fixture(texture=0, compact=True))

    @staticmethod
    def entry(class_id, bound):
        return struct.pack("<iiii", 0x100, class_id, bound, 0) + bytes((255,)) * 16

    def faces(self, game, bound):
        result = moby_classes(self.Level(game, [self.entry(601, bound)]))[601]
        return set(result.mesh.faces)

    def test_up_your_arsenal_binds_by_the_entry_word(self):
        self.assertEqual(self.faces("rac3", 1), {("moby", SHIP_TEXTURE)})
        self.assertEqual(self.faces("rac3", 2), {("moby", CLANK_TEXTURE)})
        self.assertEqual(self.faces("rac3", 0), {UNTEXTURED})

    def test_up_your_arsenal_items_keep_their_bangles(self):
        # A class he holds (level.items, from the item banks) goes out with its bangles, as a level
        # class's: the Shock Blaster (6243) draws bangle 1 from V2. Bangle 0 has no packets here.
        data = fixture(compact=True)
        data[0x2c] = 0x30
        data[0x300:0x30c] = bytes((0, 1, 2, 0, 0, 0, 0, 0, 0, 1, 0, 0))
        level = self.Level("rac3", [])
        level.items = {6243: (bytes(data), 0)}
        classes = moby_classes(level)
        self.assertEqual(sorted(classes), [6243, BANGLE_CLASSES + 6243 * 16 + 1])
        self.assertEqual(set(classes[BANGLE_CLASSES + 6243 * 16 + 1].mesh.faces), {("moby", ITEM_TEXTURES)})

    def test_going_commando_binds_an_empty_slot_to_the_ship(self):
        for bound in (0, 1, 2):
            self.assertEqual(self.faces("rac2", bound), {("moby", SHIP_TEXTURE)})

    def test_going_commando_flight_binds_occupied_slots_only_when_flagged(self):
        for flight in (False, True):
            for bound in (0, 1, 2):
                with self.subTest(flight=flight, bound=bound):
                    entry = self.entry(4308, bound)[:16] + bytes((9,)) * 16
                    level = self.Level("rac2", [entry])
                    level.flight_ship_textures = flight
                    result = moby_classes(level)[4308]
                    expected = SHIP_TEXTURE if flight and bound else 9
                    self.assertEqual(set(result.mesh.faces), {("moby", expected)})


class SceneClassTests(unittest.TestCase):
    """The classes Up Your Arsenal's scenes load (level.scene_classes): a lump of 16-byte entries
    (class, pictures, blob, 0) up to -1; a class without pictures wears Clank's."""

    def lump(self):
        blob = bytes(fixture(texture=0, compact=True))
        pif = b"2FIP" + bytes(4) + struct.pack("<3i", 4, 4, 0x13) + bytes(0x0c) + bytes(1024) + bytes(range(16))
        pictures = struct.pack("<2i", 1, 8) + pif
        head = 16 * 4
        at_blob10 = head
        at_pictures = at_blob10 + len(blob)
        at_blob2 = at_pictures + len(pictures)
        entries = (struct.pack("<4i", 10, 0, at_blob10, 0) + struct.pack("<4i", 7322, at_pictures, at_blob2, 0)
                   + struct.pack("<4i", 500, 0, at_blob10, 0) + struct.pack("<4i", -1, -1, -1, -1))
        return entries + blob + pictures + blob

    def test_scene_classes_join_the_level_with_their_pictures(self):
        level = BoundTextureTests.Level("rac3", [BoundTextureTests.entry(500, 0)])
        scene_classes(level, [self.lump(), self.lump()])
        self.assertEqual(sorted(level.scene_classes), [10, 7322])  # 500 is the level's own
        self.assertEqual(level.textures[("moby", SCENE_TEXTURES)].width, 4)
        self.assertNotIn(("moby", SCENE_TEXTURES + 1), level.textures)  # the second scene's copy
        classes = moby_classes(level)
        self.assertEqual(set(classes[10].mesh.faces), {("moby", CLANK_TEXTURE)})
        self.assertEqual(set(classes[7322].mesh.faces), {("moby", SCENE_TEXTURES)})


class MobySceneTests(unittest.TestCase):
    def test_vertex_normals_make_an_indexed_glb(self):
        mesh = Mesh("moby_1", [(0, 0, 0), (1, 0, 0), (0, 1, 0), (5, 5, 5)], [(0, 0), (1, 0), (0, 1), (0, 0)],
                    normals=[(0, 0, 1), (0, 1, 0), (1, 0, 0), (0, 0, 1)])
        mesh.add_face(("moby", 2), (2, 0, 1))
        mesh.add_face(("moby", 2), (0, 1, 2))
        gltf = Gltf()
        gltf.node("moby_1", gltf.mesh(mesh, {("moby", 2): gltf.material("moby_0002", "m.png")}))
        doc, binary = read_glb(gltf.glb())
        primitive = doc["meshes"][0]["primitives"][0]
        # Vertices in order of first use; vertex 3 is unused and left out.
        self.assertEqual(attribute(doc, binary, primitive["attributes"]["POSITION"]), [(0, 1, 0), (0, 0, 0), (1, 0, 0)])
        self.assertEqual(attribute(doc, binary, primitive["attributes"]["NORMAL"]), [(1, 0, 0), (0, 0, 1), (0, 1, 0)])
        accessor = doc["accessors"][primitive["indices"]]
        view = doc["bufferViews"][accessor["bufferView"]]
        self.assertEqual((accessor["componentType"], accessor["type"], view["target"]), (5125, "SCALAR", 34963))
        self.assertEqual(struct.unpack_from("<6I", binary, view["byteOffset"]), (0, 1, 2, 1, 2, 0))

    def test_packets_in_a_file_of_their_own(self):
        # Going Commando's Ratchet: the class's blob names no packets, a hero pack holds them, with
        # the counts and the packet table's offset at its start.
        data = fixture(compact=True)
        pack = bytearray(data)
        struct.pack_into("<4BI", pack, 0, 2, 0, 0, 0, 0x50)
        struct.pack_into("<i4B", data, 0, 0, 0, 0, 0, 0)
        data[0x50:0x70] = bytes(0x20)
        data[0x80:] = bytes(len(data) - 0x80)
        fmt = replace(games.RAC2, moby_animations=False)
        hero = moby_class(data, [1000 + i for i in range(16)], "moby_0", fmt=fmt, mesh_file=bytes(pack))
        self.assertEqual(moby_class(data, REMAP, "moby_0", fmt=fmt).mesh, None)
        self.assertEqual(set(hero.mesh.faces), {("moby", 1001)})


class BoundPicturesTest(unittest.TestCase):
    """Deadlocked binds a picture pack over a class by its entry's word +8 (level.BOUND_PACKS)."""

    class Source:
        def __init__(self, packs):
            self.packs = packs

        def bot_skin(self, number):
            return self.packs.get(number)

    @staticmethod
    def pack(count):
        """A picture table of COUNT 8 x 8 PSMT8 pictures, as level.pif_textures reads them."""
        size = 0x420 + 64
        head = struct.pack("<i", count) + b"".join(struct.pack("<i", 4 + count * 4 + i * size) for i in range(count))
        return head + b"".join(b"2FIP" + struct.pack("<i", 0) + struct.pack("<3i", 8, 8, 0x13) + bytes(size - 20)
                               for _ in range(count))

    def test_a_group_gets_its_pictures_in_order_and_the_last_one_on(self):
        level = type("Level", (), {"textures": {}, "problems": []})()
        bot_skin(level, self.Source({0: self.pack(2), 12: self.pack(2), 20: self.pack(3)}))
        self.assertEqual(level.problems, [])
        self.assertEqual(bound_slots(level, 1), [BOT_TEXTURES, BOT_TEXTURES + 1] + [BOT_TEXTURES + 1] * 14)
        self.assertEqual(bound_slots(level, 2), [BOT_TEXTURES + BOUND_STRIDE, BOT_TEXTURES + BOUND_STRIDE + 1]
                         + [BOT_TEXTURES + BOUND_STRIDE + 1] * 14)
        three = BOT_TEXTURES + 2 * BOUND_STRIDE
        self.assertEqual(bound_slots(level, 3), [three, three + 1, three + 2] + [three + 2] * 13)

    def test_no_pictures_for_an_unbound_class_or_a_missing_pack(self):
        level = type("Level", (), {"textures": {}, "problems": []})()
        bot_skin(level, self.Source({0: self.pack(2)}))
        self.assertEqual(level.problems, [])
        self.assertIsNone(bound_slots(level, 0))
        self.assertIsNone(bound_slots(level, 4))
        self.assertIsNone(bound_slots(level, 2))


if __name__ == "__main__":
    unittest.main()
