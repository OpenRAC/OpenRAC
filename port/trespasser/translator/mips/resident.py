# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Separate folded flag checks when the executable supplies an exact implementation."""

from __future__ import annotations

import hashlib
import json
import struct
from collections import defaultdict

from translator.disc import asm
from translator.catalogue.program import Program, canon, split_places
from translator.disc.retail import RAM, Retail


def _body(code: Retail, level: int, address: int, size: int) -> bytes | None:
    """Read only the named program, including the delay slot of its final jr ra."""
    if not 12 <= size <= 64 or size % 4 or address % 4:
        return None
    part = next((p for p in code.code_parts(level) if p.holds(address, size)), None)
    if part is None:
        return None
    # Some catalogues stop at jr ra, others count the instruction after it.
    if part.word(address + size - 4) == 0x03E00008:
        size += 4
    if not part.holds(address, size) or part.word(address + size - 8) != 0x03E00008:
        return None
    start = address - part.base
    return part.data[start:start + size]


def _shape(data: bytes, low: int) -> tuple | None:
    """Require identical instructions apart from absolute loads below the overlay."""
    ops = []
    loads = 0
    high = None
    for i, (word,) in enumerate(struct.iter_unpack("<I", data)):
        op = asm.decode(word, i * 4)
        if op.op == "lui" and op.rt and high is None:
            high = op
        elif op.op in ("lbu", "lw") and high and op.rs == high.rt:
            address = ((high.imm << 16) + op.imm) & 0xFFFFFFFF
            if not RAM[0] <= address < low or (op.op == "lw" and address % 4):
                return None
            high = None
            loads += 1
        elif high is not None:
            return None
        elif op.op in ("beq", "bne"):
            if not i * 4 < op.target <= len(data) - 8:
                return None
        elif op.op not in ("jr", "nop", "sltu", "addiu", "daddu"):
            return None
        elif op.op == "jr" and i * 4 != len(data) - 8:
            return None
        ops.append(word & 0xFFFF0000 if op.op in ("lui", "lw", "lbu") else word)
    return tuple(ops) if loads and high is None else None


def _eligible(program: Program, name: str) -> bool:
    f = program.functions.get(name)
    return (f is not None and f.unit is not None and not f.static and not f.asm
            and name not in program.host and name not in program.wrap and name not in program.hook
            and name not in program.from_assembly and name not in program.split_parent
            and name not in getattr(program, "resident_excluded", ())
            and f.sig.prototyped and not f.sig.variadic and not f.sig.params
            and canon(f.sig.ret, program.typedefs) == "int")


def _levels(program: Program, name: str) -> list[list[tuple[int, int]]]:
    levels = defaultdict(list)
    for lv, address in sorted(program.places.get(name, ())):
        levels[lv].append((lv, address))
    return list(levels.values())


def _digest(program: Program, name: str, order: list[str]) -> str:
    """Bind a disc-free build's order to the same catalogue and executable addresses."""
    places = [(sym, program.code_places(sym)) for sym in [name, *order]]
    key = json.dumps([program.sizes[name], places], separators=(",", ":"))
    return hashlib.sha256(key.encode()).hexdigest()


def detect(program: Program, code: Retail) -> dict:
    """Recover a common order only when every copy has one exact executable twin."""
    if not getattr(program, "relocate", None) or not code.levels:
        return {}
    boot = {a: sym for (lv, a), sym in program.by_place.items() if lv == -1}
    matches = {}
    found = {}
    for name, places in program.places.items():
        size = program.sizes.get(name, 0)
        if name in program.splits or name in program.split_parent or not 12 <= size <= 64:
            continue
        if len(places) == len({lv for lv, _ in places}):
            continue
        home = next((a for lv, a in program.code_places(name) if lv == -1), None)
        parent = boot.get(home)
        if not parent or not _eligible(program, parent):
            continue
        first = _body(code, -1, home, size)
        shape = first and _shape(first, code.low)
        if not shape:
            continue
        if size not in matches:
            index = defaultdict(list)
            for address, sym in boot.items():
                body = _body(code, -1, address, size)
                if body:
                    index[body].append(sym)
            matches[size] = index
        orders = set()
        for level in _levels(program, name):
            sequence = []
            for place in level:
                body = _body(code, *place, size)
                twins = matches[size].get(body, ())
                if len(twins) != 1 or _shape(body, code.low) != shape:
                    break
                twin = twins[0]
                if not _eligible(program, twin) or program.by_place.get(place) != parent:
                    break
                if twin != parent and any(lv >= 0 for lv, _ in program.code_places(twin)):
                    break
                sequence.append(twin)
            if len(sequence) != len(level):
                break
            orders.add(tuple(sequence))
        else:
            if len(orders) == 1:
                order = list(orders.pop())
                if parent in order and len(set(order)) > 1:
                    found[name] = {"order": order, "digest": _digest(program, name, order)}
    return found


def apply(program: Program, code: Retail | None, config) -> None:
    """Use disc evidence when available. The optional saved orders serve disc-free builds."""
    saved = {} if config is True else {k: v for k, v in config.items() if k not in program.splits}
    if code is not None and code.levels:
        found = detect(program, code)
        if any(found.get(k) != v for k, v in saved.items()):
            raise ValueError("resident_predicates: saved order disagrees with disc, regenerate with true")
    else:
        found = saved
    if not found:
        return
    rows = defaultdict(list)
    parents = {}
    for name, entry in found.items():
        order = entry["order"]
        parent = program.canonical(name)
        if (name not in program.sizes or parent not in order or entry["digest"] != _digest(program, name, order)
                or not all(_eligible(program, sym) for sym in order)
                or any(lv >= 0 for sym in order if sym != parent for lv, _ in program.code_places(sym))):
            raise ValueError(f"resident_predicates: stale catalogue or signature for {name}")
        for level in _levels(program, name):
            for place, sym in zip(level, order, strict=True):
                if program.by_place.get(place) != parent:
                    raise ValueError(f"resident_predicates: conflicting owner for {place}")
                if sym != parent:
                    if parents.setdefault(sym, name) != name:
                        raise ValueError(f"resident_predicates: more than one family for {sym}")
                    rows[sym].append(place)
    for sym, places in rows.items():
        split_places(program, parents[sym], sym, places)
    program.resident_predicates = found
    # Unlike split_places.tsv, these rows arrive after the first address index.
    program._any_owner_cache = program._owner_cache = None
    program._code_tables = program._function_at = None
    program.index_places()
