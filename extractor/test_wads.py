"""Going Commando, Up Your Arsenal and Deadlocked discs: the table of contents at sector 1001,
the level table, the level headers and a level's sections.

Synthetic images only: a made-up version of each game, with an executable of a few bytes and
levels whose core is empty, so no game data is needed.
"""

import hashlib
from pathlib import Path
import struct
import tempfile
import unittest
from unittest import mock

from disc import SECTOR, Disc
from formats import FormatError
import level
from level import Level, hero_look_texture, hero_textures, load_wad_flight, load_wad_level
import wads
from test_disc import cnf, record

EXE = b"\x7fELF later"
GC = wads.Version("rac2", "ntsc", "NTSC-U", "test", "SCUS_000.03", len(EXE), hashlib.sha1(EXE).hexdigest(), 0x60)
DL = wads.Version("rac4", "ntsc", "NTSC-U", "test", "SCUS_000.03", len(EXE), hashlib.sha1(EXE).hexdigest(), 0xc68)
TOC = wads.TOC_LBA
FILES = 1100           # the level files' first sector
CORE = bytes(range(64))


def core_index() -> bytes:
    """A core index with every table empty and the core data's size at +0x8c."""
    index = bytearray(0xc0)
    struct.pack_into("<i", index, 0x8c, len(CORE))
    struct.pack_into("<i", index, 0xac, 0xb8)   # the stash list: ends at once
    struct.pack_into("<h", index, 0xb8, -1)
    return bytes(index)


def level_data(dl: bool, gameplay: bytes, art: bytes) -> bytes:
    """A level data WAD: its header of (offset, size) pairs, then the sections, uncompressed."""
    names = wads.DATA_SECTIONS[0xc68 if dl else 0x60]
    sections = {"core_index": core_index(), "gs_ram": bytes(256), "core_data": CORE}
    if dl:
        sections.update(gameplay_core=gameplay, art_instances=art)
    data = bytearray(0x100)
    for i, name in enumerate(names):
        if name in sections:
            struct.pack_into("<ii", data, i * 8, len(data), len(sections[name]))
            data += sections[name] + bytes(-len(sections[name]) % 64)
        else:
            struct.pack_into("<ii", data, i * 8, -1, 0)
    return bytes(data)


def image(version: wads.Version, levels: list[tuple[int, int]], swap: bool = False) -> bytes:
    """An image whose table of contents has one global header and the level table, each level
    a level header (and an audio header) in the table, its file from FILES + 10 * slot.
    LEVELS: (slot, id) pairs. SWAP: the pairs in Up Your Arsenal's order (audio first)."""
    dl = version.level_header == 0xc68
    out = bytearray((FILES + 10 * (max(s for s, _ in levels) + 1)) * SECTOR)
    out[16 * SECTOR:16 * SECTOR + 7] = b"\x01CD001\x01"
    struct.pack_into("<H", out, 16 * SECTOR + 128, SECTOR)
    struct.pack_into("<II", out, 16 * SECTOR + 158, 18, 0)
    struct.pack_into("<I", out, 16 * SECTOR + 166, SECTOR)
    directory = record(b"\0", 18, SECTOR) + record(b"\1", 18, SECTOR)
    directory += record(b"SYSTEM.CNF;1", 19, len(cnf(version.executable)))
    directory += record(version.executable.encode() + b";1", 20, len(EXE))
    folder = bytearray(record(b"G", 18, SECTOR))
    folder[25] = 2  # a directory: listed, never entered
    directory += bytes(folder)
    out[18 * SECTOR:18 * SECTOR + len(directory)] = directory
    out[19 * SECTOR:19 * SECTOR + len(cnf(version.executable))] = cnf(version.executable)
    out[20 * SECTOR:20 * SECTOR + len(EXE)] = EXE
    toc = TOC * SECTOR
    struct.pack_into("<ii8x", out, toc, 0x10, 30)         # one global header of 0x10 bytes
    table = toc + 0x10
    for n, (slot, number) in enumerate(levels):
        header_lba, audio_lba, file_lba = TOC + 2 + 2 * n, TOC + 3 + 2 * n, FILES + 10 * slot
        pairs = [(header_lba, 10), (audio_lba, 1), (0, 0)]
        if swap:
            pairs[0], pairs[1] = pairs[1], pairs[0]
        struct.pack_into("<6i", out, table + slot * 24, *(v for pair in pairs for v in pair))
        header = bytearray(version.level_header)
        struct.pack_into("<iii", header, 0, version.level_header, file_lba, number)
        gameplay, art = bytes([number]) * 32, bytes([0xa0 + number]) * 16
        data = level_data(dl, gameplay, art)
        sectors = -(-len(data) // SECTOR)
        if dl:
            struct.pack_into("<ii", header, 0x18, 1, sectors)
        else:
            struct.pack_into("<ii", header, 0x10, 1, sectors)
            struct.pack_into("<ii", header, 0x20, 1 + sectors, 1)
            out[(file_lba + 1 + sectors) * SECTOR:(file_lba + 1 + sectors) * SECTOR + 32] = gameplay
        out[(file_lba + 1) * SECTOR:(file_lba + 1) * SECTOR + len(data)] = data
        out[header_lba * SECTOR:header_lba * SECTOR + len(header)] = header
        struct.pack_into("<ii", out, audio_lba * SECTOR, 0x1018, file_lba)
    return bytes(out)


class HeroPackTests(unittest.TestCase):
    def test_textures_of_a_hero_pack(self):
        record_at = 0x10
        pack = bytearray(record_at + 0x420 + 4 * 2)
        struct.pack_into("<2i", pack, 0, 1, record_at)
        struct.pack_into("<2i", pack, record_at + 8, 4, 2)
        pack[record_at + 0x20] = 0x7f
        pack[record_at + 0x420:record_at + 0x428] = bytes(range(8))
        texture, = hero_textures(bytes(pack))
        self.assertEqual((texture.width, texture.height, texture.pixels, texture.palette[0]), (4, 2, bytes(range(8)), 0x7f))


class FlightTests(unittest.TestCase):
    def test_a_flight_has_his_other_looks(self):
        """He wears his armour in the cockpit too (the Behind the Hero scenes)."""
        class Source:
            version = wads.Version("rac2", "ntsc", "", "", "", 0, "", 0x60, hero_armours=3)

            @staticmethod
            def hero_pack(number=0):
                return b"mesh%d" % number, b"pack"

            flight = staticmethod(lambda number: b"")
            ship_textures = staticmethod(lambda: [b"paint"])
            ship_bodies = staticmethod(lambda: [])

        flight = Level(98, b"", {}, b"", b"", b"", {"entry_point": 0, "sections": []})
        with (mock.patch.object(level, "flight_level", return_value=flight),
              mock.patch.object(level, "decoded", side_effect=lambda data: data),
              mock.patch.object(level, "hero_textures", return_value=["t"]),
              mock.patch.object(level, "record_texture", return_value="paint")):
            result = load_wad_flight(Source, 0)
        self.assertEqual(result.hero_mesh, b"mesh0")
        self.assertEqual(result.hero_looks, [(1, b"mesh1"), (2, b"mesh2")])
        self.assertIn(("moby", hero_look_texture(2, 0)), result.textures)


class LoadingScreenTests(unittest.TestCase):
    """Up Your Arsenal's loading screen (level 97): the maps its metal packets are drawn with."""

    def test_its_chrome_map_is_the_packs_and_its_glass_map_a_levels(self):
        gs_at, base = 0x100, 0x100 + 0x400 + 0x4000
        lump = bytearray(base + 0x40)
        struct.pack_into("<3i", lump, 0, 0, gs_at, base)
        struct.pack_into("<2i", lump, 0x15 * 4, 0x400, 0)   # the chrome map: pixels, CLUT
        lump[gs_at:gs_at + 0x400] = bytes([7]) * 0x400
        lump[gs_at + 0x400:base] = bytes(range(256)) * 0x40

        class Source:
            version = wads.Version("rac3", "pal", "", "", "", 0, "", 0x60, loading_ship_pack=11)
            loading_pack = staticmethod(lambda number: bytes(lump))

        maps = {("metal", -2): "a level's chrome", ("metal", -3): "a level's glass"}
        with mock.patch.object(level, "first_level_maps", return_value=maps):
            loading = level.load_wad_loading(Source)
        chrome = loading.textures[("metal", -2)]
        self.assertEqual((chrome.width, chrome.height), (128, 128))
        self.assertEqual((chrome.pixels, chrome.palette), (bytes(range(256)) * 0x40, bytes([7]) * 0x400))
        self.assertEqual(loading.textures[("metal", -3)], "a level's glass")

    def test_a_trips_own_scene_is_the_pack_its_number_names_with_its_terrain(self):
        # Level 27's (scene 0, under water): five packs before the ship's, with a terrain (bit 1).
        gs_at, base = 0x100, 0x500
        lump = bytearray(base + 0x40)
        struct.pack_into("<3i", lump, 0, 2, gs_at, base)
        struct.pack_into("<i", lump, 6 * 4, 0x20)          # its terrain block
        asked = []

        class Source:
            version = wads.Version("rac3", "pal", "", "", "", 0, "", 0x60, loading_ship_pack=11)

            @staticmethod
            def loading_pack(number):
                asked.append(number)
                return bytes(lump)

        with mock.patch.object(level, "first_level_maps", return_value={}):
            water, ship = level.load_wad_loading(Source, 0), level.load_wad_loading(Source)
        self.assertEqual((asked, water.id, ship.id), ([6, 11], 92, 97))
        self.assertFalse(water.no_terrain)
        self.assertEqual(struct.unpack_from("<I", water.index, 0x08), (0x20,))

    def test_the_first_levels_maps_come_from_its_stash(self):
        index = bytearray(0xc0)
        struct.pack_into("<II", index, 0x00, 0, 0xa0)      # no GS RAM entries, the table at 0xa0
        struct.pack_into("<i", index, 0x84, 1)             # one stashed block
        struct.pack_into("<i", index, 0xa8, 0x800)         # ...whose address starts the stash
        struct.pack_into("<4I", index, 0x90, 0, 0, 0x4000, 0x400)
        gs = bytearray(0x800 + 0x5000)
        gs[0x800:0x4800] = bytes([1]) * 0x4000
        gs[0x4800:0x5800] = bytes([2]) * 0x1000

        class Source:
            version = wads.RAC3_PAL
            levels = staticmethod(lambda: [{"id": 0}, {"id": 1, "level": {}}])

        with mock.patch.object(level, "wad_level_data",
                               return_value={"core_index": bytes(index), "gs_ram": bytes(gs)}) as data:
            maps = level.first_level_maps(Source)
        self.assertEqual(data.call_args.args[1]["id"], 1)
        chrome, glass = maps[("metal", -2)], maps[("metal", -3)]
        self.assertEqual((chrome.width, chrome.pixels, chrome.palette), (128, bytes([1]) * 0x4000, bytes(gs[:0x400])))
        self.assertEqual((glass.width, glass.pixels, glass.palette), (64, bytes([2]) * 0x1000, bytes(gs[0x400:0x800])))


class ItemBankTests(unittest.TestCase):
    def test_the_banks_of_what_he_holds(self):
        class Source:
            version = wads.Version("rac2", "ntsc", "", "", "", 0, "", 0x60, item_banks=0x10)
            toc = bytearray(0x10 + 4 + 48 * 20)
            read = []

            class disc:
                @staticmethod
                def sectors(lba, count):
                    Source.read.append((lba, count))
                    bank = bytearray(count * wads.SECTOR)
                    start = 3 * wads.SECTOR
                    struct.pack_into("<4I", bank, 0, start + 0x10, 4, start + 0x20, 8)
                    bank[0x10:0x14], bank[0x20:0x24] = b"item", b"tex0"
                    return bytes(bank)

        struct.pack_into("<i", Source.toc, 0x10, 100)
        struct.pack_into("<5i", Source.toc, 0x14 + 20, 192, 3, 2, 5, 1)  # the first row, class 0, is none
        (class_id, item, texture), = wads.WadDisc.item_banks(Source)
        self.assertEqual((class_id, item[:4], texture[:4], Source.read), (192, b"item", b"tex0", [(103, 2)]))


class ShipTableTests(unittest.TestCase):
    def test_a_game_keeps_its_ship_where_its_version_says(self):
        # Up Your Arsenal: hulls and paint jobs at offsets of its own, from its own base sector.
        class Source:
            version = wads.Version("rac3", "pal", "", "", "", 0, "", 0x60, ship_bodies=0x20,
                                   ship_paints=0x38, ship_paint_count=2, flight_base=0x10)
            toc = bytearray(0x60)
            read = []

            class disc:
                @staticmethod
                def sectors(lba, count):
                    Source.read.append((lba, count))
                    return b""

        struct.pack_into("<i", Source.toc, 0x10, 1000)
        struct.pack_into("<6i", Source.toc, 0x20, 1, 2, 3, 4, 5, 6)
        struct.pack_into("<4i", Source.toc, 0x38, 7, 8, 9, 10)
        Source.ship_body = lambda n: wads.WadDisc.ship_body(Source, n)
        Source.ship_texture = lambda n: wads.WadDisc.ship_texture(Source, n)
        self.assertEqual(len(wads.WadDisc.ship_bodies(Source)), 3)
        self.assertEqual(len(wads.WadDisc.ship_textures(Source)), 2)
        self.assertEqual(Source.read, [(1001, 2), (1003, 4), (1005, 6), (1007, 8), (1009, 10)])
        self.assertEqual(wads.RAC3_PAL.wrench_packs, (31,))

    def test_clanks_skins_from_the_hero_packs_base(self):
        # Up Your Arsenal: (sector, sector count) pairs from the hero packs' base sector.
        class Source:
            version = wads.Version("rac3", "pal", "", "", "", 0, "", 0x60, hero_packs=0x10,
                                   clank_skins=0x20, clank_skin_count=2)
            toc = bytearray(0x40)
            read = []

            class disc:
                @staticmethod
                def sectors(lba, count):
                    Source.read.append((lba, count))
                    return b""

        struct.pack_into("<i", Source.toc, 0x10, 700)
        struct.pack_into("<4i", Source.toc, 0x20, 1, 2, 3, 4)
        self.assertEqual(len(wads.WadDisc.clank_textures(Source)), 2)
        self.assertEqual(Source.read, [(701, 2), (703, 4)])
        self.assertEqual((wads.RAC3_PAL.clank_skins, wads.RAC3_NTSC.clank_skins), (0x2238, 0x2238))
        Source.version = wads.Version("rac2", "ntsc", "", "", "", 0, "", 0x60)
        self.assertEqual(wads.WadDisc.clank_textures(Source), [])

    def test_a_loading_screen_pack(self):
        # Up Your Arsenal: (sector, sector count) pairs after their base sector.
        class Source:
            version = wads.Version("rac3", "pal", "", "", "", 0, "", 0x60, loading_packs=0x14)
            toc = bytearray(0x40)
            read = []

            class disc:
                @staticmethod
                def sectors(lba, count):
                    Source.read.append((lba, count))
                    return b""

        struct.pack_into("<i", Source.toc, 0x10, 500)
        struct.pack_into("<4i", Source.toc, 0x14, 1, 2, 30, 40)
        wads.WadDisc.loading_pack(Source, 1)
        self.assertEqual(Source.read, [(530, 40)])
        self.assertEqual((wads.RAC3_PAL.loading_packs, wads.RAC3_PAL.loading_ship_pack), (0x1288, 11))


class WadDiscTests(unittest.TestCase):
    def open(self, version: wads.Version, levels, swap=False) -> Disc:
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        path = Path(temp.name) / "later.iso"
        path.write_bytes(image(version, levels, swap))
        patch = mock.patch.object(wads, "VERSIONS", (version,))
        patch.start()
        self.addCleanup(patch.stop)
        opened = Disc(path)
        self.addCleanup(opened.file.close)
        return opened

    def test_identify_by_system_cnf(self):
        d = self.open(GC, [(0, 0)])
        self.assertEqual(wads.identify(d), GC)
        self.assertIn(("G/", 18, SECTOR), wads.walk(d))
        with mock.patch.object(wads, "VERSIONS", ()):
            self.assertIsNone(wads.identify(d))  # Another game's disc: disc.Disc reads it.
        wrong = wads.Version("rac2", "ntsc", "NTSC-U", "test", GC.executable, len(EXE), "0" * 40, 0x60)
        with mock.patch.object(wads, "VERSIONS", (wrong,)), self.assertRaisesRegex(FormatError, "SHA-1"):
            wads.identify(d)
        # Two releases of one serial (Going Commando's v1.01 and v2.00): the executable says which.
        with mock.patch.object(wads, "VERSIONS", (wrong, GC)):
            self.assertEqual(wads.identify(d), GC)
        other_size = wads.Version("rac2", "ntsc2", "NTSC-U", "test", GC.executable, len(EXE) + 4, GC.executable_sha1, 0x60)
        with mock.patch.object(wads, "VERSIONS", (other_size, GC)):
            self.assertEqual(wads.identify(d), GC)
        with mock.patch.object(wads, "VERSIONS", (other_size,)), self.assertRaisesRegex(FormatError, "executable"):
            wads.identify(d)

    def test_walk_wants_iso_9660_version_1_with_2048_byte_blocks(self):
        for fmt, offset, value in (("<H", 16 * SECTOR + 128, 4096), ("B", 16 * SECTOR + 6, 2)):
            data = bytearray(image(GC, [(0, 0)]))
            struct.pack_into(fmt, data, offset, value)
            temp = tempfile.TemporaryDirectory()
            self.addCleanup(temp.cleanup)
            path = Path(temp.name) / "damaged.iso"
            path.write_bytes(bytes(data))
            with self.subTest(offset=offset), Disc(path) as d, self.assertRaisesRegex(FormatError, "2048-byte sectors"):
                wads.walk(d)

    def test_levels_are_numbered_by_their_headers(self):
        d = self.open(GC, [(0, 0), (1, 30)])
        source = wads.WadDisc(d, GC)
        self.assertEqual(source.level_table(), 0x10)
        levels = source.levels()
        self.assertEqual([(lv["id"], lv["slot"]) for lv in levels], [(0, 0), (30, 1)])
        self.assertEqual(levels[1]["level"]["lba"], FILES + 10)
        self.assertIn("audio", levels[1])
        self.assertEqual(source.level(30)["slot"], 1)
        with self.assertRaisesRegex(FormatError, "no level 2"):
            source.level(2)
        survey = source.survey()
        self.assertEqual((survey["game"], survey["version"]), ("rac2", "ntsc"))
        self.assertEqual(survey["levels"][0]["ranges"]["gameplay"]["sectors"], 1)

    def test_the_pairs_are_told_apart_by_their_headers(self):
        d = self.open(GC, [(0, 1)], swap=True)
        level, = wads.WadDisc(d, GC).levels()
        self.assertEqual((level["id"], level["level"]["header_lba"], level["audio"]["header_lba"]),
                         (1, TOC + 2, TOC + 3))

    def test_level_headers_are_checked(self):
        with self.assertRaisesRegex(FormatError, "0xc68 bytes, not 0x60"):
            wads.level_ranges(bytes(0x60), DL)
        with self.assertRaisesRegex(FormatError, "without level data"):
            wads.level_ranges(bytes(0x60), GC)
        d = self.open(GC, [(0, 0)])
        source = wads.WadDisc(d, GC)
        broken = bytearray(source.toc)
        struct.pack_into("<i", broken, (TOC + 2 - TOC) * SECTOR, 0x123)  # not a size of a known header
        source.toc = bytes(broken)
        with self.assertRaises(FormatError):
            source.levels()

    def test_a_level_loads_into_the_shared_level(self):
        d = self.open(GC, [(0, 4)])
        source = wads.WadDisc(d, GC)
        level = load_wad_level(source, source.level(4))
        self.assertEqual((level.id, level.game, level.version), (4, "rac2", "ntsc"))
        self.assertEqual((level.core, level.gameplay[:32], level.art), (CORE, bytes([4]) * 32, None))
        self.assertIs(level.instances, level.gameplay)
        self.assertEqual((level.textures, level.boundaries, level.problems), ({}, [len(CORE)], []))

    def test_deadlocked_keeps_its_instances_in_the_level_data(self):
        d = self.open(DL, [(0, 0), (2, 2)])
        source = wads.WadDisc(d, DL)
        level = load_wad_level(source, source.level(2))
        self.assertEqual((level.game, level.gameplay, level.art), ("rac4", bytes([2]) * 32, bytes([0xa2]) * 16))
        self.assertIs(level.instances, level.art)


if __name__ == "__main__":
    unittest.main()


class ChromeAndGlassMaps(unittest.TestCase):
    """Going Commando's chrome and glass maps: offsets into the stash, the GS RAM table's entries
    past its count, as the game uploads them; not the texture data's first picture."""

    def test_the_maps_come_from_the_stash(self):
        from level import Level, textures

        index = bytearray(0x200)
        struct.pack_into("<II", index, 0x00, 1, 0x100)                    # one GS RAM entry, then the stash
        struct.pack_into("<4I", index, 0x100, 0, 0, 0, 0)                   # a CLUT at 0
        struct.pack_into("<4I", index, 0x110, 0x13, 0x800080, 0x800, 0)     # the stash: lump 0x800
        struct.pack_into("<i", index, 0x84, 1)
        struct.pack_into("<I", index, 0xac, 0x1C0)
        struct.pack_into("<h", index, 0x1C0, -1)
        struct.pack_into("<4I", index, 0x90, 0, 0, 0x4000, 0x400)
        gs = bytes(0x800) + bytes([1]) * 0x4000 + bytes([2]) * 0x1000
        core = bytes([9]) * 0x5000                                         # texture data: another picture
        level = Level(1, b"", {}, bytes(index), core, b"", {}, game="rac2", version="ntsc")
        maps = textures(level, gs)
        self.assertEqual(maps[("metal", -2)].pixels, bytes([1]) * 128 * 128)
        self.assertEqual(maps[("metal", -3)].pixels, bytes([2]) * 64 * 64)
        self.assertEqual(maps[("metal", -3)].palette, gs[0x400:0x800])
