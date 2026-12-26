# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""hostgen.json "asm" "wide" in a function's C: more players than the game's tables have entries for.

rac3-pal's mp/wide.json names the instructions of the multiplayer programs that index one of the
game's 8-wide per-player tables, or that count to eight players, and asmc.py translates each through
the port's C (host/mp_wide.c). A function with C keeps it: this finds the expressions of the C those
instructions were compiled from, and lower.py writes them through the same functions.

The rule. Every access of the function's C whose address is worked out from a table wide.json names
for that function, and from something that is not a constant, goes through "address" with the table.
The table is told by the constant part of the address: a global's own address, the offset in the
settings object read through its pointer ("settings"), the offsets of members and constant indexes.
A local variable has the tables of everything it is given in the function (a pointer that walks a
table is one of its entries wherever it is read), and so has a static helper's parameter. Where the
instructions map the element's address itself ("value", "arg": it is stored, or handed to a call),
the expression that forms it is written so too. An entry the game has itself (0-7) comes out of
"address" as it went in and so does one mapped before, so an access more than the instructions have is
harmless while its table is right; an expression with two tables is refused, not guessed.
A "bound" is a comparison with the literal 8 (or 7) or a count that starts there.

What the rule cannot tell is in a table beside hostgen.json ("wide_c", rac3-pal's mp/wide_c.tsv),
an expression of the C a row, by its text (`text` below: the C without the casts the compiler puts
in): a value the port replaces for a reason of its own, a [row][slot] table, a bound that is no
player count. A row whose text the function's C does not have stops the build, so a changed C is seen.

A function is written from its C only when each table and each kind of edit wide.json has for it found
its place in it. Otherwise it is translated from the disc's code, and the report says why. That the
places are all of them, and the right ones, is what discdiff.py --wide checks: the disc's code with
wide.json's edits against the C with these, in rooms of 8 and of 16.
"""
from __future__ import annotations

import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

sys.path.insert(1, str(next(p for p in Path(__file__).resolve().parents if (p / "tools/openrac_common").is_dir()) / "tools"))
from openrac_common import tables as tsv  # noqa: E402

from translator.csource import ctype  # noqa: E402
from translator.catalogue.program import has_body, symbol_of  # noqa: E402

PLAYERS = 8
POOL = 24  # the effects' pool, the one table with more entries than the players
CASTS = ("ParenExpr", "ImplicitCastExpr", "CStyleCastExpr", "ConstantExpr")
COMPARES = ("<", "<=", ">", ">=", "==", "!=")
UNKNOWN = (None, 0, True)
NO_PLACE = "rooms: "  # what lower.py says of a function whose edits found no place in its C
PROTOTYPES = {"address": "uint32_t {}(uint32_t, int)", "bound": "int {}(int)", "rowoff": "uint32_t {}(uint32_t, uint32_t)",
              "rowptr": "uint32_t {}(uint32_t)", "scratch": "uint32_t {}(uint32_t, uint32_t)"}
# The kinds a row of the "wide_c" table can have, and whether a table's name follows:
#   ea, rowoff, scratch   the address of an lvalue (the last two of a subscript, whose index they take)
#   index                 an lvalue's subscript, in bytes from the array it is one of
#   value, rowptr         an expression's value
#   load, store           what an assignment, an operator as |= or ++ reads there, and what it stores
#   also                  a value handed to the port before the expression, its answer unused: "VALUE before EXPRESSION",
#                         the value a number of times over if need be ("i * 4 before ...")
#   bound                 the literals 8, 7 (and 24, the effects' pool) in an expression
EDITS = {"asm": False, "ea": True, "value": True, "bound": False, "rowoff": False, "rowptr": False, "scratch": False,
         "index": True, "load": True, "store": True, "also": True}
OF_AN_LVALUE = ("ea", "rowoff", "scratch", "index")
OF_AN_UPDATE = ("load", "store")

SIZES = {"char": 1, "signed char": 1, "unsigned char": 1, "_Bool": 1, "short": 2, "float": 4, "double": 8,
         "long double": 8, "void": 1, "__int128": 16, "unsigned __int128": 16}


def _inner(n: dict) -> list:
    return [c for c in n.get("inner", []) if isinstance(c, dict)]


def _strip(n: dict) -> dict:
    """N without the parentheses and casts around it."""
    while n.get("kind") in CASTS and _inner(n):
        n = _inner(n)[-1]
    return n


def _paren(n: dict) -> dict:
    while n.get("kind") == "ParenExpr":
        n = _inner(n)[0]
    return n


@dataclass
class Table:
    """One of wide.json's tables: its id (host/mp_wide.c's), where the game has it and its entries."""
    id: int
    stride: int = 0
    entries: int = PLAYERS
    settings: int | None = None                     # its offset in the settings object
    at: dict[int, int] = field(default_factory=dict)  # its address, by program (-1: in every one)


@dataclass
class Row:
    """One edit written by hand: "[ARG before ]TEXT[ @ INSIDE][ #N,M]"."""
    edit: str
    table: str
    text: str
    inside: str = ""                                # an expression the one meant is in
    which: tuple[int, ...] = ()                     # which of them, from 1; none: all
    arg: str = ""                                   # "also": the value handed over
    unless: bool = False                            # "not": the rule leaves the expression alone

    def __str__(self) -> str:
        return (f"{'not ' * self.unless}{self.edit} {self.table} `{self.text}`".replace("  ", " ")
                + (f" in `{self.inside}`" if self.inside else "") + (f" #{','.join(map(str, self.which))}" if self.which else ""))


@dataclass
class Rooms:
    """What the lowering needs of asm.wide: the port's functions, the tables, and for each function
    the edits its instructions have and the rows written by hand."""
    call: dict[str, str]
    tables: dict[str, Table]
    settings: int                                   # the address of the settings object's pointer
    needs: dict[str, set[tuple[str, str]]]          # function -> {(kind, table or "")}
    hand: dict[str, list[Row]]                      # function -> its rows
    rows: tuple[int, int, int] = (0, 0, 0)          # the [row][slot] tables of words: where, a table's bytes, how many


HAND_ROW = re.compile(r"(?:(?P<arg>.+?) before )?(?P<text>.+?)(?: @ (?P<inside>.+?))?(?:\s+#(?P<which>[\d,]+))?")


def read_hand(path) -> dict[str, list[Row]]:
    """The "wide_c" table: function, edit (EDITS, with its table; "not" before one the rule should leave alone), the
    expression, and the instructions it is. The expression is written as `text` has it, but for its numbers (0x10 is 16);
    "@ EXPRESSION" says what it is in, "#N,M" that the Nth and the Mth alone are meant. An "asm" row leaves the
    function to its instructions, for the reason it gives."""
    out: dict[str, list[Row]] = {}
    if path is None or not path.is_file():
        return out
    for name, edit, expression in (row[:3] for row in tsv.read_tsv(path)):
        words = edit.split()
        unless = words[0] == "not"
        kind, *table = words[unless:]
        if kind not in EDITS or len(table) != (EDITS[kind] and not unless):
            raise ValueError(f"{path.name}: {name}: {edit!r} is no edit")
        m = HAND_ROW.fullmatch(re.sub(r"\b0x[0-9A-Fa-f]+", lambda x: str(int(x[0], 16)), expression.strip()))
        if bool(m["arg"]) != (kind == "also"):
            raise ValueError(f"{path.name}: {name}: {edit!r} takes {'a value before' if kind == 'also' else 'no value before'} its expression")
        which = tuple(int(k) for k in m["which"].split(",")) if m["which"] else ()
        out.setdefault(name, []).append(Row(kind, "".join(table), m["text"], m["inside"] or "", which, m["arg"] or "", unless))
    return out


def rooms(wide: dict, needs: dict[str, set[tuple[str, str]]], hand: dict[str, list[Row]]) -> Rooms:
    """Rooms from wide.json's table and the edits each function's instructions have (hostgen.py)."""
    found = {}
    for k, name in enumerate(wide["tables"]):
        found[name] = Table(k)
        if name in wide["storage"]:
            place, offset, stride, entries = wide["storage"][name].split()
            offset = int(offset, 16)
            at = {-1: offset} if place == "at" else {
                int(level): int(own[place], 16) + offset for level, own in wide["programs"].items() if place in own}
            found[name] = Table(k, int(stride), int(entries), offset if place == "settings" else None, at)
    call = {k: wide[k] for k in ("address", "bound", "rowoff", "rowptr", "scratch") if wide.get(k)}
    rows = wide.get("rows", "0 0 0").split()
    return Rooms(call, found, int(wide["settings"], 16), needs, hand, (int(rows[0], 16), int(rows[1]), int(rows[2])))


# ---- Sizes and offsets, as the console's compiler lays records out ----

class Layout:
    """The sizes and the members' offsets of one unit's types."""

    def __init__(self, unit):
        self.unit = unit
        self.records: dict[str, dict] = {}
        self.aligned: dict[str, int] = {}   # typedef -> its aligned attribute
        self.parent: dict[str, dict] = {}   # a field's id -> its record
        self.done: dict[int, tuple[int, int, dict]] = {}
        for d in unit.decls.values():
            if d.get("kind") == "TypedefDecl":
                for c in _inner(d):
                    if c.get("kind") == "AlignedAttr":
                        self.aligned[d["name"]] = int(unit._attr_value(c), 0)
            if d.get("kind") != "RecordDecl" or not d.get("completeDefinition"):
                continue
            for tag in (unit.record_tag(d), ctype.anon_tag(f"{d.get('_file', '')}:{d.get('_line', 0)}:{d.get('_col', 0)}")):
                if tag:
                    self.records.setdefault(tag, d)
            for c in _inner(d):
                if c.get("kind") == "FieldDecl":
                    self.parent[c["id"]] = d

    def of(self, t: ctype.Type) -> tuple[int, int]:
        """A type's size and alignment."""
        least = 1
        for _ in range(32):
            if not (isinstance(t, ctype.Base) and t.name in self.unit.typedefs):
                break
            least = max(least, self.aligned.get(t.name, 1))
            t = self.unit.typedefs[t.name]
        if isinstance(t, ctype.Ptr):
            size, align = 4, 4
        elif isinstance(t, ctype.Arr):
            size, align = self.of(t.of)
            size *= t.size or 0
        elif isinstance(t, ctype.Func):
            size, align = 1, 1
        else:
            word, _, tag = t.name.partition(" ")
            if word in ("struct", "union") and tag in self.records:
                size, align, _ = self.record(self.records[tag])
            elif t.name in SIZES:
                size = align = SIZES[t.name]
            else:
                size = align = 2 if "short" in t.name else 8 if "long long" in t.name else 4
        return size, max(align, least)

    def record(self, d: dict) -> tuple[int, int, dict]:
        """A record's size, alignment and its fields' offsets by their ids (a bit-field's is its unit's)."""
        if id(d) in self.done:
            return self.done[id(d)]
        union, packed = d.get("tagUsed") == "union", any(c.get("kind") == "PackedAttr" for c in _inner(d))
        at = size = 0
        align = max([1] + [int(self.unit._attr_value(c), 0) for c in _inner(d) if c.get("kind") == "AlignedAttr"])
        offsets, bits = {}, None  # bits: the open bit-field unit's end, in bits
        for c in _inner(d):
            if c.get("kind") != "FieldDecl":
                continue
            n, a = self.of(self.unit.ty(c))
            own = [int(self.unit._attr_value(x), 0) for x in _inner(c) if x.get("kind") == "AlignedAttr"]
            a = 1 if packed or any(x.get("kind") == "PackedAttr" for x in _inner(c)) else a
            a = max([a] + own)
            if c.get("isBitfield"):
                width = next((int(x["value"], 0) for x in _inner(c) if "value" in x), 0)
                start = at * 8 if bits is None else bits
                if width == 0 or start // (n * 8) != (start + width - 1) // (n * 8):
                    start = (start + n * 8 - 1) // (n * 8) * n * 8
                offsets[c["id"]] = 0 if union else start // (n * 8) * n
                bits = start + width
                at = 0 if union else (bits + 7) // 8
                size = max(size, at, (width + 7) // 8)
            else:
                bits = None
                at = 0 if union else (at + a - 1) // a * a
                offsets[c["id"]] = at
                size = max(size, at + n)
                at = 0 if union else at + n
            align = max(align, a)
        self.done[id(d)] = ((size + align - 1) // align * align, align, offsets)
        return self.done[id(d)]

    def pointee(self, t: ctype.Type) -> int:
        """What one more is worth to a pointer (or an array) of a type, in bytes; 1 for an integer."""
        r = self.unit.resolve(t)
        if isinstance(r, ctype.Ptr):
            return self.of(r.to)[0]
        return self.of(r.of)[0] if isinstance(r, ctype.Arr) else 1

    def offset(self, member: dict) -> int:
        """The offset of the field a member expression names."""
        fid = member.get("referencedMemberDecl", "")
        return self.record(self.parent[fid])[2][fid]


# ---- An expression as text ----

def text(n: dict) -> str:
    """An expression's C without its casts and the parentheses it does not need: what names it in the
    "wide_c" table."""
    k = n.get("kind")
    kids = _inner(n)
    if k in CASTS:
        return text(kids[-1]) if kids else "?"
    if k == "DeclRefExpr":
        return n["referencedDecl"].get("name", "?")
    if k in ("IntegerLiteral", "FloatingLiteral", "CharacterLiteral", "StringLiteral"):
        return str(n.get("value", "?"))
    if k == "MemberExpr":
        base = _part(kids[0])
        return base if not n.get("name") else f"{base}{'->' if n.get('isArrow') else '.'}{n['name']}"
    if k == "ArraySubscriptExpr":
        return f"{_part(kids[0])}[{text(kids[1])}]"
    if k == "UnaryOperator":
        return f"{_part(kids[0])}{n['opcode']}" if n.get("isPostfix") else f"{n['opcode']}{_part(kids[0])}"
    if k in ("BinaryOperator", "CompoundAssignOperator"):
        return f"{_part(kids[0])} {n['opcode']} {_part(kids[1])}"
    if k == "ConditionalOperator":
        return " ? ".join(_part(c) for c in kids[:2]) + f" : {_part(kids[2])}"
    if k == "CallExpr":
        return f"{_part(kids[0])}({', '.join(text(c) for c in kids[1:])})"
    if k == "UnaryExprOrTypeTraitExpr":
        return f"{n.get('name')}({(n.get('argType') or {}).get('qualType') or ' '.join(text(c) for c in kids)})"
    return "?"


def _part(n: dict) -> str:
    """An operand's text, in parentheses when it is an operation of its own."""
    inner = _strip(n)
    whole = text(inner)
    return f"({whole})" if inner.get("kind") in ("BinaryOperator", "CompoundAssignOperator", "ConditionalOperator") else whole


# ---- Where an address comes from ----

class Function:
    """One function of a unit, its static helpers beside it, and the addresses its expressions form.

    An address is a set of (root, constant, moves): the root None (a number), "settings" (the settings object)
    or a program's number (-1: any), with the constant an address there; moves says that something not constant is
    added."""

    def __init__(self, marks: "Marks", decl: dict, needs: set[tuple[str, str]]):
        self.marks, self.unit, self.layout, self.rooms = marks, marks.unit, marks.layout, marks.rooms
        self.name = self.unit._defined_symbol(decl)
        m = re.match(r"func_L(\d\d)_", self.name)
        self.level = int(m[1]) if m else -1
        self.tables = {t for _, t in needs if t}
        # A table a row gives a value for (its base's, most often) is the rows' alone.
        by_hand = {r.table for r in self.rooms.hand.get(self.name, ()) if r.edit in ("value", "index")}
        self.formed = {t for k, t in needs if k in ("value", "arg")}
        self.tables -= by_hand
        self.formed -= by_hand
        self.rows = any(k in ("rowoff", "rowptr") for k, _ in needs)
        self.values: dict[str, set] = {}  # a local's or a parameter's, by its declaration's id
        self.stepped: set[str] = set()    # the variables ++ or -- is done to
        self.bodies = [decl]
        self.asked: list[dict] = []  # the helpers whose returned value is being worked out
        self._reach(decl)
        for _ in range(12):
            before = {k: set(v) for k, v in self.values.items()}
            for body in self.bodies:
                self._assignments(body)
            if self.values == before:
                break

    def _reach(self, decl: dict) -> None:
        """The static helpers the function calls, which the console's compiler inlined into it."""
        for n in self._nodes(decl):
            if n.get("kind") == "CallExpr":
                helper = self.marks.helpers.get(self._called(n))
                if helper is not None and all(helper is not b for b in self.bodies):
                    self.bodies.append(helper)
                    self._reach(helper)

    @staticmethod
    def _nodes(n: dict):
        stack = [n]
        while stack:
            n = stack.pop()
            yield n
            stack.extend(reversed(_inner(n)))

    @staticmethod
    def _called(call: dict) -> str | None:
        target = _strip(_inner(call)[0])
        return (target.get("referencedDecl") or {}).get("name") if target.get("kind") == "DeclRefExpr" else None

    def _give(self, var: dict, places: set) -> None:
        """A variable is given a value. A number that moves, or that it is given twice over, says nothing of an index."""
        places = {UNKNOWN if root is None and moves else (root, at, moves) for root, at, moves in places}
        now = self.values.setdefault(var["id"], set())
        now |= {p for p in places if p[0] is not None}
        numbers = {p for p in now | places if p[0] is None}
        now -= {p for p in now if p[0] is None}
        now |= numbers if len(numbers) == 1 else {UNKNOWN} if numbers else set()

    def _assignments(self, body: dict) -> None:
        for n in self._nodes(body):
            k = n.get("kind")
            kids = _inner(n)
            if k == "VarDecl" and kids and n.get("init"):
                self._give(n, self.value(kids[-1]))
            elif k == "BinaryOperator" and n["opcode"] == "=":
                var = self._variable(kids[0])
                if var is None:
                    continue
                right = _strip(kids[1])
                own = (right.get("kind") == "BinaryOperator" and right["opcode"] in "+-"
                       and self._variable(_strip(_inner(right)[0])) == var)
                self._give(var, self._moved(var) if own else self.value(kids[1]))
            elif k == "CompoundAssignOperator" or k == "UnaryOperator" and n["opcode"] in ("++", "--"):
                var = self._variable(kids[0])
                if var is not None:
                    self._give(var, self._moved(var))
                    if k == "UnaryOperator":
                        self.stepped.add(var["id"])
            elif k == "CallExpr" and (helper := self.marks.helpers.get(self._called(n))) is not None:
                for p, a in zip((c for c in _inner(helper) if c.get("kind") == "ParmVarDecl"), kids[1:]):
                    self._give(p, self.value(a))

    def _moved(self, var: dict) -> set:
        """A variable's addresses after a step from them."""
        return {(root, at, True) for root, at, _ in self.values.get(var["id"], ())} or {UNKNOWN}

    @staticmethod
    def _variable(n: dict) -> dict | None:
        """The local variable or parameter an lvalue is."""
        n = _strip(n)
        ref = n.get("referencedDecl") or {}
        return {"id": ref["id"]} if n.get("kind") == "DeclRefExpr" and ref.get("kind") in ("VarDecl", "ParmVarDecl") else None

    def value(self, n: dict) -> set:
        """The addresses (or numbers) an expression's value can be."""
        k = n.get("kind")
        kids = _inner(n)
        if k in ("ImplicitCastExpr", "CStyleCastExpr"):
            how = n.get("castKind")
            if how == "ArrayToPointerDecay":
                return self.address(kids[-1])
            if how == "LValueToRValue":
                return self._loaded(kids[-1])
            return self.value(kids[-1])
        if k in ("ParenExpr", "ConstantExpr"):
            return self.value(kids[-1])
        if k == "IntegerLiteral":
            return {(None, int(n["value"], 0), False)}
        if k == "UnaryOperator":
            if n["opcode"] == "&":
                return self.address(kids[0])
            if n["opcode"] in ("++", "--"):
                return self.value_of_lvalue(kids[0], True)
            if n["opcode"] == "-":
                return {(None, -at, moves) if root is None else UNKNOWN for root, at, moves in self.value(kids[0])}
        if k == "BinaryOperator":
            return self._binary(n, kids)
        if k == "CompoundAssignOperator":
            return self.value_of_lvalue(kids[0], True)
        if k == "ConditionalOperator":
            return self.value(kids[1]) | self.value(kids[2])
        if k == "CallExpr" and (helper := self.marks.helpers.get(self._called(n))) is not None and helper not in self.asked:
            self.asked.append(helper)
            out = set().union(*(self.value(_inner(r)[0]) for r in self._nodes(helper) if r.get("kind") == "ReturnStmt" and _inner(r)))
            self.asked.pop()
            return out or {UNKNOWN}
        return {UNKNOWN}

    def _binary(self, n: dict, kids: list) -> set:
        op = n["opcode"]
        if op in ("=", ","):
            return self.value(kids[1])
        a, b = self.value(kids[0]), self.value(kids[1])
        if op in ("+", "-"):
            # A pointer's operand counts in what it points at.
            left, right = (self.layout.pointee(self.unit.ty(c)) if self.unit.cls(self.unit.ty(c)) == "ptr" else 1 for c in kids)
            return {self._sum(x, y, op, right, left) for x in a for y in b}
        if op in ("*", "<<"):
            out = set()
            for x in a:
                for y in b:
                    if op == "*" and x[2] and not y[2]:
                        x, y = y, x
                    c, v = (1 << y[1] if op == "<<" else x[1], x if op == "<<" else y)
                    constant = not (y if op == "<<" else x)[2]
                    out.add((None, v[1] * c, v[2]) if constant and x[0] is None and y[0] is None else UNKNOWN)
            return out
        return {UNKNOWN}

    @staticmethod
    def _sum(x: tuple, y: tuple, op: str, right: int, left: int) -> tuple:
        if x[0] is not None and y[0] is not None:
            return UNKNOWN
        if op == "-":
            return (x[0], x[1] - y[1] * left, x[2] or y[2]) if y[0] is None else UNKNOWN
        return (x[0] if x[0] is not None else y[0], x[1] * right + y[1] * left, x[2] or y[2])

    def value_of_lvalue(self, n: dict, moved: bool = False) -> set:
        return {(r, a, True) for r, a, _ in self._loaded(n)} if moved else self._loaded(n)

    def _loaded(self, n: dict) -> set:
        """What an lvalue holds: a variable's addresses, or the settings object read through its pointer."""
        var = self._variable(n)
        if var is not None and var["id"] in self.values:
            return self.values[var["id"]] or {UNKNOWN}
        if any(root is not None and root != "settings" and not moves and at == self.rooms.settings
               for root, at, moves in self.address(n)):
            return {("settings", 0, False)}
        return {UNKNOWN}

    def address(self, n: dict) -> set:
        """The addresses an lvalue can have."""
        k = n.get("kind")
        kids = _inner(n)
        if k in CASTS:
            return self.address(kids[-1])
        if k == "DeclRefExpr":
            return self._global(n)
        if k == "MemberExpr":
            base = self.value(kids[0]) if n.get("isArrow") else self.address(kids[0])
            d = self.layout.offset(n)
            return {(root, at + d, moves) if root is not None else UNKNOWN for root, at, moves in base}
        if k == "ArraySubscriptExpr":
            a, b = kids if self.unit.cls(self.unit.ty(kids[0])) == "ptr" else reversed(kids)
            size = self.layout.pointee(self.unit.ty(a))
            return {self._sum(x, y, "+", 1, size) for x in self.value(a) for y in self.value(b)}
        if k == "UnaryOperator" and n["opcode"] == "*":
            return self.value(kids[0])
        return {UNKNOWN}

    def _global(self, n: dict) -> set:
        ref = n["referencedDecl"]
        if ref.get("kind") != "VarDecl":
            return {UNKNOWN}
        d = self.unit.decls.get(ref["id"], ref)
        if ref["id"] in self.values or d.get("storageClass") not in ("extern", None) or ref["id"] in self.marks.locals:
            return {UNKNOWN}
        sym = symbol_of(d)
        level = self.unit.program.data_level(sym)
        at = self.unit.program.data_address(sym)
        if at is None:
            m = re.match(r"D_(?:L(\d\d)_)?([0-9A-F]{8})", sym)
            if m is None:
                return {UNKNOWN}
            level, at = int(m[1]) if m[1] else None, int(m[2], 16)
        return {(level if level is not None else -1, at, False)}

    # ---- The table of an address ----

    def table(self, places: set) -> set[str]:
        """The tables (of those the function's instructions have) an address that moves can be in."""
        out = set()
        for root, at, moves in places:
            if root is not None and moves:
                here = {t for t in self.tables if self._offset(self.rooms.tables[t], root, at) is not None}
                # `t[i - 1]`: the constant part is before the table, and can be in the one that is there.
                before = {t: self._offset(self.rooms.tables[t], root, at + self.rooms.tables[t].stride) for t in self.tables}
                out |= here | {t for t, offset in before.items() if offset == 0 or offset is not None and not here}
        return out

    def _offset(self, t: Table, root, at: int) -> int | None:
        """How far into a table an address is; None: not in it."""
        base = t.settings if root == "settings" else t.at.get(-1, t.at.get(root if root >= 0 else self.level))
        return at - base if base is not None and 0 <= at - base < t.stride * t.entries else None


class Marks:
    """The edits of one unit's functions: an expression's node -> what lower.py puts around it."""

    def __init__(self, unit, rooms: Rooms):
        self.unit, self.rooms = unit, rooms
        self.at: dict[int, list[tuple]] = {}             # id of a node -> (edit, table, an "also"'s value and its times)
        self.left: dict[str, str] = {}                   # a function left to its instructions -> why
        self.found: dict[str, list[tuple[str, str, str]]] = {}  # function -> its edits as text, for a look at them
        mine = [d for d in _inner(unit.ast) if d.get("kind") == "FunctionDecl" and has_body(d) and unit._mine(d)]
        wanted = [d for d in mine if unit._defined_symbol(d) in rooms.needs and d.get("storageClass") != "static"]
        if not wanted:
            return
        self.helpers = {d["name"]: d for d in mine if d.get("storageClass") == "static"}
        self.locals: set[str] = set()
        for d in mine:
            self.locals |= {n["id"] for n in Function._nodes(d) if n.get("kind") in ("VarDecl", "ParmVarDecl")
                            and n.get("storageClass") != "extern"}
        self.layout = Layout(unit)
        wrong: list[str] = []
        for d in wanted:
            self._function(d, wrong)
        if wrong:
            raise SystemExit("\n".join(wrong))

    def _function(self, decl: dict, wrong: list[str]) -> None:
        name = self.unit._defined_symbol(decl)
        needs = self.rooms.needs[name]
        fn = Function(self, decl, needs)
        edits: dict[int, tuple[dict, list]] = {}
        problems = []
        told = set()  # what a row says something of, which the rule does not touch
        for row in self.rooms.hand.get(name, ()):
            nodes = self._named(fn, row.edit, row.text, row.inside)
            value = re.fullmatch(r"(.+?)(?: \* (\d+))?", row.arg)
            arg = next(((n, int(value[2] or 1)) for n in self._named(fn, "value", value[1], "")), None) if value else None
            if not nodes or row.which and max(row.which) > len(nodes) or row.arg and arg is None:
                wrong.append(f"{self.unit.unit}: {name}: the \"wide_c\" table's {row} is not in its C")
                continue
            for k, n in enumerate(nodes, 1):
                if not row.which or k in row.which:
                    told.add(id(n))
                    if not row.unless:
                        edits.setdefault(id(n), (n, []))[1].append((row.edit, row.table, arg))
        for n, kind, found in self._rule(fn, needs):
            if id(n) in told:
                continue
            if len(found) > 1:
                problems.append(f"`{text(n)}` can be in {' or '.join(sorted(found))}")
            else:
                edits.setdefault(id(n), (n, []))[1].append((kind, next(iter(found), ""), None))
        have = {e[:2] for _, es in edits.values() for e in es}
        missing = [f"no {t}" for t in sorted({t for _, t in needs if t} - {t for _, t in have})]
        # `table[row][slot]` in the C is both of the instructions' forms.
        same = {"span": "bound"} | ({"rowptr": "rowoff"} if any(k == "rowoff" for k, _ in have) else {})
        missing += [f"no {k}" for k in sorted({same.get(k, k) for k, t in needs if not t} - {k for k, _ in have})]
        self.found[name] = [(k, t, text(n)) for n, es in edits.values() for k, t, _ in es]
        if problems or missing:
            self.left[name] = "; ".join(missing + problems)
            return
        for key, (_, es) in edits.items():
            self.at.setdefault(key, [])
            self.at[key] += [e for e in es if e not in self.at[key]]

    def _named(self, fn: Function, edit: str, expression: str, inside: str) -> list[dict]:
        """The expressions with a text, in another if one is given: the lvalue for an address (OF_AN_LVALUE), the
        operator itself for OF_AN_UPDATE, the value read or worked out for the others, and for "bound" the
        literals of 8 or 7 right in it."""
        out = []
        for body in fn.bodies:
            within = body
            if inside:
                within = {"inner": [n for n in fn._nodes(body) if "valueCategory" in n and n.get("kind") not in CASTS and text(n) == inside]}
            for n in fn._nodes(within):
                if n.get("kind") in ("ParenExpr", "ConstantExpr") or "valueCategory" not in n or text(n) != expression:
                    continue
                lvalue = n["valueCategory"] == "lvalue"
                if edit == "bound":
                    if n.get("kind") not in ("ImplicitCastExpr", "CStyleCastExpr"):
                        out += [x for c in ([n] if n.get("kind") == "IntegerLiteral" else _inner(n))
                                if self._counts(x := _strip(c))]
                elif edit in OF_AN_LVALUE:
                    if lvalue and n.get("kind") not in ("ImplicitCastExpr", "CStyleCastExpr"):
                        out.append(n)
                elif edit in OF_AN_UPDATE:
                    if (n.get("kind") == "CompoundAssignOperator" or n.get("opcode") in ("++", "--")
                            or edit == "store" and n.get("kind") == "BinaryOperator" and n["opcode"] == "="):
                        out.append(n)
                elif not lvalue:
                    # the innermost cast or operation that has the value
                    kids = _inner(n)
                    if not (n.get("kind") in ("ImplicitCastExpr", "CStyleCastExpr") and kids
                            and _paren(kids[-1]).get("valueCategory") != "lvalue"):
                        out.append(n)
        return out

    @staticmethod
    def _with_parents(body: dict):
        stack = [(body, None)]
        while stack:
            n, parent = stack.pop()
            yield n, parent
            stack.extend((c, n) for c in reversed(_inner(n)))

    @staticmethod
    def _counts(n: dict) -> bool:
        return n.get("kind") == "IntegerLiteral" and int(n["value"], 0) in (PLAYERS, PLAYERS - 1, POOL)

    def _rule(self, fn: Function, needs: set[tuple[str, str]]):
        """What the rule finds in a function: (node, edit, tables)."""
        # What a loop counts to: the players, and the effects' pool, of three a player.
        bounds = [PLAYERS, PLAYERS - 1] if any(k in ("bound", "span") for k, _ in needs) else []
        if bounds and any(t and self.rooms.tables[t].entries == POOL for _, t in needs):
            bounds.append(POOL)
        for body in fn.bodies:
            yield from self._accesses(fn, body, bounds)

    def _accesses(self, fn: Function, body: dict, bounds: list[int]):
        for n, parent in self._with_parents(body):
            k = n.get("kind")
            kids = _inner(n)
            if k == "ImplicitCastExpr" and n.get("castKind") == "LValueToRValue":
                yield from self._access(fn, kids[-1])
            elif k == "CompoundAssignOperator" or k == "BinaryOperator" and n["opcode"] == "=":
                yield from self._access(fn, kids[0])
            elif k == "UnaryOperator" and n["opcode"] in ("++", "--"):
                yield from self._access(fn, kids[0])
            elif k == "GCCAsmStmt":
                for c in kids:
                    if c.get("valueCategory") == "lvalue":
                        yield from self._access(fn, c)
            if fn.formed and self._forms(n, parent):
                found = fn.table(fn.value(n)) & fn.formed
                if found:
                    yield n, "value", found
            if bounds:
                yield from self._bounds(n, bounds, fn.stepped)

    def _access(self, fn: Function, n: dict):
        """A load or a store: its address, when it is in a table (a bit-field's record's)."""
        n = _paren(n)
        if n.get("kind") == "MemberExpr" and self.unit.decls.get(n.get("referencedMemberDecl", ""), {}).get("isBitfield"):
            base = _inner(n)[0]
            if n.get("isArrow"):
                found = fn.table(fn.address(n))
                if found:
                    yield _paren(base), "value", found
                return
            n = _paren(base)
        places = fn.address(n)
        found = fn.table(places)
        if found:
            yield n, "ea", found
        elif fn.rows and n.get("kind") == "ArraySubscriptExpr" and _strip(_inner(n)[0]).get("kind") == "ArraySubscriptExpr":
            at, size, many = self.rooms.rows
            if any(root is not None and at <= a < at + size * many for root, a, _ in places):
                yield n, "rowoff", set()

    @staticmethod
    def _forms(n: dict, parent: dict | None) -> bool:
        """Whether an expression is an address worked out here and used as a value: not one a member, an index, a
        load or a further sum is taken from, nor a variable's (mapped where it was formed) but for a call's."""
        if n.get("valueCategory") == "lvalue" or "valueCategory" not in n or parent is None:
            return False
        if n.get("kind") == "ParenExpr":
            return False
        up = parent.get("kind")
        if up in ("ParenExpr", "ImplicitCastExpr", "CStyleCastExpr", "MemberExpr", "ArraySubscriptExpr", "ConstantExpr"):
            return False
        if up == "UnaryOperator" or up == "BinaryOperator" and parent["opcode"] in ("+", "-", "*", "<<"):
            return False
        inner = _strip(n)
        if inner.get("kind") == "DeclRefExpr" and not any(
                c.get("castKind") == "ArrayToPointerDecay" for c in _casts(n)):
            return up == "CallExpr" and n is not _inner(parent)[0]
        return True

    def _bounds(self, n: dict, bounds: list[int], stepped: set[str]):
        """A comparison with 8 or 7, or a for loop's count down from there."""
        kids = _inner(n)
        if n.get("kind") == "BinaryOperator" and n["opcode"] in COMPARES:
            for a, b, under in ((kids[0], kids[1], (">", "<=")), (kids[1], kids[0], ("<", ">="))):
                a = _strip(a)
                if not self._counts(a) or int(a["value"], 0) not in bounds or _strip(b).get("kind") == "IntegerLiteral":
                    continue
                # A state or a button can be 7 or 8 as well: `x < 8` and `x > 7` ask for a slot, and what else
                # there is, of the variable of a loop alone.
                asks = n["opcode"] not in ("==", "!=") and (n["opcode"] in under) == (int(a["value"], 0) != PLAYERS - 1)
                if asks or (Function._variable(b) or {}).get("id") in stepped:
                    yield a, "bound", set()
        elif n.get("kind") == "ForStmt" and len(n["inner"]) == 5:
            start, _, test, step, _ = n["inner"]
            if test and test.get("opcode") in (">=", ">", "!=") and step and step.get("opcode") == "--":
                for x in Function._nodes(start or {}):
                    if x.get("kind") == "BinaryOperator" and x["opcode"] == "=" or x.get("kind") == "VarDecl" and x.get("init"):
                        first = _strip(_inner(x)[-1])
                        if self._counts(first) and int(first["value"], 0) in bounds:
                            yield first, "bound", set()


def _casts(n: dict):
    while n.get("kind") in CASTS and _inner(n):
        yield n
        n = _inner(n)[-1]
