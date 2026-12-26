# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""The link map, its facts file, the binder and the link proof, on a small game made here."""
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from typing import ClassVar

ROOT = next(p for p in Path(__file__).resolve().parents if (p / "CONTRIBUTING.md").is_file())
sys.path.insert(0, str(ROOT / "port" / "trespasser"))

from translator.disc.retail import Part, Retail  # noqa: E402
from translator.links import addresses, binder, facts, linkmap  # noqa: E402
from translator.proof import link_proof  # noqa: E402

LOW = 0x200000
BOOT, EXE = 0x100000, 0x200000
LEVELS = {0: 0x210000, 1: 0x220000}
NOP, JR_RA = 0, 0x03E00008


def jal(to):
    return 0x0C000000 | to >> 2


def program(base, data, draws):
    """A program at BASE: `tick` calls the boot helper, draw 1 and draw 2 and reads DATA; `draw_1` and
    `draw_2` differ by a number; the last function calls the one that is DRAWS of the two."""
    first, second = base + 0x40, base + 0x50
    return [jal(BOOT), NOP, jal(first), NOP, jal(second), 0x3C100000 | data >> 16,
            0x8E030000 | data & 0xFFFF, NOP, JR_RA, NOP, NOP, NOP, NOP, NOP, NOP, NOP,
            0x24020001, JR_RA, NOP, NOP,
            0x24020002, JR_RA, NOP, NOP,
            jal((first, second)[draws]), NOP, JR_RA, NOP]


def part(base, words):
    return Part(f"{base:x}", base, struct.pack(f"<{len(words)}I", *words), True)


FUNCTIONS = {"helper": (8, [(-1, BOOT)])}
for number, (name, size) in enumerate({"tick": 40, "pad": 0, "draw_1": 12, "draw_2": 12, "last": 16}.items()):
    offset = {"tick": 0, "draw_1": 0x40, "draw_2": 0x50, "last": 0x60}.get(name)
    if offset is not None:
        FUNCTIONS[name] = (size, [(-1, EXE + offset), *((level, base + offset) for level, base in LEVELS.items())])


def game():
    """The link map of three programs. Level 1's last function calls the other draw."""
    exe = [part(BOOT, [JR_RA, NOP]), part(EXE, program(EXE, 0x201000, 0))]
    levels = {n: [part(base, program(base, base + 0x1000, n))] for n, base in LEVELS.items()}
    disc = Retail(None, levels, LOW)
    disc.exe = exe
    return linkmap.build(FUNCTIONS, disc, None)


class Links(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.links = game()

    def read(self):
        path = self.folder / "links.tsv"
        path.write_text(facts.text_of(self.links, set()), encoding="utf-8")
        return facts.read(path)

    def test_each_copy_has_its_own_links(self):
        tick, column = self.links.at[1, LEVELS[1]]
        self.assertEqual((tick.name, column), ("tick", 2))
        self.assertEqual([(s.kind, s.targets) for s in tick.sites], [
            ("call", (BOOT,) * 3), ("call", (EXE + 0x40, 0x210040, 0x220040)),
            ("call", (EXE + 0x50, 0x210050, 0x220050)),
            ("address", (0x201000, 0x211000, 0x221000))])
        self.assertEqual(self.links.findings, [])

    def test_a_word_that_is_no_link_is_a_finding(self):
        exe, level = [0x24020001, JR_RA, NOP], [0x24020007, JR_RA, NOP]
        disc = Retail(None, {0: [part(0x210000, level)]}, LOW)
        disc.exe = [part(EXE, exe)]
        found = linkmap.build({"f": (12, [(-1, EXE), (0, 0x210000)])}, disc, None).findings
        self.assertEqual([kind for kind, _, _ in found], ["unexplained word"])

    def test_the_facts_file_gives_the_calls_back(self):
        read = self.read()
        for place, (family, column) in self.links.at.items():
            if len(family.copies) > 1:
                calls = [s.targets for s in family.sites if s.kind != "address"]
                self.assertEqual([s.targets for s in read.at[place][0].sites], calls)
                self.assertEqual(read.at[place][1], column)
        self.assertFalse(read.complete)

    def test_the_file_is_the_same_each_time(self):
        self.assertEqual(facts.text_of(self.links, set()), facts.text_of(game(), set()))

    def test_a_wrong_line_is_an_error(self):
        path = self.folder / "links.tsv"
        for text in ("x:200000 0:210000\t=1\n", "low\t200000\nx:200000 0:210000\t=1\n",
                     "low\t200000\nx:200000 0:210000\nx:200000 1:220000\n", "low\t200000\nx:2 0:3\t1:4\n"):
            with self.subTest(text), self.assertRaises(ValueError):
                path.write_text(text, encoding="utf-8")
                facts.read(path)

    def bind(self, caller, callee, nth=0, named=()):
        places = {name: at for name, (_, at) in FUNCTIONS.items()}
        return binder.bind_call(self.read(), places[caller], frozenset(places[callee]), nth,
                                [frozenset(places[n]) for n in named])

    def name_at(self, place):
        return self.links.at[place][0].name

    def test_a_call_that_reaches_one_function_is_made_by_name(self):
        self.assertEqual(binder.one_function(self.links, self.bind("tick", "draw_2"), self.name_at), "draw_2")
        self.assertEqual(binder.one_function(self.links, self.bind("tick", "helper"), self.name_at), "helper")

    def test_the_disc_decides_which_function_a_level_calls(self):
        link = self.bind("last", "draw_1", named=("draw_1",))
        self.assertEqual([to for _, to in link.targets], [EXE + 0x40, 0x210040, 0x220050])
        self.assertIsNone(binder.one_function(self.links, link, self.name_at))
        self.assertFalse(link.several_in_one)

    def test_a_call_the_disc_does_not_have_is_not_answered(self):
        self.assertIsNone(self.bind("draw_1", "draw_2"))
        self.assertIsNone(self.bind("last", "tick"))

    def test_two_copies_in_one_program_call_apart(self):
        family = linkmap.Family("f", ((0, 0x210000), (0, 0x210100)), 0)
        family.sites.append(linkmap.Site(0, "call", (0x210200, 0x210300)))
        links = linkmap.LinkMap(LOW)
        links.at.update({place: (family, i) for i, place in enumerate(family.copies)})
        link = binder.bind_call(links, [(0, 0x210000)], frozenset({(0, 0x210200), (0, 0x210300)}), 0)
        self.assertTrue(link.several_in_one)

    def test_the_names_in_the_c_tell_two_calls_apart_not_their_order(self):
        # The compiler put a loop at the end: the disc calls one, two, one and the C one, one, two.
        one, two = (0, 0x210200), (0, 0x210300)
        family = linkmap.Family("f", ((0, 0x210000),), 0)
        family.sites += [linkmap.Site(i, "call", (to[1],)) for i, to in enumerate((one, two, one))]
        links = linkmap.LinkMap(LOW)
        links.at[family.copies[0]] = (family, 0)
        both, names = frozenset({one, two}), [frozenset({one}), frozenset({two})]

        def reached(nth, own, own_nth, kin):
            return binder.bind_call(links, [family.copies[0]], both, nth, [both], (own, own_nth), kin).targets[0][1]

        self.assertEqual([reached(0, names[0], 0, names), reached(1, names[0], 1, names),
                          reached(2, names[1], 0, names)], [one[1], one[1], two[1]])
        with self.subTest("one name for both: the order says which"):
            self.assertEqual([reached(i, names[0], i, names[:1]) for i in range(3)], [one[1], two[1], one[1]])

    def proof(self, last):
        """The differences of a translation whose `last` has the body LAST."""
        rows = {-1: [], 0: [], 1: []}
        for name, (_, places) in FUNCTIONS.items():
            for home, address in places:
                rows[home].append(f'    {{0x{address:08X}u, (openrac_host_fn){name}, "{name}"}},')
        tables = "".join(f"static const openrac_fn_entry {'k_exe' if home < 0 else f'k_overlay_{home:02d}'}[] = {{\n"
                         + "\n".join(lines) + "\n};\n" for home, lines in rows.items())
        (self.folder / "functions.c").write_text(tables, encoding="utf-8")
        (self.folder / "game.c").write_text(
            "void helper(void)\n{\n}\nint draw_1(void)\n{\n    return 1;\n}\nint draw_2(void)\n{\n    return 2;\n}\n"
            "void tick(void)\n{\n    helper();\n    draw_1();\n    draw_2();\n}\n"
            f"void last(void)\n{{\n    {last}\n}}\n", encoding="utf-8")
        return link_proof.rows_of(link_proof.compare(self.folder, self.read()))

    def test_the_proof_accepts_the_binders_call(self):
        call = ("GFN(int (*)(void), openrac_link((const uint32_t[])"
                f"{{0x{EXE + 0x40:08X}u, 0x01210040u, 0x02220050u}}, 3))();")
        self.assertEqual(self.proof(call), {})

    def test_the_proof_finds_a_wrong_call(self):
        self.assertEqual(self.proof("draw_1();"), {("last", "draw_1", "draw_2"): [(1, LEVELS[1] + 0x60)]})
        self.assertEqual(self.proof(""), {("last", "-", "draw_1"): [(-1, EXE + 0x60), (0, LEVELS[0] + 0x60),
                                                                    (1, LEVELS[1] + 0x60)]})

    def test_a_helper_of_one_line_ends_where_the_next_function_starts(self):
        source = "static int one(int a) { return a; }\nvoid f(void)\n{\n    one(1);\n}\nvoid g(void)\n{\n}\n"
        (self.folder / "game.c").write_text(source, encoding="utf-8")
        bodies = link_proof.read_bodies(self.folder)
        self.assertEqual(link_proof.calls_of(bodies, {"f": 1, "g": 1}, "game.c", "f"), [])

    def test_another_program_in_a_folder_of_its_own_is_left_out(self):
        (self.folder / "mp").mkdir()
        (self.folder / "mp/functions.c").write_text("")
        (self.folder / "mp/game.c").write_text("int f(void) {\n    return h();\n}\n")
        self.assertNotIn(("mp/game.c", "f"), link_proof.read_bodies(self.folder))


class AddressRows(unittest.TestCase):
    """The addresses that the search of another program's code gets wrong."""

    ROWS: ClassVar = {("f", 0, 0x1B0000): {(0, 0x300000): 0x1B0000, (2, 0x310000): 0x1B0040},
                      ("f", -1, 0x250000): {(-1, 0x260000): 0x250000, (1, 0x300000): 0x251000, (1, 0x300100): 0x252000}}

    def test_reads_what_it_writes(self):
        """The file has the rows."""
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "addresses.tsv"
            self.assertEqual(addresses.read(path), {})
            addresses.write(path, self.ROWS)
            self.assertEqual(addresses.read(path), self.ROWS)

    def test_every_form_of_a_row_is_put_in(self):
        """The search is replaced in each form of the address, and no other address is touched."""
        rows = addresses.by_function(self.ROWS)["f"]
        link = "openrac_link((const uint32_t[]){0x011B0000u, 0x031B0040u}, 2)"
        for form in ("OPENRAC_LDATA(0, 0x001B0000u)", "openrac_data_in_copy(0, 0x00300000u, 64u, openrac_self_, 0x001B0000u)",
                     "openrac_code_formed(0, 0x00300000u, 64u, openrac_self_, 0x001B0000u, OPENRAC_LCODE(0, 0x001B0000u))"):
            self.assertEqual(addresses.put(f"g({form});", rows), (f"g({link});", False))
        for other in ("OPENRAC_LDATA(1, 0x001B0000u)", "OPENRAC_DATA(0x001B0000u)", "OPENRAC_LDATA(0, 0x001B0004u)"):
            self.assertEqual(addresses.put(other, rows), (other, False))

    def test_a_plain_address_that_the_decompilation_names_wrong(self):
        rows = {(-1, 0x133E74): {(0, 0x342EB0): 0x1FEE30, (1, 0x339288): 0x1FF530}, (-1, 0x134688): {(4, 0x2FB920): 0x1BBA60}}
        text = "GREF(int, 0x00134688u) + GREF(int, 0x00133E74u) + f(openrac_link((const uint32_t[]){0x00134688u}, 1))"
        self.assertEqual(addresses.put(text, rows)[0],
                         "GREF(int, 0x001BBA60u) + GREF(int, openrac_link((const uint32_t[]){0x011FEE30u, 0x021FF530u}, 2)) + "
                         "f(openrac_link((const uint32_t[]){0x00134688u}, 1))")

    def test_several_copies_in_a_program_need_the_one_that_runs(self):
        """Level 1 has two copies, so the text asks for openrac_self_."""
        text, several = addresses.put("OPENRAC_CODE(0x00250000u)", addresses.by_function(self.ROWS)["f"])
        self.assertTrue(several)
        self.assertEqual(text, "openrac_link_copy((const uint32_t[]){0x00260000u, 0x02300000u, 0x02300100u}, "
                               "(const uint32_t[]){0x00250000u, 0x00251000u, 0x00252000u}, 3, openrac_self_)")


if __name__ == "__main__":
    unittest.main()
