# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""One translation unit of the decompilation, written again as host C.

The input is Clang's AST of the console's C (clangast.py); the output is C
that keeps the game's memory in game memory (port/runtime/include/openrac/
guest.h):

- a pointer is a gaddr, the game's 32-bit address; pointer arithmetic is
  scaled by the pointee's size, which is the console's size because every
  record keeps its layout (pointers inside it are 4-byte gaddrs too);
- a global is the object at its retail address: GREF(T, 0x0013E650u);
- *p, p->f and p[i] read and write game memory through G();
- a local whose address is taken, and every local array, struct or union,
  lives in a frame on the game stack (GFRAME), because the game passes its
  address around; other locals stay host locals;
- a direct call goes to the callee's definition, its arguments matched to
  the definition's parameters the way the EE passes them (integers and
  floats in separate registers); a call through a pointer goes through
  GFN, the table of functions by code address;
- string literals are copied into game memory once (GSTR);
- in the functions hostgen.json "ps2_float" names, and in the static
  helpers of a candidate written for one, float + - * /, sqrtf, the
  comparisons, a float's truth and the conversions between int and float
  are the EE FPU's own arithmetic, computed in software (openrac/ps2float.h:
  results cut, no infinities, NaNs or denormals), where the host's
  arithmetic gives a result the game tells apart.

What cannot be written that way (inline assembly other than the three
quadword helpers, a few rare constructs) makes the function a stub that
says so at run time, and the report lists why.

Not run on its own: hostgen.py lowers each C file with it.
"""

from __future__ import annotations

import hashlib
import re
import struct

from dataclasses import dataclass, field
from typing import NamedTuple

from translator.csource import ctype
from translator.csource import patched_c
from translator.csource import wide_c
from translator.links import addresses, binder
from translator.catalogue.program import level_unit as program_level_unit  # noqa: E402
from translator.catalogue.program import BUILTINS, IN_REGISTER, RESULT, SDA_VIEW, UNIT_LEVEL, Program, call_copy as program_call_copy, call_copy_expr, canon, cname, foreign_level, has_body, is_varying, prototype, record_sizes, register_of, symbol_of

VA_NAMES = {"va_list", "__builtin_va_list", "__gnuc_va_list"}
# The EE's float operations in software (openrac/ps2float.h), by C operator: the functions
# hostgen.json "ps2_float" names (Unit._ps2).
PS2_ARITH = {"+": "openrac_ps2_add", "-": "openrac_ps2_sub", "*": "openrac_ps2_mul", "/": "openrac_ps2_div"}
FLOAT_LITERAL = re.compile(r"\(*(-?\d[\d.]*(?:[eE][+-]?\d+)?)f\)*")


# A record is no bigger than the register it is in: what record_sizes says is only the least.
_IN_ITS_REGISTER = "_Static_assert(sizeof {} <= sizeof {}, \"a record that the EE has in no register\");"


def folded_float(op: str, x: str, y: str) -> str | None:
    """The literal of a float operator between two literals, as the game's compiler wrote it into the code: worked
    out when it compiled, to the nearest float (1.0f / 60.0f is 0x3C888889), where the EE's own divide cuts
    (0x3C888888). None: not two literals, or no ordinary number (the EE's arithmetic says what it is)."""
    a, b = (FLOAT_LITERAL.fullmatch(text) for text in (x, y))

    if a is None or b is None or (op == "/" and float(b[1]) == 0):
        return None

    m, n = (struct.unpack("<f", struct.pack("<f", float(v[1])))[0] for v in (a, b))
    # A double holds the exact sum, difference or product of two floats, and a quotient near enough.
    value = {"+": m + n, "-": m - n, "*": m * n}[op] if op != "/" else m / n

    if value == 0 or not 2.0**-126 <= abs(value) < 2.0**127:
        return None

    text = f"{struct.unpack('<f', struct.pack('<f', value))[0]:.9g}"
    return f"({text if any(ch in text for ch in '.e') else text + '.0'}f)"
HW_RANGES = [(0x10000000, 0x12002000)]  # EE registers, VU memory, GS registers
# Level programs' addresses (rac1: 0x15F000 up, with their data): what a shared level function's
# globals are relocated in (_shared_level).
LEVEL_RELOCATE = (0x0015F000, 0x00400000)
# A level function's name, with its level: rac1/pal's func_L05_..., the NTSC decomp's FUN_L05_....
LEVEL_NAME = re.compile(r"(?:func|FUN)_L(\d\d)_")
# A function name with a suffix after its address: a per-caller alias of that function (rac3).
CALLER_ALIAS = re.compile(r"(func_[0-9A-Fa-f]{8})_\w+$")
# A per-caller alias of a level function (rac3's func_L01_0047C518_0059A4A8 in func_L39_0059A4A8).
LEVEL_CALLER_ALIAS = re.compile(r"((?:func|FUN)_L\d\d_[0-9A-Fa-f]{8})_[0-9A-Fa-f]{8}")
# The start of a unit problem that stops the build (hostgen.py): a six-digit name its level lacks.
LEVEL_SHORT_MISS = "level_short_names: "
# A row of hostgen.json "jump_tables" whose labels the function no longer has: an error of the run.
STALE_JUMP_TABLE = "jump_tables "
# The start of a unit problem that stops the build (hostgen.py): a function or global of a level the
# executable does not load (hostgen.json "place_levels").
OTHER_LEVEL = "place_levels: "
# A call_copies row with an executable target: the executable's call, else the level copy's.
_EXE_OR_COPY = "(openrac_guest_overlay() == OPENRAC_OVERLAY_EXE ? "
# The level a C file is named for, a file of one function too (src/us/levels/func_L08_0039CDC8.c).
FILE_LEVEL = re.compile(r"(?:^|[/_])L(\d\d)_")
# A name a level's build derived for the datum a function of it reaches (ref_L02_00385E18_00).
DERIVED_REF = re.compile(r"ref_L(\d\d)_[0-9A-Fa-f]{8}_\d+")
# A datum's name with a word after its number (D_001A7390_sda): the same datum; a number after it
# (D_L00_001B1B00_1) is one of the build's own, a datum of its own.
GLOBAL_VIEW = re.compile(r"^(D_(?:L\d\d_)?[0-9A-Fa-f]{8})_[A-Za-z_]\w*$")
# An asm statement that calls through a register with a0 set, skipping the call when the target is
# null (Unit._asm_call): `beq %1,$0,1f; move $4,%2; jal $31,%1; 1:`, or `beqz`, `jalr`, `$a0`, `$ra`.
_ASM_SEP = r"\s*(?:\n|;)\s*"
_ASM_CALL = re.compile(
    r"\s*(?:beqz\s+%(?P<guard>\d+)\s*,\s*1f" + _ASM_SEP
    + r"|beq\s+%(?P<guard2>\d+)\s*,\s*\$(?:0|zero)\s*,\s*1f" + _ASM_SEP + r")?"
    + r"move\s+\$(?:4|a0)\s*,\s*%(?P<arg>\d+)" + _ASM_SEP
    + r"jalr?\s+(?:\$(?:31|ra)\s*,\s*)?%(?P<target>\d+)\s*"
    + r"(?:(?:\n|;)\s*1:\s*)?")
# The stores and moves Unit._asm_scalar writes as C: `sb $5, 0x74($4)`, `swc1 $12, 0x70($4)`,
# `sq $0, 0x0(%0)`; `daddu %0, %1, $0`, `move %0, %1`.
_ASM_STORE = re.compile(r"(sb|sh|sw|sq|swc1)\s+(\$\w+|%\d+)\s*,\s*(-?(?:0x[0-9A-Fa-f]+|\d+))?\s*\(\s*(\$\w+|%\d+)\s*\)")
_ASM_LOAD_IMMEDIATE = re.compile(r"li\s+%(\d+)\s*,\s*(-?(?:0[xX][0-9A-Fa-f]+|\d+))")
_ASM_MOVE = re.compile(r"(?:daddu|addu|or)\s+%(\d+)\s*,\s*%(\d+)\s*,\s*\$(?:0|zero)|move\s+%(\d+)\s*,\s*%(\d+)")
_ASM_STORED = {"sb": "uint8_t", "sh": "uint16_t", "sw": "uint32_t", "swc1": "float"}


# Type names the host's standard headers (included by guest.h) define.
HOST_TYPES = {
    "size_t", "ssize_t", "ptrdiff_t", "wchar_t", "max_align_t", "off_t", "time_t", "FILE",
    "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t",
    "intptr_t", "uintptr_t", "intmax_t", "uintmax_t",
}

# The call hostgen puts where Clang could not read inline assembly (clangast.py).
HOSTGEN_ASM = "openrac_hostgen_asm"
# An argument a call to a K&R function leaves out (clangast.py fixes such a call with it).
HOSTGEN_UNSET = "openrac_hostgen_unset"

# C library maths functions on plain values, called by the host's name when
# the game uses them without defining them.
ARG_SLOTS = 8  # the EE's integer argument registers, $a0-$t3

HOST_MATH = {
    "fabsf", "fabs", "sqrtf", "sqrt", "sinf", "sin", "cosf", "cos", "tanf", "tan", "asinf", "asin",
    "acosf", "acos", "atanf", "atan", "atan2f", "atan2", "floorf", "floor", "ceilf", "ceil", "powf",
    "pow", "fmodf", "fmod", "expf", "exp", "logf", "log", "abs", "labs",
}



def _spr_register(addr: str) -> int | None:
    """The address of a scratchpad DMA channel's register (0x1000D000 to 0x1000D4FF) that C names
    as a constant (`*(volatile u32 *)0x1000D400`), or None."""
    m = re.fullmatch(r"[\s()]*(?:\((?:gaddr|uint32_t|openrac_u32|unsigned int|int)\)\s*)*\(?\s*(0[xX][0-9a-fA-F]+|\d+)[uUlL]*\s*\)?[\s)]*", addr)
    if m is None:
        return None
    v = int(m.group(1), 0) & 0xFFFFFFFF
    return v if 0x1000D000 <= v < 0x1000D100 or 0x1000D400 <= v < 0x1000D500 else None


class Reached(NamedTuple):
    """What a call of a function reaches (Lowerer._link)."""
    name: str | None = None            # the function to call by name, or None
    address: str = ""                  # else the C of the address
    function: str | None = None        # and the function there, when it is one in all programs
    link: binder.Link | None = None


class Unsupported(Exception):
    """A construct this translator does not write; the function becomes a stub."""


@dataclass(frozen=True)
class ByRef:
    """A frame slot for a copy of a record passed by its address (Unit._record_copy_slot)."""
    record: ctype.Type


@dataclass
class LV:
    """An lvalue: in game memory (addr) or a host variable (text only)."""

    text: str
    addr: str | None = None
    rec: str | None = None       # for an object: its record type, as host C


@dataclass
class FnReport:
    """What hostgen did with one function: translated or stubbed, and why."""
    name: str
    status: str                  # "translated", "stub"
    reason: str = ""
    passthrough: list = field(default_factory=list)  # arguments passed through from the caller's registers
    zero_args: list = field(default_factory=list)  # calls short of arguments the caller had none for
    # Computed gotos through a table hostgen.json "jump_tables" does not name yet (jumptables.py reads them):
    # {"table", "labels": [[label, what follows it first], ...]} in the function's source order.
    computed_gotos: list = field(default_factory=list)
    hw: int = 0                  # accesses to hardware register addresses
    # Literal addresses cast to pointers (`*(s32 *)0x1610A8`) and what each became: "0x... -> C".
    literals: list = field(default_factory=list)
    calls: set = field(default_factory=set)  # functions it calls or takes the address of
    # Direct calls whose call site disagrees with the callee's definition (arity, kinds, result):
    # "callee: what differs", for port/trespasser/translator/checks/priority.py.
    mismatches: list = field(default_factory=list)
    # Callees of calls whose result it reads from a register the callee does not set (a void, or a
    # result of the other kind), which the translation takes as 0 (result_guard).
    zeroed_results: set = field(default_factory=set)
    fallen: bool = False         # ends without a return and gives its last call's result ("fallen_results")
    # Instructions of its asm statements that the host does not run (asm_stmt): what they compute is
    # missing from the translation.
    asm_skipped: list = field(default_factory=list)
    # Why a native inline-assembly translation was refused, alongside the skipped mnemonics.
    asm_unsupported: list[str] = field(default_factory=list)


@dataclass
class UnitReport:
    """What hostgen did with one C file: its functions, its problems and the fixes made to it."""
    unit: str
    functions: list[FnReport] = field(default_factory=list)
    problems: list[str] = field(default_factory=list)
    fixes: list[str] = field(default_factory=list)
    # hostgen.py --patched-c-out: the literals of its functions the table's words change, read
    # (patched_c.py): name -> (fingerprint, literals).
    patched_c_uses: dict = field(default_factory=dict)
    # asm.wide's edits in its functions' C, and why a function has none (wide_c.py).
    wide: dict = field(default_factory=dict)
    wide_left: dict = field(default_factory=dict)


@dataclass
class _Fn:
    """The function being translated."""

    name: str
    sig: ctype.Func
    params: list
    memory: dict = field(default_factory=dict)       # decl id -> frame field
    statics: dict = field(default_factory=dict)      # decl id -> static address variable
    vla: dict = field(default_factory=dict)          # decl id -> guest address of a variable-length array
    host: dict = field(default_factory=dict)         # decl id -> host name
    frame: list = field(default_factory=list)        # (field, type)
    report: FnReport | None = None
    tail_id: str | None = None                       # the last statement, a call whose result is returned
    void_call: str | None = None                     # the last direct call to a function without a result
    fallen_id: str | None = None                     # the call a closing `if` tests, whose result is returned
    labels: dict = field(default_factory=dict)       # label decl id -> name
    label_arrays: dict = field(default_factory=dict)  # decl id of a local array of &&labels -> label names
    int_params: list = field(default_factory=list)   # host names, in register order
    record_params: set = field(default_factory=set)  # host names of parameters passed as records
    float_params: list = field(default_factory=list)
    wide: set = field(default_factory=set)           # locals kept 64-bit (returns_64)
    wide_params: set = field(default_factory=set)    # parameters only passed on to 64-bit ones (widen_forwarded)
    wide_result: bool = False                        # returns a "returns_64" call's result whole (widen_returns)
    sibling_named: set = field(default_factory=set)  # folded functions the body also names by another place's name
    # A static helper's copy for one call site (Unit._inline_copy): the function whose code its calls
    # sit in, as the console's compiler inlined it there.
    home: str | None = None
    static: bool = False                             # a static definition (Unit._ps2)
    arg_area: str | None = None                      # the frame field holding the EE's argument save area
    named_functions: set | None = None               # Unit._named_functions
    link_calls: dict = field(default_factory=dict)   # function -> how many calls of it were written (Unit._link)
    spr_used: set | None = None                      # the scratchpad DMA channels whose registers it writes (_spr_store)

    @property
    def code(self) -> str:
        """The function whose code this body is in the retail program: its own, or for an inline helper's
        copy the caller's (its address, size, level and copies)."""
        return self.home or self.name


def _inner(n: dict) -> list:
    return n.get("inner", [])


def _does_something(n: dict) -> bool:
    """An expression with an effect of its own: a call, an assignment, an increment."""
    k = n.get("kind")
    if (k in ("CallExpr", "CompoundAssignOperator") or (k == "BinaryOperator" and n.get("opcode") == "=")
            or (k == "UnaryOperator" and n.get("opcode") in ("++", "--"))):
        return True
    return any(isinstance(c, dict) and _does_something(c) for c in _inner(n))


def _strip_parens(n: dict) -> dict:
    while n.get("kind") == "ParenExpr":
        n = _inner(n)[0]
    return n


def _fallen_call(body: dict) -> tuple[dict | None, bool]:
    """The call whose result is in the EE's result register where BODY, of a function with a result, ends without
    a return: its last statement (True), or the call that its last statement, an `if` whose one branch returns,
    tests against zero (False). (None, False) where the body ends otherwise."""
    last = next((s for s in reversed(_inner(body)) if s.get("kind") not in (None, "NullStmt")), {})
    call = _strip_casts(last)
    if call.get("kind") == "CallExpr":
        return call, True
    if last.get("kind") != "IfStmt" or last.get("hasElse") or last.get("hasInit") or last.get("hasVar"):
        return None, False
    cond, then = _inner(last)[:2]
    while then.get("kind") == "CompoundStmt" and _inner(then):
        then = _inner(then)[-1]
    if then.get("kind") != "ReturnStmt":
        return None, False
    cond = _strip_casts(cond)
    if cond.get("kind") == "UnaryOperator" and cond.get("opcode") == "!":
        cond = _strip_casts(_inner(cond)[0])
    elif cond.get("kind") == "BinaryOperator" and cond.get("opcode") in ("==", "!="):
        cond, zero = (_strip_casts(k) for k in _inner(cond))
        if zero.get("kind") != "IntegerLiteral" or zero.get("value") != "0":
            return None, False
    return (cond, False) if cond.get("kind") == "CallExpr" else (None, False)


def _strip_casts(n: dict) -> dict:
    """N without the parentheses and casts around it."""
    while n.get("kind") in ("ParenExpr", "ImplicitCastExpr", "CStyleCastExpr"):
        kids = _inner(n)
        if not kids:
            break
        n = kids[0]
    return n


def _in(address: int, rng) -> bool:
    return bool(rng) and rng[0] <= address < rng[1]


def _constant(n: dict) -> int | None:
    """The value of an integer constant expression of literals (`0x1610A8`, `(u32)0x160F00 + 8`), or
    None."""
    n = _strip_parens(n)
    k = n.get("kind")
    if k == "IntegerLiteral":
        try:
            return int(n["value"], 0)
        except ValueError:
            return None
    if k == "ConstantExpr" or (k in ("ImplicitCastExpr", "CStyleCastExpr")
                               and n.get("castKind") in ("IntegralCast", "NoOp")):
        return _constant(_inner(n)[0])
    if k == "BinaryOperator" and n.get("opcode") in ("+", "-", "|"):
        a, b = (_constant(c) for c in _inner(n)[:2])
        if a is None or b is None:
            return None
        return a + b if n["opcode"] == "+" else a - b if n["opcode"] == "-" else a | b
    return None


def hexaddr(a: int) -> str:
    """An address as a C unsigned hexadecimal literal of eight digits."""
    return f"0x{a:08X}u"


def _offset(d: int) -> str:
    """ + D or - |D|, for an address written as another one and the distance to it."""
    return f" + {hexaddr(d)}" if d >= 0 else f" - {hexaddr(-d)}"


class Unit:
    """Lowers one C file's AST to the port's C."""
    def __init__(self, program: Program, unit: str, ast: dict, report: UnitReport):
        self.program = program
        self.unit = unit
        self._least_sizes = None  # record_sizes, when a call asks (_records_as_defined)
        self._ps2_statics_cache: set[str] | None = None  # _ps2_statics
        self.ast = ast
        self.report = report
        self.decls: dict[str, dict] = {}
        self.tag_of: dict[str, str] = {}          # anonymous record/enum id -> typedef name
        self.typedefs: dict[str, ctype.Type] = {}  # sugared
        self.fn: _Fn | None = None
        self.local_names: dict[str, str] = {}
        self.emitted_tags: set[str] = set()  # the unnamed records written so far
        self.enum_consts: dict[str, str | None] = {}  # enumerators written so far -> value text
        self.const_names: dict[str, str] = {}  # a function's enumerators renamed apart from another's
        # Type names that are also a function's name (a names.h macro used as a
        # typedef name): renamed in this unit, since the port declares the function.
        self.type_renames: dict[str, str] = {}
        # Static helpers inlined per call site (_inline_copy): the copies written so far, their count
        # per caller, the helpers being copied (a helper that calls itself is called as it is).
        self.inline_copies: list[tuple[str, str]] = []
        self.families: dict[str, set[str]] | None = None                     # _places_of
        self.family_places: dict[str, frozenset[tuple[int, int]]] = {}
        self._inline_count: dict[str, int] = {}
        self._inlining: set[str] = set()
        # The call an expression statement makes, whose result nothing reads (result_guard), and
        # for each call being lowered, whether it is that one.
        self._discarded_id = None
        self._discarded_calls: list[bool] = []
        self._helpers: dict[str, dict] | None = None
        # asm.wide's edits of this unit's functions (wide_c.py), by the expression's node; emit sets them.
        self.wide_at: dict[int, list[tuple]] = {}
        self.wide_left: dict[str, str] = {}
        self.wide_calls: set[str] = set()
        self._index(ast)
        for name in list(self.typedefs):
            if name in HOST_TYPES:
                # The game's own size_t or uint32_t: the host's headers define those.
                self.type_renames[name] = f"openrac_game_{name}"
                continue
            if name.startswith("func_") or name in program.functions:
                self.type_renames[name] = f"openrac_type_{name}"
                self.type_renames[f"openrac_td_{name}"] = f"openrac_td_type_{name}"

    # ---- What the unit declares ----

    def _index(self, node: dict) -> None:
        stack = [node]
        while stack:
            n = stack.pop()
            if "id" in n and n.get("kind", "").endswith("Decl"):
                self.decls[n["id"]] = n
            if n.get("kind") == "TypedefDecl":
                anon_word = None
                for c in _inner(n):
                    owned = c.get("ownedTagDecl")
                    if owned and not owned.get("name"):
                        self.tag_of[owned["id"]] = n["name"]
                        anon_word = c["type"]["qualType"].split(" ", 1)[0]
                try:
                    if anon_word:
                        self.typedefs[n["name"]] = ctype.Base(f"{anon_word} openrac_td_{n['name']}")
                    else:
                        self.typedefs[n["name"]] = ctype.parse(n["type"]["qualType"])
                except ctype.TypeError_:
                    pass
            stack.extend(reversed(_inner(n)))

    # ---- Types ----

    def ty(self, n: dict) -> ctype.Type:
        """The node's type as written (typedef names kept)."""
        written = n["type"]["qualType"]
        try:
            return ctype.parse(written)
        except ctype.TypeError_ as e:
            # GNU C's typeof (`typeof (p->motion) *`): Clang's desugared type says what it is.
            plain = n["type"].get("desugaredQualType")
            if plain and "typeof" in written:
                try:
                    return ctype.parse(plain)
                except ctype.TypeError_:
                    pass
            m = re.fullmatch(r"typeof \((\w+)->(\w+)\)((?: \*)*)", written)
            if m and self.fn is not None:
                # `typeof (p->motion) *`, a pointer to an unnamed struct member: the field's type in p's record.
                var = self._local_named(m.group(1))
                if var is not None:
                    base = self.resolve(self.ty(var))
                    if isinstance(base, ctype.Ptr):
                        ft = self._field_type(self.resolve(base.to), m.group(2))
                        for _ in range(m.group(3).count("*")):
                            ft = ctype.Ptr(ft, frozenset())
                        return ft
            raise Unsupported(str(e)) from e

    def _local_named(self, name: str) -> dict | None:
        """The parameter or local of the function being translated called NAME."""
        for p in getattr(self.fn, "params", ()) or ():
            if p.get("name") == name:
                return p
        stack = [getattr(self.fn, "body_node", None) or {}]
        while stack:
            n = stack.pop()
            if n.get("kind") == "VarDecl" and n.get("name") == name:
                return n
            stack.extend(_inner(n))
        return None

    def resolve(self, t: ctype.Type) -> ctype.Type:
        seen = 0
        while isinstance(t, ctype.Base) and t.name in self.typedefs and seen < 32:
            if t.name in VA_NAMES:
                return t
            nxt = self.typedefs[t.name]
            if isinstance(nxt, ctype.Base) and nxt.name in (f"struct {t.name}", f"union {t.name}", f"enum {t.name}"):
                return nxt
            t = nxt
            seen += 1
        return t

    def cls(self, t: ctype.Type) -> str:
        t = self.resolve(t)
        if isinstance(t, ctype.Ptr):
            return "ptr"
        if isinstance(t, ctype.Arr):
            return "arr"
        if isinstance(t, ctype.Func):
            return "func"
        name = t.name
        if name in VA_NAMES:
            return "valist"
        if name == "void":
            return "void"
        if name == "float":
            return "float"
        if name in ("double", "long double"):
            return "double"
        if name.startswith(("struct ", "union ")):
            return "rec"
        return "int"

    def sig_cls(self, t: ctype.Type) -> str:
        """cls of a type from another unit's signature (a callee's parameter or result): a typedef
        this unit does not declare (the callee's file has `f32`, the caller's only `float`) is
        read through the whole program's typedefs, so a float stays a float and a pointer a
        pointer, as the registers the console used for them."""
        c = self.cls(t)
        r = self.resolve(t)
        if c == "int" and isinstance(r, ctype.Base) and r.name not in self.typedefs and r.name not in ctype.INT_NAMES:
            k = canon(r, self.program.typedefs)
            if k in ctype.FLOAT_NAMES:
                return "float"
            if k == "gaddr":
                return "ptr"
            if k in ("double", "long double"):
                return "double"
        return c

    def host(self, t: ctype.Type) -> str:
        if isinstance(t, ctype.Base) and t.name in VA_NAMES:
            return "va_list"
        return ctype.host(self._rename_type(t))

    def _frame_slot(self, t: ctype.Type, name: str) -> str:
        """A frame field for a local, in the slot the console's compiler gave it. An array or
        record with no machine mode of its own (a `float v[3]`, a `float m[4][4]`, a 12-byte
        struct) gets a slot aligned to 16 and rounded up to 16 bytes (OPENRAC_FRAME_SIZE and
        OPENRAC_FRAME_ALIGN, in openrac/guest.h): the game copies such locals with quadword
        loads and stores (lq/sq, which the host makes movaps), and a 16-byte copy into a
        `float v[3]` puts its fourth word in the slot's padding there, not in the next local."""
        if isinstance(t, ByRef):
            # Space only when the record is passed by address (bigger than eight bytes): none
            # otherwise, so such a frame keeps the console's size.
            tn = self.host(t.record)
            return (f"    char {name}[sizeof({tn}) > 8 ? OPENRAC_FRAME_SIZE({tn}) : 0]"
                    f" __attribute__((aligned(sizeof({tn}) > 8 ? OPENRAC_FRAME_ALIGN({tn}) : 1)));")
        decl = self.declare(t, name)
        r = self.resolve(t)
        aggregate = isinstance(r, ctype.Arr) or (
            isinstance(r, ctype.Base) and r.name.split(" ")[0] in ("struct", "union"))
        if not aggregate or (isinstance(r, ctype.Base) and r.name in VA_NAMES):
            return f"    {decl};"
        tn = self.host(t)
        return (f"    union {{ {decl}; char {name}_slot_[OPENRAC_FRAME_SIZE({tn})]; }}"
                f" __attribute__((aligned(OPENRAC_FRAME_ALIGN({tn}))));")

    def declare(self, t: ctype.Type, name: str) -> str:
        if isinstance(t, ctype.Base) and t.name in VA_NAMES:
            return f"va_list {name}"
        return ctype.declare(self._rename_type(t), name)

    # Types a function declares inside itself are written at file scope, before
    # the function (its frame may hold them), under names of their own.
    def _renamed(self, name: str) -> str:
        name = self.local_names.get(name, name)
        return self.type_renames.get(name, name)

    def _rename_type(self, t: ctype.Type) -> ctype.Type:
        if not self.local_names and not self.type_renames:
            return t
        if isinstance(t, ctype.Base):
            word, _, rest = t.name.partition(" ")
            if word in ("struct", "union", "enum") and rest:
                new = self._renamed(rest)
                return ctype.Base(f"{word} {new}", t.quals) if new != rest else t
            new = self._renamed(t.name)
            return ctype.Base(new, t.quals) if new != t.name else t
        if isinstance(t, ctype.Ptr):
            return t
        if isinstance(t, ctype.Arr):
            return ctype.Arr(self._rename_type(t.of), t.size)
        if isinstance(t, ctype.Func):
            return ctype.Func(self._rename_type(t.ret), tuple(self._rename_type(p) for p in t.params),
                              t.variadic, t.prototyped)
        return t

    def canon(self, t: ctype.Type) -> str | None:
        """The type as the shared prototypes write it, or None (a record by value)."""
        c = self.cls(t)
        if c == "ptr":
            return "gaddr"
        if c == "valist":
            return "va_list"
        if c == "rec":
            return None
        r = self.resolve(t)
        if isinstance(r, ctype.Base):
            if r.name.startswith("enum "):
                return "int"
            if r.name in self.typedefs or r.name in ctype.INT_NAMES or r.name in ctype.FLOAT_NAMES or r.name in (
                    "void", "double", "long double"):
                return r.name
            # A typedef of another file (a callee's signature): the program's.
            return canon(r, self.program.typedefs)
        return None

    def pointee_size(self, t: ctype.Type) -> str:
        r = self.resolve(t)
        if not isinstance(r, ctype.Ptr):
            raise Unsupported(f"pointer arithmetic on {ctype.host(t)}")
        to = r.to
        c = self.cls(to)
        if c in ("void", "func"):
            return "1"
        return f"(gaddr)sizeof({self.host(ctype.strip_quals(to))})"

    def gref(self, t: ctype.Type, addr: str) -> str:
        r = self.resolve(t)
        if isinstance(r, (ctype.Arr, ctype.Func)):
            return f"(*({self.declare(t, '(*)')})G({addr}))"
        if isinstance(r, ctype.Base) and r.name in ("__int128", "unsigned __int128"):
            # lq and sq ignore the address's low four bits; the host's aligned load faults on them
            # (rac3's func_L09_003CE7A0 copies a position from its object + 0x18, which reads + 0x10).
            return f"GREF({self.host(t)}, (gaddr)({addr}) & ~15u)"
        return f"GREF({self.host(t)}, {addr})"

    # ---- Emission of the unit ----

    def emit(self) -> str:
        out = [
            f"/* Generated by port/trespasser from {self.unit}. Do not edit: change the",
            " * decompilation, or hostgen, and build again. */",
            "#include <math.h>",
            "#include <stdarg.h>",
            "#include \"openrac/guest.h\"",
            "#include \"game_protos.h\"",
            "",
        ]
        statics_protos = []
        bodies = []
        if getattr(self.program, "rooms", None):
            marks = wide_c.Marks(self, self.program.rooms)
            self.wide_at, self.wide_left = marks.at, marks.left
            self.report.wide = marks.found
            self.report.wide_left = marks.left
        for decl in _inner(self.ast):
            kind = decl.get("kind")
            if decl.get("isImplicit"):
                continue  # Clang's own builtin declarations
            if kind == "RecordDecl":
                out.extend(self.record(decl))
            elif kind == "EnumDecl":
                out.extend(self.enum(decl))
            elif kind == "TypedefDecl":
                out.extend(self.typedef(decl))
            elif kind == "VarDecl":
                self.file_var(decl)
            elif kind == "FunctionDecl" and has_body(decl):
                patched = self._patched_symbol(decl)
                if decl.get("_file") == self.unit and patched in getattr(self.program, "patched_c_probe", ()):
                    uses = patched_c.literal_uses(next(c for c in _inner(decl) if c.get("kind") == "CompoundStmt"))
                    self.report.patched_c_uses[patched] = (
                        patched_c.fingerprint(uses), patched_c.serial(uses))
                if not self._mine(decl):
                    continue
                proto, text = self.function(decl)
                if decl.get("storageClass") == "static":
                    statics_protos.append(proto + ";")
                for copy_proto, copy_text in self.inline_copies:
                    statics_protos.append(copy_proto + ";")
                    bodies.append(copy_text)
                self.inline_copies = []
                bodies.append(text)
        if getattr(self, "uses_ps2", False):
            lead = ["#include \"openrac/ps2float.h\""]
            if any("openrac_ps2s_" in b for b in bodies):
                from translator.mips import asmc  # it imports this module

                lead = asmc.PS2_LEAD
            at = out.index("#include \"openrac/guest.h\"") + 1
            out[at:at] = lead
        if getattr(self, "uses_ee", False):
            # VU0 inline assembly written as C (vu0asm.py): the EE's float helpers and openrac_vu0_state.
            out.insert(out.index("#include \"openrac/guest.h\"") + 1, "#include \"openrac/ee.h\"")
        out += [f"extern {wide_c.PROTOTYPES[k].format(self.program.rooms.call[k])};" for k in sorted(self.wide_calls)]
        return "\n".join(out + [""] + statics_protos + [""] + bodies) + "\n"

    def _mine(self, decl: dict) -> bool:
        """Definitions this unit translates: its own, and static ones from headers.
        A function the port writes itself (a library it replaces) is left out."""
        sym = self._defined_symbol(decl)
        if sym in BUILTINS:
            return False
        if sym in self.program.host and decl.get("storageClass") != "static":
            return False
        if sym in self.program.from_assembly and decl.get("storageClass") != "static":
            return False
        if decl.get("storageClass") != "static":
            first = self.program.functions.get(sym)
            if first is not None and first.unit in self.program.copy_units and first.unit != self.unit:
                return False
            if first is not None and first.unit is not None and first.unit != self.unit:
                # Defined in two units: the program keeps the first (index problems).
                self.report.problems.append(f"{sym} is defined again here; {first.unit}'s definition is used")
                return False
        if decl.get("_file") == self.unit:
            return True
        return decl.get("storageClass") == "static"

    def record_tag(self, decl: dict) -> str | None:
        if decl.get("name"):
            return self._renamed(decl["name"])
        if decl["id"] in self.tag_of:
            return self._renamed(f"openrac_td_{self.tag_of[decl['id']]}")
        return None

    def record(self, decl: dict, indent: str = "", member: bool = False,
               hoist: list[str] | None = None) -> list[str]:
        tag_word = decl.get("tagUsed", "struct")
        tag = self.record_tag(decl)
        if tag is None and not member:
            tag = ctype.anon_tag(f"{decl.get('_file', '')}:{decl.get('_line', 0)}:{decl.get('_col', 0)}")
        if not decl.get("completeDefinition"):
            return [f"{indent}{tag_word} {tag};"] if tag else []
        if tag:
            self.emitted_tags.add(tag)
        # A tag declared inside a record belongs to the enclosing scope in C, so
        # it is written before the outermost record instead of in it: with
        # Microsoft's extensions (Clang's default when targeting Windows) a
        # tagged declaration inside a record is an anonymous member.
        before = [] if hoist is None else hoist
        attrs = []
        lines = [f"{indent}{tag_word}{(' ' + tag) if tag else ''} {{"]
        children = _inner(decl)
        i = 0
        while i < len(children):
            c = children[i]
            k = c.get("kind")
            if k == "AlignedAttr":
                attrs.append(f"aligned({self._attr_value(c)})")
            elif k == "PackedAttr":
                attrs.append("packed")
            elif k == "RecordDecl":
                nxt = children[i + 1] if i + 1 < len(children) else {}
                if nxt.get("kind") == "FieldDecl" and nxt.get("isImplicit"):
                    # An anonymous member: written untagged, in place.
                    body = self.record(c, indent + "    ", member=True, hoist=before)
                    body[-1] = body[-1].rstrip(";") + ";"
                    lines.extend(body)
                    i += 2
                    continue
                before.extend(self.record(c, indent, hoist=before))
            elif k == "EnumDecl":
                # An enum declared in a member's type (`enum { A = 1 } value;`): its constants
                # are the enclosing scope's in C, so it is written before the record too.
                before.extend(self.enum(c))
            elif k == "FieldDecl":
                lines.append(indent + "    " + self.field(c) + ";")
            i += 1
        attr = f" __attribute__(({', '.join(attrs)}))" if attrs else ""
        lines.append(f"{indent}}}{attr};")
        return lines if hoist is not None else before + lines

    def _attr_value(self, attr: dict) -> str:
        for c in _inner(attr):
            if "value" in c:
                return c["value"]
        return "16"

    def field(self, f: dict) -> str:
        t = self.ty(f)
        text = self.declare(t, f.get("name", ""))
        attrs = []
        width = None
        for c in _inner(f):
            if c.get("kind") == "AlignedAttr":
                attrs.append(f"aligned({self._attr_value(c)})")
            elif c.get("kind") == "PackedAttr":
                attrs.append("packed")
            elif f.get("isBitfield") and "value" in c:
                width = c["value"]
        if width is not None:
            text += f" : {width}"
        if attrs:
            text += f" __attribute__(({', '.join(attrs)}))"
        return text

    def enum(self, decl: dict) -> list[str]:
        tag = decl.get("name") or (f"openrac_td_{self.tag_of[decl['id']]}" if decl["id"] in self.tag_of else None)
        if tag and decl.get("name"):
            tag = self._renamed(tag)
        items = []
        for c in _inner(decl):
            if c.get("kind") != "EnumConstantDecl":
                continue
            value = next((x.get("value") for x in _inner(c) if "value" in x), None)
            name = c["name"]
            if name in self.enum_consts:
                # Hoisted from several functions (each declared `enum { X = 7 };` locally): one
                # file-scope constant when they agree, the function's own name when they differ.
                if self.enum_consts[name] == value and value is not None:
                    continue
                if self.fn is not None:
                    self.const_names[name] = f"{cname(self.fn.name)}__{name}"
                    name = self.const_names[name]
            self.enum_consts.setdefault(name, value)
            items.append(f"    {name}" + (f" = {value}" if value is not None else "") + ",")
        if not items:
            return [f"enum {tag};"] if tag else []
        return [f"enum{(' ' + tag) if tag else ''} {{", *items, "};"]

    def typedef(self, decl: dict) -> list[str]:
        name = decl["name"]
        if name in VA_NAMES:
            return []
        try:
            t = ctype.parse(decl["type"]["qualType"])
        except ctype.TypeError_ as e:
            self.report.problems.append(f"typedef {name}: {e}")
            return []
        if isinstance(t, ctype.Base) and t.name in VA_NAMES:
            return [f"typedef va_list {name};"]
        # typedef ... T __attribute__((aligned(16))): objects of T (a vector the game copies with
        # lq/sq, which the host makes movaps) keep the alignment the console gave them.
        aligned = [f"aligned({self._attr_value(c)})" for c in _inner(decl) if c.get("kind") == "AlignedAttr"]
        attr = f" __attribute__(({', '.join(aligned)}))" if aligned else ""
        for c in _inner(decl):
            owned = c.get("ownedTagDecl")
            if owned and not owned.get("name") and isinstance(t, ctype.Base):
                word = t.name.split(" ", 1)[0]
                return [f"typedef {word} {self._renamed('openrac_td_' + name)} {self._renamed(name)}{attr};"]
        return [f"typedef {self.declare(t, self._renamed(name))}{attr};"]

    def file_var(self, decl: dict) -> None:
        name = decl.get("name", "")
        if name.startswith("openrac_asm_"):
            return
        if decl.get("storageClass") != "extern" and (decl.get("init") or decl.get("_file") == self.unit):
            self.report.problems.append(
                f"{name}: a global defined in C; the port reads the game's data from its executable, "
                "so this definition is not used")

    # ---- Functions ----

    def signature(self, sym: str, sig_t: ctype.Func, names: list[str], static: bool) -> str:
        params = []
        for t, n in zip(sig_t.params, names):
            c = self.canon(t)
            params.append(f"{c} {n}" if c is not None else self.declare(t, n))
        if sig_t.variadic:
            params.append("...")
        ret = self.canon(sig_t.ret)
        if ret is None:
            ret = self.host(sig_t.ret)
        # An unprototyped definition (`int f()`) stays one: callers may pass arguments.
        plist = ", ".join(params) if params else ("void" if sig_t.prototyped else "")
        name = (self._function_name(sym) if static else
                cname(sym) + ("__game" if sym in self.program.wrap else ""))
        return f"{'static ' if static else ''}{ret} {name}({plist})"

    def _function_name(self, sym: str) -> str:
        """The host C name of a function this unit names. game_protos.h declares every function of the
        program, so a static of the unit's own with the name of one (isnan) gets another."""
        clash = (self.unit, sym) in self.program.statics and sym in self.program.functions
        return cname(sym) + ("__static" if clash else "")

    def _defined_symbol(self, decl: dict) -> str:
        sym = symbol_of(decl)
        if decl.get("storageClass") == "static":
            return sym
        return self.program.grouped(self.unit, sym)

    def _patched_symbol(self, decl: dict) -> str:
        """The function whose "retail_patches" words a definition's literals can have, "" for none. A level's copy of a
        front-end function with a type of its own is a call of that C (front_L01_004050C0, hostgen.py
        frontbin_copy_text), which has them."""
        name = decl.get("name") or ""
        if decl.get("storageClass") == "static":
            return f"func_{name[6:]}" if name.startswith("front_L") else ""
        inner = f"front_{name.removeprefix('func_')}"
        if inner.startswith("front_L") and any(d.get("name") == inner for d in _inner(self.ast)):
            return ""
        return self._defined_symbol(decl)

    def function(self, decl: dict, inline: tuple[str, _Fn] | None = None) -> tuple[str, str]:
        """The host C of a definition: its prototype and its text. INLINE, for a static helper's copy for
        one call site (_inline_copy): the copy's name and the function being translated that calls it."""
        sym = self._defined_symbol(decl)
        static = decl.get("storageClass") == "static"
        try:
            sig_t = ctype.parse(decl["type"]["qualType"])
        except ctype.TypeError_ as e:
            raise SystemExit(f"{self.unit}: {sym}: {e}")
        if not isinstance(sig_t, ctype.Func):
            raise SystemExit(f"{self.unit}: {sym} has type {sig_t}")
        params = [c for c in _inner(decl) if c.get("kind") == "ParmVarDecl"]
        names = [p.get("name") or f"arg{i}" for i, p in enumerate(params)]
        # A definition that returns nothing and ends in a call returns that call's result, as the
        # console's result register did (program.py, inherit_results).
        known = self.program.lookup(self.unit, sym)
        widened = dict(getattr(known, "widened", None) or {}) if known is not None and not static else {}
        if widened:
            # Parameters the C only passes on to 64-bit ones (program.py widen_forwarded): 64-bit here, as the
            # EE's register reaches the callee with all its bits.
            sig_t = ctype.Func(sig_t.ret, tuple(ctype.Base(widened[i]) if i in widened else t
                                               for i, t in enumerate(sig_t.params)), sig_t.variadic, sig_t.prototyped)
        extra = tuple(getattr(known, "extra", ()) or ()) if known is not None and not static and inline is None else ()
        if extra and not sig_t.variadic:
            # Parameters its callers pass that the C leaves out and hands on (program.py params_from_declarations).
            sig_t = ctype.Func(sig_t.ret, tuple(sig_t.params) + extra, False, True)
            names = names + [f"pass_{len(params) + i}" for i in range(len(extra))]
        else:
            extra = ()
        addressed = getattr(known, "by_address", frozenset()) if known is not None and not static and inline is None else ()
        if addressed:
            # Records its callers pass by address (program.py by_address): the pointer here, and a copy of what it
            # points at in the frame, as the console's function takes one before anything else (_function_body).
            sig_t = ctype.Func(sig_t.ret, tuple(ctype.Ptr(ctype.Base("void")) if i in addressed else t
                                               for i, t in enumerate(sig_t.params)), sig_t.variadic, sig_t.prototyped)
        registers = getattr(known, "in_register", frozenset()) if known is not None and not static and inline is None else ()
        bits = [f"{n}_bits_" if i in registers else n for i, n in enumerate(names)]
        record_t = sig_t.ret if RESULT in registers else None
        if registers:
            # Records, a parameter or the result: the registers they are in (program.py in_registers). Each parameter's
            # record is made from its own before anything else (_function_body).
            sig_t = ctype.Func(known.sig.ret if record_t is not None else sig_t.ret,
                               tuple(known.sig.params[i] if i in registers else t for i, t in enumerate(sig_t.params)),
                               sig_t.variadic, sig_t.prototyped)
        inherits = known is not None and getattr(known, "inherits", False) and self.cls(sig_t.ret) == "void"
        if inherits:
            sig_t = ctype.Func(known.sig.ret, sig_t.params, sig_t.variadic, sig_t.prototyped)
        # A 32-bit result that is a "returns_64" call's result returned as it is: 64 bits (program.py widen_returns).
        wide_result = known is not None and not static and getattr(known, "wide_result", False)
        if wide_result:
            sig_t = ctype.Func(known.sig.ret, sig_t.params, sig_t.variadic, sig_t.prototyped)
        own = inline[0] if inline is not None else sym
        copies_before = len(self.inline_copies)
        proto = self.signature(own, sig_t, bits, static)
        report = FnReport(own, "translated")
        self.fn = _Fn(own, sig_t, params, report=report, static=static)
        self.fn.by_address = {names[i] for i in addressed}
        self.fn.in_register = {names[i] for i in registers if i != RESULT}
        self.fn.record_t = record_t
        self.fn.extra_params = [(t_, n) for t_, n in zip(extra, names[len(params):])]
        if inline is not None:
            # The caller's code: its address, size and level, and its counts of the calls to each folded
            # function (shared: the copy's calls are the caller's next ones, as the jals in its code are).
            caller = inline[1]
            self.fn.home = caller.code
            for counts in ("folded_calls", "family_calls", "hook_calls", "folded_addresses"):
                if getattr(caller, counts, None) is None:
                    setattr(caller, counts, {})
                setattr(self.fn, counts, getattr(caller, counts))
            self.fn.link_calls = caller.link_calls
        self.fn.wide_params = {params[i].get("id") for i in widened if i < len(params)}
        self.fn.wide_result = wide_result
        body = next(c for c in _inner(decl) if c.get("kind") == "CompoundStmt")
        patched = self._patched_symbol(decl)
        if (inline is None and patched in getattr(self.program, "patched_c", {})
                and not body.get("_patched_c")):
            # hostgen.json "retail_patches" words in this C's literals (patched_c.py)
            fp, change = self.program.patched_c[patched]
            uses = patched_c.literal_uses(body)
            if fp and patched_c.fingerprint(uses) != fp:
                raise SystemExit(f"{self.unit}: {sym}: its C is not the one the retail_patches \"c\" table "
                                 f"was written from: write the table again with the disc (hostgen.py "
                                 f"--patched-c-out)")
            patched_c.apply(uses, change)
            body["_patched_c"] = True
        if inline is None and not static and sym in self.program.literals_apart:
            # --literals-apart: discdiff.py --search tries other numbers in their places
            for k, use in enumerate(patched_c.literal_uses(body)):
                use["node"]["_apart"] = k
        self.fn.body_node = body
        self.fn.sibling_named = self._sibling_named(body)
        if inherits:
            self.fn.tail_id = [s for s in _inner(body) if s.get("kind")][-1].get("id")
        elif getattr(self.program, "fallen_results", False) and self.cls(sig_t.ret) in ("int", "ptr"):
            # hostgen.json "fallen_results": a function with a result that ends without a return leaves its
            # callers the last call's, as the register does (func_L39_004FAA68, a certificate's field read:
            # `if (read(...) == 0) { report(); return 0; }` and nothing after it).
            call, last = _fallen_call(body)
            if call is not None and self.cls(self.ty(call)) in ("int", "ptr"):
                report.fallen = True
                if last:
                    self.fn.tail_id = [s for s in _inner(body) if s.get("kind") not in (None, "NullStmt")][-1].get("id")
                else:
                    self.fn.fallen_id = call.get("id")
        local_types = self._local_types(body)
        self.local_names = {}
        for d in local_types:
            if d.get("name"):
                self.local_names[d["name"]] = f"{cname(own)}__{d['name']}"
                self.local_names[f"openrac_td_{d['name']}"] = f"openrac_td_{cname(own)}__{d['name']}"
        consts_before = dict(self.enum_consts)
        try:
            if inline is None and sym in self.wide_left:
                raise Unsupported(f"{wide_c.NO_PLACE}{self.wide_left[sym]}")
            hoisted = []
            for d in local_types:
                k = d.get("kind")
                hoisted += self.record(d) if k == "RecordDecl" else self.enum(d) if k == "EnumDecl" else self.typedef(d)
            hoisted_text = "\n".join(hoisted) + "\n" if hoisted else ""
            frame, text = self._function_body(decl, body, params, names)
            missing = set(re.findall(r"\bopenrac_anon_\w+", frame + text)) - self.emitted_tags
            if missing:
                # Clang's JSON leaves out a record defined inside an expression
                # (a cast to an unnamed struct): its layout is not known here.
                raise Unsupported("an unnamed struct defined inside an expression")
            out = f"{hoisted_text}{frame}{proto}\n{text}"
        except Unsupported as e:
            report.status = "stub"
            report.reason = str(e)
            del self.inline_copies[copies_before:]  # the copies of helpers it called go with it
            # Its hoisted enumerators go with it too: another function's `enum { X = 0 }` that was
            # left to share this one's X must write its own.
            self.enum_consts = consts_before
            unused = " ".join(f"(void){n};" for n in names)
            ret_canon = self.canon(sig_t.ret)
            ret = "" if self.cls(sig_t.ret) == "void" else (
                " return 0;" if ret_canon else f" {{ {self.host(sig_t.ret)} zero_; memset(&zero_, 0, sizeof zero_); return zero_; }}")
            out = (f"/* Not translated: {e} */\n{proto} {{\n    {unused}\n"
                   f"    static openrac_reach_site site_ = {{\"{sym}\", \"untranslated\", 0, 0, 0}};\n"
                   f"    openrac_guest_reach(&site_);\n   {ret}\n}}\n")
        if inline is None:
            self.report.functions.append(report)
        self.fn = None
        self.local_names = {}
        self.const_names = {}
        return proto, out

    def _local_types(self, body: dict) -> list[dict]:
        out = []
        stack = [body]
        seen = set()
        while stack:
            n = stack.pop()
            # Anywhere in the body: in a declaration, or inside a cast or sizeof.
            if n.get("kind") in ("RecordDecl", "EnumDecl", "TypedefDecl") and n.get("id") not in seen:
                seen.add(n.get("id"))
                out.append(n)
                continue  # its own members are written with it
            stack.extend(reversed(_inner(n)))
        return out

    def _function_body(self, decl: dict, body: dict, params: list, names: list[str]) -> str:
        fn = self.fn
        memory_ids = self._memory_resident(body, params)
        for p, n in zip(params, names):
            fn.host[p["id"]] = n
            c = self.cls(self.ty(p))
            (fn.float_params if c == "float" else fn.int_params).append(n)
            if c == "rec" and n not in getattr(fn, "by_address", ()):
                fn.record_params.add(n)
        for t_, n in getattr(fn, "extra_params", ()):
            (fn.float_params if self.cls(t_) == "float" else fn.int_params).append(n)
        self._collect_labels(body)
        self._collect_label_arrays(body)
        memory_ids -= set(fn.label_arrays)
        prologue = []
        for p, n in zip(params, names):
            if n in getattr(fn, "in_register", ()):
                prologue.append(f"    {self.declare(ctype.strip_quals(self.ty(p)), n)}; "
                                f"{_IN_ITS_REGISTER.format(n, f'{n}_bits_')} memcpy(&{n}, &{n}_bits_, sizeof {n});")
        for p, n in zip(params, names):
            if p["id"] in memory_ids:
                f = self._frame_field(p, n)
                fn.memory[p["id"]] = f
        # Locals: frame fields for memory-resident ones, in declaration order (a set's order
        # changes from run to run, and with it the frame's layout: a candidate that overruns a
        # buffer would then fail in one build and not the next).
        order = []
        stack = [body]
        while stack:
            n = stack.pop()
            if n.get("kind") == "VarDecl" and n.get("id") in memory_ids:
                order.append(n["id"])
            stack.extend(reversed(_inner(n)))
        order += sorted(v for v in memory_ids if v not in set(order))
        for vid in order:
            d = self.decls.get(vid)
            if d is not None and d.get("kind") == "VarDecl" and vid not in fn.memory:
                if d.get("storageClass") == "extern":
                    continue
                if d.get("storageClass") == "static":
                    var = f"{d.get('name')}_at_"
                    # Another block's static of the same name is another variable.
                    fn.statics[vid] = var if var not in fn.statics.values() else f"{var}{len(fn.statics)}_"
                elif self._vla_length(d) is not None:
                    fn.vla[vid] = f"{d.get('name', 'v')}_vla{len(fn.vla)}"
                    fn.memory[vid] = None
                else:
                    fn.memory[vid] = self._frame_field(d, d.get("name", "v"))
        fn.wide = self._wide_locals(body)
        lines = self.compound(body, 1)
        if fn.fallen_id is not None:
            prologue.append(f"    {self.host(ctype.strip_quals(fn.sig.ret))} fallen_ = 0;")
            lines.insert(-1, "    return fallen_;")
        for ch in sorted(fn.spr_used or ()):
            # The scratchpad DMA channel's registers this function writes (_spr_store): its own words.
            prologue.append(f"    uint32_t openrac_spr{ch}_madr = 0, openrac_spr{ch}_qwc = 0, "
                            f"openrac_spr{ch}_sadr = 0, openrac_spr{ch}_tadr = 0; "
                            f"(void)openrac_spr{ch}_tadr;")
        frame_decl = []
        if fn.frame:
            fields = "\n".join(self._frame_slot(t, f) for f, t in fn.frame)
            frame_decl = [f"struct openrac_frame_{fn.name} {{\n{fields}\n}};"]
            prologue.append(f"    GFRAME(frame_, sizeof(struct openrac_frame_{fn.name}));")
            for p, n in zip(params, names):
                if p["id"] in fn.memory and n in getattr(fn, "by_address", ()):
                    prologue.append(f"    memcpy(G({self._mem_addr(p['id'])}), G({n}), sizeof({self.host(self.ty(p))}));")
                elif p["id"] in fn.memory:
                    prologue.append(f"    {self._mem_text(p['id'])} = {n};")
            if fn.arg_area is not None:
                # The EE's argument save area (_next_arg): the doublewords its callers pass (_area_args).
                if not names:
                    raise Unsupported("__builtin_next_arg with no named parameter")
                slots = self._area_slots(fn.sig)
                area = f"(frame_ + (gaddr)offsetof(struct openrac_frame_{fn.name}, {fn.arg_area}))"
                prologue.append(
                    f"    {{ __builtin_va_list ap_; __builtin_va_start(ap_, {names[-1]}); "
                    f"for (int k_ = 0; k_ < {slots}; k_++) "
                    f"GREF(uint64_t, {area} + (gaddr)(8 * k_)) = __builtin_va_arg(ap_, uint64_t); "
                    f"__builtin_va_end(ap_); }}")
        for vid, var in fn.statics.items():
            d = self.decls[vid]
            loc = d.get("loc", {})
            site_key = f"{self.unit}\0{fn.name}\0{fn.home}\0{loc.get('offset', 0)}\0{var}"
            site = int.from_bytes(hashlib.blake2b(site_key.encode(), digest_size=8).digest(), "little")
            generation = f"{var}cache_generation_"
            fresh = f"{var}fresh_"
            prologue.insert(0, f"    static uint64_t {generation} = UINT64_MAX;")
            prologue.insert(0, f"    static gaddr {var};")
            init = self._static_init(d, var)
            prologue.append(
                f"    if ({generation} != openrac_guest_cache_generation()) {{ "
                f"int {fresh} = 0; {var} = openrac_guest_static_site(sizeof({self.host(self.ty(d))}), "
                f"0x{site:016X}ULL, &{fresh}); {generation} = openrac_guest_cache_generation(); "
                f"if ({fresh}) {{ {init} }} }}"
            )
        if getattr(fn, "uses_vu0", False):
            # The vector unit's registers that the function's inline assembly names (vu0asm.py): its own.
            prologue.insert(0, "    openrac_vu0_state openrac_vu_s_ = {{{0.0f, 0.0f, 0.0f, 1.0f}}}; "
                               "openrac_vu0_state *const openrac_vu_ = &openrac_vu_s_; (void)openrac_vu_;")
        if getattr(fn, "uses_alloca", False):
            # alloca's space is the frame's: given back when the function returns, by any path.
            prologue.insert(0, "    gaddr openrac_alloca_sp_ __attribute__((cleanup(openrac_guest_frame_end))) = "
                               "openrac_guest_sp;")
        if own := getattr(self.program, "address_rows", {}).get(fn.code):
            # Addresses that the runtime's search gets wrong in another program (links/addresses.py).
            body, several = addresses.put("\n".join(lines), own)
            lines = body.split("\n")
            fn.uses_self = getattr(fn, "uses_self", False) or several
        if getattr(fn, "uses_self", False):
            prologue.insert(0, f"    const gaddr openrac_self_ = openrac_guest_entry((openrac_host_fn){cname(fn.code)});")
        text = "{\n" + "\n".join(prologue + lines[1:])
        return ("\n".join(frame_decl) + "\n" if frame_decl else ""), text

    def _frame_field(self, d: dict, name: str):
        fn = self.fn
        r = self.resolve(self.ty(d))
        while isinstance(r, ctype.Arr):
            if r.vla:
                raise Unsupported(f"variable-length array {name}")
            r = self.resolve(r.of)
        fname = f"{name}_{len(fn.frame)}"
        fn.frame.append((fname, self.ty(d)))
        return fname

    def _vla_length(self, d: dict) -> str | None:
        """The length of a variable-length array whose length is a local or parameter by name
        (`struct Moby *found[count]`), and whose elements have a fixed size (`float v[count][4]`),
        else None."""
        r = self.resolve(self.ty(d))
        if not isinstance(r, ctype.Arr) or not r.vla:
            return None
        inner = self.resolve(r.of)
        while isinstance(inner, ctype.Arr):
            if inner.size is None:
                return None  # a variable length inside, or an unknown one
            inner = self.resolve(inner.of)
        return r.vla.strip() if re.fullmatch(r"[A-Za-z_]\w*", r.vla.strip()) else None

    def _vla_decl(self, d: dict) -> str:
        """Space for a variable-length array on the guest stack, given back when its block ends,
        as the console's frame gives it back."""
        fn = self.fn
        length = self._vla_length(d)
        ids = [i for i, h in fn.host.items() if self.decls.get(i, {}).get("name") == length]
        ids += [i for i in fn.memory if fn.memory[i] is not None and self.decls.get(i, {}).get("name") == length]
        if len(set(ids)) == 1:
            vid = ids[0]
            n = self._mem_text(vid) if vid in fn.memory else fn.host[vid]
        else:
            # A length that is a global (`f32 extra[D_L11_001B0634][4]`): read where the program has it.
            n = self._global_length(length) if not ids else None
            if n is None:
                raise Unsupported(f"variable-length array {d.get('name')}")
        of = self.resolve(self.ty(d)).of
        return f"GFRAME({fn.vla[d['id']]}, (uint32_t)({n}) * (uint32_t)sizeof({self.host(of)}));"

    def _global_length(self, name: str) -> str | None:
        """A global int named NAME, read as a variable-length array's length; None where it has no address."""
        level = None
        address = self.program.data_address(name)
        if address is None:
            level, address = self._level_only_data(name) or (None, None)
        if address is None:
            return None
        if level is None and hasattr(self.program, "data_level"):
            level = self.program.data_level(name)
        return f"GREF(int32_t, {self.global_address(address, False, level, name)})"

    def _mem_text(self, vid: str) -> str:
        d = self.decls[vid]
        return self.gref(self.ty(d), self._mem_addr(vid))

    def _mem_addr(self, vid: str) -> str:
        fn = self.fn
        if vid in fn.statics:
            return fn.statics[vid]
        if vid in fn.vla:
            return fn.vla[vid]
        return f"(frame_ + (gaddr)offsetof(struct openrac_frame_{fn.name}, {fn.memory[vid]}))"

    def _static_init(self, d: dict, var: str) -> str:
        init = [c for c in _inner(d) if c.get("kind") not in ("AlignedAttr", "AsmLabelAttr")]
        if not d.get("init") or not init:
            return ""
        return self._store_init(self.ty(d), var, init[0]) + " "

    def _store_init(self, t: ctype.Type, addr: str, init: dict) -> str:
        c = self.cls(t)
        if c in ("rec", "arr"):
            return (f"{{ {self.declare(t, 'init_')} = {self.initializer(init, t)}; "
                    f"memcpy(G({addr}), &init_, sizeof init_); }}")
        return f"{self.gref(t, addr)} = {self.convert(init, t)};"

    def _memory_resident(self, body: dict, params: list) -> set[str]:
        """Locals and parameters that must live in game memory."""
        out = set()
        local_ids = {p["id"] for p in params}
        stack = [body]
        while stack:
            n = stack.pop()
            k = n.get("kind")
            if k == "VarDecl":
                if n.get("storageClass") != "extern":
                    local_ids.add(n["id"])
                    if self.cls(self.ty(n)) in ("rec", "arr"):
                        out.add(n["id"])
            elif k == "UnaryOperator" and n.get("opcode") == "&":
                target = _strip_parens(_inner(n)[0])
                while target.get("kind") in ("MemberExpr", "ArraySubscriptExpr") and not (
                        target.get("kind") == "MemberExpr" and target.get("isArrow")):
                    target = _strip_parens(_inner(target)[0])
                    if target.get("kind") == "ImplicitCastExpr" and target.get("castKind") == "ArrayToPointerDecay":
                        target = _strip_parens(_inner(target)[0])
                if target.get("kind") == "DeclRefExpr":
                    ref = target["referencedDecl"]
                    if ref.get("kind") in ("VarDecl", "ParmVarDecl") and ref.get("storageClass") != "extern":
                        out.add(ref["id"])
            stack.extend(_inner(n))
        for p in params:
            if self.cls(self.ty(p)) == "rec":
                out.add(p["id"])
        return {i for i in out if i in local_ids or self.decls.get(i, {}).get("kind") == "ParmVarDecl"}

    def _collect_labels(self, body: dict) -> None:
        stack = [body]
        while stack:
            n = stack.pop()
            if n.get("kind") == "LabelStmt":
                self.fn.labels[n.get("declId", n.get("id"))] = n["name"]
            stack.extend(_inner(n))

    def _collect_label_arrays(self, body: dict) -> None:
        """Local arrays of label addresses (`static void *arms[] = {&&a, &&b}`): GNU C's computed goto's tables.
        They are not written (the host's goto takes no guest address); a `goto *arms[i]` becomes a switch
        over their labels (_indirect_goto)."""
        stack = [body]
        while stack:
            n = stack.pop()
            if n.get("kind") == "VarDecl":
                inits = [c for c in _inner(n) if c.get("kind") == "InitListExpr"]
                if inits:
                    names = []
                    for e in _inner(inits[0]):
                        e = _strip_casts(e)
                        if e.get("kind") != "AddrLabelExpr":
                            names = None
                            break
                        names.append(self.fn.labels.get(e.get("labelDeclId")))
                    if names and None not in names:
                        self.fn.label_arrays[n["id"]] = names
                        continue
            stack.extend(_inner(n))

    def _label_leads(self) -> list:
        """Each label of the function being translated, in source order, with what its code does first: its
        first two calls (["call", callee, next callee]), or a return (["return"], ["return", value] for a
        constant): what jumptables.py matches with the instructions at each address of a table."""
        events = []
        stack = [self.fn.body_node]
        while stack:
            n = stack.pop()
            k = n.get("kind")
            if k == "LabelStmt":
                events.append(("label", n["name"]))
            elif k == "CallExpr":
                callee = _strip_casts(_inner(n)[0]) if _inner(n) else {}
                name = callee.get("referencedDecl", {}).get("name") if callee.get("kind") == "DeclRefExpr" else None
                events.append(("call", name))
            elif k == "GotoStmt":
                events.append(("goto", self.fn.labels.get(n.get("targetLabelDeclId"))))
            elif k == "IndirectGotoStmt":
                events.append(("goto", None))
            elif k == "ReturnStmt":
                # `return f(x)` calls first: the return follows what its value does.
                value = _strip_casts(_inner(n)[0]) if _inner(n) else {}
                stack.append({"kind": "openrac_return",
                              "value": value.get("value") if value.get("kind") == "IntegerLiteral" else None})
            elif k == "openrac_return":
                events.append(("return", n["value"]))
            if k == "CallExpr":
                # Its arguments run first, but a call inside them is rare: the call itself leads.
                continue
            stack.extend(reversed(_inner(n)))
        at = {name: i for i, (k, name) in enumerate(events) if k == "label"}

        def lead(i: int, seen: frozenset, calls: tuple = ()) -> list:
            # A goto leads where its label does (the compiler's code is followed through its branches too).
            for kk, nn in events[i + 1:]:
                if kk == "label":
                    continue
                if kk == "call":
                    calls += (nn,)
                    if len(calls) == 2:
                        break
                    continue
                if kk == "goto" and nn in at and nn not in seen:
                    return lead(at[nn], seen | {nn}, calls)
                if kk == "return" and not calls and nn is not None:
                    return ["return", int(nn)]
                break
            return ["call", *calls] if calls else ["return"]
        return [[name, lead(i, frozenset({name}))] for i, (k, name) in enumerate(events) if k == "label"]

    def _table_of(self, base: dict) -> dict:
        """The table a local pointer was set to from (`s8 *tb = D_0026C550;`): its declaration's
        reference, else BASE as it is."""
        if base.get("kind") == "DeclRefExpr":
            var = self._local_named(base.get("referencedDecl", {}).get("name", ""))
            inits = [c for c in _inner(var or {}) if c.get("kind") not in ("AlignedAttr",)]
            if var is not None and var.get("init") and inits:
                ref = _strip_casts(inits[0])
                if ref.get("kind") == "DeclRefExpr":
                    return ref
        return base

    def _indirect_goto(self, n: dict, pad: str) -> list[str]:
        """`goto *table[i]`: a switch on i over the labels the table holds, in its order. A local array of
        &&labels says them itself (_collect_label_arrays); a table in the game's data holds code addresses,
        which hostgen.json "jump_tables" names, by table, as the labels at those addresses."""
        e = _strip_casts(_inner(n)[0]) if _inner(n) else {}
        if e.get("kind") == "UnaryOperator" and e.get("opcode") == "*":
            e = _strip_casts(_inner(e)[0])
        if e.get("kind") == "BinaryOperator" and e.get("opcode") == "+":
            # `*(s32 *)(tb + sel * 4)`: a word table through a pointer, its index scaled by hand.
            base, scaled = (_strip_casts(x) for x in _inner(e))
            if base.get("kind") == "BinaryOperator":
                base, scaled = scaled, base
            index = None
            if scaled.get("kind") == "BinaryOperator" and scaled.get("opcode") == "*":
                a, b = (_strip_casts(x) for x in _inner(scaled))
                if _constant(b) == 4:
                    index = a
                elif _constant(a) == 4:
                    index = b
            if index is None:
                raise Unsupported("computed goto that is not through a table")
            e = {"kind": "ArraySubscriptExpr", "inner": [self._table_of(base), index]}
        if e.get("kind") != "ArraySubscriptExpr":
            raise Unsupported("computed goto that is not through a table")
        base, index = _inner(e)
        base = _strip_casts(base)
        ref = base.get("referencedDecl", {}) if base.get("kind") == "DeclRefExpr" else {}
        labels = self.fn.label_arrays.get(ref.get("id"))
        name = ref.get("name")
        if labels is None:
            tables = getattr(self.program, "jump_tables", {}) or {}
            labels = tables.get(name)
            if labels is None:
                self.fn.report.computed_gotos.append({"table": name, "labels": self._label_leads()})
                raise Unsupported(f"computed goto through {name}, which hostgen.json jump_tables does not name")
            known = set(self.fn.labels.values())
            if any(l not in known for l in labels if l):
                raise Unsupported(f"{STALE_JUMP_TABLE}{name} names a label {self.fn.name} does not have")
        out = [pad + f"switch ((int)({self.rv(index)})) {{"]
        for i, label in enumerate(labels):
            if label:
                out.append(pad + f"case {i}: goto {label};")
        out.append(pad + f"default: {{ static openrac_reach_site site_ = {{\"{self.fn.name}\", \"jump-table\", "
                         f"\"{name} index out of its table\", 0, 0}}; openrac_guest_reach(&site_); }} break;")
        out.append(pad + "}")
        return out

    # ---- Statements ----

    def compound(self, n: dict, depth: int) -> list[str]:
        lines = ["    " * (depth - 1) + "{"]
        for s in _inner(n):
            lines.extend(self.stmt(s, depth))
        lines.append("    " * (depth - 1) + "}")
        return lines

    def body(self, n: dict, depth: int) -> list[str]:
        if n.get("kind") == "CompoundStmt":
            return self.compound(n, depth + 1)
        return ["    " * depth + "{", *self.stmt(n, depth + 1), "    " * depth + "}"]

    def stmt(self, n: dict, depth: int) -> list[str]:
        pad = "    " * depth
        k = n.get("kind")
        if k is None:
            return []
        if k == "CompoundStmt":
            return self.compound(n, depth + 1)
        if k == "DeclStmt":
            out = []
            for d in _inner(n):
                out.extend(self.local_decl(d, depth))
            return out
        if self.fn is not None and self.fn.tail_id is not None and n.get("id") == self.fn.tail_id:
            ret = self.host(ctype.strip_quals(self.fn.sig.ret))
            call = self.rv(n)
            if call.startswith("GFN(void (*)"):
                # Called by code address (a folded wrapper's own callee): through a pointer to a
                # function with the result this one returns, as the definition there has it.
                call = f"GFN({ret} (*)" + call[len("GFN(void (*)"):]
            elif call.startswith(_EXE_OR_COPY):
                # A call_copies row's two calls (the executable's target, the level copy's): each so.
                call = call.replace(f"{_EXE_OR_COPY}GFN(void (*)", f"{_EXE_OR_COPY}GFN({ret} (*)", 1)
                call = call.replace(" : GFN(void (*)", f" : GFN({ret} (*)", 1)
            elif call.startswith("(openrac_link_has("):
                # A call of functions whose types differ (_call_by_order): each so.
                call = re.sub(r"( [?:] )GFN\(void \(\*\)", rf"\1GFN({ret} (*)", call)
            elif (call.startswith("({ float fr_;") and call.endswith(", &fr_, 0); })")
                  and "(void)openrac_guest_call_regs(" in call):
                # With the EE's registers (_call_with_registers, a call through a computed address):
                # the result openrac_guest_call_regs gives, the statement's own value being void.
                # Up Your Arsenal's func_L39_00532550 in the multiplayer's level copies.
                head, _, rest = call.rpartition("(void)openrac_guest_call_regs(")
                if self.cls(self.fn.sig.ret) == "float":
                    call = f"{head}(void)openrac_guest_call_regs({rest[:-len('0); })')]}1); fr_; }})"
                else:
                    call = f"{head}({ret})openrac_guest_call_regs({rest}"
            elif call == self.fn.void_call:
                # The disc's callee there is one whose C returns nothing: no caller can use the result.
                return [pad + f"return ({call}, ({ret})0);"]
            return [pad + f"return ({ret})({call});"]
        if k == "ReturnStmt":
            kids = _inner(n)
            if not kids:
                # A bare return in a function with a result (old GCC takes `return;` in an int
                # function, the matching C keeps it, today's Clang refuses it), or in a definition
                # that returns its last call's result: the register is left as it was, nothing a
                # caller could use. Zero, for a scalar or a pointer.
                ret = self.cls(self.fn.sig.ret)
                if self.fn.tail_id is not None or ret in ("int", "ptr", "float", "double"):
                    return [pad + "return 0;"]
                return [pad + "return;"]
            if self.cls(self.fn.sig.ret) == "void":
                return [pad + f"{self._discarded_rv(kids[0])};", pad + "return;"]
            if getattr(self.fn, "record_t", None) is not None:
                return [pad + f"return {self._record_bits(self.rv(kids[0]), self.fn.record_t, self.fn.sig.ret)};"]
            value = (self._wide_value(kids[0], self.fn.sig.ret) if self.fn.wide_result
                     else self.convert(kids[0], self.fn.sig.ret))
            return [pad + f"return {value};"]
        if k == "IfStmt":
            kids = _inner(n)
            if n.get("hasInit") or n.get("hasVar"):
                raise Unsupported("if with a declaration")
            cond, then = kids[0], kids[1]
            out = [pad + f"if ({self.rv(cond)})", *self.body(then, depth)]
            if n.get("hasElse") and len(kids) > 2:
                out += [pad + "else", *self.body(kids[2], depth)]
            return out
        if k == "WhileStmt":
            kids = _inner(n)
            return [pad + f"while ({self.rv(kids[0])})", *self.body(kids[1], depth)]
        if k == "DoStmt":
            kids = _inner(n)
            return [pad + "do", *self.body(kids[0], depth), pad + f"while ({self.rv(kids[1])});"]
        if k == "ForStmt":
            init, var, cond, inc, body = (_inner(n) + [{}] * 5)[:5]
            if var:
                raise Unsupported("for with a condition variable")
            init_text = ""
            pre = []
            if init:
                if init.get("kind") == "DeclStmt":
                    pre = self.stmt(init, depth)
                else:
                    init_text = self.rv(init)
            cond_text = self.rv(cond) if cond else ""
            inc_text = self.rv(inc) if inc else ""
            loop = [pad + f"for ({init_text}; {cond_text}; {inc_text})", *self.body(body, depth)]
            if pre:
                return [pad + "{", *pre, *["    " + line for line in loop], pad + "}"]
            return loop
        if k == "SwitchStmt":
            kids = _inner(n)
            return [pad + f"switch ({self.rv(kids[0])})", *self.body(kids[-1], depth)]
        if k == "CaseStmt":
            kids = _inner(n)
            lo = self._const(kids[0])
            if n.get("isGNURange"):
                hi = self._const(kids[1])
                label = f"case {lo} ... {hi}:"
                sub = kids[2] if len(kids) > 2 else {}
            else:
                label = f"case {lo}:"
                sub = kids[1] if len(kids) > 1 else {}
            return ["    " * max(depth - 1, 0) + label, *self.stmt(sub, depth)] if sub else [pad + label + " ;"]
        if k == "DefaultStmt":
            kids = _inner(n)
            return ["    " * max(depth - 1, 0) + "default:", *(self.stmt(kids[0], depth) if kids else [pad + ";"])]
        if k == "BreakStmt":
            return [pad + "break;"]
        if k == "ContinueStmt":
            return [pad + "continue;"]
        if k == "GotoStmt":
            name = self.fn.labels.get(n.get("targetLabelDeclId"))
            if name is None:
                raise Unsupported("goto to an unknown label")
            return [pad + f"goto {name};"]
        if k == "IndirectGotoStmt":
            return self._indirect_goto(n, pad)
        if k == "LabelStmt":
            kids = _inner(n)
            return [f"{n['name']}:", *(self.stmt(kids[0], depth) if kids else [pad + ";"])]
        if k == "NullStmt":
            return [pad + ";"]
        if k == "GCCAsmStmt":
            return [pad + self.asm_stmt(n)]
        if k in ("AttributedStmt",):
            return self.stmt(_inner(n)[-1], depth)
        # An expression statement.
        return [pad + self._discarded_rv(n) + ";"]

    def _discarded_rv(self, n: dict) -> str:
        """rv of an expression whose value nothing reads: a call there that reads a result its
        callee does not set reads nothing (result_guard)."""
        e = _strip_parens(n)
        while e.get("kind") in ("CStyleCastExpr", "ImplicitCastExpr") and _inner(e):
            e = _strip_parens(_inner(e)[0])
        saved, self._discarded_id = self._discarded_id, e.get("id")
        try:
            return self.rv(n)
        finally:
            self._discarded_id = saved

    def asm_stmt(self, n: dict) -> str:
        """An asm statement (its instructions from clangast.asm_strings): an ordering barrier or a
        nop (sync, sync.l, sync.p, nop: the console's scheduling) is GBARRIER. Other instructions
        (the VU0's, COP0's, a sqrt.s) are code the host does not run: the statement stays a barrier,
        as before, and the function's report lists what it skips (report.json
        "inline_assembly_skipped"), since what those instructions compute is missing from the
        translation. One whose text hostgen could not read (instructions a macro's argument spells)
        is a barrier, reported the same way: what it does is missing too."""
        text = n.get("asmString")
        if text is None:
            self._asm_skipped(["(asm text hostgen cannot read)"])
            return "GBARRIER();"
        words = text.replace(";", "\n").split("\n")
        ops = [w.strip().split()[0] for w in words if w.strip()]
        cons = n.get("asmConstraints") or {}
        store = re.fullmatch(r"\s*sw\s+%(\d+)\s*,\s*%(\d+)\s*", text)
        if store and cons.get("out"):
            # One word stored to a memory output (the NTSC decomp's func_0012C4C8,
            # src/sdk/video/mpeg/headers/update_mpeg_frame_size.c: `__asm__("sw %2,%1" : "=r"(field5),
            # "=m"(mpeg->width) : "r"(width), "0"(last_field))`): the store, then each register output
            # takes the input tied to it, as below.
            kids = _inner(n)
            outs, ins = kids[:len(cons["out"])], kids[len(cons["out"]):]
            src, dst = int(store.group(1)), int(store.group(2))
            if (dst < len(outs) and "m" in cons["out"][dst] and len(outs) <= src < len(outs) + len(ins)
                    and cons["in"][src - len(outs)].strip() == "r"):
                stored = f"({self.lv(outs[dst]).text} = {self.convert(ins[src - len(outs)], self.ty(outs[dst]))});"
                return " ".join(["GBARRIER();", stored, *self._asm_tied(cons, outs, ins, skip=dst)])
        call = self._asm_call(text, cons, _inner(n))
        if call is not None:
            return call
        scalar = self._asm_scalar(n, text, cons)
        if scalar is not None:
            return scalar
        lowered = self._vu0_asm(n, text, cons)
        if lowered is not None:
            return lowered
        if not ops and cons.get("out"):
            # No instructions, only operands: each output gets the input tied to it ("0" for output 0), the
            # value the register holds (kputchar's pointer to the SIO's transmit register, hidden this way from
            # the optimizer). An output tied to none keeps whatever it held, as before, and is reported.
            kids = _inner(n)
            outs, ins = kids[:len(cons["out"])], kids[len(cons["out"]):]
            return " ".join(["GBARRIER();", *self._asm_tied(cons, outs, ins)])
        if not all(op in ("sync", "sync.l", "sync.p", "nop") for op in ops):
            self._asm_skipped(ops)
        return "GBARRIER();"

    def _vu0_asm(self, n: dict, text: str, cons: dict) -> str | None:
        """An asm statement of VU0 instructions (vu0asm.py) as C on locals: the instructions on the
        function's own vector-unit state and on its operands' C variables. None when the statement
        has no VU0 instruction, or (for one on named registers only, which Clang reads) when
        vu0asm.py cannot write it: it stays a barrier, reported, as before. One with an operand in a
        vector register (GCC's "j", read by Clang as "m", prep.py) that cannot be written makes the
        function a stub, as when Clang refused it."""
        from translator.lower import vu0asm

        if not vu0asm.is_vu0(text):
            return None
        kids = _inner(n)
        outs, ins = list(cons.get("out") or ()), list(cons.get("in") or ())
        in_register = vu0asm.operand_in_register(text)
        fn = self.fn

        def give_up(why: str) -> None:
            if fn is not None and fn.report is not None:
                fn.report.asm_unsupported.append(why)
            if in_register:
                raise Unsupported(f"VU0 inline assembly: {why}")
            return None

        if fn is None or len(kids) != len(outs) + len(ins):
            return give_up("operands hostgen cannot read")
        operands = []
        for k, kid in enumerate(kids):
            output = k < len(outs)
            c = (outs[k] if output else ins[k - len(outs)]).strip()
            t = self.ty(kid)
            o = vu0asm.Operand(k, c, output, self.cls(t), self.host(ctype.strip_quals(t)))
            try:
                lv = self.lv(kid)
                o.lv_text, o.lv_addr = lv.text, lv.addr
            except Unsupported:
                if output:
                    return give_up(f"output {k} is no lvalue")
            if not output and self.cls(t) not in ("rec", "arr"):
                o.value = self.rv(kid)
            operands.append(o)
        body = fn.body_node or {}
        first = next(iter(_inner(body)), None)
        region = self._vu0_region(n)
        # Operand evaluation can itself call C and overwrite the incoming physical registers.
        leading = first is not None and first.get("id") == n.get("id") and region == (0,)

        def arg_register(r: int) -> str | None:
            at = r - 4
            return fn.int_params[at] if leading and 0 <= at < len(fn.int_params) else None

        def float_arg_register(register: int) -> str | None:
            from translator.mips import asmc

            if not leading or register not in asmc.FARG_REGS:
                return None
            at = asmc.FARG_REGS.index(register)
            return fn.float_params[at] if at < len(fn.float_params) else None

        states = getattr(fn, "vu0_states", None)
        if states is None:
            states = fn.vu0_states = {}
        if region not in states:
            states[region] = vu0asm.FunctionState()
        state = states[region]
        try:
            c_text = vu0asm.lower_statement(text, operands, state, vu_flush=getattr(self.program, "vu_flush", False),
                                            arg_register=arg_register, float_arg_register=float_arg_register,
                                            symbol_address=self._global_symbol_address, ps2=self._ps2())
        except vu0asm.Vu0Unsupported as e:
            return give_up(str(e))
        except vu0asm.NotVu0:
            return None
        if state.used:
            fn.uses_vu0 = True
        self.uses_ee = True
        return c_text

    def _vu0_region(self, statement: dict) -> tuple:
        """A straight-line region: do not infer named-register values across branches or calls."""
        fn = self.fn
        regions = getattr(fn, "vu0_regions", None)
        if regions is None:
            regions = fn.vu0_regions = {}
            controls = {"IfStmt", "WhileStmt", "DoStmt", "ForStmt", "SwitchStmt", "CaseStmt",
                        "DefaultStmt", "LabelStmt", "GotoStmt", "IndirectGotoStmt",
                        "ConditionalOperator", "BinaryConditionalOperator"}

            def walk(node: dict, path: tuple, epoch: int) -> int:
                kind = node.get("kind")
                conditional = kind == "BinaryOperator" and node.get("opcode") in ("&&", "||")
                if kind in controls or conditional:
                    # Each arm starts independently, and following code learns nothing from it.
                    for index, child in enumerate(_inner(node)):
                        walk(child, path + ((node.get("id"), index),), 0)
                    return epoch + 1
                for child in _inner(node):
                    epoch = walk(child, path, epoch)
                if kind == "GCCAsmStmt":
                    regions[node.get("id")] = path + (epoch,)
                # A C callee may overwrite the console's named vector registers.
                return epoch + 1 if kind == "CallExpr" else epoch

            walk(fn.body_node or {}, (), 0)
        return regions.get(statement.get("id"), ("isolated", statement.get("id", id(statement))))

    def _asm_call(self, text: str, cons: dict, kids: list) -> str | None:
        """A call through a register written as inline assembly: `move $4, %A` then `jal $31, %F` (or
        `jalr %F`), after a `beq %F, $0, 1f` (or `beqz %F, 1f`) that skips it when F is null.
        rac2-decomp's call_hook (include/common.h), which its moby update loops (func_002B6658,
        func_L00_0032CF60) call each object's update hook with, as RAC1's
        update_visible_resident_objects does; the NTSC decomp's MOBY_CALL_UPDATE is the same. As a
        barrier the hook never ran: no moby updated, Hrugis Cloud's ship and HUD among them. Now the
        call goes through the code address with a0 set (guest.h, openrac_guest_call_a0), as the
        translation of a jalr from assembly does. None when the text is not such a call."""
        m = _ASM_CALL.fullmatch(text)
        if m is None:
            return None
        guard = m.group("guard") or m.group("guard2")
        guard, arg, target = (int(guard) if guard is not None else None), int(m.group("arg")), int(m.group("target"))
        if guard is not None and guard != target:
            return None
        outs = len(cons.get("out") or ())
        ins = cons.get("in") or []
        operands = {}
        for k in (arg, target):
            i = k - outs
            if not 0 <= i < len(ins) or ins[i].strip() != "r" or outs + i >= len(kids):
                return None
            operands[k] = f"(gaddr)({self.rv(kids[outs + i])})"
        # The operands once each, the target before the argument (the asm's inputs are read before it runs).
        call = "openrac_guest_call_a0(openrac_asm_fn_, openrac_asm_a0_);"
        if guard is not None:
            call = f"if (openrac_asm_fn_ != 0u) {call}"
        return (f"GBARRIER(); {{ const gaddr openrac_asm_fn_ = {operands[target]}; "
                f"const gaddr openrac_asm_a0_ = {operands[arg]}; {call} }} GBARRIER();")

    def _asm_scalar(self, n: dict, text: str, cons: dict) -> str | None:
        """An asm statement of stores and register moves only, each instruction as its C. Up Your
        Arsenal's front end writes some with it: func_003BA4E0 stores its arguments
        (`sb $5, 0x74($4)`, `swc1 $12, 0x70($4)`), func_003A8220 clears a quadword
        (`sq $0, 0x0(%0)`) and func_003AAB68 copies its pointer argument (`daddu %0, %1, $0`). As a
        barrier none of it ran. A store's value and base are an input operand, $0, or, in the
        function's first statement, the register an argument arrives in ($4-$11, $f12-$f19); sq
        stores only $0. A move is `daddu`, `addu` or `or` with $0, or `move`, from an input operand
        to an output. None when an instruction is anything else: the statement stays a barrier,
        reported, as before."""
        fn = self.fn
        lines = [w.strip() for w in text.replace(";", "\n").split("\n") if w.strip()]
        if fn is None or not lines:
            return None
        kids = _inner(n)
        outs, ins = list(cons.get("out") or ()), list(cons.get("in") or ())
        if len(kids) != len(outs) + len(ins):
            return None
        first = next(iter(_inner(fn.body_node or {})), None)
        leading = first is not None and first.get("id") == n.get("id")
        values: dict[int, str] = {}  # input operand -> its value, read once before the instructions

        def operand(token: str, float_value: bool = False) -> str | None:
            k = int(token[1:])
            if k < len(outs) or k >= len(kids) or ins[k - len(outs)].strip() not in (("f",) if float_value else ("r", "d")):
                return None
            if k not in values:
                kind = "float" if float_value else "uint64_t"
                values[k] = f"const {kind} openrac_asm_in{k}_ = ({kind})({self.rv(kids[k])});"
            return f"openrac_asm_in{k}_"

        def gpr(token: str) -> str | None:
            if token.startswith("%"):
                return operand(token)
            name = {"zero": "0", "a0": "4", "a1": "5", "a2": "6", "a3": "7"}.get(token[1:], token[1:])
            if not name.isdigit():
                return None
            r = int(name)
            if r == 0:
                return "0"
            at = r - 4
            if not leading or not 0 <= at < len(fn.int_params) or fn.int_params[at] in fn.record_params:
                return None
            return f"({fn.int_params[at]})"

        def fpr(token: str) -> str | None:
            if token.startswith("%"):
                return operand(token, float_value=True)
            m = re.fullmatch(r"\$f?(\d+)", token)
            at = int(m.group(1)) - 12 if m else -1
            if not leading or not 0 <= at < 8 or at >= len(fn.float_params):
                return None
            return f"({fn.float_params[at]})"

        body = []
        for line in lines:
            store, move, load = _ASM_STORE.fullmatch(line), _ASM_MOVE.fullmatch(line), _ASM_LOAD_IMMEDIATE.fullmatch(line)
            if store:
                op, value_token, offset, base_token = store.groups()
                base = gpr(base_token)
                value = fpr(value_token) if op == "swc1" else gpr(value_token)
                if base is None or value is None or (op == "sq" and value != "0"):
                    return None
                try:
                    displacement = int(offset or "0", 0)
                except ValueError:
                    return None
                at = f"(gaddr)((gaddr){base} + (gaddr)({displacement}))"
                if op == "sq":
                    body.append(f"memset(G({at}), 0, 16);")
                else:
                    stored = _ASM_STORED[op]
                    body.append(f"GREF({stored}, {at}) = ({stored}){value};")
            elif move:
                dst, src = (int(move.group(1)), int(move.group(2))) if move.group(1) else (int(move.group(3)), int(move.group(4)))
                if dst >= len(outs) or not outs[dst].strip().startswith("=") or "r" not in outs[dst]:
                    return None
                if not len(outs) <= src < len(kids) or ins[src - len(outs)].strip() not in ("r", "d"):
                    return None
                body.append(f"({self.lv(kids[dst]).text} = {self.convert(kids[src], self.ty(kids[dst]))});")
            elif load:
                dst = int(load.group(1))
                if dst >= len(outs) or not outs[dst].strip().startswith("=") or "r" not in outs[dst]:
                    return None
                body.append(f"({self.lv(kids[dst]).text} = {self._cast_to(load.group(2), self.ty(kids[dst]))});")
            else:
                return None
        return " ".join(["GBARRIER(); {", *values.values(), *body, "} GBARRIER();"])

    def _asm_tied(self, cons: dict, outs: list, ins: list, skip: int = -1) -> list[str]:
        """Each register output of an asm statement (but SKIP) takes the input tied to it; one tied to
        none keeps whatever it held, and is reported."""
        stmts = []
        for k, (c, o) in enumerate(zip(cons["out"], outs)):
            if k == skip or c.startswith("+"):
                continue
            tied = [i for i, ic in enumerate(cons["in"]) if ic.strip() == str(k)]
            if not tied or tied[0] >= len(ins):
                self._asm_skipped([f"(output {k} without an input)"])
                continue
            stmts.append(f"({self.lv(o).text} = {self.convert(ins[tied[0]], self.ty(o))});")
        return stmts

    def _asm_skipped(self, what: list[str]) -> None:
        """Notes instructions (or operands) of an asm statement the host does not run in the report of
        the function being translated."""
        if self.fn is not None and self.fn.report is not None:
            skipped = self.fn.report.asm_skipped
            skipped.extend(w for w in dict.fromkeys(what) if w not in skipped)

    def _const(self, n: dict) -> str:
        if "value" in n:
            return n["value"]
        return self.rv(n)

    # ---- Values the console keeps 64-bit in a register (hostgen.json "returns_64") ----
    #
    # A function that returns a 64-bit value which the matching C declares as int (GetEffectTex's
    # TEX0): on the console its caller's int local or expression still holds all 64 bits in the
    # register, and passes them on whole. Here such a call keeps its 64 bits, and a local that only
    # receives it is declared 64-bit.

    def _wide_cast_callee(self, c: dict) -> ctype.Type | None:
        """The 64-bit result type of a function the call site casts to one returning int, as
        `((int (*)(int))get_effect_texture)(i)` (the smoke and fire emitter's draw, a fakematch):
        the cast is no instruction on the EE, whose register still holds the 64 bits the function
        returned, and the caller's sd stores them all. Called through the cast's type, the TEX0's
        upper word (CBP, CPSM, CSM) came back as the sign of the lower one, and the fires of
        Oltanis's buildings drew with no palette. None for any other callee."""
        if c.get("kind") != "CStyleCastExpr":
            return None
        pt = self.resolve(self.ty(c))
        ft = self.resolve(pt.to) if isinstance(pt, ctype.Ptr) else pt
        if not isinstance(ft, ctype.Func) or self.cls(ft.ret) != "int" or self._wide(ft.ret):
            return None
        inner = _strip_parens(_inner(c)[0])
        if inner.get("kind") != "ImplicitCastExpr" or inner.get("castKind") != "FunctionToPointerDecay":
            return None
        target = _strip_parens(_inner(inner)[0])
        if target.get("kind") != "DeclRefExpr" or target["referencedDecl"].get("kind") != "FunctionDecl":
            return None
        own = self.resolve(self.ty(target))
        if isinstance(own, ctype.Func) and self._wide(own.ret):
            return self._canon_type(own.ret)
        sym = self._callee_symbol(target)
        if sym in getattr(self.program, "returns_64", ()):
            own_f = self.program.lookup(self.unit, sym)
            if own_f is not None and self._wide(own_f.sig.ret):
                return self._canon_type(own_f.sig.ret)
            return ctype.Base("long long")
        return None

    def _wide_call(self, n: dict) -> bool:
        while n.get("kind") in ("ParenExpr", "ImplicitCastExpr", "CStyleCastExpr"):
            if n.get("kind") == "CStyleCastExpr" and self.cls(self.ty(n)) != "int":
                return False
            n = _inner(n)[0]
        if n.get("kind") != "CallExpr":
            return False
        c = _strip_parens(_inner(n)[0])
        if self._wide_cast_callee(c) is not None or self._double_call(n):
            return True
        if c.get("kind") == "ImplicitCastExpr" and c.get("castKind") == "FunctionToPointerDecay":
            target = _strip_parens(_inner(c)[0])
            if target.get("kind") == "DeclRefExpr" and target["referencedDecl"].get("kind") == "FunctionDecl":
                return self._callee_symbol(target) in getattr(self.program, "returns_64", ())
        return False

    def _double_call(self, n: dict) -> bool:
        """N calls a function that returns a double, which the C declares as an integer or a pointer: the
        register holds the double's 64 bits (rac2's func_L14_0042D018 keeps one in a `void *`)."""
        n = _strip_parens(n)
        if n.get("kind") != "CallExpr" or self.cls(self.ty(n)) not in ("int", "ptr"):
            return False
        c = _strip_parens(_inner(n)[0])
        target = _strip_parens(_inner(c)[0]) if c.get("castKind") == "FunctionToPointerDecay" else {}
        if target.get("kind") != "DeclRefExpr" or target["referencedDecl"].get("kind") != "FunctionDecl":
            return False
        callee = self.program.lookup(self.unit, self._callee_symbol(target))
        return callee is not None and self.sig_cls(callee.sig.ret) == "double"

    def _wide_value(self, n: dict, t: ctype.Type) -> str:
        """N as the 64-bit value T that the EE's register holds: a "returns_64" call's result, a local kept 64-bit
        or a widened parameter all their bits; an unsigned int or a pointer sign-extended from 32 bits, as every
        32-bit load and operation leaves it (lui/ori, addiu, lw, addu), where C's conversion would zero-extend it: an
        unsigned wide local's other values (RibbonTrailDraw's `color = (color & 0xFFFFFF) + (a << 24)` is
        sign-extended in the register, where FastTweenColor's colour is zero-extended), a wide result's other return
        values. Anything else converts as C converts it (a signed int: sign-extended already)."""
        whole = self._wide_name(n)
        if whole is not None:
            return f"({self.host(ctype.strip_quals(t))})({whole})"
        if self._sign_extends(n):
            return f"({self.host(ctype.strip_quals(t))})(int32_t)({self.rv(n)})"
        return self.convert(n, t)

    def _sign_extends(self, n: dict) -> bool:
        """N is an unsigned int or a pointer (not a "returns_64" call's result) that the EE keeps sign-extended in a
        register, where C's conversion to 64 bits would zero-extend it (_wide_value). A signed or narrower value
        converts as the register holds it already."""
        if self._wide_call(n) or self._wide_name(n) is not None:
            return False
        if self.cls(self.ty(n)) == "ptr":
            return True
        r = self.resolve(self.ty(n))
        return isinstance(r, ctype.Base) and r.name in ("unsigned int", "unsigned")

    def _wide_name(self, n: dict) -> str | None:
        """The host name of the local kept 64-bit (returns_64) or the widened parameter (widen_forwarded) that N reads
        as it is: through parentheses, reads, NoOp casts and conversions between 32-bit integers, which are no
        instruction on the EE. None for anything else."""
        if self.fn is None or not (self.fn.wide or self.fn.wide_params):
            return None
        while _inner(n) and (n.get("kind") == "ParenExpr" or (n.get("kind") in ("ImplicitCastExpr", "CStyleCastExpr")
                                                               and (n.get("castKind") in ("LValueToRValue", "NoOp")
                                                                    or (n.get("castKind") == "IntegralCast"
                                                                        and self._is_int32(self.ty(n)))))):
            n = _inner(n)[0]
        ref = n.get("referencedDecl", {}) if n.get("kind") == "DeclRefExpr" else {}
        if ref.get("id") in self.fn.wide or ref.get("id") in self.fn.wide_params:
            return self.fn.host.get(ref.get("id"))
        return None

    def _is_int32(self, t: ctype.Type) -> bool:
        r = self.resolve(t)
        return isinstance(r, ctype.Base) and r.name in ("int", "signed int", "unsigned int", "unsigned")

    def _holds_wide(self, t: ctype.Type, n: dict) -> bool:
        """A local of type T that is set to the call N holds the 64 bits of the call's register."""
        return self._double_call(n) if self.cls(t) == "ptr" else self._is_int32(t) and self._wide_call(n)

    def _wide_locals(self, body: dict) -> set:
        wide = set()
        # Locals the original keeps in a stack slot across calls (hostgen.json "spilled_locals"): GCC stores the
        # 32-bit value it believes the result is (sw) and loads it back sign-extended (lw), so the 64 bits are gone.
        spilled = set(getattr(self.program, "spilled_locals", {}).get(self.fn.name, ()))
        stack = [body]
        while stack:
            n = stack.pop()
            k = n.get("kind")
            if k == "VarDecl" and n.get("init") and n["id"] not in self.fn.memory and n.get("storageClass") not in ("static", "extern"):
                init = [c for c in _inner(n) if c.get("kind") not in ("AlignedAttr", "AsmLabelAttr", "SectionAttr")]
                if init and self._holds_wide(self.ty(n), init[0]) and n.get("name") not in spilled:
                    wide.add(n["id"])
            elif k == "BinaryOperator" and n.get("opcode") == "=":
                a, b = _inner(n)
                a = _strip_parens(a)
                if a.get("kind") == "DeclRefExpr" and a["referencedDecl"].get("kind") == "VarDecl":
                    vid = a["referencedDecl"]["id"]
                    if (vid not in self.fn.memory and self._holds_wide(self.ty(a), b)
                            and a["referencedDecl"].get("name") not in spilled):
                        wide.add(vid)
            stack.extend(_inner(n))
        return wide

    def local_decl(self, d: dict, depth: int) -> list[str]:
        pad = "    " * depth
        k = d.get("kind")
        if k != "VarDecl":  # types are written before the function (_local_types)
            return []
        fn = self.fn
        t = self.ty(d)
        name = d.get("name", "v")
        init = [c for c in _inner(d) if c.get("kind") not in ("AlignedAttr", "AsmLabelAttr", "SectionAttr")]
        init = init[0] if (d.get("init") and init) else None
        if d.get("storageClass") == "extern":
            return []
        if d["id"] in fn.label_arrays:
            return []  # a computed goto's table: its gotos are switches (_indirect_goto)
        if d["id"] in fn.statics:
            return []  # set up in the prologue
        if d["id"] in fn.vla:
            return [pad + self._vla_decl(d)]
        if d["id"] in fn.memory:
            if init is None:
                return []
            return [pad + self._store_init(t, self._mem_addr(d["id"]), init)]
        if d.get("storageClass") == "static":
            fn.host[d["id"]] = name
            text = f"static {self.declare(t, name)}"
            if init is not None:
                value = self.initializer(init, t)
                if "GSTR" in value or "G(" in value:
                    raise Unsupported(f"static local {name} initialised with an address")
                text += f" = {value}"
            return [pad + text + ";"]
        fn.host[d["id"]] = name
        if d["id"] in fn.wide:
            t = ctype.Base("long long")
            if init is not None and (self._sign_extends(init) or self._wide_name(init) is not None):
                return [pad + f"{self.declare(t, name)} = {self._wide_value(init, t)};"]
        text = self.declare(t, name)
        kind = self.cls(t)
        if init is not None:
            text += f" = {self.initializer(init, t)}"
        elif kind != "valist":  # va_start sets a va_list
            # A local the source leaves unset starts at zero. Reading it unset is undefined in the
            # host's C, and Clang drops the code that does: a branch on it (both arms one store,
            # retail's FUN_L00_00269d20) went the other way and every spark took the collision
            # arm; a loop passing it to a call (replenish_hero_drones' first spawn) was removed,
            # the ammo spent and no drone made. The console read whatever a register held there;
            # zero at least runs the code the source wrote.
            text += " = {0}" if kind in ("rec", "arr") else " = 0"
        return [pad + text + ";"]

    def initializer(self, init: dict, t: ctype.Type) -> str:
        k = init.get("kind")
        if k == "InitListExpr":
            r = self.resolve(t)
            items = _inner(init)
            if "array_filler" in init and not items:
                # A partly initialised array: Clang gives the filler (the zeros after the last
                # element), then the elements, under array_filler and no inner.
                items = init["array_filler"][1:]
            if isinstance(r, ctype.Arr):
                parts = [self.initializer(i, r.of) for i in items]
                return "{" + ", ".join(parts) + "}" if parts else "{0}"
            if self.cls(t) == "rec":
                fields = self._record_fields(r)
                if init.get("field"):  # a union: the member initialised
                    name = init["field"].get("name", "")
                    ft = self._field_type(r, name)
                    if not name:
                        # A member with no name (a struct of the union's own fields) has no designator:
                        # the first member takes the value without one.
                        if fields[0][0]:
                            raise Unsupported("an initializer for a member with no name that is not the first")
                        return "{ " + (self.initializer(items[0], ft) if items else "0") + " }"
                    return "{ ." + name + " = " + (self.initializer(items[0], ft) if items else "0") + " }"
                parts = []
                for item, (fname, ft) in zip(items, fields):
                    parts.append(self.initializer(item, ft))
                return "{" + ", ".join(parts) + "}" if parts else "{0}"
            return self.convert(items[0], t) if items else "0"
        if k == "ImplicitValueInitExpr":
            return "{0}" if self.cls(t) in ("rec", "arr") else "0"
        if k == "StringLiteral" and self.cls(t) == "arr":
            return init["value"]
        return self.convert(init, t)

    def _record_decl(self, r: ctype.Type) -> dict | None:
        if not isinstance(r, ctype.Base):
            return None
        word, _, tag = r.name.partition(" ")
        for d in self.decls.values():
            if d.get("kind") == "RecordDecl" and d.get("completeDefinition") and self.record_tag(d) == tag:
                return d
        for d in self.decls.values():
            if d.get("kind") == "RecordDecl" and d.get("completeDefinition") and ctype.anon_tag(
                    f"{d.get('_file', '')}:{d.get('_line', 0)}:{d.get('_col', 0)}") == tag:
                return d
        return None

    def _record_fields(self, r: ctype.Type) -> list[tuple[str, ctype.Type]]:
        d = self._record_decl(r)
        if d is None:
            raise Unsupported(f"initialiser for an unknown record {r}")
        out = []
        for c in _inner(d):
            if c.get("kind") == "FieldDecl":
                out.append((c.get("name", ""), self.ty(c)))
        return out

    def _field_type(self, r: ctype.Type, name: str) -> ctype.Type:
        for fname, ft in self._record_fields(r):
            if fname == name:
                return ft
        raise Unsupported(f"no field {name}")

    # ---- Expressions ----

    def convert(self, n: dict, t: ctype.Type) -> str:
        """n as a value of type t (an assignment's or a return's conversion)."""
        c = self.cls(t)
        v = self.rv(n)
        if c in ("rec", "arr", "valist", "void"):
            return v
        if c == "ptr":
            return f"(gaddr)({v})"
        return f"({self.host(ctype.strip_quals(t))})({v})"

    def rv(self, n: dict) -> str:
        edits = self.wide_at.get(id(n))
        if not edits or n.get("valueCategory") == "lvalue":
            return self._rv(n)
        # asm.wide: a value the port gives another one for (wide_c.py)
        t = self.ty(n)
        update = [e for e in edits if e[0] in wide_c.OF_AN_UPDATE]
        v = self._room_update(n, update) if update else self._rv(n)
        for kind, table, arg in edits:
            if kind == "also":
                value, times = arg
                given = self.rv(value) + (f" * {times}" if times != 1 else "")
                v = f"((void){self._room_value('also', table, given)}, {v})"
            elif kind not in wide_c.OF_AN_UPDATE:
                v = self._room_value(kind, table, v)
                v = v if self.cls(t) == "ptr" else f"({self._room_type(t)}){v}"
        return v

    def _room_type(self, t: ctype.Type) -> str:
        """The type of a value the port gives for one of type T: a char's or a short's keeps the width of the
        register it is in (the talking bits of 16 players are one byte's and a byte's of the port)."""
        name = self.resolve(t).name if self.cls(t) == "int" else ""
        return "int" if "char" in name or "short" in name else self.host(ctype.strip_quals(t))

    def _room_call(self, name: str, *args: str) -> str:
        """A call of one of the port's functions asm.wide names."""
        self.wide_calls.add(name)
        return f"{self.program.rooms.call[name]}({', '.join(args)})"

    def _room_value(self, kind: str, table: str, v: str) -> str:
        """What the port has for a value: "address" with its table, or the function the kind names."""
        if table:
            return self._room_call("address", f"(uint32_t)({v})", str(self.program.rooms.tables[table].id))
        return self._room_call(kind, v)

    def _room_update(self, n: dict, edits: list[tuple]) -> str:
        """An assignment, an operator as |=, or ++: what it reads and what it stores go through the port."""
        target, *rest = _inner(n)
        lv, t = self.lv(target), self.ty(target)
        if self.cls(t) != "int":
            raise Unsupported(f"{wide_c.NO_PLACE}`{wide_c.text(n)}` is of no whole number")
        host, op = self.host(ctype.strip_quals(t)), n["opcode"]
        place, ref = ("", lv.text) if lv.addr is None else (f"gaddr wa_ = (gaddr)({lv.addr}); ", self.gref(t, "wa_"))
        tables = {kind: table for kind, table, _ in edits}
        was, now = ref, self.rv(rest[0]) if rest else "1"
        if "load" in tables:
            was = f"({self._room_type(t)}){self._room_value('load', tables['load'], ref)}"
        if op != "=":
            now = f"wv_ {op[0] if op in ('++', '--') else op[:-1]} ({now})"
        if "store" in tables:
            now = self._room_value("store", tables["store"], now)
        stored = f"{ref} = ({host})({now});"
        read = "" if op == "=" else f"{self._room_type(t)} wv_ = {was}; "
        return f"({{ {place}{read}{stored} {'wv_;' if n.get('isPostfix') else ''} }})"

    def _room_lv(self, n: dict, lv: LV, edits: list[tuple]) -> LV:
        """An access of one of the tables asm.wide widens: the same one, where the port has the entry."""
        addr = lv.addr
        if addr is None:
            raise Unsupported(f"{wide_c.NO_PLACE}`{wide_c.text(n)}` has no address")
        for kind, table, _ in edits:
            if kind == "ea":
                addr = self._room_call("address", addr, str(self.program.rooms.tables[table].id))
                continue
            array, slot = _inner(n)
            index = f"(uint32_t)({self.rv(slot)})"
            if kind == "index":
                offset = self._room_value(kind, table, f"{index} * {self.pointee_size(self.ty(array))}")
                addr = f"((gaddr)({self.rv(array)}) + {offset})"
                continue
            if kind == "scratch":
                addr = self._room_call("scratch", addr, index)
                continue
            # table[row][slot], of words and eight slots a row: the offset is worked out from both
            cell = _strip_casts(array)
            table_of_rows, row = _inner(cell)
            addr = (f"((gaddr)({self.rv(table_of_rows)}) + "
                    + self._room_call("rowoff", f"{index} * 4u", f"(uint32_t)({self.rv(row)}) * 32u") + ")")
        return LV(self.gref(self.ty(n), addr), addr, lv.rec)

    def _rv(self, n: dict) -> str:
        k = n.get("kind")
        m = getattr(self, f"rv_{k}", None)
        if m is None:
            if n.get("valueCategory") == "lvalue":
                return self.lv(n).text
            raise Unsupported(f"expression {k}")
        return m(n)

    def rv_IntegerLiteral(self, n: dict) -> str:
        if "_apart" in n:
            return f"OPENRAC_LITERAL({n['_apart']}, {self.rv({k: v for k, v in n.items() if k != '_apart'})})"
        v = n["value"]
        t = self.resolve(self.ty(n))
        name = t.name if isinstance(t, ctype.Base) else "int"
        if "unsigned" in name and "long long" in name:
            return f"{v}ULL"
        if "long long" in name:
            return f"{v}LL"
        if "unsigned" in name:
            return f"{v}u"
        if name == "__int128" or name == "unsigned __int128":
            return f"((openrac_s128){v}LL)"
        return v

    def rv_CharacterLiteral(self, n: dict) -> str:
        return str(n["value"])

    def rv_FloatingLiteral(self, n: dict) -> str:
        if "_apart" in n:
            return f"OPENRAC_LITERAL({n['_apart']}, {self.rv({k: v for k, v in n.items() if k != '_apart'})})"
        v = n["value"]
        if not any(ch in v for ch in ".eEn"):
            v += ".0"
        t = self.resolve(self.ty(n))
        return f"{v}f" if isinstance(t, ctype.Base) and t.name == "float" else v

    def rv_StringLiteral(self, n: dict) -> str:
        return f"GSTR({n['value']})"

    def rv_ParenExpr(self, n: dict) -> str:
        if n.get("valueCategory") == "lvalue":
            return self.lv(n).text
        return f"({self.rv(_inner(n)[0])})"

    def rv_ConstantExpr(self, n: dict) -> str:
        return re.sub(r"OPENRAC_LITERAL\(\d+, ([^()]*)\)", r"\1", self.rv(_inner(n)[0]))

    def rv_ImplicitCastExpr(self, n: dict) -> str:
        return self.cast(n, implicit=True)

    def rv_CStyleCastExpr(self, n: dict) -> str:
        return self.cast(n, implicit=False)

    def cast(self, n: dict, implicit: bool) -> str:
        kind = n["castKind"]
        child = _inner(n)[0]
        t = self.ty(n)
        if kind == "LValueToRValue":
            wide = self._wide_param(child)
            if wide is not None:
                # A parameter made 64-bit for what it passes on (program.py widen_forwarded), read as its own C type
                # where the C computes with it: the EE's 32-bit arithmetic and shifts read the register's low half
                # (DrawFramedText's `(s32)color >> 24`, a sra).
                return f"(({self.host(ctype.strip_quals(self.ty(child)))})({wide}))"
            lv = self.lv(child)
            if (lv.addr is not None and getattr(self.program, "spr_copies", False) and self._volatile_word(self.ty(child))
                    and (spr := _spr_register(lv.addr)) is not None):
                # A scratchpad DMA channel's register read by C (_spr_store): a copy is over when its
                # CHCR store returns, so CHCR reads STR clear; MADR, QWC and SADR read the function's words.
                field = self.SPR_FIELDS.get(spr & 0xFF)
                return f"((uint32_t){self._spr_local(9 if spr >= 0x1000D400 else 8, field)})" if field else "((uint32_t)0)"
            return lv.text
        if kind == "IntegralCast" and self._wide(t):
            wide = self._wide_param(child)
            if wide is not None:
                # ... and whole where the C converts it to a 64-bit integer, which is no instruction on the EE
                # (DrawFramedText's `(s64)color & ...`, an and of the register as the caller left it).
                return f"(({self.host(ctype.strip_quals(t))})({wide}))"
        if kind == "ArrayToPointerDecay":
            if self._code_variable(child):
                return self.function_value(child)
            lv = self.lv(child)
            if lv.addr is None:
                raise Unsupported("an array that is not in game memory")
            return lv.addr
        if kind == "FunctionToPointerDecay":
            return self.function_value(child)
        if kind in ("NoOp",):
            return self.rv(child)
        if kind == "ToVoid":
            return f"(void)({self.rv(child)})"
        if kind == "NullToPointer":
            return "(gaddr)0"
        tc = self.cls(t)
        v = self.rv(child)
        if tc == "ptr":
            if kind == "IntegralToPointer" and (lit := self._literal_pointer(child, t)) is not None:
                return lit
            if kind in ("BitCast", "IntegralToPointer"):
                return f"(gaddr)({v})" if kind == "IntegralToPointer" else v
            raise Unsupported(f"cast {kind} to a pointer")
        if kind == "PointerToIntegral":
            host = self.host(ctype.strip_quals(t))
            r = self.resolve(t)
            if isinstance(r, ctype.Base) and "long long" in r.name and not self._double_call(child):
                return f"(({host})(int32_t)({v}))"  # the EE sign-extends a 32-bit value
            return f"(({host})({v}))"
        if kind == "FloatingToBoolean" and self.cls(self.ty(child)) == "float" and self._ps2():
            return f"(!openrac_ps2_eq({v}, 0.0f))"  # every zero is zero (no denormals)
        if kind == "IntegralToFloating" and tc == "float" and self._ps2_int_source(self.ty(child)) and self._ps2():
            return f"openrac_ps2_itof((int32_t)({v}))"  # cvt.s.w: cut to 24 bits
        if kind in ("PointerToBoolean", "IntegralToBoolean", "FloatingToBoolean"):
            return f"(({v}) != 0)"
        if (kind == "FloatingToIntegral" and tc == "int" and self.cls(self.ty(child)) == "float"
                and self._ps2_int_source(t) and self._ps2()):
            # cvt.w.s: saturating by the sign, also for an exponent of 255 (a NaN to the host).
            return f"(({self.host(ctype.strip_quals(t))})openrac_ps2_ftoi({v}))"
        if kind == "FloatingToIntegral" and tc == "int":
            # The EE's own conversion (guest.h): C leaves a value out of the target's range
            # undefined, and the hosts differ there (x86 wraps a negative float into an unsigned
            # int, ARM gives 0), so a HUD's alpha or offset computed below zero came out different
            # on a phone.
            host = self.host(ctype.strip_quals(t))
            r = self.resolve(t)
            name = r.name if isinstance(r, ctype.Base) else ""
            if "long long" in name:
                return f"(({host})({v}))"
            if name.startswith("unsigned") and "char" not in name and "short" not in name:
                return f"(({host})openrac_f2u({v}))"
            return f"(({host})openrac_f2i({v}))"
        if kind in ("IntegralCast", "FloatingCast", "IntegralToFloating", "FloatingToIntegral", "BitCast"):
            if tc in ("rec", "arr"):
                raise Unsupported(f"cast {kind} to an aggregate")
            return f"(({self.host(ctype.strip_quals(t))})({v}))"
        raise Unsupported(f"cast {kind}")

    def _literal_pointer(self, child: dict, t) -> str | None:
        """A constant address made a pointer (`*(s32 *)0x1610A8`, `((S *)0x160F08)->f`): lowered as
        the global a name at that address would be (global_address), so in a range the levels move
        it is the loaded level's, not the executable's copy under it. A function pointer is code:
        OPENRAC_CODE in an executable function, OPENRAC_LCODE in one several levels carry. None
        when it is not a constant, or nothing relocates it (the plain address is right)."""
        address = _constant(child)
        if address is None or self.fn is None or not getattr(self.program, "relocate", None):
            return None
        address &= 0xFFFFFFFF
        r = self.resolve(t)
        pointee = self.resolve(ctype.strip_quals(r.to)) if isinstance(r, ctype.Ptr) else None
        if isinstance(pointee, ctype.Func):
            # A function's address as a number is a reference to it like its name (assembly_guard).
            named = getattr(self.program, "by_place", {}).get((-1, address))
            if named is not None and self.fn.report is not None:
                self.fn.report.calls.add(named)
            if self._relocated(address):
                text = f"OPENRAC_CODE({hexaddr(address)})"
            elif (level := self._shared_level()) is not None and _in(address, self.program.relocate):
                text = f"OPENRAC_LCODE({level}, {hexaddr(address)})"
            else:
                text = None
        else:
            text = self.global_address(address, self._exe_code_at(address))
            if text == hexaddr(address):
                text = None
        if self.fn.report is not None and (text is not None or _in(address, self.program.relocate)):
            # In the range but kept: a function of one level, written with that level's addresses.
            self.fn.report.literals.append(f"{address:#08x} -> {text or 'kept'}")
        return text

    def _exe_code_at(self, address: int) -> bool:
        """An executable function starts at `address` (its code read as data through a literal)."""
        if self.fn is None or LEVEL_NAME.match(self.fn.code):
            return False
        places = getattr(self.program, "by_place", {})
        return (-1, address) in places

    def function_value(self, n: dict) -> str:
        """The code address of a function designator, as a gaddr."""
        n = _strip_parens(n)
        if n.get("kind") == "DeclRefExpr" and (n["referencedDecl"].get("kind") == "FunctionDecl"
                                               or self._code_variable(n)):
            sym = self._callee_symbol(n)
            named = self._folded_place_name(n, sym)
            address = self.code_address(named)
            # A body that also names another place of the fold by that place's own name tells the
            # places apart itself: the folded name is its own first place, which the code forms
            # there (code_address). RegisterPartTypes stores 0x26AB10 and its copy 0x26B2B8
            # (func_L00_0026B2B8) in entries 5 and 7, and its code forms 0x26B2B8 first: the k-th
            # formation of any place put 0x26B2B8 in entry 5.
            sibling = self.fn is not None and sym in self.fn.sibling_named
            places = self._folded_places(sym) if named == sym and self.fn is not None and not sibling else []
            own_size = getattr(self.program, "sizes", {}).get(self.fn.code) or 0 if places else 0
            if places and own_size:
                # A name the catalogue folded, whose places in one program are other functions (each
                # wrapper calls its own; split_places.tsv): the place the caller's own code forms,
                # its k-th address of any of them (openrac_folded_address), this one when it forms
                # none. The first place in the level was taken before: Umbris's sea classes
                # registered a wrapper of another routine as their draw callback, and the sea was
                # never drawn.
                literal = ", ".join(f"0x{(o + 1) << 24 | a:08X}u" for o, a in places)
                taken = getattr(self.fn, "folded_addresses", None)
                if taken is None:
                    taken = self.fn.folded_addresses = {}
                k = taken.get(sym, 0)
                taken[sym] = k + 1
                return (f"openrac_folded_address((const uint32_t[]){{{literal}}}, {len(places)}, "
                        f"{self._own_address()}, {own_size}u, {k}, {address})")
            return address
        if n.get("kind") == "UnaryOperator" and n["opcode"] == "*":
            return self.rv(_inner(n)[0])
        raise Unsupported(f"function designator {n.get('kind')}")

    def code_address(self, sym: str) -> str:
        """The code address of the function sym as the function being translated forms it, as a
        gaddr: the copy in the program loaded. The assembly's translation (asmc.py) asks here too."""
        looked_up = self._looked_up(sym)
        if looked_up is not None:
            if self.fn is not None and not is_varying(sym):
                self.fn.report.calls.add(sym)
            return looked_up
        reached = sym
        # A name whose places all went to a variant (split_places.tsv) is still where it sits.
        places = self.program.code_places(sym) or list(getattr(self.program, "splits", {}).get(sym, []))
        if not places and (at := self._level_only_data(sym)) is not None:
            # A function the C declares by a datum's name (`cb = D_L39_004F2398`): where the release's build of
            # the level links it, the catalogue's function there having another name.
            places = [at]
            reached = getattr(self.program, "by_place", {}).get(at, sym)
        if self.fn is not None:
            self.fn.report.calls.add(reached)
        if not places:
            raise Unsupported(f"the address of {sym}, which has none")
        if getattr(self.program, "relocate", None) and self.fn is not None                     and not LEVEL_NAME.match(self.fn.code) and places[0][0] < 0:
            return f"OPENRAC_CODE({hexaddr(places[0][1])})"
        # A place split off as a variant of its own (split_places.tsv) is still where this name
        # sits in that level: the address the level's own instruction forms.
        places = places + [p for p in getattr(self.program, "splits", {}).get(sym, []) if p not in places]
        # An executable function whose level copies the catalogue lists under level names
        # (level_twins): those copies are its places in the levels. Going Commando v2.00's
        # thruster flame is taken by a level function; the executable's address drew it with the
        # wrong level's data.
        twin = getattr(self.program, "level_twins", {}).get(sym)
        if twin is not None:
            places = places + [p for p in twin[1] if p not in places]
        level = self._shared_level()
        copy = self._copy_places()
        rel = getattr(self.program, "relocate", None)
        if copy is not None and places[0][0] < 0 and rel and rel[0] <= places[0][1] < rel[1]:
            home, canon, size = copy
            mine = [a for o, a in places if o == home]
            if mine:
                # An executable function taken by name in code written for a level: the executable's
                # address is level code while that runs (the level's program overwrites it there). The
                # place the code forms in its level, and in another level's copy the same instructions'
                # (guest.h); of a function the catalogue folded (one name for small routines at several
                # places, the `return 0` leaf func_001E97C8), whichever of them this code forms. Where no
                # copy forms one: a function with one place there is that place relocated
                # (OPENRAC_LCODE), a folded one the executable's address (level 18 has nothing at level
                # 0's first place of func_001E9768).
                self.fn.uses_self = True
                fallback = f"OPENRAC_LCODE({home}, {hexaddr(mine[0])})" if len(mine) == 1 else hexaddr(places[0][1])
                return (f"openrac_code_formed({home}, {hexaddr(canon)}, {size}u, openrac_self_, {hexaddr(mine[0])}, "
                        f"{fallback})")
        if copy is not None and places[0][0] >= 0:
            # One C for copies at several places: the address this copy forms (guest.h).
            home, canon, size = copy
            own = next((a for o, a in places if o == home), places[0][1])
            own = getattr(self.program, "misnamed_calls", {}).get((self.fn.code, sym), own)
            self.fn.uses_self = True
            return f"openrac_code_in_copy({home}, {hexaddr(canon)}, {size}u, openrac_self_, {hexaddr(own)})"
        if level is not None and (places[0][0] >= 0 or sum(o == level for o, _ in places) == 1):
            # An executable function the levels' programs also carry (its catalogue places)
            # counts as theirs here: the copy in the level loaded, as the level's own
            # instruction forms it, not the executable's address under the level program. Not
            # one the catalogue folds at several places of a level (func_001E9768, an empty
            # routine at 43 places of level 0): which of them is the copy's own is not known
            # here, and level 18 has none at level 0's first; the executable's does the same.
            own = next((a for o, a in places if o == level), places[0][1])
            return f"OPENRAC_LCODE({level}, {hexaddr(own)})"
        # A function of one level only: the place of the other in that level (its program is
        # loaded whenever this runs), not the first level's.
        levels = {o for o, _ in self.program.run_places(self.fn.code)} if self.fn is not None else set()
        if len(levels) == 1 and min(levels) >= 0:
            here = next((a for o, a in places if o == min(levels)), None)
            if here is not None:
                return hexaddr(here)
        return hexaddr(places[0][1])

    def _looked_up(self, sym: str) -> str | None:
        """Where SYM is in the relocatable module that is loaded (modules.py): the entry of the table of places, or
        its place itself in a function that one module alone has. None for what no table has."""
        name = self.program.looked_up_name(sym)
        modules = self._own_modules()
        if name is None:
            if len(modules) > 1 and len({o for o, _ in self.program.code_places(sym)}) > 1:
                raise Unsupported(f"nothing looks up the place of {sym} in the module that is loaded")
            return None
        if len(modules) == 1 and next(iter(modules)) in self.program.looked_up[name]:
            return hexaddr(self.program.looked_up[name][next(iter(modules))])
        return f"OPENRAC_PLACE({self.program.looked_up_number(name)})"

    def _own_modules(self) -> set[int]:
        """The relocatable modules that have the function being translated; none in a program without modules."""
        if not self.program.looked_up or self.fn is None:
            return set()
        return {o for o, _ in self.program.code_places(self.fn.code) if o >= 0}

    def _own_level_name(self, sym: str) -> str:
        """hostgen.json "place_levels": another executable's level function as this program names
        it (keep_place_levels: func_L01_00519990 is func_L39_00613F20 here), a per-caller alias of
        one (func_L01_00484A80_0067EF00) too, or the name whose variants it has (split_places.tsv);
        any other name as it is."""
        if foreign_level(self.program, sym) is None:
            return sym
        alias = LEVEL_CALLER_ALIAS.fullmatch(sym)
        base = alias.group(1) if alias else sym
        if base in self.program.kind_renames:
            return self.program.kind_renames[base]
        return base if self.program.splits.get(base) else sym

    def _code_variable(self, n: dict) -> bool:
        """A variable that names code: `extern char f[] __asm__("func_L06_00300AB0")`, the way matched
        C takes a function's address. Its address is the function's, found as for a function
        designator (the copy in the level loaded), not the one place its name has."""
        n = _strip_parens(n)
        if n.get("kind") != "DeclRefExpr" or n["referencedDecl"].get("kind") != "VarDecl":
            return False
        d = self.decls.get(n["referencedDecl"]["id"])
        if d is None or d.get("storageClass") != "extern":
            return False
        sym = self.program.canonical(self._own_level_name(symbol_of(d)))
        return sym in self.program.functions and bool(self.program.code_places(sym))

    def _folded_place_name(self, ref: dict, sym: str) -> str:
        """For the address of a function: the name as written when it is one place of a function
        the catalogue folded several places of one program into (func_L00_00238128, the second
        of func_L00_00237B70's five level 0 wrappers), so the address is that place's and not
        the folded function's first (each wrapper calls another function)."""
        d = self.decls.get(ref["referencedDecl"]["id"])
        raw = symbol_of(d) if d is not None else ref["referencedDecl"].get("name", "")
        raw = self.program.aliases.get((self.unit, raw), raw)
        if program_level_unit(self.unit):
            raw = self.program.kind_renames.get(raw, raw)
        if raw == sym or raw in self.program.places:
            return sym
        named = self.program.code_places(raw)
        if len(named) != 1:
            return sym
        overlay = named[0][0]
        folded = [p for p in self.program.code_places(sym) if p[0] == overlay]
        return raw if len(folded) > 1 and named[0] in folded else sym

    def _sibling_named(self, body: dict) -> set:
        """The folded functions whose address the body also takes by the name of another of their
        places in one program (_folded_place_name): it tells their places apart itself."""
        out: set = set()
        stack = [body]
        while stack:
            n = stack.pop()
            if not isinstance(n, dict):
                continue
            if n.get("kind") == "DeclRefExpr" and (n.get("referencedDecl") or {}).get("kind") == "FunctionDecl":
                try:
                    sym = self._callee_symbol(n)
                    if self._folded_place_name(n, sym) != sym:
                        out.add(sym)
                except (KeyError, AttributeError):
                    pass
            stack.extend(c for c in n.get("inner", ()) if isinstance(c, dict))
        return out

    def _level_short_name(self, sym: str) -> str:
        return self.program.level_short_name(self.unit, sym, self.fn.code if self.fn is not None else "")

    def _callee_symbol(self, ref: dict) -> str:
        d = self.decls.get(ref["referencedDecl"]["id"])
        sym = symbol_of(d) if d is not None else ref["referencedDecl"].get("name", "")
        sym = self.program.aliases.get((self.unit, sym), sym)
        if (self.unit, sym) not in self.program.statics:
            sym = self._own_level_name(sym)
        if program_level_unit(self.unit) and sym in self.program.kind_renames and \
                (self.unit, sym) not in self.program.statics:
            sym = self.program.kind_renames[sym]
        if program_level_unit(self.unit) and (copy := self.program.level_copy_named(self.unit, sym)):
            sym = copy
        if (self.unit, sym) in self.program.statics:
            return sym
        # hostgen.json "calls_as": a level's C names a routine its level has only as a variant of
        # another name, which its own jal reaches (rac2: func_L04_002E04A8's func_L00_002B6BC8).
        if self.fn is not None:
            calls_as = getattr(self.program, "calls_as", {})
            own = LEVEL_NAME.match(self.fn.code)
            sym = calls_as.get(self.fn.code, {}).get(sym, sym)
            sym = calls_as.get(f"L{int(own.group(1)):02d}", {}).get(sym, sym) if own else sym
        miss = self.program.level_short_miss(self.unit, sym, self.fn.code if self.fn is not None else "")
        if miss is not None:
            problem = f"{LEVEL_SHORT_MISS}{sym} names no function of this file's level; it would call level 0's {miss}"
            if problem not in self.report.problems:
                self.report.problems.append(problem)
        sym = self._level_short_name(sym)
        self._other_level(sym)
        alias = None
        if self.program.caller_aliases:
            alias = CALLER_ALIAS.match(sym) or LEVEL_CALLER_ALIAS.fullmatch(sym)
        if alias and (alias.group(1) in self.program.wrap or alias.group(1) in self.program.host):
            # hostgen.json "caller_aliases": a per-caller declaration of a function the port wraps
            # or replaces (rac3's func_0038EBC8_00390768, FontPrint as func_00390768's C declares
            # it) is that function, or the call would run its own translation and miss the port's.
            # So is a level function's (func_L01_004C5858_003F08C8, the list swap in the level's
            # main loop: the window was not told of each new list and kept the old ones' commands).
            sym = alias.group(1)
        own = self.program.grouped(self.unit, sym)
        if own != sym and own in self.program.functions:
            return own  # the unit's group (a separate program) has its own
        alias = CALLER_ALIAS.match(sym) if self.program.group_of(self.unit) else None
        if alias:
            # A per-caller alias of a function (rac3's `func_003AE240_003B3910`, another declaration
            # of one function) in a group's unit: the group's function at that place, if it has one.
            own = self.program.grouped(self.unit, alias.group(1))
            if own in self.program.functions:
                return own
        sym = self.program.canonical(sym)
        f = self.program.functions.get(sym)
        if f is None or (f.unit is None and sym not in self.program.host):
            for g in self.program.groups:
                other = f"{sym}__{g['suffix']}"
                if other in self.program.functions:
                    return other  # only a group defines it
        return sym

    def rv_DeclRefExpr(self, n: dict) -> str:
        ref = n["referencedDecl"]
        kind = ref.get("kind")
        if kind == "EnumConstantDecl":
            return self.const_names.get(ref["name"], ref["name"])
        if kind == "FunctionDecl":
            return self.function_value(n)
        return self.lv(n).text

    def _ps2(self) -> bool:
        """Whether this function's float arithmetic is the EE's (hostgen.json "ps2_float")."""
        if self.fn is None:
            return False
        names = getattr(self.program, "ps2_float", ())
        # A release's assembly-only function is spelled FUN_ (PAL's FUN_002A0F68, v1.01's func_002A05A8,
        # the animation step), and the list says func_ at its address: the same function. Unmatched, its
        # candidate C divided by a zero rate into infinity, then NaN, and stepped frames for ever (T-38).
        code = "func_" + self.fn.code[4:] if self.fn.code.startswith("FUN_") else self.fn.code
        if code not in names and not (self.fn.static and self.fn.name in self._ps2_statics(names)):
            return False
        self.uses_ps2 = True
        return True

    def _ps2_statics(self, names) -> set[str]:
        """The static helpers of the candidate C written for a function hostgen.json "ps2_float"
        names: they compute as the EE does too. Such C is that routine's arithmetic split up (a
        functional candidate's vector helpers, a callee it writes out). prep.py pastes each
        candidate file at the end of the unit with its own names suffixed _hcN: the helpers of
        block N go with the functions block N defines. A static helper of vector-unit assembly
        (vu0.h's vec_add_ab) that such a function calls is its arithmetic too."""
        if self._ps2_statics_cache is None:
            blocks: dict[int, set[str]] = {}
            ps2_blocks: set[int] = set()
            block = None
            for decl in _inner(self.ast):
                name = decl.get("name") or ""
                m = re.search(r"_hc(\d+)$", name)
                if m:
                    block = int(m[1])
                if block is None or decl.get("kind") != "FunctionDecl" or not has_body(decl):
                    continue
                if decl.get("storageClass") == "static":
                    blocks.setdefault(block, set()).add(symbol_of(decl))
                elif self._defined_symbol(decl) in names:
                    ps2_blocks.add(block)
            self._ps2_statics_cache = set().union(*(blocks.get(b, set()) for b in ps2_blocks))
            self._ps2_statics_cache |= self._ps2_vector_helpers(names)
        return self._ps2_statics_cache

    def _ps2_vector_helpers(self, names) -> set[str]:
        """The unit's static vector helpers that a "ps2_float" function reaches: those with inline
        assembly, and vu0.h's, which are plain C here. With hostgen.json "ps2_float_helpers" every
        static helper it reaches: the compiler inlined them into it."""
        calls: dict[str, set[str]] = {}
        vector: set[str] = set()
        reached: set[str] = set()

        def visit(node: dict, into: str) -> None:
            if node.get("kind") == "GCCAsmStmt":
                vector.add(into)
            ref = node.get("referencedDecl") or {}
            if ref.get("kind") == "FunctionDecl":
                calls[into].add(ref.get("name") or "")
            for child in _inner(node):
                visit(child, into)

        for decl in _inner(self.ast):
            if decl.get("kind") != "FunctionDecl" or not has_body(decl):
                continue
            static = decl.get("storageClass") == "static"
            name = decl.get("name") or ""
            calls.setdefault(name, set())
            visit(decl, name)
            if static and (str(decl.get("_file", "")).endswith("vu0.h")
                           or self.program.ps2_float_helpers):
                vector.add(name)
            if not static and self._defined_symbol(decl) in names:
                reached.add(name)
        todo = list(reached)
        while todo:
            for name in calls.get(todo.pop(), ()):
                if name in calls and name not in reached:
                    reached.add(name)
                    todo.append(name)
        return {symbol_of(decl) for decl in _inner(self.ast)
                if decl.get("kind") == "FunctionDecl" and decl.get("storageClass") == "static"
                and decl.get("name") in reached & vector}

    def _ps2_binary(self, op: str, x: str, y: str) -> str | None:
        """A float operator as the EE's (openrac/ps2float.h): arithmetic cuts its result (but between two
        literals, which the game's compiler worked out: folded_float),
        comparisons are of sign and magnitude with every zero equal (c.lt.s, c.le.s, c.eq.s). The
        operands stay in source order (a > b is gt(a, b), not lt(b, a)): with a call on each side,
        the left one is made first, as the game's code makes it."""
        if op in PS2_ARITH:
            return folded_float(op, x, y) or f"{PS2_ARITH[op]}({x}, {y})"
        return {"<": f"openrac_ps2_lt({x}, {y})", ">": f"openrac_ps2_gt({x}, {y})",
                "<=": f"openrac_ps2_le({x}, {y})", ">=": f"openrac_ps2_ge({x}, {y})",
                "==": f"openrac_ps2_eq({x}, {y})", "!=": f"(!openrac_ps2_eq({x}, {y}))"}.get(op)

    def _ps2_int_source(self, t: ctype.Type) -> bool:
        """An integer the EE converts to or from a float with cvt.s.w / cvt.w.s: a signed one of
        32 bits or fewer, or a narrower unsigned one (an unsigned int or a 64-bit integer takes
        other code: the conversions of guest.h, as in any function)."""
        r = self.resolve(ctype.strip_quals(t))
        name = r.name if isinstance(r, ctype.Base) else ""
        return name.startswith("enum ") or name in (
            "int", "signed int", "signed", "short", "signed short", "short int", "signed short int",
            "signed char", "char", "unsigned char", "unsigned short", "unsigned short int", "_Bool",
            "s8", "s16", "s32", "u8", "u16")

    def rv_UnaryOperator(self, n: dict) -> str:
        op = n["opcode"]
        child = _inner(n)[0]
        if op == "!" and self.cls(self.ty(child)) == "float" and self._ps2():
            return f"openrac_ps2_eq({self.rv(child)}, 0.0f)"  # every zero is zero (no denormals)
        if op == "&":
            c = _strip_parens(child)
            if c.get("kind") == "DeclRefExpr" and (c["referencedDecl"].get("kind") == "FunctionDecl"
                                                   or self._code_variable(c)):
                return self.function_value(c)
            lv = self.lv(child)
            if lv.addr is None:
                raise Unsupported("the address of a host local")
            return f"((gaddr)({lv.addr}))"
        if op == "*":
            return self.lv(n).text
        if op in ("++", "--"):
            lv = self.lv(child)
            t = self.ty(child)
            if self.cls(t) == "ptr":
                step = self.pointee_size(t)
                sign = "+" if op == "++" else "-"
                if n.get("isPostfix"):
                    return f"(({lv.text} {sign}= {step}) {'-' if sign == '+' else '+'} {step})"
                return f"({lv.text} {sign}= {step})"
            if self.cls(t) == "float" and self._ps2():
                # add.s and sub.s of 1.0, as the compound assignments (rv_CompoundAssignOperator)
                name = PS2_ARITH[op[0]]
                place, ref = "", lv.text
                if lv.addr is not None:  # read and written once, through its address
                    place, ref = f"gaddr pa_ = (gaddr)({lv.addr}); ", self.gref(t, "pa_")
                if n.get("isPostfix"):
                    return f"({{ {place}float pv_ = {ref}; {ref} = {name}(pv_, 1.0f); pv_; }})"
                return f"({{ {place}{ref} = {name}({ref}, 1.0f); }})"
            return f"({lv.text}{op})" if n.get("isPostfix") else f"({op}{lv.text})"
        if op in ("-", "+", "~", "!"):
            return f"({op}{self.rv(child)})"
        if op == "__extension__":
            return self.rv(child)
        raise Unsupported(f"unary {op}")

    def _volatile_word(self, t: ctype.Type) -> bool:
        """Whether T is a volatile 32-bit integer (written through a typedef or not)."""
        if self.cls(t) != "int":
            return False
        quals = set(getattr(t, "quals", ())) | set(getattr(self.resolve(t), "quals", ()))
        host = ctype.host(self.resolve(t))
        return "volatile" in quals | set(self.host(t).split()) and host.split()[-1] in (
            "int", "int32_t", "uint32_t", "openrac_u32", "openrac_s32") and "long" not in host and "short" not in host

    # The scratchpad DMA channels' registers C writes (rv_BinaryOperator): by their offset from the
    # channel's CHCR, the words kept as the function's locals.
    SPR_FIELDS = {0x10: "madr", 0x20: "qwc", 0x30: "tadr", 0x80: "sadr"}

    def _spr_local(self, ch: int, field: str) -> str:
        """The function's own word for a scratchpad DMA channel's register (declared in its
        prologue, _function_body)."""
        if self.fn.spr_used is None:
            self.fn.spr_used = set()
        self.fn.spr_used.add(ch)
        return f"openrac_spr{ch}_{field}"

    def _spr_store(self, spr: int, value: str) -> str:
        """C for a store of VALUE to the scratchpad DMA register at SPR: a word kept, the copy a CHCR
        with STR starts (as openrac_spr_copy, ee_ops.h), or nothing for a register the copies do not use."""
        ch = 9 if spr >= 0x1000D400 else 8
        off = spr & 0xFF
        if off in self.SPR_FIELDS:
            return f"({self._spr_local(ch, self.SPR_FIELDS[off])} = (uint32_t)({value}))"
        if off:
            return f"((void)({value}))"
        madr, qwc, sadr = (self._spr_local(ch, f) for f in ("madr", "qwc", "sadr"))
        memory = "GREF(uint64_t, (gaddr)(((" + madr + " + 16u * spr_k_) & 0x01FFFFF0u) + spr_j_))"
        pad = "GREF(uint64_t, (gaddr)(0x70000000u + ((" + sadr + " + 16u * spr_k_) & 0x3FF0u) + spr_j_))"
        move = f"{pad} = {memory};" if ch == 9 else f"{memory} = {pad};"
        return (f"({{ uint32_t spr_c_ = (uint32_t)({value}); if (spr_c_ & 0x100u) {{ "
                f"if ((spr_c_ >> 2) & 3u) {{ extern void openrac_ee_dma_register(const char *, uint32_t, uint32_t); "
                f"openrac_ee_dma_register(\"{self.fn.name}\", 0u, {spr & ~0xFF:#010x}u); }} else {{ "
                f"uint32_t spr_n_ = {qwc} & 0xFFFFu; "
                f"for (uint32_t spr_k_ = 0; spr_k_ < spr_n_; spr_k_++) for (uint32_t spr_j_ = 0; spr_j_ < 16u; spr_j_ += 8u) {move} "
                f"{madr} += 16u * spr_n_; {sadr} += 16u * spr_n_; {qwc} = 0; }} }} }})")

    def _spr_dynamic_store(self, addr: str, value: str) -> str:
        """C for a volatile word store to ADDR, an address known only when it runs: a scratchpad DMA
        channel's register there is _spr_store's, any other address a plain store."""
        k = self._spr_serial = getattr(self, "_spr_serial", 0) + 1
        a, v = f"spr_a{k}_", f"spr_v{k}_"
        cases = []
        for ch in (8, 9):
            arms = " else ".join(f"if (({a} & 0xFFu) == {off:#x}u) {self._spr_store(base + off, v)};"
                                 for base in (0x1000D400 if ch == 9 else 0x1000D000,)
                                 for off in (0x00, *self.SPR_FIELDS))
            cases.append(f"{{ {arms} }}")
        return (f"({{ gaddr {a} = (gaddr)({addr}); uint32_t {v} = (uint32_t)({value}); "
                f"if (({a} & 0xFFFFFB00u) == 0x1000D000u) {{ if ({a} & 0x400u) {cases[1]} else {cases[0]} }} "
                f"else GREF(volatile uint32_t, {a}) = {v}; {v}; }})")

    def rv_BinaryOperator(self, n: dict) -> str:
        op = n["opcode"]
        a, b = _inner(n)
        if op == "=":
            lv = self.lv(a)
            sa = _strip_parens(a)
            if sa.get("kind") == "DeclRefExpr" and sa["referencedDecl"].get("id") in self.fn.wide:
                return f"({lv.text} = {self._wide_value(b, ctype.Base('long long'))})"
            ta = self.ty(a)
            if (lv.addr is not None and getattr(self.program, "spr_copies", False) and self._volatile_word(ta)
                    and (spr := _spr_register(lv.addr)) is not None):
                # A scratchpad DMA channel's register written by C at a constant address, as the
                # kernels' are (asmc.py): there is no DMA controller and no register page behind it.
                # MADR, QWC, SADR and TADR are the function's own words (_spr_local), and the CHCR
                # store with STR is the copy itself, over before the next statement, so the C's
                # poll of STR or QWC reads it done (Going Commando's GS slot allocator
                # func_002F35B0, the SDK's MPEG library). A start in any other mode than normal (a
                # tag chain) stops the game (openrac_ee_dma_register).
                value = self.convert(b, ta)
                return self._spr_store(spr, value)
            if (lv.addr is not None and getattr(self.program, "spr_copies", False) and self._volatile_word(ta)
                    and not re.fullmatch(r"[\s()]*(?:\((?:gaddr|uint32_t|openrac_u32|unsigned int|int)\)\s*)*\(?\s*"
                                         r"(?:0[xX][0-9a-fA-F]+|\d+)[uUlL]*\s*\)?[\s)]*", lv.addr)):
                # A volatile word stored through a pointer the translation cannot follow: a register
                # block's base in a local (Going Commando's CollLine, func_002761F8, writes toSPR's
                # registers through `d[8]`, `d[32]`, `d[4]`, `d[0]`). Where it lands in a scratchpad
                # DMA channel's registers it is the same words and copy as a constant address's
                # (_spr_store); anywhere else it is the store it says.
                return self._spr_dynamic_store(lv.addr, self.convert(b, ta))
            return f"({lv.text} = {self.convert(b, ta)})"
        if op in ("+", "-"):
            ta, tb = self.ty(a), self.ty(b)
            pa, pb = self.cls(ta) == "ptr", self.cls(tb) == "ptr"
            if pa and pb and op == "-":
                return f"((int32_t)((gaddr)({self.rv(a)}) - (gaddr)({self.rv(b)})) / (int32_t){self.pointee_size(ta)})"
            code = self._code_as_data(a) if pa else None
            if code is not None:
                # An address inside a function the C declares as data (an entry 8 bytes into
                # what the catalogue starts earlier): a code address, relocated as one, offset
                # included, so a loaded level gives its own copy of the code.
                return f"OPENRAC_CODE((gaddr)({hexaddr(code)}) {op} (gaddr)({self.rv(b)}) * {self.pointee_size(ta)})"
            if pa:
                return f"((gaddr)({self.rv(a)}) {op} (gaddr)({self.rv(b)}) * {self.pointee_size(ta)})"
            if pb:
                return f"((gaddr)({self.rv(b)}) + (gaddr)({self.rv(a)}) * {self.pointee_size(tb)})"
        if (self.cls(self.ty(a)) == "float" and self.cls(self.ty(b)) == "float"
                and op in (*PS2_ARITH, "<", ">", "<=", ">=", "==", "!=") and self._ps2()):
            return self._ps2_binary(op, self.rv(a), self.rv(b))
        if op == "/" and self.cls(self.ty(n)) == "float":
            return f"openrac_fdiv({self.rv(a)}, {self.rv(b)})"  # the EE's divide (guest.h)
        helper = self._int_divide(op, self.ty(n), b)
        if helper:
            return f"{helper}({self.rv(a)}, {self.rv(b)})"
        if op in ("<<", ">>"):
            return f"({self.rv(a)} {op} {self._shift_count(self.ty(n), b)})"
        return f"({self.rv(a)} {op} {self.rv(b)})"

    def _shift_count(self, t: ctype.Type, count: dict) -> str:
        """COUNT for a shift of a T: the EE uses only its low 5 bits, or 6 for 64 bits. A larger one is
        undefined in the host's C. An __int128's shift is a library call that takes the whole count."""
        r = self.resolve(t)
        if _constant(_strip_casts(count)) is not None or "__int128" in getattr(r, "name", ""):
            return self.rv(count)
        return f"({self.rv(count)} & {63 if self._wide(t) else 31})"

    def _int_divide(self, op: str, t: ctype.Type, divisor: dict) -> str | None:
        """The EE's divide for a 32-bit int's / or % by a divisor that is not a constant (guest.h, openrac_sdiv):
        it does not trap on zero, where the host's would."""
        if op not in ("/", "%") or _constant(_strip_casts(divisor)) is not None:
            return None
        c = self.canon(ctype.strip_quals(t))
        if c in ("int", "signed int", "s32"):
            return "openrac_sdiv" if op == "/" else "openrac_smod"
        if c in ("unsigned int", "u32"):
            return "openrac_udiv" if op == "/" else "openrac_umod"
        return None

    def rv_CompoundAssignOperator(self, n: dict) -> str:
        op = n["opcode"]
        a, b = _inner(n)
        lv = self.lv(a)
        ta = self.ty(a)
        if self.cls(ta) == "ptr" and op in ("+=", "-="):
            return f"({lv.text} {op} (gaddr)({self.rv(b)}) * {self.pointee_size(ta)})"
        if (op[:-1] in PS2_ARITH and self.cls(ta) == "float" and self.cls(self.ty(b)) == "float"
                and self._ps2()):
            if lv.addr is not None:  # read and written once, through its address
                ref = self.gref(ta, "pa_")
                return f"({{ gaddr pa_ = (gaddr)({lv.addr}); {ref} = {PS2_ARITH[op[:-1]]}({ref}, {self.rv(b)}); }})"
            return f"({lv.text} = {PS2_ARITH[op[:-1]]}({lv.text}, {self.rv(b)}))"
        if (op[:-1] in PS2_ARITH and self._ps2_int_source(ta) and self.cls(self.ty(b)) == "float"
                and self._ps2()):
            # an integer worked on as a float: cvt.s.w, the operation, cvt.w.s
            place, ref = "", lv.text
            if lv.addr is not None:
                place, ref = f"gaddr pa_ = (gaddr)({lv.addr}); ", self.gref(ta, "pa_")
            value = f"{PS2_ARITH[op[:-1]]}(openrac_ps2_itof((int32_t)({ref})), {self.rv(b)})"
            return f"({{ {place}{ref} = ({self.host(ctype.strip_quals(ta))})openrac_ps2_ftoi({value}); }})"
        if op == "/=" and self.cls(ta) == "float" and self.cls(self.ty(b)) == "float":
            return f"({lv.text} = openrac_fdiv({lv.text}, {self.rv(b)}))"
        helper = self._int_divide(op[:-1], ta, b) if self.cls(self.ty(b)) != "float" else None
        if helper and lv.addr is None:
            return f"({lv.text} = {helper}({lv.text}, {self.rv(b)}))"
        if helper:   # read and written once, through its address
            ref = self.gref(ta, "pa_")
            return f"({{ gaddr pa_ = (gaddr)({lv.addr}); {ref} = {helper}({ref}, {self.rv(b)}); }})"
        if op in ("<<=", ">>="):
            return f"({lv.text} {op} {self._shift_count(ta, b)})"
        return f"({lv.text} {op} {self.rv(b)})"

    def rv_ConditionalOperator(self, n: dict) -> str:
        c, a, b = _inner(n)
        t = self.ty(n)
        if self.cls(t) == "ptr":
            return f"({self.rv(c)} ? (gaddr)({self.rv(a)}) : (gaddr)({self.rv(b)}))"
        return f"({self.rv(c)} ? {self.rv(a)} : {self.rv(b)})"

    def rv_UnaryExprOrTypeTraitExpr(self, n: dict) -> str:
        name = n.get("name")
        if name not in ("sizeof", "alignof", "__alignof"):
            raise Unsupported(name)
        if "argType" in n:
            t = ctype.parse(n["argType"]["qualType"])
        else:
            t = self.ty(_inner(n)[0])
        word = "sizeof" if name == "sizeof" else "_Alignof"
        return f"((unsigned int){word}({self.host(ctype.strip_quals(t))}))"

    def rv_StmtExpr(self, n: dict) -> str:
        lines = self.compound(_inner(n)[0], 1)
        return "({ " + " ".join(line.strip() for line in lines[1:-1]) + " })"

    def rv_ImplicitValueInitExpr(self, n: dict) -> str:
        return "0"

    def rv_PredefinedExpr(self, n: dict) -> str:
        return self.rv(_inner(n)[0])

    def rv_VAArgExpr(self, n: dict) -> str:
        ap = self.lv(_inner(n)[0]).text
        t = self.ty(n)
        c = self.cls(t)
        host = "gaddr" if c == "ptr" else self.host(ctype.strip_quals(t))
        return f"__builtin_va_arg({ap}, {host})"

    def rv_CallExpr(self, n: dict) -> str:
        return self.call(n)

    def rv_MemberExpr(self, n: dict) -> str:
        """A member of a record that is a value itself (a call's result): not an lvalue, so Clang
        writes no load around it."""
        return self.lv_member(n).text

    # ---- Lvalues ----

    def lv(self, n: dict) -> LV:
        lv = self._lv(n)
        edits = self.wide_at.get(id(n))
        return self._room_lv(n, lv, edits) if edits else lv

    def _lv(self, n: dict) -> LV:
        k = n.get("kind")
        if k == "ParenExpr":
            return self.lv(_inner(n)[0])
        if k == "DeclRefExpr":
            return self.lv_decl(n)
        if k == "MemberExpr":
            return self.lv_member(n)
        if k == "ArraySubscriptExpr":
            a, b = _inner(n)
            if self.cls(self.ty(a)) == "ptr":
                p, i, pt = a, b, self.ty(a)
            else:
                p, i, pt = b, a, self.ty(b)
            addr = f"((gaddr)({self.rv(p)}) + (gaddr)({self.rv(i)}) * {self.pointee_size(pt)})"
            self._note_hw(p)
            return LV(self.gref(self.ty(n), addr), addr)
        if k == "UnaryOperator" and n["opcode"] == "*":
            child = _inner(n)[0]
            addr = self.rv(child)
            self._note_hw(child)
            return LV(self.gref(self.ty(n), addr), addr)
        if k == "StringLiteral":
            addr = f"GSTR({n['value']})"
            return LV(self.gref(self.ty(n), addr), addr)
        if k == "CompoundLiteralExpr":
            # An unnamed local: a slot in the frame, filled where it is written.
            fn = self.fn
            if fn is None:
                raise Unsupported("compound literal outside a function")
            t = self.ty(n)
            fname = f"literal_{len(fn.frame)}"
            fn.frame.append((fname, t))
            slot = f"(frame_ + (gaddr)offsetof(struct openrac_frame_{fn.name}, {fname}))"
            store = self._store_init(t, slot, _inner(n)[0])
            addr = f"({{ {store} {slot}; }})"
            return LV(self.gref(t, addr), addr)
        if k in ("ImplicitCastExpr", "CStyleCastExpr") and n.get("castKind") in ("NoOp", "LValueBitCast"):
            inner = self.lv(_inner(n)[0])
            if inner.addr is not None:
                return LV(self.gref(self.ty(n), inner.addr), inner.addr)
            return inner
        raise Unsupported(f"lvalue {k}")

    def _note_hw(self, n: dict) -> None:
        n = _strip_parens(n)
        while n.get("kind") in ("ImplicitCastExpr", "CStyleCastExpr"):
            n = _strip_parens(_inner(n)[0])
        if n.get("kind") == "IntegerLiteral":
            try:
                a = int(n["value"]) & 0xFFFFFFFF
            except ValueError:
                return
            if any(lo <= a < hi for lo, hi in HW_RANGES) and self.fn and self.fn.report:
                self.fn.report.hw += 1

    def lv_decl(self, n: dict) -> LV:
        ref = n["referencedDecl"]
        rid = ref["id"]
        fn = self.fn
        t = self.ty(n)
        if fn is not None and (rid in fn.memory or rid in fn.statics):
            addr = self._mem_addr(rid)
            return LV(self.gref(t, addr), addr)
        if fn is not None and rid in fn.host:
            return LV(fn.host[rid])
        d = self.decls.get(rid, ref)
        sym = symbol_of(d)
        if ref.get("kind") == "FunctionDecl":
            raise Unsupported(f"function {sym} as an lvalue")
        addr = self._global_symbol_address(sym)
        if addr is None:
            value = self._static_constant(d)
            if value is not None:
                return LV(value)
            raise Unsupported(f"global {sym} has no known address")
        return LV(self.gref(t, addr), addr)

    def _global_symbol_address(self, sym: str) -> str | None:
        """A C global or assembly label through the same release/level relocation rules."""
        looked_up = self._looked_up(sym)
        if looked_up is not None:
            return looked_up
        address = self.program.data_address(sym)
        only_level = None
        if address is None:
            only_level, address = self._level_only_data(sym) or (None, None)
        if address is None:
            return None
        if only_level is not None and LEVEL_NAME.match(self.fn.code) is None:
            return f"OPENRAC_LDATA({only_level}, {hexaddr(address)})"
        named_level = self.program.data_level(sym) if hasattr(self.program, "data_level") else None
        if only_level is not None:
            named_level = only_level
        return self.global_address(address, self._code_symbol(sym) is not None, named_level, sym)

    def global_address(self, address: int, code: bool = False, named_level: int | None = None,
                       symbol: str | None = None) -> str:
        """The address of a global at `address` as the running program finds it: in a range the
        levels move (hostgen.json "relocate"), the loaded level's (guest.h). `code`: the address is
        an executable function's code read as data; `named_level`: the level its name gives
        (D_L00_...). A global's name and a literal address of it (`*(s32 *)0x1610A8`) take the
        same path."""
        # A $gp view of a global (common.h's SDATA) is the global, and so is a second declaration of
        # it under a suffixed name (D_L00_001B1B00_sda, D_001B1BC4_base): left whole, the name read
        # as another name of the executable's datum at that number and took that datum's place in
        # the level (func_L00_00329520's area table: no region ever held the hero).
        symbol = symbol.removesuffix("__gp") if symbol else symbol
        if symbol and getattr(self.program, "global_views", False):
            symbol = GLOBAL_VIEW.sub(r"\1", symbol)
        misnamed = (getattr(self.program, "data_misnamed", {}).get((self.fn.code, address))
                    if self.fn is not None and not code else None)
        if misnamed is not None:
            # A datum the C names in the wrong level (four columns in data_copies.tsv): rac3's
            # func_L12_003D3978 says D_L01_001DEEE4 for level 12's 0x001DEEE4.
            return f"OPENRAC_LDATA({misnamed[0]}, {hexaddr(misnamed[1])})"
        # A level function's datum by its name, where the build's derived table holds the address of
        # the executable's copy (D_L00_001B043C as 0x001B00FC): the name's own place in that level.
        named = re.fullmatch(r"D_L(\d\d)_([0-9A-Fa-f]{8})(?:_\d+)?", symbol or "")
        if (named and not code and foreign_level(self.program, symbol) is not None
                and getattr(self.program, "release_places", False) and (here := self._level_only_data(symbol))):
            # The C names the datum after another executable's level, and the release's build links that name in
            # the levels loaded here too (config/us/levels/names.tsv: the maps' D_L01_001D67C8 is 0x00242BD0).
            return f"OPENRAC_LDATA({here[0]}, {hexaddr(here[1])})"
        if symbol:
            # Another executable's level function or global, by its name: its address is that
            # executable's (func_L01_00519990 is level 39's 0x00613F20, not 0x00519990).
            self._other_level(symbol)
        if symbol and self.program.sda is not None and SDA_VIEW.fullmatch(symbol):
            # A $gp slot (hostgen.json "sda", Program.data_address): at the same address in every
            # level program with this $gp, so not paired between levels.
            placed = self._level_only_data(symbol) if getattr(self.program, "release_places", False) else None
            if placed is not None and placed[1] != address:
                # Not in a release whose $gp area has other slots: its table has the slot's own place in each
                # level (rac3 NTSC-U's D_001D8220_sda, PAL's D_001D80A0_sda, is 0x002438E8, not 0x00243AB0).
                return f"OPENRAC_LDATA({placed[0]}, {hexaddr(placed[1])})"
            return hexaddr(address)
        formed_level = getattr(self.program, "formed_as", {}).get(symbol or "") if named and not code else None
        if formed_level is not None:
            # A level's datum the code only forms with something added (hostgen.json "formed_as",
            # func_L00_002D5E30's D_L00_00262260, formed as the table + 2): the sum, as that level
            # has it, less what was added.
            return f"(OPENRAC_LDATA({int(named.group(1))}, {hexaddr(formed_level)}){_offset(address - formed_level)})"
        if (named and not code and int(named.group(2), 16) != address
                and (self._shared_level() is not None or UNIT_LEVEL.search(self.unit))):
            return f"OPENRAC_LDATA({int(named.group(1))}, {hexaddr(int(named.group(2), 16))})"
        # A level file's bare name its level's build placed elsewhere (D_001FEAC0 is level 2's
        # 0x001FF1C0): that address, as the level loaded has it.
        unit_level = UNIT_LEVEL.search(self.unit)
        if unit_level and not code and symbol:
            level = self._file_level(int(unit_level.group(1)))
            moved = self.program.level_data.get(level, {})
            placed = moved.get(symbol)
            if (placed is None and not re.fullmatch(rf"D_(?:L\d\d_)?{address:08X}(?:_\d+)?", symbol)
                    and symbol not in getattr(self.program, "level_names", {})):
                # Another name of the executable's datum (r1_D_L01_00160058 and D_L02_001B359C are
                # 0x001B1B5C, the moby table's base): where this level's build put that datum. Not
                # a name a level's build derived (ref_L00_00424F98_00): its address is that
                # level's already, and the executable's datum there is another. Nor the build's
                # own second name of the datum at its number (D_L00_001B060C_1): a release table
                # leaves it out where it did not move, and D_001B060C is another datum (PAL's
                # Mini-Nuke blast pointer was never cleared, so the third blast deleted itself).
                placed = moved.get(f"D_{address:08X}")
            low, high = getattr(self.program, "relocate", None) or LEVEL_RELOCATE
            # Not a global that does not pair between levels (data_copies.tsv): that one is read
            # below, where the running copy forms it. rac2: level 0 reads and writes 0x001B15DC
            # in func_L00_004272A0 and func_L00_00427290; in the ship levels these are two
            # globals, and the first pair made the minimap's object count read the other one.
            by_place = placed is not None and getattr(self.program, "data_copies_by_place", False)
            own_copy = ((placed == address or by_place) and self.fn is not None and self._shared_level() is not None
                        and ((self.fn.code, placed) in getattr(self.program, "data_copies", ())
                             or by_place and self._copies_in_one_program() is not None))
            if own_copy and placed != address:
                # (By the other release's name: rac3 NTSC-U has D_L01_002A3A40 at 0x002A3AC0.)
                return self._datum_of_the_copy(symbol, self._shared_level(), placed)
            if placed is not None and low <= placed < high and not own_copy:
                return f"OPENRAC_LDATA({level}, {hexaddr(placed)})"
            if placed is not None and placed < low and placed != address:
                # An executable datum the level's build placed below the moving range: use that
                # address, not the name's number (PAL Todano lifts: D_00701818 is 0x001886E0).
                return hexaddr(placed)
            if placed is None and named and level != int(unit_level.group(1)) and low <= address < high:
                return f"OPENRAC_LDATA({level}, {hexaddr(address)})"
        formed =getattr(self.program, "formed_as", {}).get(symbol or "")
        if formed is not None:
            # An address the code only forms with something added (hostgen.json "formed_as"): pairing
            # the programs finds the sum, so the name is that, relocated, less what was added.
            return f"(OPENRAC_DATA({hexaddr(formed)}){_offset(address - formed)})"
        # A level function written with another level's name for the datum (func_L16_00435CE8 was
        # matched from level 23's copy and says D_L23_001B2144, which level 16 has at 0x001B24C4;
        # func_L00_002A53B8 says D_L24_0025B710): the name's level's address, as the level loaded
        # has it. So too one level's own function whose name the derived table holds as the
        # executable's copy (func_L00_003CD8E0's D_L00_001B8C80, the camera, as 0x001B5200).
        if named and not code and getattr(self.program, "level_short_names", None) is not None:
            own = LEVEL_NAME.match(self.fn.code) if self.fn is not None else None
            if own and (int(own.group(1)) != int(named.group(1)) or int(named.group(2), 16) != address):
                return f"OPENRAC_LDATA({int(named.group(1))}, {hexaddr(int(named.group(2), 16))})"
        addr = hexaddr(address)
        if self._relocated(address) and code:
            # A function's code declared as data: where that code is in the program loaded. A
            # reference to the function like its name (assembly_guard).
            named_fn = getattr(self.program, "by_place", {}).get((-1, address))
            if named_fn is not None and self.fn is not None and self.fn.report is not None:
                self.fn.report.calls.add(named_fn)
            addr = f"OPENRAC_CODE({addr})"
        elif (self._relocated(address) and named_level is not None and self._named_at(symbol, address)
              and self._in_a_level_file()):
            # A level's datum by its name (D_L00_...) in a function that is not a level's (a
            # static helper of a level file): that level's, looked up for the level loaded, as in
            # the level functions beside it; OPENRAC_DATA would take it for the executable's.
            addr = f"OPENRAC_LDATA({named_level}, {addr})"
        elif (self._relocated(address) and unit_level and not code
              and (SDA_VIEW.fullmatch(symbol or "") or getattr(self.program, "place_levels", None) is not None)):
            # A $gp slot by its address (rac3's D_001DA8B8_sda) in a static helper of a level's file:
            # that level's own, as in the level functions beside it, not the executable's datum there.
            # So too every datum where the levels are another executable's (rac3's multiplayer lobby).
            addr = f"OPENRAC_LDATA({int(unit_level.group(1))}, {addr})"
        elif self._relocated(address) and (small := self._small_folded()) is not None and small[0] < 0:
            # A small executable function the catalogue folded with level functions of the same
            # instructions on other operands: the address the running copy forms itself (guest.h),
            # OPENRAC_DATA's when it runs as the executable's or is called directly. rac1:
            # func_0023BF48 (the movie's printf, a0 its buffer) is also a Novalis moby's update,
            # whose a0 is a draw callback of its level; as data that was 0x001613B8.
            home, canon, size = small
            self.fn.uses_self = True
            addr = f"openrac_data_in_copy({home}, {hexaddr(canon)}, {size}u, openrac_self_, {addr})"
        elif self._relocated(address):
            addr = f"OPENRAC_DATA({addr})"
        else:
            level = self._shared_level()
            low, high = getattr(self.program, "relocate", None) or LEVEL_RELOCATE
            placed = self.program.level_data.get(level, {}).get(symbol) if level is not None and symbol else None
            if (placed is None and level is not None and symbol and not named
                    and symbol not in self.program.level_names and symbol in self.program.symbols):
                # The same datum by another name the build gave the executable's address (PAL's
                # func_L00_00329930, v1.01's executable func_002B1C20, reads g_ground_check_inhibit
                # as ref_L00_00327858_02, 0x001A8D50, which level 0's build put at 0x001A9070):
                # read as level 0's 0x001A8D50 it was text, never 0, and every enemy's hit
                # reaction took the planet gravity motion.
                placed = self.program.level_data.get(level, {}).get(f"D_{address:08X}")
            if placed is not None and low <= placed < high and not code:
                # A level function written with another program's address for the datum: v1.01's
                # executable function that a release has only in its levels (USA v2.00's
                # func_L00_00362138, v1.01's func_002E71B8) says the executable's D_001B87C0, which
                # level 0's build put at 0x001BCA40. 0x001B87C0 of level 0 is another datum.
                address, addr = placed, hexaddr(placed)
            copies = self._copies_in_one_program()
            if copies is not None and low <= address < high:
                # Copies of this function in one program, each on its own globals: the one the
                # running copy uses (guest.h).
                home, canon, size = copies
                self.fn.uses_self = True
                addr = f"openrac_data_in_copy({home}, {hexaddr(canon)}, {size}u, openrac_self_, {addr})"
            elif level is not None and (self.fn.code, address) in getattr(self.program, "data_copies", ()):
                # A global that does not pair between levels (data_copies.tsv): what the running
                # copy forms itself (guest.h). A row below the relocated range too: a value each
                # level's copy builds as an address (rac3's bolts_drop limit, D_L01_00000258, is
                # `lui v1, 0; addiu t0, v1, LIMIT`: 600 in Veldin, 360 in Florana).
                addr = self._datum_of_the_copy(symbol, level, address)
            elif (level is not None and low <= address < high and (size := self._small_copy_size()) is not None):
                # A leaf the catalogue fingerprints without its operands may be another field in
                # another level (Going Commando's func_L00_00367720 reads word 15 of the ship
                # mission in level 0 and word 9 in level 25): what the running copy forms itself.
                self.fn.uses_self = True
                home, canon = self._copy_named_in(symbol, level)
                addr = f"openrac_data_in_copy({home}, {hexaddr(canon)}, {size}u, openrac_self_, {addr})"
            elif level is not None and low <= address < high:
                # A name another level's build derived is that level's address: Going Commando's
                # fade_set_level (func_L00_0037E670) stores the Shield Charger's strength as
                # ref_L02_00385E18_00, level 2's 0x001B3DB0; read as level 0's it was another word
                # in every level, fade_get_value saw 0 and the shield went at once.
                derived = DERIVED_REF.fullmatch(symbol or "")
                from_level = int(derived.group(1)) if derived else level
                if (not derived and named and int(named.group(1)) != level
                        and int(named.group(2), 16) == address
                        and any(o == int(named.group(1)) for o, _ in self.program.run_places(self.fn.code))):
                    # A level function matched from another level's copy says that level's name for
                    # the datum: that level's address, as the level loaded has it. Up Your
                    # Arsenal's func_L13_003ABD48 names the path table D_L16_0021ED00, which level 13
                    # has at 0x0021D540; read as level 13's 0x0021ED00, its walkers took a path
                    # pointer from other data and faulted in levels 13, 16 and 22.
                    from_level = int(named.group(1))
                addr = f"OPENRAC_LDATA({from_level}, {addr})"
        if address in getattr(self.program, "expanded_target_table_addresses", set()):
            addr = f"OPENRAC_TARGET_TABLE({addr})"
        if address in getattr(self.program, "expanded_ram_top_addresses", set()):
            addr = f"OPENRAC_RAM_TOP({addr})"
        return addr

    def _datum_of_the_copy(self, symbol: str | None, level: int, address: int) -> str:
        """The address the running copy of a level's function forms where the named copy forms ADDRESS."""
        home, canon = self._copy_named_in(symbol, level)
        self.fn.uses_self = True
        return f"openrac_data_in_copy({home}, {hexaddr(canon)}, {self._copy_size()}u, openrac_self_, {hexaddr(address)})"

    def _in_a_level_file(self) -> bool:
        """Whether this file is a level's. A matched file of the executable can spell a global with
        a level's name and it still compiled to the executable's address: Going Commando's frame
        list cursor 0x001B22A8 as D_L06_001B22A8, which level 6 uses for something else."""
        if getattr(self.program, "level_short_names", None) is None:
            return True     # a game whose files aren't named for their level: rac1's overlays
        # Or the levels' copy of a front-end function (hostgen.py frontbin_copy_units), named for its
        # first level.
        return UNIT_LEVEL.search(self.unit) is not None or "/levels/frontbin_copies/" in f"/{self.unit}"

    @staticmethod
    def _named_at(symbol: str | None, address: int) -> bool:
        """Whether a level-named datum resolved to the address its name states. A build's derived
        value can be the executable's instead (rac2: D_L06_001B2180 in func_00270210, a boot function
        whose C took a level's spelling, is 0x001B14C0): that one is the executable's global."""
        m = re.fullmatch(r"D_L\d\d_([0-9A-Fa-f]{8})", symbol or "")
        return m is None or int(m.group(1), 16) == address

    def _is_folded_wrapper(self) -> bool:
        """Whether this function is a wrapper (64 bytes or less) of hostgen.json "folded_wrappers",
        whose level copies call different functions (asmc.py's _folded_wrapper_call)."""
        size = getattr(self.program, "sizes", {}).get(self.fn.code) if self.fn is not None else None
        return bool(size) and size <= 64 and self.fn.code in getattr(self.program, "folded_wrappers", ())

    def _folded_wrapper_callee(self, sym: str) -> tuple[int, int, int, int] | None:
        """For a call from level code to a wrapper of hostgen.json "folded_wrappers": the level the
        caller is written for, its place there, its size, and the wrapper's place there."""
        fn = self.fn
        if (fn is None or sym == fn.code or sym not in getattr(self.program, "folded_wrappers", ())
                or not getattr(self.program, "relocate", None)):
            return None
        caller = [(o, a) for o, a in self.program.run_places(fn.code) if o >= 0]
        size = getattr(self.program, "sizes", {}).get(fn.code)
        if not caller or not size:
            return None
        level = self._shared_level()
        home = level if level is not None else caller[0][0]
        canon = next((a for o, a in caller if o == home), None)
        own = next((a for o, a in self.program.code_places(sym) if o == home), None)
        if canon is None or own is None:
            return None
        return home, canon, size, own

    def _variant_call(self, sym: str) -> tuple[int, int, int, int] | None:
        """For a call from a level function placed in several levels to a level function missing
        from some of them (a level whose copy of the caller calls a variant of its own there): the
        level the caller is written for, its place there, its size, and the callee's place there."""
        fn = self.fn
        if fn is None or not getattr(self.program, "relocate", None) or not LEVEL_NAME.match(fn.code):
            return None
        caller = [(o, a) for o, a in self.program.run_places(fn.code) if o >= 0]
        callee = [(o, a) for o, a in self.program.code_places(sym) if o >= 0]
        caller_levels, callee_levels = {o for o, _ in caller}, {o for o, _ in callee}
        if len(caller_levels) < 2 or not callee_levels or caller_levels <= callee_levels:
            return None
        level = self._shared_level()
        home = level if level is not None else min(caller_levels)
        if home not in callee_levels:
            return None
        canon = next(a for o, a in caller if o == home)
        own = next(a for o, a in callee if o == home)
        return home, canon, self._copy_size(), own

    def _copy_size(self) -> int:
        """This function's size, up to which its running copy is searched for a call or a datum.
        Too short, a call past it was not found and kept the first level's target (Florana's
        func_L01_004B8ED0 calls its own hero tick at +0x740: Ratchet stood still)."""
        return self.program.size_of(self.fn.code) or 0x400

    def _small_copy_size(self) -> int | None:
        """This function's size, when hostgen.json's "small_copies_own_data" covers it."""
        limit = getattr(self.program, "small_copies_own_data", 0)
        size = getattr(self.program, "sizes", {}).get(self.fn.code) if self.fn is not None else None
        return size if size and size <= limit else None

    def _copy_named_in(self, symbol: str | None, level: int) -> tuple[int, int]:
        """The level copy of this function whose instructions form the address a datum's name
        gives, and that copy's place: the level the name was derived in when it is another
        (Going Commando's func_L00_0032B270, the pause's lock, says ref_L01_00320AE8_00, which is
        0x001AA3F0 in level 1, where level 0's copy reads 0x001AA430 and has a float of 30 at
        0x001AA3F0, so Start never paused), else the function's own level's."""
        places: dict[int, int] = {}
        for o, a in self.program.run_places(self.fn.code):
            places.setdefault(o, a)
        named = self.program.data_level(symbol) if symbol else None
        if named is not None and named != level and named in places:
            return named, places[named]
        if named is not None and named != level and symbol not in getattr(self.program, "cross_level_data", {}):
            # Level `level`'s copy would be searched for level `named`'s address and fall back to
            # it: another datum of the level loaded, read silently. Fail instead (hostgen.json
            # "cross_level_data" lists one known to be right, with its reason).
            raise ValueError(f"{self.fn.code}: {symbol} is level {named}'s datum and no copy of the "
                             f"function in level {named} forms it; add it to \"cross_level_data\" with a reason "
                             f"if level {level}'s copy reads that address too")
        return level, places[level]

    def _copies_in_one_program(self) -> tuple[int, int, int] | None:
        """For a level function the catalogue places more than once in one program (the same code
        on other globals): the program it is written for, its place there and its size."""
        fn = self.fn
        if fn is None or not getattr(self.program, "relocate", None) or not LEVEL_NAME.match(fn.code):
            return None
        places = [(o, a) for o, a in self.program.run_places(fn.code) if o >= 0]
        overlays = [o for o, _ in places]
        if len(overlays) == len(set(overlays)):
            return None
        level = self._shared_level()
        home = level if level is not None else places[0][0]
        canon = next((a for o, a in places if o == home), places[0][1])
        return home, canon, self._copy_size()

    def _static_constant(self, d: dict) -> str | None:
        """A file's `static const double huge = 1.0e300;` (fdlibm's): a scalar constant with no address of its
        own in the program (a static is in no symbol table), read as its value."""
        if d.get("kind") != "VarDecl" or d.get("storageClass") != "static":
            return None
        written = d.get("type", {}).get("qualType", "")
        if not written.startswith("const ") and " const" not in written:
            return None
        if self.cls(self.ty(d)) not in ("int", "float", "double", "i64", "u64", "uint", "long"):
            if self.cls(self.ty(d)) in ("rec", "arr", "ptr", "valist", "void"):
                return None
        inits = [c for c in _inner(d) if c.get("kind") not in ("AlignedAttr", "SectionAttr", "UsedAttr")]
        if not d.get("init") or not inits:
            return None
        saved, self.fn_static_init = getattr(self, "fn_static_init", False), True
        try:
            return f"(({self.host(ctype.strip_quals(self.ty(d)))})({self.rv(inits[0])}))"
        except Unsupported:
            return None
        finally:
            self.fn_static_init = saved

    def _run_at(self, sym: str, places: list[tuple[int, int]]) -> set[str]:
        """The functions a call of SYM through its PLACES runs, for the report: SYM, or its variants there
        (split_places.tsv) in a program that has no C of SYM itself, another executable's level function."""
        own = self.program.functions.get(sym)
        if (own is not None and own.unit is not None) or self.program.code_places(sym):
            return {sym}
        by_place = getattr(self.program, "by_place", {})
        return {by_place.get(place, sym) for place in places} or {sym}

    def _level_only_data(self, sym: str) -> tuple[int, int] | None:
        """A datum only the levels' builds place (derived.py level_data: D_len, g_001B2B0C), for the function
        being translated: its address in the levels that carry the function, when they agree."""
        fn = self.fn
        if fn is None or not sym:
            return None
        levels = {o for o, _ in self.program.run_places(fn.code) if o >= 0}
        m = LEVEL_NAME.match(fn.code)
        if not levels and (m := m or FILE_LEVEL.search(self.unit)):
            # (A static helper of a level's file, scale_0039E8C8, has no place: its file's level.)
            levels = {int(m.group(1))}
        found = {level: self.program.level_data.get(level, {}).get(sym) for level in sorted(levels)}
        found = {level: a for level, a in found.items() if a is not None}
        if not found:
            return None
        # Levels that disagree: one level's address, which the run time moves to the level loaded
        # (OPENRAC_LDATA, by the two levels' programs), as it does for the function's other globals.
        own = int(m.group(1)) if m else None
        level = own if own in found else min(found)
        return level, found[level]

    def _other_level(self, symbol: str) -> None:
        """Says when SYMBOL is a function or global of a level this executable does not load
        (hostgen.json "place_levels"): its address is that executable's (hostgen.py stops)."""
        level = foreign_level(self.program, symbol)
        if level is None:
            return
        problem = (f"{OTHER_LEVEL}{self.fn.code if self.fn is not None else 'the unit'}: {symbol} is level "
                   f"{level}'s, which this executable does not load")
        if problem not in self.report.problems:
            self.report.problems.append(problem)

    def _file_level(self, level: int) -> int:
        """The level whose build gives the names of the function's data: its file's (LEVEL). A release can have
        the function in other levels alone, built from that file: NTSC-U's func_L01_0037D7D8, Veldin's aim, is
        PAL's level 18 file, whose D_L18_001DDD50 is 0x001DDBC0 there (config/us/levels/names.tsv, by the level
        it is linked in). Read as level 18's 0x001DDD50 it was the word 0x40 before it. The function's first."""
        fn = self.fn
        if fn is None or not getattr(self.program, "release_places", False):
            return level
        levels = [o for o, _ in self.program.run_places(fn.code) if o >= 0]
        return level if level in levels or not levels else levels[0]

    def _shared_level(self) -> int | None:
        """For a function several levels' programs carry (func_LNN_..., placed in more than one
        level), the level whose addresses it is written with: its globals and the functions whose
        addresses it takes are looked up for the level loaded (guest.h, level to level)."""
        fn = self.fn
        if fn is None or not getattr(self.program, "relocate", None):
            return None
        cached = getattr(fn, "shared_level", False)
        if cached is not False:
            return cached
        m = LEVEL_NAME.match(fn.code)
        level = None
        if m and len({o for o, _ in self.program.run_places(fn.code)}) > 1:
            level = int(m.group(1))
        fn.shared_level = level
        return level

    def _copy_places(self) -> tuple[int, int, int] | None:
        """For a level function at more than one place (folded copies in one program, or copies
        in several levels' programs): the program it is written for, its place there and its
        size; else None."""
        fn = self.fn
        if fn is None or not getattr(self.program, "relocate", None) or not LEVEL_NAME.match(fn.code):
            return None
        places = [(o, a) for o, a in self.program.run_places(fn.code) if o >= 0]
        if len(places) < 2:
            return None
        level = self._shared_level()
        home = level if level is not None else places[0][0]
        canon = next((a for o, a in places if o == home), places[0][1])
        size = self._copy_size()
        return home, canon, size

    def _code_symbol(self, sym: str) -> int | None:
        """The executable address of sym when it names a function of the executable (its name is
        a code name, e.g. func_0022F4C0) and this is an executable function in a program whose
        levels move code (hostgen.json "relocate"); otherwise None."""
        if not getattr(self.program, "relocate", None) or self.fn is None or LEVEL_NAME.match(self.fn.code):
            return None
        if not any(p.match(sym) for p in self.program.code_names):
            return None
        places = self.program.code_places(sym)
        return places[0][1] if places and places[0][0] < 0 else None

    def _code_as_data(self, n: dict) -> int | None:
        """Of an array declared over a function's code (extern u8 x[] __asm__("func_..."), its
        decayed address): the function's executable address, else None."""
        n = _strip_parens(n)
        while n.get("kind") in ("ImplicitCastExpr", "CStyleCastExpr") and n.get("castKind") in (
                "ArrayToPointerDecay", "NoOp", "BitCast"):
            n = _strip_parens(_inner(n)[0])
        if n.get("kind") != "DeclRefExpr" or n["referencedDecl"].get("kind") != "VarDecl":
            return None
        ref = n["referencedDecl"]
        if self.fn is not None and (ref["id"] in self.fn.memory or ref["id"] in self.fn.statics
                                    or ref["id"] in self.fn.host):
            return None
        d = self.decls.get(ref["id"], ref)
        return self._code_symbol(symbol_of(d))

    def _relocated(self, address: int) -> bool:
        """An executable function's global in the range that level programs move (hostgen.json
        "relocate"): its address is looked up for the level loaded (guest.h)."""
        rel = getattr(self.program, "relocate", None)
        return bool(rel) and self.fn is not None and not LEVEL_NAME.match(self.fn.code)             and rel[0] <= address < rel[1]

    def lv_member(self, n: dict) -> LV:
        name = n.get("name", "")
        base = _inner(n)[0]
        obj = self.object_of(base, n.get("isArrow", False))
        if name == "":
            return obj  # an anonymous member: its fields are the object's own
        decl = self.decls.get(n.get("referencedMemberDecl", ""), {})
        bitfield = decl.get("isBitfield", False)
        if obj.addr is None:
            return LV(f"({obj.text}.{name})")
        text = f"((({obj.rec} *)G({obj.addr}))->{name})"
        addr = None if bitfield else f"((gaddr)({obj.addr}) + (gaddr)offsetof({obj.rec}, {name}))"
        return LV(text, addr)

    def object_of(self, base: dict, arrow: bool) -> LV:
        """The record object a member is taken from."""
        b = _strip_parens(base)
        if arrow:
            pt = self.resolve(self.ty(base))
            if not isinstance(pt, ctype.Ptr):
                raise Unsupported("-> on a non-pointer")
            rec = self.host(ctype.strip_quals(pt.to))
            p = self.rv(base)
            self._note_hw(base)
            return LV(self.gref(pt.to, p), p, rec)
        if b.get("kind") == "MemberExpr" and b.get("name") == "":
            return self.object_of(_inner(b)[0], b.get("isArrow", False))
        if b.get("valueCategory") != "lvalue":
            return LV(f"({self.rv(b)})")
        lv = self.lv(b)
        if lv.addr is None:
            return LV(lv.text)
        if lv.rec is not None:
            return lv
        return LV(lv.text, lv.addr, self.host(ctype.strip_quals(self.ty(b))))

    # ---- Calls ----

    def call(self, n: dict) -> str:
        self._discarded_calls.append(n.get("id") is not None and n.get("id") == self._discarded_id)
        try:
            if self.fn is not None and self.fn.fallen_id is not None and n.get("id") == self.fn.fallen_id:
                ret = self.host(ctype.strip_quals(self.fn.sig.ret))
                return f"(({self.host(ctype.strip_quals(self.ty(n)))})(fallen_ = ({ret})({self._call(n)})))"
            return self._call(n)
        finally:
            self._discarded_calls.pop()

    def _zeroed_result(self, sym: str) -> None:
        """A call that reads a result its callee does not set, which the translation takes as 0:
        for result_guard, unless nothing reads it (an expression statement)."""
        if not (self._discarded_calls and self._discarded_calls[-1]):
            self.fn.report.zeroed_results.add(sym)

    def _call(self, n: dict) -> str:
        kids = _inner(n)
        callee, args = kids[0], kids[1:]
        result_t = self.ty(n)
        c = _strip_parens(callee)
        if c.get("kind") == "ImplicitCastExpr" and c.get("castKind") == "BuiltinFnToFnPtr":
            return self.builtin_call(_strip_parens(_inner(c)[0]), args)
        named = None  # the function a call by name reaches through a code address
        forward_registers = False
        folded = False  # through a place of a name the catalogue folded (openrac_folded_call)
        call_copy = None  # runtime-selected target of a shared caller's own call
        exe_call = None  # a call_copies row's executable target and the function there
        computed = False  # through an address the game computes (a vtable, a callback table)
        linked = False  # through the link map, a call through a cast of the name
        mixed, reached = False, None  # reaches different functions in different programs (_link)
        wide_ret = self._wide_cast_callee(c)
        if c.get("kind") == "ImplicitCastExpr" and c.get("castKind") == "FunctionToPointerDecay":
            target = _strip_parens(_inner(c)[0])
            if target.get("kind") == "DeclRefExpr" and target["referencedDecl"].get("kind") == "FunctionDecl":
                # A host-inserted decision query is a native call, not an EE code address.
                if target["referencedDecl"].get("name") == "openrac_mod_play_query":
                    if len(args) != 5:
                        raise Unsupported("a gameplay query needs five scalar arguments")
                    return "openrac_mod_play_query(" + ", ".join(self.rv(a) for a in args) + ")"
                sym = self._callee_symbol(target)
                if sym in getattr(self.program, "returns_64", ()):
                    # A function returning 64 bits that this unit declares int (hostgen.json
                    # "returns_64"): called through a code address below, it keeps them as a direct
                    # call does (EnvMapA_Draw's GetEffectTex TEX0 in the copy at 0x2EB460).
                    own_f = self.program.lookup(self.unit, sym)
                    if own_f is not None:
                        wide_ret = self._canon_type(own_f.sig.ret)
                if is_varying(sym) and (looked_up := self._looked_up(sym)) is not None:
                    # Another function in some of the modules that have this one: through its address there, by the
                    # call site's own type, or by the registers where that could go wrong (_call_by_kind).
                    return self._call_through(c, callee, looked_up, args, result_t, wide_ret)
                named = sym
                # Calls to a folded function and to the variants split off it (split_places.tsv)
                # are counted together, in the order they come: retail's k-th call to any of the
                # function's places is the k-th of them all (openrac_folded_call). Counted per name,
                # a function calling three variants before the function itself took its call for the
                # first variant's: the frame draw ran draw callback list 3 in place of list 1, and
                # no list-1 callback (the nanotech crates' sphere among them) was ever drawn.
                # An executable function whose level copies are variants (split_places.tsv's fourth
                # column: the variant's twin) is called by its own name and counts with them, in the
                # family of the first function its variant was split off (a variant may be split off
                # a variant): the frame draw (func_001F3D78) calls func_00234F40 and func_00234EE0,
                # whose level copies the catalogue folds into AA_BlurPass (func_001FB848), eight
                # times before AA_BlurPass; counted without them, AA_BlurPass took the first of those
                # jals, and in every level the port ran func_00234F40's copy (a packet call) in
                # place of the blur pass.
                split_parent = getattr(self.program, "split_parent", {})
                twin = getattr(self.program, "split_twin", {}).get(sym)
                if twin is None:
                    parent = split_parent.get(sym, self.program.split_name(sym))
                else:
                    parent, seen = twin, {twin}
                    while parent in split_parent and split_parent[parent] not in seen:
                        parent = split_parent[parent]
                        seen.add(parent)
                family_k = None
                if self.fn is not None and parent in getattr(self.program, "splits", {}):
                    family = getattr(self.fn, "family_calls", None)
                    if family is None:
                        family = self.fn.family_calls = {}
                    family_k = family.get(parent, 0)
                    family[parent] = family_k + 1
                link = self._link(sym)
                if link is not None and link.name is not None:
                    return self.direct_call(link.name, args, result_t)
                places = self._folded_places(sym)
                copy = self._small_folded()
                if copy is None and self._is_folded_wrapper():
                    # One copy a level, but the copies call different functions: rac3's pause menu
                    # WEAPONS button on Marcadia ran Veldin's copy, which leaves the menu.
                    copy = self._copy_places()
                if copy is None and not places:
                    # A larger level function the catalogue placed twice in one program: its copies
                    # are the same instructions, and may call different functions all the same.
                    # rac1's func_L02_002D75F8 (76 bytes) is both of the circular saw's (class 340)
                    # Suck Cannon hooks on Eudora: the one at 0x2C53B0 calls the grab, the one at
                    # 0x2C5400 places the moby in the cannon. Called as the C names it, the second
                    # ran the grab with garbage for its position and owner, and the saw's next
                    # update read the cannon's joints through that owner.
                    copies = self._copies_in_one_program()
                    if copies is not None and any(o == copies[0] for o, _ in self.program.code_places(sym)):
                        copy = copies
                callee_places = self.program.code_places(sym) if copy is not None and not places else []
                hook = self._level_hook(sym) if not callee_places else None
                if link is not None:
                    fp, named, reached = link.address, link.function, link.link
                    mixed = named is None
                    self.fn.report.calls.add(sym)
                    folded = True
                    wrapper = self.program.lookup(self.unit, sym)
                    forward_registers = bool(self.fn.extra_params) or bool(wrapper and wrapper.extra)
                elif hook is not None:
                    # A call to one of the executable's empty hook stubs, from engine code the level
                    # programs carry: each level fills the hook with its own function (guest.h).
                    exe_fn, size, home, home_fn, stub = hook
                    calls = getattr(self.fn, "hook_calls", None)
                    if calls is None:
                        calls = self.fn.hook_calls = {}
                    k = calls.get(sym, 0)
                    calls[sym] = k + 1
                    self.fn.report.calls.add(sym)
                    fp = f"openrac_hook_in_copy({hexaddr(exe_fn)}, {size}u, {home}, {hexaddr(home_fn)}, {hexaddr(stub)}, {k}u)"
                    # As in asmc, the stub's prototype need not match the selected level.
                    # RAC2's 0x26F750 takes an int, but six levels read all 64 bits of a0.
                    if self.program.level_hooks_by_registers and args:
                        classes = [self._arg_class(a) for a in args]
                        by_kind = self._call_with_registers(fp, args, wide_ret or result_t, classes,
                                                            level_hook=True)
                        if by_kind is not None:
                            return by_kind
                    named = None
                elif (call_copy := program_call_copy(self.program, self.fn.code if self.fn else None, sym)) is not None:
                    # A jal that differs between this function's places (call_copies.tsv): the one
                    # in the copy that runs.
                    self.fn.report.calls.add(sym)
                    self.fn.uses_self = True
                    fp = call_copy_expr(call_copy)
                    named = self._function_at(call_copy[0], call_copy[3]) or sym
                    if call_copy[4]:
                        # The executable's copy calls a function of its own, whose definition may
                        # put its kinds in another order than the level copy's (func_0033B018 is
                        # (void *, float, float), level 0's func_L00_00430948 (float, float, void *)):
                        # each is called by its own type (_call_as_defined). Windows x64, 0.10.1:
                        # the title's menus read their position through a float.
                        fp = call_copy_expr(call_copy[:4] + (0,))
                        exe_call = (f"(gaddr)0x{call_copy[4]:08X}u",
                                    self._function_at(-1, call_copy[4]))
                elif not places and callee_places:
                    forward_registers = bool(self.fn.extra_params)
                    # Inside a function the catalogue folded (copies that differ in what they
                    # call): the function this copy's own call at that place calls (guest.h).
                    home, canon, size = copy
                    own = next((a for o, a in callee_places if o == home), callee_places[0][1])
                    self.fn.report.calls.add(sym)
                    self.fn.uses_self = True
                    fp = f"openrac_call_in_copy({home}, {hexaddr(canon)}, {size}u, openrac_self_, {hexaddr(own)})"
                    named = self._function_at(home, own) or sym
                elif not places and (wrapped := self._folded_wrapper_callee(sym)) is not None:
                    # A one-call wrapper the catalogue folded across the levels although its copies
                    # call different functions (hostgen.json "folded_wrappers"): by its name, every
                    # level ran Veldin's copy's callee; through the address this copy's own call
                    # reaches, the runtime follows that place's jal (guest.cpp).
                    home, canon, size, own = wrapped
                    self.fn.report.calls.add(sym)
                    self.fn.uses_self = True
                    fp = f"openrac_call_in_copy({home}, {hexaddr(canon)}, {size}u, openrac_self_, {hexaddr(own)})"
                    named = self._function_at(home, own) or sym
                elif not places and (variant := self._variant_call(sym)) is not None:
                    # Engine code several levels carry, calling a level function some of those levels
                    # have another of in its place: the function this copy's own call calls.
                    home, canon, size, own = variant
                    self.fn.report.calls.add(sym)
                    self.fn.uses_self = True
                    fp = f"openrac_call_in_copy({home}, {hexaddr(canon)}, {size}u, openrac_self_, {hexaddr(own)})"
                    named = self._function_at(home, own) or sym
                elif not places and (cross := self._cross_level(sym)) is not None:
                    # A function of one level's program calling, by name, a function the catalogue
                    # lists in other levels only (the decompilation names the copy by its twin):
                    # the loaded level's own copy of it (OPENRAC_LCODE, guest.h).
                    self.fn.report.calls.add(sym)
                    fp = f"OPENRAC_LCODE({cross[0]}, {hexaddr(cross[1])})"
                    named = self._function_at(cross[0], cross[1]) or sym
                elif not places:
                    return self.direct_call(sym, args, result_t)
                elif (self.program.split_name(sym) in getattr(self.program, "splits", {})
                      and not getattr(self.program, "sizes", {}).get(self.fn.code)
                      and all(o < 0 for o, _ in self.program.run_places(self.fn.code))):
                    # Code of the executable alone calls the executable's own function.
                    return self.direct_call(sym, args, result_t)
                else:
                    # A name the catalogue folded: each place is its own function (guest.h,
                    # openrac_guest_nearest); the call goes through the place nearest this function,
                    # with the call site's own type.
                    # The k-th call to it here is taken to be this function's k-th call to any of
                    # its places (openrac_folded_call), the nearest place when that fails.
                    self.fn.report.calls.update(self._run_at(sym, places))
                    literal = ", ".join(f"0x{(o + 1) << 24 | a:08X}u" for o, a in places)
                    calls = getattr(self.fn, "folded_calls", None)
                    if calls is None:
                        calls = self.fn.folded_calls = {}
                    k = calls.get(sym, 0)
                    calls[sym] = k + 1
                    if family_k is not None:
                        k = family_k
                    own_size = getattr(self.program, "sizes", {}).get(self.fn.code) or 0
                    copies = self._copies_in_one_program()
                    own = self._own_address()
                    if copies is not None and self._shared_level() is not None:
                        # This function is several levels' code and has more than one copy in some
                        # program, each calling its own place (level 7's two func_L00_002E0490 call
                        # AddDrawCallback's places 0x2214C8 and 0x2216D0): the k-th call of the copy
                        # that runs, when it was called through its code address (guest.h).
                        self.fn.uses_self = True
                        own = f"(openrac_self_ != 0 ? openrac_self_ : {own})"
                    fp = (f"openrac_folded_call((const uint32_t[]){{{literal}}}, {len(places)}, "
                          f"{own}, {own_size}u, {k})")
                    folded = True
                    wrapper = self.program.lookup(self.unit, sym)
                    forward_registers = bool(wrapper and wrapper.extra)
                    if copies is not None and self._shared_level() is None:
                        # This function is itself one of several copies in one level's program, and a
                        # copy may call another function at that place than the first copy does (Drek's
                        # Fleet's third window-glass callback calls a reflection helper of its own): the
                        # function the running copy's own call goes to (guest.h).
                        home, canon, size = copies
                        self.fn.uses_self = True
                        fp = f"openrac_call_in_copy({home}, {hexaddr(canon)}, {size}u, openrac_self_, {fp})"
            else:
                fp = self.function_value(target)
                computed = True
        else:
            cast = self._cast_function(c)
            link = self._link(cast, by_address=True) if cast is not None else None
            direct = self._cast_exe_call(c, wide_ret)
            if direct is not None:
                return self.direct_call(direct, args, result_t)
            if link is not None:
                fp, named = link.address, link.function
                linked = True
                self.fn.report.calls.add(cast)
            else:
                fp = self.rv(callee)
            computed = True
        # A call through a code address: the call site's own type.
        pt = self.resolve(self.ty(callee))
        ft = self.resolve(pt.to) if isinstance(pt, ctype.Ptr) else pt
        if not isinstance(ft, ctype.Func):
            raise Unsupported("a call through something that is not a function pointer")
        hostft = ctype.Func(self._canon_type(ft.ret), tuple(self._canon_type(p) for p in ft.params),
                            ft.variadic, ft.prototyped)
        if wide_ret is not None and self.cls(hostft.ret) == "int" and self.cls(wide_ret) == "int":
            hostft = ctype.Func(wide_ret, hostft.params, hostft.variadic, hostft.prototyped)
        if call_copy is not None:
            # The running copy can call another definition than the canonical one, with
            # a different integer/float order. RAC2's Museum draw helper takes its object
            # in the sixth integer register; Boldan's mixed prototype puts a float in
            # Windows x64's sixth argument slot. Use the selected callee's existing
            # register thunk, including when the executable has a target of its own.
            by_kind = self._call_by_kind(call_copy_expr(call_copy), args, wide_ret or result_t)
            if by_kind is not None:
                return by_kind
        if exe_call is not None:
            exe_fp, exe_named = exe_call
            recast = self._recast_call(c, ft, args, result_t, call_copy_expr(call_copy))
            if recast is not None:
                return recast
            values = [self.rv(a) for a in args]
            plain = f"({', '.join(values)})"
            exe = (exe_named and self._call_as_defined(exe_named, exe_fp, args, result_t)
                   or f"GFN({ctype.fn_pointer(hostft)}, {exe_fp}){plain}")
            copy = (named and self._call_as_defined(named, fp, args, result_t)
                    or f"GFN({ctype.fn_pointer(hostft)}, {fp}){plain}")
            return f"{_EXE_OR_COPY}{exe} : {copy})"
        recast = self._recast_call(c, ft, args, result_t, fp) if not linked else None
        if recast is not None:
            return recast
        if forward_registers:
            # A folded wrapper can forward a register that only one of its copies takes.
            # Use the selected definition's thunk on both sides, even at a no-argument
            # call site. On PAL Aridia the init copy passes f12 with a scratch pointer
            # while the draw copy reaches a function taking neither.
            by_kind = self._call_by_kind(fp, args, result_t, forwarded=True)
            if by_kind is not None:
                return by_kind
        if named is not None:
            defined = self._call_as_defined(named, fp, args, result_t)
            if defined is not None:
                return defined
        if folded or computed:
            # A call through an address the game computes (a vtable's slot, a callback table) is
            # typed by its call site alone, and the functions it reaches put their kinds where
            # they like: func_00349680's key interpolation calls (void *, int, void *, void *, float)
            # and reaches func_00335B10's (float, void *, void *, void *, void *). Windows x64,
            # 0.10.1: Aranos read its key through the fraction. A call passing integers only goes
            # so too: a moby's update is called (Moby *), and a level registers 77 functions that
            # take a float before an integer, which would read their integers a register late.
            # A cast of a named function (wide_ret) reaches a definition hostgen knows: not computed.
            by_kind = self._call_by_kind(fp, args, result_t, integers_too=mixed or computed and wide_ret is None,
                                         forwarded=computed and self._forwards_unpassed(ft))
            if by_kind is not None:
                return by_kind
        if mixed:
            by_order = self._call_by_order(reached, hostft, args, result_t)
            if by_order is not None:
                return by_order
        return self._call_by_type(ft, hostft, fp, args, result_t)

    def _call_through(self, c: dict, callee: dict, fp: str, args: list, result_t, wide_ret) -> str:
        """A call by name of what FP is the address of, a function that only the running program knows."""
        pt = self.resolve(self.ty(callee))
        ft = self.resolve(pt.to) if isinstance(pt, ctype.Ptr) else pt
        if not isinstance(ft, ctype.Func):
            raise Unsupported("a call through something that is not a function pointer")
        recast = self._recast_call(c, ft, args, result_t, fp)
        if recast is not None:
            return recast
        by_kind = self._call_by_kind(fp, args, result_t, forwarded=self._forwards_unpassed(ft))
        if by_kind is not None:
            return by_kind
        hostft = ctype.Func(self._canon_type(ft.ret), tuple(self._canon_type(p) for p in ft.params),
                            ft.variadic, ft.prototyped)
        if wide_ret is not None and self.cls(hostft.ret) == "int" and self.cls(wide_ret) == "int":
            hostft = ctype.Func(wide_ret, hostft.params, hostft.variadic, hostft.prototyped)
        return self._call_by_type(ft, hostft, fp, args, result_t)

    def _call_by_type(self, ft: ctype.Func, hostft: ctype.Func, fp: str, args: list, result_t) -> str:
        """A call through the address FP by the call site's own type, its records as the definitions have them."""
        hostft, values = self._records_as_defined(ft, hostft, args)
        register = self._result_register(result_t)
        if register:
            hostft = ctype.Func(ctype.Base(register), hostft.params, hostft.variadic, hostft.prototyped)
        text = f"GFN({ctype.fn_pointer(hostft)}, {fp})({', '.join(values)})"
        return self._record_of(text, result_t) if register else text

    def _result_register(self, t: ctype.Type, result: bool = True) -> str | None:
        """The type of the register that the EE has T in, a record that a call returns, or without RESULT one that it
        passes (hostgen.json "records_in_registers", program.py register_of); else None."""
        if not getattr(self.program, "records_in_registers", False) or self.cls(t) != "rec":
            return None
        if self._least_sizes is None:
            self._least_sizes = record_sizes(self.ast)
        return register_of(ctype.strip_quals(t), self._least_sizes, result)

    def _record_bits(self, value: str, t: ctype.Type, register: ctype.Type | None = None) -> str:
        """What is in the register, REGISTER or one of 64 bits, that the EE has VALUE in, a record of type T."""
        return (f"({{ {self.declare(ctype.strip_quals(t), 'rec_')} = {value}; "
                f"{ctype.declare(register or ctype.Base(IN_REGISTER), 'bits_')} = 0; "
                f"{_IN_ITS_REGISTER.format('rec_', 'bits_')} memcpy(&bits_, &rec_, sizeof rec_); bits_; }})")

    def _record_of(self, bits: str, t: ctype.Type) -> str:
        """The record of type T that is in the register BITS."""
        return (f"({{ __auto_type bits_ = {bits}; {self.declare(ctype.strip_quals(t), 'rec_')}; "
                f"{_IN_ITS_REGISTER.format('rec_', 'bits_')} memcpy(&rec_, &bits_, sizeof rec_); rec_; }})")

    def _records_as_defined(self, ft: ctype.Func, hostft: ctype.Func, args: list) -> tuple[ctype.Func, list[str]]:
        """A call's host type and its arguments with each record of more than eight bytes passed as the address
        of a copy in the frame (hostgen.json "records_by_address"), and a smaller one as its register's bits
        ("records_in_registers"), as the definitions take them."""
        if not (self.program.records_by_address or getattr(self.program, "records_in_registers", False)
                ) or len(args) != len(ft.params):
            return hostft, [self.rv(a) for a in args]
        if self._least_sizes is None:
            self._least_sizes = record_sizes(self.ast)
        params, values = list(hostft.params), []
        for i, (a, p) in enumerate(zip(args, ft.params)):
            if self._arg_class(a) == "agg" and self._result_register(p, result=False):
                values.append(self._record_bits(self.rv(a), p))
                params[i] = ctype.Base(IN_REGISTER)
            elif self.program.records_by_address and self._arg_class(a) == "agg" and self._least_sizes(p) > 8:
                copy = self._record_copy_slot(self.ty(a))
                values.append(f"({{ {self.declare(self.ty(a), 'rec_')} = {self.rv(a)}; "
                              f"memcpy(G({copy}), &rec_, sizeof rec_); {copy}; }})")
                params[i] = ctype.Ptr(ctype.Base("void"))
            else:
                values.append(self.rv(a))
        return ctype.Func(hostft.ret, tuple(params), hostft.variadic, hostft.prototyped), values

    def _forwards_unpassed(self, ft: ctype.Func) -> bool:
        """Whether a call through a computed address of type FT hands on the caller's own argument
        registers (hostgen.json "unpassed_registers"), as a call by name to a K&R function does
        (_match_args). The callee is known only at run time, so it may read registers the call
        site's type leaves out, K&R or a prototype the decompilation wrote: Up Your Arsenal's page
        callbacks are called `fn()` with the page still in $a0 (func_003E7420), and the LOAD GAME
        page's update stored through it; Annihilation Nation's func_L07_003B89C0 calls a
        `void (*)(void)` with the moby still in $a0, which func_L07_003B8AE0 reads."""
        if not getattr(self.program, "unpassed_registers", False) or ft.variadic or self.fn is None:
            return False
        return any(r not in self.fn.record_params for r in self.fn.int_params) or bool(self.fn.float_params)

    def _cast_function(self, callee: dict) -> str | None:
        """The function that a call through a cast of its name names (`((int (*)(float, int))f)(x, n)`), or None."""
        if callee.get("kind") != "CStyleCastExpr" or self.fn is None:
            return None
        inner = _strip_parens(_inner(callee)[0])
        if inner.get("kind") == "ImplicitCastExpr" and inner.get("castKind") == "FunctionToPointerDecay":
            inner = _strip_parens(_inner(inner)[0])
        if inner.get("kind") != "DeclRefExpr" or inner["referencedDecl"].get("kind") != "FunctionDecl":
            return None
        return self._callee_symbol(inner)

    def _cast_exe_call(self, callee: dict, wide_ret) -> str | None:
        """The function a call through a cast of a plain executable function names (PAL's
        `((s32 (*)(s32))func_001F98C0)(12)`), called directly as a call by name is; else None.
        Through OPENRAC_CODE such a call found no level copy for an executable function the
        catalogue places nowhere else, kept the executable's address, and ran the level's own
        function there: the PAL flight to Quartu faded to black for 1.4M frames."""
        sym = self._cast_function(callee) if wide_ret is None else None
        if sym is None:
            return None
        if "__" in sym or sym in getattr(self.program, "splits", {}) or self._folded_places(sym):
            return None
        places = self.program.code_places(sym)
        if not places or any(o >= 0 for o, _ in places):
            return None
        if not getattr(self.program, "relocate", None) or LEVEL_NAME.match(self.fn.code):
            return None  # code_address forms no OPENRAC_CODE here
        if self._level_hook(sym) is not None:
            return None
        f = self.program.lookup(self.unit, sym)
        if f is None or not f.sig.prototyped or f.sig.variadic:
            return None
        return sym

    def _function_at(self, overlay: int, address: int) -> str | None:
        """The function a call through that place finds (Program.function_at), or None."""
        at = getattr(self.program, "function_at", None)
        return at(overlay, address) if at is not None else None

    def _call_as_defined(self, sym: str, fp: str, args: list, result_t: ctype.Type) -> str | None:
        """A call by name that goes through a code address (a folded name's place, a level's copy,
        another level's function): through the definition's own type, its arguments matched to its
        parameters as the EE passes them (each kind in its order, as a direct call), when the call
        site's declaration puts a kind at another position or reads another kind of result. On the
        EE, System V and AArch64 integers and floats travel in registers of their own, so the
        declaration's order did not matter there; on Windows x64 a position decides the register
        whatever the type, and `f(float, void *, void *)` reaching `f(void *, void *, float)` read
        its pointers from registers nobody set (rac1/ntsc's Rilgar, 0.8.0). None when the call
        site's type already lines up with the definition, or the definition cannot be matched so."""
        f = self.program.lookup(self.unit, sym)
        if f is None or not f.sig.prototyped or f.sig.variadic:
            return None
        sig = f.sig
        classes = self._arg_classes(args, sig)
        pcls = [("agg" if self.sig_cls(p) == "rec" else self._reg_class(self.sig_cls(p))) for p in sig.params]
        # A record the definition takes by its address (hostgen.json "records_by_address"): the call site's type
        # would hand the record itself on (Up Your Arsenal's func_L01_003C7D38 calls func_L01_003C7C80 through its
        # level's copy, which read the vector's x as the address of the vector).
        by_address = ("agg" in classes and len(classes) == len(pcls)
                      and all(c == pc or (c, pc) == ("agg", "i") for c, pc in zip(classes, pcls)))
        if (("agg" in classes or "agg" in pcls) and not by_address
                or any(self.cls(p) == "valist" for p in sig.params)):
            return None
        if self._folded_places(sym) and any(classes.count(k) > pcls.count(k) for k in ("i", "f")):
            # A name the catalogue folded (a small wrapper at several places of one program, each
            # calling another function): its definition is one of them, and a call site that passes
            # more of a kind than that one takes calls another, whose type is the call site's.
            # PartType74Update's colour tween goes through a place of func_L00_00237B70 with
            # (float, int, int); as the folded definition's (void *) the tween got neither the
            # fraction nor the second colour, and the fraction's IntToFloat never ran.
            return None
        result_cls = self.cls(result_t)
        ret_cls = self.sig_cls(sig.ret)
        if ret_cls == "rec":
            return None
        common = min(len(classes), len(pcls))
        same_ret = result_cls == "void" or (ret_cls != "void"
                                            and self._reg_class(ret_cls) == self._reg_class(result_cls))
        # A 64-bit parameter that the call site's type passes as a 32-bit integer: on the EE the
        # register carries all 64 bits either way; on the host the upper half is whatever the
        # caller's register held (zero on x86-64, the value's own bits on AArch64). The level 9
        # target's ring: func_002729A0's casts pass its TEX0 to func_0027E4A8's `long long` as an
        # s32, and on Linux the texture lost TH's high bits and CBP (64x4, no palette).
        narrowed = any(pc == "i" and self._wide(p) and not self._wide(self.ty(a))
                       for a, p, pc in zip(args, sig.params, pcls))
        # A parameter the definition takes past the call site's arguments, held on the console by
        # the caller's own argument in that register (a wrapper that hands its object on to a
        # level's copy: func_L00_003827C0's moby to func_0029F338's delete): passed on, as a direct
        # call does (_match_args). Through the call site's shorter type the callee read a register
        # the host had not set: Linux kept the caller's value by chance, AArch64 had a host address
        # there, and Windows' thunk nothing (Going Commando's New Game).
        passes_on = any(
            k < len(regs)
            for kind, regs in (("i", self.fn.int_params), ("f", self.fn.float_params))
            for k in range(classes.count(kind), pcls.count(kind))
        ) if self.fn is not None else False
        if classes[:common] == pcls[:common] and same_ret and not narrowed and not passes_on:
            return None  # the call site's own type passes them alike
        self.fn.report.calls.add(sym)
        self._note_mismatch(sym, sig, args, result_cls, ret_cls)
        own = ctype.Func(self._canon_type(sig.ret), tuple(self._canon_type(p) for p in sig.params), False, True)
        first, values = self._calls_in_order(sym, sig, args)
        text = f"GFN({ctype.fn_pointer(own)}, {fp})({', '.join(values)})"
        if first:
            text = f"({{ {' '.join(first)} {text}; }})"
        if result_cls == "void":
            self.fn.void_call = text if ret_cls == "void" else None
            return text
        if result_cls == "rec" and ret_cls == "int" and self._result_register(result_t):
            return self._record_of(text, result_t)
        if ret_cls == "void" or self._reg_class(ret_cls) != self._reg_class(result_cls):
            # On the console the caller read a register the callee did not set.
            self._zeroed_result(sym)
            return f"({text}, ({self.host(ctype.strip_quals(result_t))})0)"
        if result_cls == "ptr":
            return f"(gaddr)({text})"
        return f"(({self.host(ctype.strip_quals(result_t))})({text}))"

    def _call_by_order(self, link: binder.Link, hostft: ctype.Func, args: list, result_t: ctype.Type) -> str | None:
        """A call that reaches different functions, with more arguments than the registers hold (_call_by_kind
        gave None): a function that puts its integers and floats in another order than the call site is
        called through its own type, in the programs that call it. None when none does. Going Commando's
        PAL executable has the floats of func_0032DF28 after its integers, its levels' copies before."""
        if link.several_in_one:
            return None
        groups: dict[str | None, list[str]] = {}
        classes = [self._arg_class(a) for a in args]
        for (program, _), address in link.targets:
            name = self._function_at(program, address)
            function = self.program.lookup(self.unit, name) if name is not None else None
            order = [self._reg_class(self.sig_cls(p)) for p in function.sig.params] if function is not None else classes
            groups.setdefault(name if order[:len(classes)] != classes[:len(order)] else None, []).append(
                f"0x{(program + 1) << 24 | address:08X}u")
        if set(groups) == {None}:
            return None
        text = ""
        counted = dict(self.fn.link_calls)
        for name, places in groups.items():   # the first program's is the last choice: a program without a copy takes it
            self.fn.link_calls = dict(counted)   # the same calls among the arguments each time
            table = f"(const uint32_t[]){{{', '.join(places)}}}, {len(places)}"
            call = name and self._call_as_defined(name, f"openrac_link({table})", args, result_t) or (
                f"GFN({ctype.fn_pointer(hostft)}, openrac_link({table}))({', '.join(self.rv(a) for a in args)})")
            text = f"(openrac_link_has({table}) ? {call} : {text})" if text else call
        return text

    def _call_by_kind(self, fp: str, args: list, result_t: ctype.Type, integers_too: bool = False,
                      *, forwarded: bool = False) -> str | None:
        """A call through a folded name's place that passes a float: with the EE's registers, each
        kind in its order (openrac_guest_call_regs). The place is often a small wrapper that the
        runtime resolves to the function it calls (guest.cpp), whose type hostgen does not know, so
        the call site's own type is all there is; on Windows x64 a position decides the register,
        and `(float, int, int)` reaching `(unsigned, unsigned, float)` gave the colour tween of
        Batalia's bomber tank explosions garbage (blue debris). The callee's thunk gives the
        registers to its own parameters there; elsewhere the call is the same cast as before.
        integers_too: a call that passes integers only goes so as well (a call through a computed
        address, whose callee may take a float before them). With forwarded, even an empty
        argument list can leave the caller's registers for a folded wrapper. Return None
        when the arguments do not fit the registers."""
        classes = [self._arg_class(a) for a in args]
        if not forwarded and (not classes or ("f" not in classes and not integers_too)):
            return None
        return self._call_with_registers(fp, args, result_t, classes)

    def _call_with_registers(self, fp: str, args: list, result_t: ctype.Type,
                             classes: list[str], *, level_hook: bool = False) -> str | None:
        """Pack arguments for the selected definition's register thunk when they fit."""
        if "agg" in classes or self.cls(result_t) in ("rec", "double"):
            return None
        if any(self.cls(self.ty(a)) == "double" and c == "i" for a, c in zip(args, classes)):
            return None  # a double: in an integer register on the EE, in a float one on the host
        if classes.count("i") > 8 or classes.count("f") > 8:
            return None
        # Each argument into a local first, in the call's order, so that calls among them (the
        # game's random numbers) run in the order they did through the call site's type. Their names
        # are no name of the game's C: `uint64_t a1_ = (uint64_t)(a1_);` reads itself, not its a1_.
        locals_, ints, floats = [], [], []
        for k, (a, c) in enumerate(zip(args, classes)):
            if c == "i":
                # Pass a hook's integers as for a known doubleword parameter. In particular,
                # lw sign-extends a 32-bit load even when the source calls it a pointer.
                value = self._as_param(a, ctype.Base("unsigned long long")) if level_hook else self.rv(a)
                locals_.append(f"uint64_t openrac_a{k}_ = (uint64_t)({value});")
                ints.append(f"openrac_a{k}_")
            else:
                locals_.append(f"float openrac_a{k}_ = (float)({self.rv(a)});")
                floats.append(f"openrac_a{k}_")
        # A register the call does not set still held the caller's own argument on the console, as
        # a direct call passes it (_match_args); else 0.
        own_i = ["0" if r in self.fn.record_params else f"(uint64_t){r}" for r in self.fn.int_params]
        own_f = list(self.fn.float_params)
        ints += [own_i[k] if k < len(own_i) else "0" for k in range(len(ints), 8)]
        floats += [own_f[k] if k < len(own_f) else "0.0f" for k in range(len(floats), 8)]
        result_cls = self.cls(result_t)
        float_result = 1 if result_cls == "float" else 0
        regs = (f"openrac_guest_call_regs({fp}, (const uint64_t[8]){{{', '.join(ints)}}}, "
                f"(const float[8]){{{', '.join(floats)}}}, &fr_, {float_result})")
        head = " ".join(["float fr_;", *locals_])
        if result_cls == "void":
            return f"({{ {head} (void){regs}; }})"
        if result_cls == "float":
            return f"({{ {head} (void){regs}; fr_; }})"
        host = "gaddr" if result_cls == "ptr" else self.host(ctype.strip_quals(result_t))
        return f"({{ {head} ({host}){regs}; }})"

    def _recast_call(self, callee: dict, ft: ctype.Func, args: list, result_t: ctype.Type, fp: str) -> str | None:
        """A call through a named function cast to another prototype, `((void (*)(void *, float,
        int))f)(p, x, n)` for an `f(void *, int, float)`: the decompilation's way to set up the
        arguments in another order. On the EE the integers and the floats go in registers of their
        own, each kind in order, so the call is f's own; the host's ABI may not assign them that way
        (Windows x64 gives each argument a slot by position), so the call goes through f's own
        type with each kind's arguments in its order, as a direct call matches them (_call_as_defined).
        None when the callee is not such a cast or the cast's type already lines up."""
        sym = self._cast_function(callee) if ft.prototyped and not ft.variadic else None
        if sym is None:
            return None
        # Also a cast to fewer arguments of one kind (`((s32 (*)(f32))f)(1.0f)` for an
        # `f(u8 *, s32, f32)`, rac3's text width): f's own type, the parameters the call does not
        # pass taken as a direct call takes them (the caller's own, passed through).
        if "__" in sym and self.program.group_of(self.unit) is None:
            # A separate program's function standing in for one of the executable with no C
            # (_callee_symbol): the address is the executable's too, and its function is found
            # there while no other program is loaded over it.
            base = sym.rsplit("__", 1)[0]
            if base in self.program.functions:
                sym = base
        return self._call_as_defined(sym, fp, args, result_t)

    def _cross_level(self, sym: str) -> tuple[int, int] | None:
        """For a call from a function of some levels' programs to a level function placed in none
        of those levels: the callee's first place; else None."""
        if self.fn is None:
            return None
        mine = self.program.run_places(self.fn.code)
        theirs = self.program.code_places(sym)
        if not mine or not theirs or any(o < 0 for o, _ in mine) or any(o < 0 for o, _ in theirs):
            return None
        if {o for o, _ in mine} & {o for o, _ in theirs}:
            return None
        return min(theirs)

    def _port_replaces(self, sym: str | None) -> bool:
        """Whether the port has its own code in place of a function, or around it (libraries.tsv)."""
        name = self.program.canonical(sym) if sym else None
        return name in self.program.wrap or name in self.program.host or name in self.program.hook

    def _family(self, sym: str) -> str:
        """The function whose name stands for SYM and others in the C (split_places.tsv): one that a
        variant was split off, also for the executable's own function that a variant is the twin of."""
        parents, twins, seen = getattr(self.program, "split_parent", {}), getattr(self.program, "split_twin", {}), set()
        while sym not in seen:
            seen.add(sym)
            sym = twins.get(sym) or parents.get(sym) or self.program.split_name(sym)
        return sym

    def _places_of(self, sym: str) -> frozenset[tuple[int, int]]:
        """The places of a function and of those that its name stands for in the C."""
        if self.families is None:
            self.families = {}
            for name in (*getattr(self.program, "split_parent", {}), *getattr(self.program, "split_twin", {})):
                self.families.setdefault(self._family(name), set()).add(name)
        family = self._family(sym)
        if family not in self.family_places:
            names = {family, *self.families.get(family, ())}
            self.family_places[family] = frozenset(place for name in names for place in self.program.code_places(name))
        return self.family_places[family].union(self.program.code_places(sym))

    def _named_functions(self) -> set[str]:
        """The functions that this function's C names."""
        if self.fn.named_functions is None:
            self.fn.named_functions = set()
            stack = [self.fn.body_node]
            while stack:
                n = stack.pop()
                if n.get("kind") == "DeclRefExpr" and (n.get("referencedDecl") or {}).get("kind") == "FunctionDecl":
                    self.fn.named_functions.add(self._callee_symbol(n))
                stack.extend(_inner(n))
        return self.fn.named_functions

    def _link(self, sym: str, *, by_address: bool = False) -> Reached | None:
        """What this function's next call of SYM reaches, from the link map (binder.bind_call). BY_ADDRESS: never by name, for a call that has a type of its own. None when the map does not say."""
        links = getattr(self.program, "links", None)
        if links is None or self.fn is None or (self.unit, sym) in self.program.statics:
            return None
        program = self.program
        family = self._family(sym)
        nth, own_nth = (self.fn.link_calls.get(key, 0) for key in (family, (family, sym)))
        self.fn.link_calls[family], self.fn.link_calls[family, sym] = nth + 1, own_nth + 1
        kin = {frozenset(program.code_places(name)) for name in self._named_functions() if self._family(name) == family}
        link = binder.bind_call(links, program.run_places(self.fn.code), self._places_of(sym), nth,
                                {self._places_of(name) for name in self._named_functions()},
                                (frozenset(program.code_places(sym)), own_nth), kin)
        if link is None:
            return None
        name = binder.one_function(links, link, program.by_place.get)
        if name is not None and not by_address:
            return Reached(name=sym if program.canonical(sym) == name else name)
        if self._port_replaces(sym) and not all(
                self._port_replaces(program.by_place.get(links.place(place[0], to))) for place, to in link.targets):
            # The port puts its own code in front of the function the C names, and the levels' copies
            # call a twin of it that has none: the port's code is for all of them.
            return None
        places = ", ".join(f"0x{(program_ + 1) << 24 | address:08X}u" for program_, address in (
            [place for place, _ in link.targets] if link.several_in_one else link.places()))
        if not link.several_in_one:
            text = f"openrac_link((const uint32_t[]){{{places}}}, {len(link.targets)})"
        else:
            self.fn.uses_self = True
            to_each = ", ".join(f"{hexaddr(address)}" for _, address in link.targets)
            text = (f"openrac_link_copy((const uint32_t[]){{{places}}}, (const uint32_t[]){{{to_each}}}, "
                    f"{len(link.targets)}, openrac_self_)")
        reached = {self._function_at(*links.place(place[0], address)) for place, address in link.targets}
        # Different functions can put their integers and floats in another order: no one definition
        # types the call.
        return Reached(address=text, function=reached.pop() if len(reached) == 1 else None, link=link)

    def _level_hook(self, sym: str):
        """For a call to a hook stub (the game's `level_hooks`) from a function of the executable
        that the levels' programs also carry: that function's address in the executable, its size,
        its first level place, and the stub's address; else None."""
        fn = self.fn
        if fn is None or sym not in getattr(self.program, "level_hooks", ()):
            return None
        size = getattr(self.program, "sizes", {}).get(fn.code)
        places = self.program.run_places(fn.code)
        exe = [a for o, a in places if o < 0]
        levels = [(o, a) for o, a in places if o >= 0]
        twin = getattr(self.program, "level_twins", {}).get(fn.code)
        if not levels and twin is not None:
            # Its level copies are under level names (hostgen.json "level_twins"): the ammo pickup's
            # update gives the ammo through hook 0x0026F740, which ran as the empty stub.
            size, levels = twin
        if not size or not getattr(self.program, "relocate", None):
            return None
        stub = [a for o, a in self.program.code_places(sym) if o < 0]
        if not exe or not levels or not stub:
            return None
        return exe[0], size, levels[0][0], levels[0][1], stub[0]

    def _inline_helpers(self) -> dict[str, dict]:
        """The unit's static helpers that the console's compiler inlined into their callers and whose
        calls go where the caller's code goes: static definitions with no place of their own in the
        catalogue that call a folded function (_folded_places) or take the address of a level's function
        (a call through a cast of its name), themselves or through another such helper.
        symbol -> definition."""
        if self._helpers is not None:
            return self._helpers
        defs: dict[str, dict] = {}
        for decl in _inner(self.ast):
            if (decl.get("kind") == "FunctionDecl" and has_body(decl) and not decl.get("isImplicit")
                    and decl.get("storageClass") == "static" and self._mine(decl)):
                sym = self._defined_symbol(decl)
                if not self.program.code_places(sym):
                    defs[sym] = decl
        calls: dict[str, set[str]] = {}
        needed: set[str] = set()
        for sym, decl in defs.items():
            out: set[str] = set()
            called: set[int] = set()
            stack = [decl]
            while stack:
                n = stack.pop()
                if n.get("kind") == "CallExpr" and _inner(n):
                    c = _strip_parens(_inner(n)[0])
                    if c.get("kind") == "ImplicitCastExpr" and c.get("castKind") == "FunctionToPointerDecay":
                        target = _strip_parens(_inner(c)[0])
                        if (target.get("kind") == "DeclRefExpr"
                                and target["referencedDecl"].get("kind") == "FunctionDecl"):
                            out.add(self._callee_symbol(target))
                            called.add(id(target))
                elif (n.get("kind") == "DeclRefExpr" and id(n) not in called
                      and n["referencedDecl"].get("kind") == "FunctionDecl"
                      and self._in_levels(self._callee_symbol(n))):
                    # Each level has the function at another address, which only code with a place finds:
                    # Up Your Arsenal's ship vendor showed its button's text through a helper that called
                    # Veldin's address on every planet.
                    needed.add(sym)
                stack.extend(_inner(n))
            calls[sym] = out
        needed |= {sym for sym, out in calls.items() if any(c not in defs and self._folded_places(c) for c in out)}
        grew = True
        while grew:
            more = {sym for sym, out in calls.items() if sym not in needed and out & needed}
            needed |= more
            grew = bool(more)
        self._helpers = {sym: defs[sym] for sym in needed}
        return self._helpers

    def _in_levels(self, sym: str) -> bool:
        """Whether sym is a level function that more than one level's program carries."""
        if not getattr(self.program, "relocate", None):
            return False
        return len({o for o, _ in self.program.code_places(sym) if o >= 0}) > 1

    def _inline_copy(self, sym: str) -> str | None:
        """For a call of a static helper the console's compiler inlined (_inline_helpers) from a
        function that has a place of its own: a copy of the helper for this call site, translated as if
        its body were the caller's, and its name; else None.

        The helper has no code of its own in the retail program: its calls are jals in each caller's
        code. A call it makes to a folded function (one name for places that are different functions,
        which the caller's own jal tells apart: openrac_folded_call) is the caller's next call of it, and
        goes where the caller's code goes. Translated once on its own, the helper had no address to look
        in, and every caller's call went to the place nearest address 0: rac1/pal's matched
        func_L03_00251AC8 takes its particles' lifetimes from game_frames(n), a helper calling
        func_001F9850, whose places in a level's program are three tick scales; retail calls the
        level's 50/60 one there, the helper's call took another."""
        caller = self.fn
        decl = self._inline_helpers().get(sym)
        if caller is None or decl is None or sym in self._inlining:
            return None
        if not self.program.run_places(caller.code):
            return None
        k = self._inline_count.get(caller.code, 0)
        self._inline_count[caller.code] = k + 1
        name = f"{sym}__in_{caller.code}_{k}"
        counts = {c: dict(getattr(caller, c) or {}) for c in ("folded_calls", "family_calls", "hook_calls",
                                                               "folded_addresses") if getattr(caller, c, None)}
        saved = (self.fn, self.local_names, self.const_names)
        self._inlining.add(sym)
        try:
            proto, text = self.function(decl, inline=(name, caller))
            translated = not text.startswith("/* Not translated:")
        finally:
            self._inlining.discard(sym)
            self.fn, self.local_names, self.const_names = saved
        if not translated:
            # The helper is a stub (it says why itself): the caller calls it as it is, its counts as they were.
            for c in ("folded_calls", "family_calls", "hook_calls", "folded_addresses"):
                if getattr(caller, c, None) is not None:
                    getattr(caller, c).clear()
                    getattr(caller, c).update(counts.get(c, {}))
            return None
        self.inline_copies.append((proto, text))
        return name

    def _small_folded(self) -> tuple[int, int, int] | None:
        """For a small function (at most 64 bytes: a wrapper of a call or two) the catalogue folded
        (two or more places in one program, whose calls may go to different functions): the
        program of its first place, that place and its size; else None."""
        fn = self.fn
        if fn is None or not getattr(self.program, "relocate", None):
            return None
        size = getattr(self.program, "sizes", {}).get(fn.code)
        if not size or size > 64:
            return None
        places = self.program.run_places(fn.code)
        overlays = [o for o, _ in places]
        if len(overlays) == len(set(overlays)):
            return None
        home = places[0][0]
        return home, places[0][1], size

    def _folded_places(self, sym: str) -> list[tuple[int, int]]:
        """The places of a wrapper the catalogue folded, or []: a function of at most 64 bytes (a
        frame and a call or two) at two or more addresses of one program, each calling something
        else. Folded copies of a whole function are the same code and need nothing."""
        cache = getattr(self.program, "folded_cache", None)
        if cache is None:
            cache = self.program.folded_cache = {}
        split = self.program.split_name(sym) if sym not in cache else sym
        if sym not in cache and getattr(self.program, "splits", {}).get(split):
            # Some of its places are other functions (split_places.tsv): the caller's own jal says
            # which one it calls.
            cache[sym] = self.program.code_places(sym) + self.program.splits[split]
        if sym not in cache:
            # Any function with copies in one program: a wrapper's call other functions, a larger
            # function's use other globals (_copies_in_one_program); the caller's jal says which.
            places = self.program.code_places(sym) if getattr(self.program, "relocate", None) else []
            overlays = [o for o, _ in places]
            cache[sym] = places if len(overlays) != len(set(overlays)) else []
        return cache[sym]

    def _own_address(self) -> str:
        """This function's address in the program loaded when it runs."""
        places = self.program.run_places(self.fn.code)
        if not places:
            return "0u"
        level = self._shared_level()
        if level is not None:
            own = next((a for o, a in places if o == level), places[0][1])
            return f"OPENRAC_LCODE({level}, {hexaddr(own)})"
        if len({o for o, _ in places}) > 1:
            # Engine code at a place in the executable and one in each level program: the copy the
            # loaded program has (the executable's is overwritten while a level is loaded).
            literal = ", ".join(f"0x{(o + 1) << 24 | a:08X}u" for o, a in places)
            return f"openrac_guest_nearest((const uint32_t[]){{{literal}}}, {len(places)}, 0u)"
        return hexaddr(places[0][1])

    def _canon_type(self, t: ctype.Type) -> ctype.Type:
        c = self.canon(t)
        if c is None:
            return t
        return ctype.Base(c)

    def builtin_call(self, ref: dict, args: list) -> str:
        name = ref["referencedDecl"]["name"] if "referencedDecl" in ref else ref.get("name", "")
        v = [self.rv(a) for a in args]
        if name == "__builtin_va_start":
            return f"__builtin_va_start({self.lv(args[0]).text}, {v[1]})"
        if name == "__builtin_va_end":
            return f"__builtin_va_end({self.lv(args[0]).text})"
        if name == "__builtin_va_copy":
            return f"__builtin_va_copy({self.lv(args[0]).text}, {self.lv(args[1]).text})"
        if name in ("__builtin_memcpy", "__builtin_memmove"):
            return f"((gaddr)({v[0]}), {name[10:]}(G({v[0]}), G({v[1]}), {v[2]}), (gaddr)({v[0]}))"
        if name == "__builtin_memset":
            return f"((gaddr)({v[0]}), memset(G({v[0]}), {v[1]}, {v[2]}), (gaddr)({v[0]}))"
        if name == "__builtin_sqrtf" and self._ps2():
            return f"openrac_ps2_sqrt({v[0]})"  # sqrt.s: the root of |x|, cut
        if name in ("__builtin_fabsf", "__builtin_sqrtf", "__builtin_fabs", "__builtin_sqrt", "__builtin_abs"):
            return f"{name}({', '.join(v)})"
        if name == "__builtin_alloca" and self.fn is not None:
            # Space on the game stack, as the console's alloca takes it from the frame.
            self.fn.uses_alloca = True
            return f"openrac_guest_frame((uint32_t)({v[0]}))"
        raise Unsupported(f"builtin {name}")

    @staticmethod
    def _reg_class(t_cls: str) -> str:
        return "f" if t_cls == "float" else "i"

    def direct_call(self, sym: str, args: list, result_t: ctype.Type) -> str:
        if sym in BUILTINS:
            return f"{BUILTINS[sym]}({', '.join(self.rv(a) for a in args)})"
        if sym == HOSTGEN_ASM:
            raise Unsupported("inline assembly Clang cannot read")
        if sym == HOSTGEN_UNSET:
            return "0"
        if sym == "__builtin_next_arg":
            return self._next_arg(result_t)
        if sym == "__builtin_args_info" and self.fn is not None and args and _constant(args[0]) == 2:
            # The console's va_start: how many argument registers the named parameters take.
            return str(ARG_SLOTS - self._area_slots(self.fn.sig))
        f = self.program.lookup(self.unit, sym)
        if sym in ("memcpy", "memmove", "memset") and (f is None or (f.unit is None and sym not in self.program.host)):
            # The C library's, which the game declares by name without defining it (its own copies
            # sit at other addresses): on game memory, as the builtins are.
            v = [self.rv(a) for a in args]
            if sym == "memset":
                return f"((gaddr)({v[0]}), memset(G({v[0]}), {v[1]}, {v[2]}), (gaddr)({v[0]}))"
            return f"((gaddr)({v[0]}), {sym}(G({v[0]}), G({v[1]}), {v[2]}), (gaddr)({v[0]}))"
        if sym in HOST_MATH and (f is None or (f.unit is None and sym not in self.program.host)):
            # A C library maths function the game calls without defining it (declared or
            # not): the host's, on values.
            # abs and labs are in stdlib.h, which would declare the game's own names (free, rand).
            name = "__builtin_abs" if sym in ("abs", "labs") else sym
            if sym == "sqrtf" and self._ps2():
                name = "openrac_ps2_sqrt"  # sqrt.s: the root of |x|, cut
            return f"{name}({', '.join(self.rv(a) for a in args)})"
        if f is None:
            raise Unsupported(f"call to {sym}, which the program does not know")
        if f.unit is not None and f.unit != self.unit and prototype(f, self.program.typedefs) is None:
            # A record by value: game_protos.h has no form for it (callers_of_unprototyped).
            raise Unsupported(f"call to {sym}, whose signature the shared prototypes cannot hold")
        if self.cls(result_t) == "rec" and self.sig_cls(f.sig.ret) != "rec" and not self._result_register(result_t):
            # The definition is written from its instructions, with the record's register as a number.
            raise Unsupported(f"call to {sym} for a record, which it returns as a number here")
        self.fn.report.calls.add(sym)
        sig = f.sig
        result_cls = self.cls(result_t)
        first, values = self._calls_in_order(sym, sig, args)
        # A static helper the console's compiler inlined here: its copy for this call site (after the
        # arguments, whose calls come first in the caller's code too).
        copy = self._inline_copy(sym)
        text = f"{cname(copy) if copy else self._function_name(sym)}({', '.join(values)})"
        if first:
            text = f"({{ {' '.join(first)} {text}; }})"
        ret_cls = self.sig_cls(sig.ret)
        self._note_mismatch(sym, sig, args, result_cls, ret_cls)
        if result_cls == "void":
            self.fn.void_call = text if ret_cls == "void" else None
            return text
        if result_cls == "rec" and ret_cls == "int":
            return self._record_of(text, result_t)
        if ret_cls == "void" or self._reg_class(ret_cls) != self._reg_class(result_cls) or ret_cls == "rec" != result_cls:
            # On the console the caller read a register the callee did not set.
            self._zeroed_result(sym)
            return f"({text}, ({self.host(ctype.strip_quals(result_t))})0)"
        # A double comes back in an integer register too (_as_param), all 64 bits of it.
        if ret_cls == "double" and result_cls in ("int", "ptr"):
            return f"((long long)openrac_double_bits({text}))"
        elif result_cls == "double" and ret_cls in ("int", "ptr"):
            return f"openrac_bits_double((uint64_t)({text}))"
        if result_cls == "ptr":
            return f"(gaddr)({text})"
        if result_cls == "rec":
            return text
        if sym in getattr(self.program, "returns_64", ()) and result_cls == "int":
            return f"((long long)({text}))"  # all 64 bits, as the register holds them
        return f"(({self.host(ctype.strip_quals(result_t))})({text}))"

    def _note_mismatch(self, sym: str, sig, args: list, result_cls: str, ret_cls: str) -> None:
        """Record a direct call whose site disagrees with the callee's definition in what the EE's
        registers carry: fewer or more integer (or float) arguments than it takes, or a result it
        does not return. Another order of the two kinds is the same call on the EE. For
        report.json's call_site_mismatches."""
        if not sig.prototyped:
            return
        what = []
        kinds = [self._arg_class(a) for a in args]
        pkinds = [("agg" if self.sig_cls(p) == "rec" else self._reg_class(self.sig_cls(p))) for p in sig.params]
        for k, label in (("i", "integer"), ("f", "float"), ("agg", "record")):
            n, m = kinds.count(k), pkinds.count(k)
            if n != m and not (sig.variadic and n > m):
                what.append(f"{n} {label} arguments for {m}")
        if result_cls != "void" and (ret_cls == "void" or self._reg_class(ret_cls) != self._reg_class(result_cls)):
            what.append(f"reads a {result_cls} result, returns {ret_cls}")
        if what:
            self.fn.report.mismatches.append(f"{sym}: {'; '.join(what)}")

    def _spent_arguments(self, sig, args: list) -> list[tuple[int, str]]:
        """The arguments past what the callee takes that do something (`f(g())` where f takes nothing): the
        call passes them to no one, but the EE ran them, and _match_args leaves them out. Each one's place in
        ARGS and its C."""
        if not sig.prototyped or sig.variadic:
            return []
        classes = self._arg_classes(args, sig)
        pcls = [("agg" if self.sig_cls(p) == "rec" else self._reg_class(self.sig_cls(p))) for p in sig.params]
        if "agg" in classes or "agg" in pcls:
            return []
        out = []
        for kind in ("i", "f"):
            given = [place for place, c in enumerate(classes) if c == kind]
            out += [(place, f"(void)({self.rv(args[place])});") for place in given[pcls.count(kind):]
                    if _does_something(args[place])]
        return out

    def _record_copy_slot(self, t: ctype.Type) -> str:
        """Space for a copy of a record of type T in the function's frame, for passing it by
        its address (used only when T is bigger than eight bytes)."""
        fn = self.fn
        if fn is None:
            raise Unsupported("a record passed by address outside a function")
        fname = f"byref_{len(fn.frame)}"
        fn.frame.append((fname, ByRef(t)))
        return f"(frame_ + (gaddr)offsetof(struct openrac_frame_{fn.name}, {fname}))"

    def _arg_classes(self, args, sig) -> list[str]:
        """_arg_class of each of ARGS, passed to a function of type SIG. A float that it takes as a double is passed
        as one, in an integer register."""
        doubles = {k for k, p in enumerate(sig.params) if self.sig_cls(p) == "double"}
        return ["i" if k in doubles and self.cls(self.ty(a)) == "double" else self._arg_class(a)
                for k, a in enumerate(args)]

    def _arg_class(self, a: dict) -> str:
        """Which register file the call site put the argument in."""
        t = self.ty(a)
        c = self.cls(t)
        if c == "double" and a.get("kind") == "ImplicitCastExpr" and a.get("castKind") == "FloatingCast":
            inner_t = self.ty(_inner(a)[0])
            if self.cls(inner_t) == "float":
                return "f"  # a float promoted by an unprototyped call: kept a float
        if c == "rec":
            return "agg"
        return self._reg_class(c)

    def _calls_in_order(self, sym: str, sig, args: list) -> tuple[list[str], list[str]]:
        """The statements that keep the arguments' own calls in the call site's order, and the values of the
        parameters (_match_args), some of them as locals of those statements. The definition can take its integers before a float that the call site passes
        between them (_match_args), or not take one that calls (_spent_arguments): two random numbers
        among the arguments would then swap places."""
        values = self._match_args(sym, sig, args)
        sources, self._sources = self._sources, []
        spent = self._spent_arguments(sig, args)
        at = {id(a): k for k, a in enumerate(args)}
        calling = [(at[id(a)], k) for k, a in enumerate(sources) if id(a) in at and self._has_call(a)]
        if calling == sorted(calling) and all(place < own for place, _ in spent for own, _ in calling):
            return [text for _, text in spent], values
        first, values = dict(spent), list(values)
        for place, k in calling:
            first[place] = f"__auto_type arg{place}_ = {values[k]};"
            values[k] = f"arg{place}_"
        return [first[place] for place in sorted(first)], values

    def _has_call(self, a: dict) -> bool:
        """Whether evaluating an argument calls a function."""
        if a.get("kind") == "CallExpr":
            return not self._is_unset(a)
        return any(self._has_call(c) for c in _inner(a))

    def _is_unset(self, a: dict) -> bool:
        """An argument clangast.py put in for one a call to a K&R function leaves out."""
        while a.get("kind") in ("ImplicitCastExpr", "CStyleCastExpr", "ParenExpr") and _inner(a):
            a = _inner(a)[0]
        if a.get("kind") != "CallExpr" or not _inner(a):
            return False
        callee = _inner(a)[0]
        while callee.get("kind") in ("ImplicitCastExpr", "ParenExpr") and _inner(callee):
            callee = _inner(callee)[0]
        return callee.get("kind") == "DeclRefExpr" and callee.get("referencedDecl", {}).get("name") == HOSTGEN_UNSET

    def _match_args(self, sym: str, sig, args: list) -> list[str]:
        self._sources = []  # the argument each value comes from, for _calls_in_order
        if getattr(self.program, "unpassed_registers", False):
            # hostgen.json "unpassed_registers": an argument a call to a K&R function leaves out
            # is the register the caller left: its own argument there, as for any call that
            # passes fewer than the callee takes (Up Your Arsenal's func_003AB608 hands its
            # second and third arguments to func_003AB3F0 that way).
            args = [a for a in args if not self._is_unset(a)]
        if not sig.prototyped:
            return [self.rv(a) for a in args]
        classes = self._arg_classes(args, sig)
        pcls = [("agg" if self.sig_cls(p) == "rec" else self._reg_class(self.sig_cls(p))) for p in sig.params]
        if "agg" in classes or "agg" in pcls:
            if len(args) != len(sig.params):
                raise Unsupported(f"call to {sym} with records, and {len(args)} arguments for {len(sig.params)}")
            out = []
            for a, c, p, pc in zip(args, classes, sig.params, pcls):
                if c == "agg" and pc != "agg":
                    # A record where the callee takes a scalar. The EE's ABI (EABI) passes a
                    # record of up to eight bytes in the register, and a bigger one as the
                    # address of a copy in the caller's frame (PAL Yeedil's trooper_init_spawned
                    # hands its three links to moby_fuse_linked_objects so).
                    canon_p = self.canon(p) or "int"
                    copy = self._record_copy_slot(self.ty(a))
                    out.append(f"({{ {self.declare(self.ty(a), 'rec_')} = {self.rv(a)}; uint64_t bits_ = 0; "
                               f"if (sizeof rec_ > 8) {{ memcpy(G({copy}), &rec_, sizeof rec_); bits_ = {copy}; }} "
                               f"else memcpy(&bits_, &rec_, sizeof rec_); ({canon_p})bits_; }})")
                elif c != "agg" and pc == "agg":
                    raise Unsupported(f"call to {sym}: a scalar where it takes a record")
                else:
                    out.append(self._as_param(a, p))
            return out
        ints = [a for a, c in zip(args, classes) if c == "i"]
        floats = [a for a, c in zip(args, classes) if c == "f"]
        out, sources = [], []
        ni = nf = 0
        counted = False
        for p, pc in zip(sig.params, pcls):
            if pc == "f":
                src, k, regs = floats, nf, self.fn.float_params
                nf += 1
            else:
                src, k, regs = ints, ni, self.fn.int_params
                ni += 1
            sources.append(src[k] if k < len(src) else None)
            if k < len(src):
                out.append(self._as_param(src[k], p))
            elif k < len(regs):
                # The callee reads a register the call did not set: on the
                # console it still held the caller's own argument.
                self.fn.report.passthrough.append(f"{sym} argument {len(out) + 1}")
                if regs[k] in self.fn.record_params:
                    # The caller's own argument was a record: as for a record passed
                    # where a scalar is taken, the register held its first eight bytes.
                    canon_p = self.canon(p) or "int"
                    out.append(f"({{ uint64_t bits_ = 0; memcpy(&bits_, &{regs[k]}, sizeof {regs[k]} < 8 ? "
                               f"sizeof {regs[k]} : 8); ({canon_p})bits_; }})")
                else:
                    out.append(self._cast_to(regs[k], p))
            elif len(out) >= len(sig.params) - len(getattr(self.program.lookup(self.unit, sym), "extra", ()) or ()):
                # A parameter the callee's C leaves out that this call does not pass either
                # (params_from_declarations): 0, as the callee's short definition passed on before.
                out.append(self._cast_to("0", p))
            else:
                # Nothing of the caller's own in that register either: on the console it held
                # whatever the caller last put there, which C does not say (hostgen's report).
                detail = f"{sym} argument {len(out) + 1}"
                self.fn.report.zero_args.append(detail)
                if not counted:
                    # Counted once a call, in a site of the call's own (guest.h, openrac_reach_site):
                    # the run's OPENRAC_REACH file says which of these the game reached.
                    counted = True
                    out.append(self._cast_to(
                        f"({{ static openrac_reach_site site_ = {{\"{self.fn.name}\", \"zero-args\", "
                        f"\"{detail}\", 0, 0}}; openrac_guest_reach(&site_); 0; }})", p))
                else:
                    out.append(self._cast_to("0", p))
        if sig.variadic:
            extra = {id(a) for a in ints[ni:] + floats[nf:]}
            rest = [a for a in args if id(a) in extra]
            f = self.program.lookup(self.unit, sym)
            if (f is not None and getattr(f, "arg_area", False) and f.unit is not None and sym not in self.program.host
                    and sym not in self.program.wrap):
                out += self._area_args(sym, rest, ARG_SLOTS - ni)
            else:
                out += [self.rv(a) for a in rest]
        self._sources = sources
        return out

    def _area_args(self, sym: str, args: list, slots: int) -> list[str]:
        """The variable arguments of a call to a function that reaches them as the EE's argument save area
        (program.py uses_arg_area): each the doubleword its register held, a 32-bit value sign-extended as
        the EE keeps one, and zeros for the registers the call does not set, so the callee's va_arg reads
        exactly SLOTS doublewords (_arg_area), as the assembly's calls and the dispatcher pass them."""
        if len(args) > slots:
            raise Unsupported(f"call to {sym} with variable arguments on the stack, past the argument registers")
        out = []
        for a in args:
            t = self.ty(a)
            c = self.cls(t)
            if c in ("float", "double"):
                raise Unsupported(f"call to {sym} with a floating-point variable argument")
            if c not in ("int", "ptr"):
                raise Unsupported(f"call to {sym} with a variable argument of type {t}")
            v = self.rv(a)
            out.append(f"(uint64_t)({v})" if self._wide(t) else f"(uint64_t)(int64_t)(int32_t)({v})")
        return out + ["(uint64_t)0"] * (slots - len(args))

    def _next_arg(self, result_t: ctype.Type) -> str:
        """__builtin_next_arg(last) in a variadic definition: on the EE the address past the last named
        argument's slot in the save area GCC spills the argument registers to, where the stack arguments
        begin. The C steps back from it to the first unnamed register's doubleword and passes the area on
        (`(char *)__builtin_next_arg(id) - 0x38`). Here the area is a frame field of the doublewords the
        host's variable arguments carry (one per register past the named ones; _area_args), filled on
        entry, and the builtin is its end."""
        fn = self.fn
        if fn is None or not fn.sig.variadic:
            raise Unsupported("__builtin_next_arg outside a variadic function")
        slots = self._area_slots(fn.sig)
        if slots <= 0:
            raise Unsupported("__builtin_next_arg with every argument register named")
        if fn.arg_area is None:
            fn.arg_area = f"openrac_arg_area_{len(fn.frame)}"
            fn.frame.append((fn.arg_area, ctype.Arr(ctype.Base("unsigned long long"), slots)))
        end = (f"(frame_ + (gaddr)offsetof(struct openrac_frame_{fn.name}, {fn.arg_area}) + "
               f"(gaddr){slots * 8})")
        return self._cast_to(end, result_t) if self.cls(result_t) != "ptr" else f"(gaddr){end}"

    def _area_slots(self, sig) -> int:
        """How many argument registers ($a0-$t3) a variadic function's named parameters leave: the
        doublewords of its save area. A float parameter goes in a float register."""
        return ARG_SLOTS - sum(1 for p in sig.params if self.sig_cls(p) != "float")

    def _as_param(self, a: dict, p: ctype.Type) -> str:
        c = self.cls(p)
        if (c == "valist") != (self.cls(self.ty(a)) == "valist"):
            # On the console a va_list is a pointer into the caller's argument area,
            # so C passes one where the other is declared; on the host it is the
            # compiler's own type, which a game address cannot stand for.
            raise Unsupported("a va_list passed as a game pointer, or the other way round")
        if c in ("rec", "valist"):
            return self.rv(a)
        if self.fn is not None and self.fn.wide_params and self._wide(p):
            # A parameter of the function's own that it only passes on (widen_forwarded): all 64 bits, unchanged,
            # whatever casts the C puts around it.
            n = a
            while n.get("kind") in ("ImplicitCastExpr", "CStyleCastExpr", "ParenExpr") and _inner(n):
                n = _inner(n)[0]
            ref = n.get("referencedDecl", {}) if n.get("kind") == "DeclRefExpr" else {}
            if ref.get("id") in self.fn.wide_params and ref.get("id") in self.fn.host:
                return self._cast_to(self.fn.host[ref["id"]], p)
        v, given, taken = self.rv(a), self.cls(self.ty(a)), self.sig_cls(p)
        # A double travels in an integer register: C that calls it a `long long` passes its bits
        # (rac2's func_L14_0042D018 multiplies 0x4000000000000000LL, which is 2.0).
        if taken == "double" and given in ("int", "ptr"):
            return f"openrac_bits_double((uint64_t)({v}))"
        if given == "double" and taken in ("int", "ptr"):
            return self._cast_to(f"openrac_double_bits({v})", p)
        if (self._wide(p) and given in ("int", "ptr") and not self._wide(self.ty(a))
                and not self._names_a_variable(a) and not self._wide_call(a)):
            # A 32-bit value (an int, an unsigned, a pointer: the call site's own type) that the
            # call computes or loads, where the definition takes 64 bits: on the EE the register
            # holds it sign-extended, as every 32-bit load and operation leaves it (rac1:
            # FontPrintWindow hands its colour on as a `void *` loaded from a table to FontPrint's
            # u64, 0x80FFA888 is 0xFFFFFFFF80FFA888 there). A variable or parameter passed as it is
            # keeps whatever its register held, as the port carries it (a TEX0 the matching C keeps
            # in an int, a parameter passed on); so does a call of a "returns_64" function (all its
            # bits: Effect_DrawEntryList(..., GetEffectTex(0x2C), ...)).
            v = f"(int32_t)({v})"
        return self._cast_to(v, p)

    def _wide_param(self, n: dict) -> str | None:
        """The host name of the widened parameter (widen_forwarded) N reads, through parentheses, NoOp casts
        and the read itself; None for anything else."""
        if self.fn is None or not self.fn.wide_params:
            return None
        while (n.get("kind") == "ParenExpr" or (n.get("kind") in ("ImplicitCastExpr", "CStyleCastExpr")
                                                 and n.get("castKind") in ("LValueToRValue", "NoOp"))) and _inner(n):
            n = _inner(n)[0]
        ref = n.get("referencedDecl", {}) if n.get("kind") == "DeclRefExpr" else {}
        if ref.get("id") in self.fn.wide_params and ref.get("id") in self.fn.host:
            return self.fn.host[ref["id"]]
        return None

    def _names_a_variable(self, a: dict) -> bool:
        """The argument is a variable or parameter by name (through casts and parentheses)."""
        n = a
        while n.get("kind") in ("ImplicitCastExpr", "CStyleCastExpr", "ParenExpr") and _inner(n):
            n = _inner(n)[0]
        return n.get("kind") == "DeclRefExpr" and n.get("referencedDecl", {}).get("kind") in ("VarDecl", "ParmVarDecl")

    _WIDE_INTS = frozenset({"long long", "long long int", "unsigned long long", "unsigned long long int",
                            "signed long long", "signed long long int"})

    def _wide(self, t: ctype.Type) -> bool:
        """An integer type of 64 bits (the EE's long, long long and their typedefs)."""
        r = self.resolve(t)
        if self.cls(r) != "int" or not isinstance(r, ctype.Base):
            return False
        k = r.name if r.name in ctype.INT_NAMES else canon(r, self.program.typedefs if self.program else None)
        return k in self._WIDE_INTS

    def _cast_to(self, v: str, p: ctype.Type) -> str:
        canon = self.canon(p)
        if canon is None:
            return v
        return f"({canon})({v})"
