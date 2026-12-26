# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""hostgen.json "retail_patches" in a function's C: the same new numbers written into the literals of
its C, so a function with C keeps it rather than being translated from the patched disc's code.

rac3-pal's tables/pal60.tsv changes about 2,800 functions' 50 Hz numbers into NTSC-U's 60 Hz ones:
a float a lui (and ori) loads ("float 0.02 -> 0.0166667"), an immediate of addiu, slti or sltiu
("150 -> 180"). The C those words were compiled from has the same numbers as literals. This finds,
for each function, which literals they are, and only where it can show that every word of the
function's code that holds such a number comes from one of those literals and is changed alike:

  - a float: every lui (and its ori) of the function's code that loads the number is changed to the
    same new number, and the C has at least as many float literals of it as the code has loads
    (the compiler may load it once for two), never as a double or worked out with another literal,
    and more only where no literal of the function is worked out with another;
  - an immediate: every addiu, slti, sltiu, daddiu, andi, ori and xori of the code that has it (but
    the stack's and an address's low half) is changed to the same new one, and at least as many
    literals of the C give it (`x = 150`, `x + 150`, `x < 150`, `x / 6`; `x <= 149` gives slti 150)
    as the code has; more only where no other literal next to it (149 to 151) is in a place whose
    word cannot be told (`p + 150`, `a[150]`);
  - every changed word of the function is one of these: a rewritten instruction ("x * 5 -> x"), a
    moved one or a lui's whole number leaves the function to its code, as before.

The answer is kept in a table (hostgen.json "retail_patches" "c", written with the disc by
`hostgen.py --patched-c-out`), so a build without the disc translates the same functions from C.
Where the same number is changed in some places of the C only, or is worked out into another
instruction, this cannot tell which literal is which. The original compiler can: literal_proof.py
changes one literal at a time, compiles the function and keeps the change that gives the patched
code word for word. Its rows name the literals ("#12>i27": the function's literal 12, as
literal_uses counts them, becomes 27; "#24>f3B32673A" a float's bits), and --patched-c-out keeps them
while their fingerprint holds.

Each row holds a fingerprint of the function's literals: a change to the C makes it stale, and the
build says so (as asm_interface.json's fingerprint does).
"""
from __future__ import annotations

import hashlib
import struct
from collections import Counter, defaultdict
from pathlib import Path

LUI, ORI, ADDIU, SLTI, SLTIU, ANDI, XORI, DADDIU = 0x0F, 0x0D, 0x09, 0x0A, 0x0B, 0x0C, 0x0E, 0x19
IMMEDIATE_OPS = {ADDIU: True, SLTI: True, SLTIU: True, DADDIU: True, ANDI: False, ORI: False, XORI: False}
SP = 29
WRAPPERS = ("ParenExpr", "ImplicitCastExpr", "CStyleCastExpr")
# what a comparison with the literal on the right adds to it: `x <= 149` is slti 150
RELATIONS = {"<": 0, ">=": 0, "<=": 1, ">": 1}
FLIPPED = {"<": ">", ">": "<", "<=": ">=", ">=": "<="}


def _inner(n: dict) -> list:
    return n.get("inner", [])


def _type(n: dict) -> str:
    t = n.get("type") or {}
    return (t.get("desugaredQualType") or t.get("qualType") or "").strip()


def _is_float(t: str) -> bool:
    return t == "float" or t.startswith("const float") or t == "volatile float"


def _is_double(t: str) -> bool:
    return "double" in t


def _is_pointer(t: str) -> bool:
    return "*" in t or "[" in t


def float_bits(value: float) -> int:
    return struct.unpack("<I", struct.pack("<f", value))[0]


def bits_float(bits: int) -> float:
    return struct.unpack("<f", struct.pack("<I", bits))[0]


def _strip(n: dict) -> dict:
    while n.get("kind") in WRAPPERS + ("UnaryOperator",) and _inner(n) and (
            n.get("kind") != "UnaryOperator" or n.get("opcode") in "-+"):
        n = _inner(n)[0]
    return n


def _is_constant(n: dict) -> bool:
    return _strip(n).get("kind") in ("IntegerLiteral", "FloatingLiteral", "CharacterLiteral")


def literal_uses(body: dict) -> list[dict]:
    """Every number literal of a function's body, in the AST's order, with what the code makes of it:
    "kind" float (a float's value, "bits"), int (an integer, "value", and "imm", the immediate its
    instruction has, or None where that cannot be told) or double; "sign" -1 under a unary minus;
    "folded" where the compiler works it out with another literal. "node" is the literal's node."""
    out: list[dict] = []

    def visit(n: dict, parents: list[dict]) -> None:
        kind = n.get("kind")
        if kind in ("IntegerLiteral", "FloatingLiteral"):
            out.append(_use(n, parents))
        parents.append(n)
        for c in _inner(n):
            if isinstance(c, dict):
                visit(c, parents)
        parents.pop()

    visit(body, [])
    return out


def _use(n: dict, parents: list[dict]) -> dict:
    sign, top, k = 1, n, len(parents) - 1
    # a number made a float and then an integer again is worked out by the compiler: not told
    real = _is_float(_type(n)) or _is_double(_type(n))
    truncated = False
    while k >= 0:
        p = parents[k]
        pk = p.get("kind")
        if pk in WRAPPERS:
            t = _type(p)
            if _is_float(t) or _is_double(t):
                real = True
            elif real:
                truncated = True
        elif pk == "UnaryOperator" and p.get("opcode") in ("-", "+"):
            sign = -sign if p.get("opcode") == "-" else sign
        else:
            break
        top, k = p, k - 1
    use_node = parents[k] if k >= 0 else None
    final = _type(top)
    raw = n.get("value", "0")
    out = {"node": n, "sign": sign, "folded": False, "imm": None}
    if n["kind"] == "FloatingLiteral":
        value = float(raw)
    else:
        value = int(raw, 0)
    if _is_float(final) and not truncated:
        # a float the code loads: lui (and ori) of its bits
        out.update(kind="float", bits=float_bits(sign * float(value)), integral=n["kind"] == "IntegerLiteral")
        out["folded"] = _folded(use_node, top)
        return out
    if real:
        # a double, or a number that went through a float and back: not told
        out.update(kind="double", bits=float_bits(sign * float(value)) if abs(value) < 3e38 else 0)
        return out
    out.update(kind="int", value=value, effective=sign * value)
    out["imm"] = _immediate(use_node, top, sign * value, final)
    if (out["imm"] is None and use_node is not None and use_node.get("opcode") in ("*", "*=")
            and not _is_pointer(final) and not any(_is_constant(c) for c in _inner(use_node) if c is not top)):
        # `x * 5`: shifts and adds, or li 5 for mult; no other immediate
        out["maybe"] = [sign * value]
    # -1 where the immediate goes down as the literal goes up (`x - 150`: addiu -150)
    minus = use_node is not None and (use_node.get("kind"), use_node.get("opcode")) in (
        ("BinaryOperator", "-"), ("CompoundAssignOperator", "-="))
    out["slope"] = -1 if out["imm"] is not None and minus else 1
    return out


def _folded(use: dict | None, top: dict) -> bool:
    """Whether the compiler works the number out with another literal (`0.02f * 2.0f`)."""
    if use is None or use.get("kind") not in ("BinaryOperator", "CompoundAssignOperator"):
        return False
    if use.get("kind") == "CompoundAssignOperator":
        return False
    others = [c for c in _inner(use) if c is not top]
    return use.get("opcode") in ("+", "-", "*", "/") and any(_is_constant(o) for o in others)


def _immediate(use: dict | None, top: dict, value: int, final: str) -> int | None:
    """The immediate the instruction of an integer literal has, where the C says it: `x = 150`, a
    call's argument, `x + 150`, `x - 150` (-150), `x < 150`, `x <= 149` (150). None otherwise."""
    if use is None or _is_pointer(final):
        return None
    kind, op = use.get("kind"), use.get("opcode")
    inner = _inner(use)
    imm = None
    if kind == "BinaryOperator":
        if _is_pointer(_type(use)) or any(_is_pointer(_type(c)) for c in inner):
            return None
        others = [c for c in inner if c is not top]
        if len(inner) != 2 or len(others) != 1 or _is_constant(others[0]):
            return None
        right = inner[1] is top
        if op == "+":
            imm = value
        elif op == "-" and right:
            imm = -value
        elif op in ("==", "!="):
            imm = value
        elif op in ("/", "%") and right and value > 0 and value & (value - 1):
            # the divisor in a register for div: li (a power of two is a shift)
            imm = value
        elif op in ("&", "|", "^") and 0 <= value <= 0xFFFF:
            # andi, ori, xori: an immediate of 16 bits without a sign
            return value if value <= 0x7FFF else None
        elif op in RELATIONS:
            imm = value + RELATIONS[op if right else FLIPPED[op]]
        elif op == "=" and right:
            imm = value
    elif kind == "CompoundAssignOperator":
        if _is_pointer(_type(use)) or inner[1] is not top:
            return None
        imm = value if op == "+=" else -value if op == "-=" else None
        if op in ("/=", "%=") and value > 0 and value & (value - 1):
            imm = value
    elif kind in ("VarDecl", "ReturnStmt"):
        imm = value
    elif kind == "CallExpr":
        imm = value if inner and inner[0] is not top else None
    elif kind == "ConditionalOperator":
        imm = value if inner and inner[0] is not top else None
    if imm is None or not -0x8000 <= imm <= 0x7FFF:
        return None
    return imm


def fingerprint(uses: list[dict]) -> str:
    """The function's literals as this reads them: a row of the table is for this C only."""
    text = ";".join(f"{u['kind']}:{u.get('bits', u.get('value'))}:{u['sign']}:{u['imm']}:{int(u['folded'])}"
                    for u in uses)
    return hashlib.sha256(text.encode()).hexdigest()[:16]


def serial(uses: list[dict]) -> list[dict]:
    """USES without their nodes, to hand from a worker."""
    return [{k: v for k, v in u.items() if k != "node"} for u in uses]


# The function's code


def _rt(w: int) -> int:
    return (w >> 16) & 31


def _rs(w: int) -> int:
    return (w >> 21) & 31


def _sets(w: int) -> int | None:
    """The general register an instruction sets, roughly: enough to end a lui's reach."""
    op = w >> 26
    if op in (0x00, 0x1C):
        return (w >> 11) & 31 or None
    if op == 0x03:
        return 31
    if op in (0x10, 0x11, 0x12):
        return _rt(w) if _rs(w) in (0, 1, 2) else None
    if op in (0x01, 0x02, 0x04, 0x05, 0x06, 0x07, 0x14, 0x15, 0x16, 0x17, 0x28, 0x29, 0x2A, 0x2B, 0x2C,
              0x2D, 0x2E, 0x2F, 0x1F, 0x31, 0x35, 0x36, 0x39, 0x3D, 0x3E, 0x3F):
        return None
    return _rt(w)


def constants(words: list[int]) -> tuple[list[tuple[int, int | None, int]], list[tuple[int, int, int]], set[int]]:
    """A function's numbers: (lui's index, its ori's index or None, the 32 bits) for every lui, and
    (index, opcode, immediate) for the arithmetic with an immediate. The third: the indexes of the
    low halves of addresses (addiu after a lui) and the ori of a lui, which are no numbers of their own."""
    pairs, imms, halves = [], [], set()
    for i, w in enumerate(words):
        op = w >> 26
        if op == LUI:
            r, ori = _rt(w), None
            for j in range(i + 1, min(i + 9, len(words))):
                v = words[j]
                if v >> 26 == ORI and _rs(v) == r and _rt(v) == r:
                    ori = j
                    break
                if v >> 26 in (ADDIU, DADDIU) and _rs(v) == r:
                    halves.add(j)
                    break
                if _sets(v) == r:
                    break
            if ori is not None:
                halves.add(ori)
            pairs.append((i, ori, ((w & 0xFFFF) << 16) | (words[ori] & 0xFFFF if ori is not None else 0)))
    for i, w in enumerate(words):
        op = w >> 26
        if op in IMMEDIATE_OPS and i not in halves and SP not in (_rs(w), _rt(w)):
            imm = w & 0xFFFF
            if IMMEDIATE_OPS[op] and imm & 0x8000:
                imm -= 0x10000
            imms.append((i, op, imm))
    return pairs, imms, halves


def decide(uses: list[dict], before: list[int], after: list[int]) -> tuple[dict | None, str]:
    """The literals to change for one place of a function: ({"f": {old bits: new bits}, "i": {old
    immediate: new}}, "") or (None, why not). BEFORE is the disc's code, AFTER with the table's
    words in."""
    changed = {i for i, (a, b) in enumerate(zip(before, after)) if a != b}
    if not changed:
        return {"f": {}, "i": {}}, ""
    if len(before) != len(after):
        return None, "code of another length"
    for i in changed:
        if before[i] >> 26 != after[i] >> 26 or (before[i] & 0xFFFF0000) != (after[i] & 0xFFFF0000):
            return None, f"the word at +{i * 4:X} is another instruction"
    pairs_b, imms_b, halves = constants(before)
    pairs_a, imms_a, _ = constants(after)
    covered: set[int] = set()
    floats: dict[int, set[int]] = defaultdict(set)
    float_count: Counter = Counter()
    for (i, j, old), (_, _, new) in zip(pairs_b, pairs_a):
        floats[old].add(new)
        float_count[old] += 1
        if old != new:
            covered |= {i} | ({j} if j is not None else set())
    ints: dict[int, set[int]] = defaultdict(set)
    int_count: Counter = Counter()
    for (i, op, old), (_, _, new) in zip(imms_b, imms_a):
        ints[old].add(new)
        int_count[old] += 1
        if old != new:
            covered.add(i)
    if changed - covered:
        k = min(changed - covered)
        return None, f"the word at +{k * 4:X} is no number this reads"
    fmap = {old: next(iter(news)) for old, news in floats.items() if news != {old}}
    imap = {old: next(iter(news)) for old, news in ints.items() if news != {old}}
    for old, news in floats.items():
        if len(news) > 1:
            return None, f"float {bits_float(old):g} changed in some places only"
    for old, news in ints.items():
        if len(news) > 1:
            return None, f"{old} changed in some places only"
    c_floats = Counter(u["bits"] for u in uses if u["kind"] == "float")
    folding = any(u["kind"] == "float" and u["folded"] for u in uses)
    for old, new in fmap.items():
        # The compiler may load a number once for two of its literals (fewer loads than literals),
        # but no load may come from elsewhere: a number worked out from others, or a function's
        # inlined into this one (more loads than literals).
        if c_floats[old] < float_count[old] or c_floats[old] > float_count[old] and folding:
            return None, (f"float {bits_float(old):g}: the code loads it {float_count[old]} times, "
                          f"the C has it {c_floats[old]} times")
        if (bits_float(new) < 0) != (bits_float(old) < 0):
            return None, f"float {bits_float(old):g} changes sign"
        for u in uses:
            if u.get("bits") == old and (u["kind"] != "float" or u["folded"]):
                return None, f"float {bits_float(old):g} is also a double or worked out with another number"
            if u["kind"] == "float" and u["bits"] == old and u.get("integral") and bits_float(new) != int(bits_float(new)):
                return None, f"float {bits_float(old):g} is a whole number in the C, {bits_float(new):g} is not"
    c_ints = Counter(u["imm"] for u in uses if u["kind"] == "int" and u["imm"] is not None)
    for old, new in imap.items():
        if c_ints[old] < int_count[old]:
            return None, f"{old}: the code has it {int_count[old]} times, the C gives it {c_ints[old]} times"
        if c_ints[old] == int_count[old]:
            # each literal that gives it is one of the code's: another literal next to it (`p + 150`,
            # `x * 151`) did not become one of them
            continue
        # Fewer in the code than in the C (one register for two literals): only where no other
        # literal next to it could have given one of them.
        for u in uses:
            if u["kind"] != "int" or abs(u["value"]) not in (abs(old) - 1, abs(old), abs(old) + 1):
                continue
            if u["imm"] is None and old in u.get("maybe", (old,)):
                return None, f"the literal {u['value']} is in a place whose word this cannot tell"
            if u["imm"] is not None and u["imm"] != old and c_ints[u["imm"]] != int_count[u["imm"]]:
                return None, f"the literal {u['value']} (immediate {u['imm']}) is not where the code has it"
    for u in uses:
        if u["kind"] == "int" and u["imm"] in imap and _new_int(u, imap[u["imm"]]) is None:
            return None, f"{u['imm']} -> {imap[u['imm']]} changes the literal's sign"
    return {"f": fmap, "i": imap}, ""


def _new_int(use: dict, new_imm: int) -> int | None:
    """The literal that gives NEW_IMM where USE gave its immediate: the same step from it."""
    value = use["value"] + use["sign"] * use.get("slope", 1) * (new_imm - use["imm"])
    return value if value >= 0 else None


def _float_text(bits: int) -> str:
    return repr(bits_float(bits))


def apply(uses: list[dict], change: dict) -> int:
    """Writes the new numbers into the literals' nodes. The count of literals changed."""
    n = 0
    for k, (kind, new) in change.get("n", {}).items():
        node = uses[k]["node"]
        if kind == "i":
            node["value"] = str(new)
        else:
            if node["kind"] == "IntegerLiteral" and bits_float(new) != int(bits_float(new)):
                # `x = 1` whose new number is a fraction: a float literal in its place
                node.update(kind="FloatingLiteral", type={"qualType": "float"})
            node["value"] = str(int(bits_float(new))) if node["kind"] == "IntegerLiteral" else _float_text(new)
        n += 1
    for u in uses:
        node = u["node"]
        if u["kind"] == "float" and u["bits"] in change["f"]:
            value = abs(bits_float(change["f"][u["bits"]]))
            node["value"] = str(int(value)) if node["kind"] == "IntegerLiteral" else _float_text(float_bits(value))
            n += 1
        elif u["kind"] == "int" and u["imm"] is not None and u["imm"] in change["i"]:
            node["value"] = str(_new_int(u, change["i"][u["imm"]]))
            n += 1
    return n


# The table


def format_change(change: dict) -> str:
    items = [f"f{old:08X}>{new:08X}" for old, new in sorted(change["f"].items())]
    items += [f"i{old}>{new}" for old, new in sorted(change["i"].items())]
    items += [f"#{k}>{kind}{new if kind == 'i' else f'{new:08X}'}" for k, (kind, new) in sorted(change.get("n", {}).items())]
    return " ".join(items)


def parse_change(text: str) -> dict:
    change = {"f": {}, "i": {}}
    for item in text.split():
        old, new = item[1:].split(">")
        if item[0] == "#":
            change.setdefault("n", {})[int(old)] = (new[0], int(new[1:]) if new[0] == "i" else int(new[1:], 16))
            continue
        if item[0] == "f":
            change["f"][int(old, 16)] = int(new, 16)
        else:
            change["i"][int(old)] = int(new)
    return change


HEADER = ("# Functions whose retail_patches words hostgen writes into their C's literals instead of\n"
          "# translating them from the patched code (patched_c.py; written by hostgen.py --patched-c-out\n"
          "# with the disc, never by hand): function, fingerprint of its literals, the numbers changed\n"
          "# (f: a float's bits, i: an immediate; the code's old > new; #: the literal of that number in\n"
          "# the function, proved by literal_proof.py with the original compiler).\n")


def write(path: Path, rows: dict[str, tuple[str, dict]]) -> None:
    lines = [f"{name}\t{fp}\t{format_change(change)}" for name, (fp, change) in sorted(rows.items())]
    path.write_text(HEADER + "\n".join(lines) + "\n", newline="\n")


def read(path: Path) -> dict[str, tuple[str, dict]]:
    out = {}
    if not path.is_file():
        return out
    for line in path.read_text().splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        name, fp, *rest = line.split("\t")
        out[name] = (fp, parse_change(rest[0] if rest else ""))
    return out
