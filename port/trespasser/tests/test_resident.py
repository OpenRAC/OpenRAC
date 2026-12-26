# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Check predicate discovery and disc-free generation on a synthetic catalogue."""

import json
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch


sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.mips import asmc
from translator.csource import ctype
from translator.catalogue.program import Function, Program, Signature, split_places
from translator.mips import resident
from translator.disc.retail import Part, Retail

sys.path.insert(0, str(Path(__file__).resolve().parent / "support"))
import assembler


def predicate(offset, upper=0x12):
    instructions = [
        ("lui", ["$5", str(upper)]), ("lbu", ["$2", f"{offset}($5)"]),
        ("jr", ["$31"]), ("sltu", ["$2", "$0", "$2"]),
    ]
    return b"".join(struct.pack("<I", assembler.encode(op, args, 4*i, {}, {}))
                    for i, (op, args) in enumerate(instructions))


A = "func_00100100"
B = "func_00100110"


def fixture():
    p = Program()
    p.relocate = [0x150000, 0x260000]
    p.places[A] = [(0, 0x210000), (0, 0x210010), (1, 0x220000), (1, 0x220010)]
    p.sizes[A] = 16
    for name in (A, B):
        p.functions[name] = Function(name, Signature(ctype.Base("int"), ()), unit="checks.c")
    p.index_places()
    body = predicate(-4) + predicate(-3)
    disc = Retail(None, {lv: [Part("text", 0x210000 + lv*0x10000, body, True)]
                         for lv in (0, 1)}, p.relocate[0])
    disc.exe = [Part("text", 0x100100, body, True)]
    return p, disc


class ResidentPredicates(unittest.TestCase):
    def test_generation_and_disc_free_build_agree(self):
        p, disc = fixture()
        self.assertEqual(p.function_at(0, 0x210010), A)
        with patch.object(asmc, "retail_source", return_value=disc):
            asmc.run(p, {"asm": {"enabled": True, "resident_predicates": True}}, Path("."))
        self.assertEqual(p.function_at(0, 0x210010), B)
        self.assertEqual(p.function_at(1, 0x220000), A)
        self.assertEqual(p.function_at(1, 0x220010), B)
        self.assertEqual(p.function_at(-1, 0x100110), B)
        cached = json.loads(json.dumps(p.resident_predicates))
        self.assertEqual(cached[A]["order"], [A, B])
        q, _ = fixture()
        with patch.object(asmc, "retail_source", return_value=None):
            asmc.run(q, {"asm": {"enabled": True, "resident_predicates": cached}}, Path("."))
        self.assertEqual(p.code_tables(), q.code_tables())
        self.assertEqual(p.splits, q.splits)

    def test_manual_split_has_priority(self):
        p, disc = fixture()
        cache = resident.detect(p, disc)
        split_places(p, A, B, [(0, 0x210010)])
        p.index_places()
        for source in (disc, None):
            resident.apply(p, source, cache)
            self.assertEqual(p.places[B], [(0, 0x210010)])

    def test_different_level_order_and_missing_level_are_not_guessed(self):
        p, disc = fixture()
        disc.levels[1] = [Part("text", 0x220000, predicate(-3) + predicate(-4), True)]
        self.assertFalse(resident.detect(p, disc))
        del disc.levels[1]
        self.assertFalse(resident.detect(p, disc))

    def test_no_ambiguous_twin_or_incompatible_signature(self):
        p, disc = fixture()
        p.functions["func_00100120"] = Function("func_00100120", p.functions[B].sig, unit="more.c")
        p.index_places()
        disc.exe.append(Part("text", 0x100120, predicate(-3), True))
        self.assertFalse(resident.detect(p, disc))
        disc.exe.pop()
        p.functions[B].sig = Signature(ctype.Base("int"), (ctype.Base("float"),))
        self.assertFalse(resident.detect(p, disc))

    def test_return_slot_must_match_even_when_outside_catalogue_size(self):
        p, disc = fixture()
        p.sizes[A] = 12
        self.assertTrue(resident.detect(p, disc))
        disc.levels[0] = [Part("text", 0x210000, predicate(-4) + predicate(-3)[:-4] + bytes(4), True)]
        self.assertFalse(resident.detect(p, disc))

    def test_overlay_loads_and_host_replacements_stay_alone(self):
        p, disc = fixture()
        self.assertIsNone(resident._shape(predicate(12, upper=0x20), disc.low))
        p.host.add(B)
        self.assertFalse(resident.detect(p, disc))

    def test_saved_order_must_match_catalogue_and_disc(self):
        p, disc = fixture()
        cache = resident.detect(p, disc)
        cache[A]["order"].reverse()
        for source in (disc, None):
            with self.assertRaises(ValueError):
                resident.apply(p, source, cache)
        self.assertEqual(p.function_at(1, 0x220010), A)
        cache = resident.detect(p, disc)
        p.places[A][-1] = (1, 0x220014)
        with self.assertRaises(ValueError):
            resident.apply(p, None, cache)
