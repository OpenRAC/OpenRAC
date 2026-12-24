# SPDX-License-Identifier: GPL-3.0-or-later
"""copies.py: a folded routine's partner on a map is the one that names the same places."""
import unittest

import copies


class Made:
    """A program made of words, as copies.Code reads one from an ELF."""

    def __init__(self, routines: dict[int, tuple[int, ...]]) -> None:
        self.routines = routines

    def words(self, at: int, size: int) -> tuple[int, ...]:
        words = self.routines.get(at, ())
        assert not words or len(words) == size // 4
        return words


def setter(table: int) -> tuple[int, ...]:
    """lui, addiu of a handler table's address, and a return: what the widgets' setters differ in."""
    return (0x3C040000 | (table + 0x8000 >> 16), 0x24840000 | (table & 0xFFFF), 0x03E00008, 0)


def setup(*tables: int) -> tuple[int, ...]:
    """The routine that fills every table, which has one copy a program."""
    return tuple(w for t in tables for w in setter(t)[:2])


class Partners(unittest.TestCase):
    ROWS = [(24, "setup", {39: 0x612F68, 40: 0x4E4E90}),
            (16, "setter", {39: 0x611018, 40: 0x4E3690}),
            (16, "setter", {39: 0x611100, 40: 0x4E3780}),
            (16, "setter", {39: 0x6111E8, 40: 0x4E3868}),
            (16, "setter", {39: 0x6112D0})]
    HOME = Made({0x612F68: setup(0x2FA2E0, 0x2FA370, 0x2FA3B8), 0x611018: setter(0x2FA2E0),
                 0x611100: setter(0x2FA328), 0x6111E8: setter(0x2FA370), 0x6112D0: setter(0x2FA3B8)})

    def test_a_routine_the_map_leaves_out_shifts_the_ones_after_it(self) -> None:
        there = Made({0x4E4E90: setup(0x2FEA20, 0x2FEAB0, 0x2FEAF8), 0x4E3690: setter(0x2FEA20),
                      0x4E3780: setter(0x2FEAB0), 0x4E3868: setter(0x2FEAF8)})
        found = copies.corrections(self.ROWS, self.HOME, there, 40)
        self.assertIn((0x6111E8, 0x4E3780, 0x4E3868), found)
        self.assertNotIn(0x611018, [a for a, _, _ in found])
        # The catalogue has no partner for the last one: its place was given to the one before it.
        self.assertIn((0x6112D0, 0x4E3868, None), found)

    def test_partners_that_name_the_same_places_stay(self) -> None:
        rows = self.ROWS[:2] + [(16, "setter", {39: 0x6111E8, 40: 0x4E3780})]
        there = Made({0x4E4E90: setup(0x2FEA20, 0x2FEAB0, 0x2FEAF8), 0x4E3690: setter(0x2FEA20),
                      0x4E3780: setter(0x2FEAB0)})
        self.assertEqual(copies.corrections(rows, self.HOME, there, 40), [])

    def test_a_negative_low_half_belongs_to_the_upper_one_before_it(self) -> None:
        self.assertEqual(copies.names(setter(0x2FEAB0)), [(1, 0x2FEAB0)])


if __name__ == "__main__":
    unittest.main()
