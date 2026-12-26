# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""rac3_hand_pairs.py on made-up instructions, and what it wrote against rac3-pal's hand C (no disc).

    python3 -m unittest discover -s port/trespasser/tests -p test_rac3_hand_pairs.py
"""
import json
import tempfile
import unittest
from pathlib import Path

import sys

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.match import frontbin_copies_rac3 as copies
from translator.match import rac3_hand_pairs as hp
from translator.match import rac3_level_pairs as lp
from translator.match import release_hand

GP = 0x001DC8B0
JR_RA = 0x03E00008


def lui(register: int, value: int) -> int:
    return 0x0F << 26 | register << 16 | value


def load(base: int, register: int, offset: int) -> int:
    """lw register, offset(base)"""
    return 0x23 << 26 | base << 21 | register << 16 | (offset & 0xFFFF)


def jal(address: int) -> int:
    return 0x03 << 26 | address >> 2


class SameCode(unittest.TestCase):
    """The routines a file of hand C may stand for on both discs."""

    pal = [lui(2, 0x20), load(2, 3, 0x40), jal(0x00100100), load(28, 4, -0x10), JR_RA, 0]

    def test_other_addresses_and_call_targets_are_the_same_code(self):
        ntsc = [lui(2, 0x20), load(2, 3, 0xC0), jal(0x00100080), load(28, 4, -0x20), JR_RA, 0]
        self.assertTrue(hp.same_code(self.pal, ntsc, GP, GP))
        pairs = lp.pair_code([("f", self.pal, ntsc)], GP, GP, {0x00200040, GP - 0x10})
        self.assertEqual({k: v[0] for k, v in pairs.items()}, {0x00200040: 0x002000C0, GP - 0x10: GP - 0x20})

    def test_another_instruction_or_field_is_other_code(self):
        self.assertFalse(hp.same_code(self.pal, [*self.pal[:4], 0, 0], GP, GP))  # no return
        self.assertFalse(hp.same_code(self.pal, self.pal[:4], GP, GP))
        # The same load from what a register holds, 4 bytes on: no address, so another field.
        a, b = [load(5, 3, 8), JR_RA, 0], [load(5, 3, 12), JR_RA, 0]
        self.assertFalse(hp.same_code(a, b, GP, GP))


    def test_a_vector_load_forms_an_address_as_any_load_does(self):
        lqc2 = [0x36 << 26 | 28 << 21 | 18 << 16 | imm for imm in (0xDE30, 0xDEB0)]
        self.assertTrue(hp.same_code([lqc2[0], JR_RA, 0], [lqc2[1], JR_RA, 0], GP, GP))

    def test_an_address_formed_along_a_path_is_no_field(self):
        """A lui's register that another use of it writes in between, down the words (func_003A7EF8's texture)."""
        def code(low):
            # beq to the addiu; the path it skips loads the same register anew and returns
            return [lui(2, 0x20), 0x04 << 26 | 3 << 21 | 4, 0, lui(2, 0x30), JR_RA, 0, 0x09 << 26 | 2 << 21 | 5 << 16 | low, JR_RA, 0]

        pal, ntsc = code(0x40), code(0xC0)
        flows = tuple(copies.formed_flow(tuple(c), GP, []) for c in (pal, ntsc))
        self.assertEqual([f[6] for f in flows], [0x00200040, 0x002000C0])
        self.assertTrue(hp.same_code(pal, ntsc, GP, GP, flows))

    def test_pals_code_is_read_with_its_60_hz_numbers(self):
        """tables/pal60.tsv's words, where the disc has the word it changes."""
        self.assertEqual(hp.at_60_hz([1, 2, 3], {4: (2, 20), 8: (9, 90), 40: (1, 10)}), [1, 20, 3])

    def test_a_datum_keeps_the_function_at_its_end(self):
        """rac3-decomp's D_00222480_00388258: the clip view as func_00388258 has it."""
        name = "D_00222480_00388258"
        self.assertEqual(hp.datum(name), ("D_00222480", "_00388258"))
        self.assertEqual(hp.datum("D_L39_0024C400"), ("D_L39_0024C400", ""))
        self.assertEqual(release_hand.rename(f"&{name}", {name: "D_00222500_00388258"}), "&D_00222500_00388258")
        self.assertEqual(release_hand.words(f"x = {name};"), {name})

    def test_a_routine_with_more_code_pairs_what_is_the_same(self):
        """PAL's step of 60/50 in the middle: the calls and addresses around it are beside NTSC-U's."""
        ntsc = [*self.pal[:2], jal(0x00100080), load(28, 4, -0x20), JR_RA, 0]
        pal = [*self.pal[:4], 0x46000002, 0x46000842, *self.pal]
        self.assertEqual(hp.alongside(pal, ntsc), [(6 + k, k) for k in range(6)])


    def test_a_seeds_number_inside_a_structure_goes_with_its_start(self):
        starts = {0x00225B80: 0x80, 0x00225BC0: 0x80}
        self.assertEqual(hp.within({"0x00225B94", "0x00225BC4", "0x00225B7C", "0x00300000"}, starts),
                         {"0x00225B94": 0x00225B80, "0x00225BC4": 0x00225BC0})
        # Further into it, the next start must have moved as far (the viewport's 0x00225A80).
        for moved, found in ((0x80, {"0x00225A80": 0x00225900}), (0x40, {})):
            self.assertEqual(hp.within({"0x00225A80"}, {0x00225900: 0x80, 0x00225AA0: moved}), found)

    def test_a_global_below_gp_is_one_address(self):
        """$gp is the same on both discs and the offset is not: the C read PAL's global on NTSC-U."""
        text = "#define OBJECTS W(0x001DC8B0 - 0x2414)\nx = 0x001DC8B0u - n;"
        self.assertEqual(release_hand.words(text), {"0x001DA49C", "0x001DC8B0"})
        self.assertEqual(release_hand.rename(text, {"0x001DA49C": "0x001DA51C"}),
                         "#define OBJECTS W(0x001DA51C)\nx = 0x001DC8B0u - n;")

    def test_a_number_below_0_is_no_address(self):
        """A check's seed gives an argument of -0x18, written 0x0 - 0x18."""
        self.assertEqual([release_hand.number_of(m) for m in release_hand.WORD.finditer("arg(0x0 - 0x18);")],
                         [None, "0xFFFFFFE8"])
        self.assertEqual(release_hand.words("arg(0x0 - 0x18);"), set())

    def test_a_float_is_a_whole_word(self):
        # release.json "hand_numbers": a frame's time in PAL's hand C, which tables/pal60_c.tsv makes 60 Hz there.
        text = "a = 0.020000001f * 10.020000001f + 0.02f;"
        self.assertEqual(release_hand.words(text), set())
        self.assertEqual(release_hand.rename(text, {"0.020000001f": "0.016666668f"}), "a = 0.016666668f * 10.020000001f + 0.02f;")


    def test_a_callers_own_spelling_is_one_name(self):
        """A function as one caller has it (hostgen.json "call_copies"): renamed whole, or PAL's stays in the C."""
        text = "return ((s32 (*)())func_0038E548_00390D20)();"
        self.assertEqual(release_hand.words(text), {"func_0038E548_00390D20"})
        self.assertEqual(release_hand.rename(text, {"func_0038E548_00390D20": "func_00389D18_00390D20"}),
                         "return ((s32 (*)())func_00389D18_00390D20)();")

    def test_a_name_without_its_zeros_is_a_name(self):
        """func_11B2E8 and D_1A43E0, as some of the decompilation's C and the hand C write addresses."""
        text = "func_11B2E8(D_1A43E0, D_L39_00268C40);"
        self.assertEqual(release_hand.words(text), {"func_11B2E8", "D_1A43E0", "D_L39_00268C40"})
        self.assertEqual([release_hand.long_name(n) for n in ("func_11B2E8", "D_1A43E0", "D_L39_00268C40", "D_001A43E0")],
                         ["func_0011B2E8", "D_001A43E0", "D_L39_00268C40", "D_001A43E0"])
        self.assertEqual(release_hand.rename(text, {"D_1A43E0": "D_001A4560"}), "func_11B2E8(D_001A4560, D_L39_00268C40);")

    def test_a_datums_name_can_end_in_any_word(self):
        """D_L05_001DC8F0_003293B0 kept PAL's address on NTSC-U while the tool did not see it."""
        for word, parts in {"D_L05_001DC8F0_003293B0": ("D_L05_001DC8F0", "_003293B0"), "D_001D6410_sda": ("D_001D6410", "_sda"),
                            "D_L20_001E029C_d": ("D_L20_001E029C", "_d"), "D_001A4BE0": ("D_001A4BE0", "")}.items():
            self.assertEqual((release_hand.words(f"x = {word};"), hp.datum(word)), ({word}, parts))
        with self.assertRaises(ValueError):
            release_hand.words("my_func_0038D348x();")

    def test_a_levels_copy_of_a_front_end_function_is_one_name(self):
        """fe_func_003C2880 (hostgen's name of the copy a level calls): renamed whole, prefix kept."""
        text = "fe_func_003C2880(0);"
        self.assertEqual(release_hand.words(text), {"fe_func_003C2880"})
        self.assertEqual(release_hand.rename(text, {"fe_func_003C2880": "fe_func_003BD360"}), "fe_func_003BD360(0);")


    def test_a_levels_copy_goes_by_its_first_place(self):
        """The catalogue has it under the front end's name, the tables under its first level's address."""
        rows = {"func_0038DF10": (0x1558, {1: 0x00416DC8, 2: 0x003EF1A0}), "func_L01_002FB318": (0x40, {1: 0x002FB318}),
                "func_00385980": (0x20, {})}
        self.assertEqual(hp.front_copies(rows), {"func_L01_00416DC8": (0x1558, {1: 0x00416DC8, 2: 0x003EF1A0})})


class Places(unittest.TestCase):
    """Where a function is on each disc (Discs.place), from made-up catalogues."""

    @staticmethod
    def place(us: dict[int, int]):
        discs = hp.Discs.__new__(hp.Discs)
        discs.catalogues = {"pal": {"func_L09_003861F8": (1748, {9: 0x003861F8, 16: 0x00399938})},
                            "us": {"func_L16_00398500": (1748, us)}}
        discs.copies = {"pal": {}, "us": {}}
        return discs.place("func_L09_003861F8", "func_L16_00398500")

    def test_pals_place_is_the_one_its_name_gives(self):
        """NTSC-U has level 9's targeting in level 16 alone; PAL's C and seed write level 9's addresses."""
        self.assertEqual(self.place({16: 0x00398500}), ("levels", 9, 16, (0x003861F8, 1748), (0x00398500, 1748)))
        self.assertEqual(self.place({9: 0x00385000, 16: 0x00398500})[1:4], (9, 9, (0x003861F8, 1748)))

    def test_no_level_of_both_is_no_place(self):
        self.assertIsNone(self.place({20: 0x00398500}))

    def test_an_entry_inside_a_function_runs_to_its_end(self):
        """func_0012FE98: the levels call the vector normaliser 0x18 in. Past every function there is no code."""
        discs = hp.Discs.__new__(hp.Discs)
        discs.sizes = {"pal": {("boot_elf", 0x0012FE80): 0x40, ("boot_elf", 0x0012FEC0): 8},
                       "us": {("boot_elf", 0x0012FE80): 0x40}}
        self.assertEqual(discs.place("func_0012FE98", "func_0012FE98"),
                         ("boot_elf", 0, 0, (0x0012FE98, 0x28), (0x0012FE98, 0x28)))
        self.assertEqual(discs.size("pal", "boot_elf", 0x0012FEC0), 8)
        self.assertEqual(discs.size("us", "boot_elf", 0x0012FEC0), 0)

    def test_a_split_place_is_a_function_of_its_own(self):
        """split_places.tsv's variant: the size of the row it is folded into, at its own levels; a catalogue's own
        row of that name stays."""
        with tempfile.TemporaryDirectory() as folder:
            split = Path(folder) / "split_places.tsv"
            split.write_text("# function\tvariant\tplaces\nfunc_L01_004D4C50\tfunc_L03_0047EFA0\t03:0047EFA0,24:004769D8\n"
                             "func_L01_004D4C50\tfunc_L05_00400000\t05:00400000\n", encoding="utf-8")
            rows = hp.with_variants({"func_L01_004D4C50": (8, {1: 0x004D4C50}), "func_L05_00400000": (16, {5: 0x00400000})}, split)
        self.assertEqual(rows["func_L03_0047EFA0"], (8, {3: 0x0047EFA0, 24: 0x004769D8}))
        self.assertEqual(rows["func_L05_00400000"], (16, {5: 0x00400000}))


class Seeds(unittest.TestCase):
    """The seed files of rac3-pal's checks."""

    def test_a_copy_with_the_front_ends_seed_file_is_paired_as_the_front_ends(self):
        rows = [r for r in hp.checks() if len(r) > 3 and r[3].startswith("front:")]
        self.assertTrue(rows)
        front, seeds = hp.front_seeds(), hp.seeds_of()

        for name, _, _, seed, *_ in rows:
            with self.subTest(name=name):
                self.assertRegex(front[name], r"^func_[0-9A-F]{8}__frontbin$")
                self.assertTrue((hp.PRIMARY / "hand/checks" / seed.removeprefix("front:")).is_file())
                self.assertIn(name, seeds)


class Written(unittest.TestCase):
    """release/hand_pairs.json."""

    def test_every_name_of_a_carried_file_has_a_pair(self):
        """A row added to rac3-pal's hand C has no pair until the tool is run: that is no error, the
        carry leaves the file out. A file that is carried has all of its names."""
        pairs = json.loads(hp.OUT.read_text(encoding="utf-8"))

        for file, row in [*pairs["files"].items(), *pairs["lines"].items(), *pairs["checks"].items()]:
            if file in pairs["files"] and not (hp.PRIMARY / "hand" / file).is_file() or not any(f["is"] for f in row["functions"].values()):
                continue
            with self.subTest(file=file):
                self.assertFalse([n for n, r in row["names"].items() if r["is"] is None])
                self.assertTrue(all(r["why"] for r in row["names"].values()))

    def test_a_carried_line_names_nothing_of_pals_place(self):
        """The overrides of one line in NTSC-U's table say what the pairs say (which have their checks'
        numbers too), and no name PAL alone has. (release.json's "overrides" are NTSC-U's own.)"""
        own = json.loads((hp.OUT.parent / "release.json").read_text(encoding="utf-8")).get("overrides", {})
        lines = json.loads(hp.OUT.read_text(encoding="utf-8"))["lines"]
        said = {row["functions"][name]["is"].removesuffix("__frontbin"): {r["is"] for r in row["names"].values()}
                for name, row in lines.items() if row["functions"][name]["is"]}
        written = [r for r in hp.tables.read_tsv(hp.OUT.parents[1] / "hand/overrides.tsv") if "{" in r[1]]
        self.assertTrue(written)

        for name, text, *_ in written:
            if name in own:
                self.assertEqual(text, own[name]["c"])
                continue
            with self.subTest(name=name):
                self.assertNotIn("_PAL_", text)
                self.assertLessEqual(release_hand.words(text), said[name])

    def test_a_carried_file_names_nothing_of_pals_place(self):
        """The C as NTSC-U reads it: no name of its table is left in it, or maps on to another. (A function
        in place of the file has the numbers of its check's seed.)"""
        shared = release_hand.Shared(hp.PORT / "game/rac3-ntsc", json.loads(
            (hp.PORT / "game/rac3-ntsc/hostgen.json").read_text(encoding="utf-8")))

        for file, names in shared.names.items():
            if not file.endswith(".c"):
                self.assertTrue(all(n.startswith("0x") for n in names))
                continue
            with self.subTest(file=file):
                before = release_hand.words((shared.folder / file).read_text(encoding="utf-8"))
                after = release_hand.words(shared.text(shared.folder / file))
                self.assertEqual(after, {names.get(n, n) for n in before if "_PAL_" not in names.get(n, n)})
                self.assertEqual(len(set(names.values())), len(names))

    def test_a_file_beside_the_primarys_folder_is_carried_too(self):
        """A second program's row names a routine of the first by its path there; a file no table lists stays."""
        with tempfile.TemporaryDirectory() as tmp:
            pal, us = Path(tmp) / "pal", Path(tmp) / "us/mp"
            for folder in (pal / "hand", pal / "mp/hand", us):
                folder.mkdir(parents=True)
            for name in ("listed.c", "other.c"):
                (pal / "hand" / name).write_text("void func_00122848(void) {}\n")
            (us / "names.tsv").write_text("../../hand/listed.c\tfunc_00122848\tfunc_00122888\n")
            shared = release_hand.Shared(us, {"hand_shared": {"dir": "../../pal/mp/hand", "names": "names.tsv"}})
            listed, other = (shared.path(us / "hand.tsv", f"../../hand/{name}") for name in ("listed.c", "other.c"))
            self.assertEqual(shared.text(listed), "void func_00122888(void) {}\n")
            self.assertEqual(shared.text(other), "void func_00122848(void) {}\n")


if __name__ == "__main__":
    unittest.main()
