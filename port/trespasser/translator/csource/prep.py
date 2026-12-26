# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""The decompilation's sources, prepared for Clang to read as the console's C.

hostgen never changes the decompilation. It copies the files it reads into
its own build directory and changes the copies in ways that keep every line
where it was:

- `long` becomes `long long`: the EE's GCC has a 64-bit long, where Clang's
  32-bit MIPS target has a 32-bit one. `long long` stays as it is. So does an
  integer constant's L suffix: `1UL << 60` is a 64-bit shift on the console.
- In a unit the game's own compiler built (hostgen.json "long_long_128"),
  `long long` is a 128-bit integer, as that compiler has it (SN's GCC 2.95.3:
  `*(long long *)p = 0` is `por` + `sq`), and is written openrac_ti /
  openrac_uti first (widen_long_long); the libraries Sony's 2.9-ee built keep
  a 64-bit one.
- File-scope `__asm__(...)` statements are blanked: they only lay out the
  matching build's object files (padding, sections).
- An `#include "data_inc/<block>.inc"` is written `0`: the block's values, which
  the decompilation's own build writes from the disc and its repository leaves
  out. The port has a global's values from the player's disc (without_disc_values).
- A string literal that runs across lines, which GCC 2.95 accepted, becomes
  one literal per line, concatenated: the same string, the same lines.
- A struct or union defined inside a cast, `((struct { ... } *)p)->field`,
  gets a name and is defined on the first line of its function: Clang's JSON
  leaves out a record defined inside an expression, so hostgen could not lay
  it out and the whole function became a stub.
- A file that declares `typedef char *va_list;` itself calls it game_va_list: the console's
  va_list, a game pointer, not the host's (own_va_list). So is one a file's functions are given
  and never start (given_va_list).
- With candidates (hostgen.json "candidates"), a function the decompilation
  still has as an assembly stub gets the candidate's C at the end of its file
  (use_candidates).
- With overrides (hostgen.json "overrides"), a function the decompilation has
  as matching C has its definition blanked and the port's own C at the end of
  its file (use_overrides).
- With aliases (hostgen.json "aliases"), a readable name the decompilation
  defines as a macro for an address name (`#define DrawFlare func_0022F258`)
  is written as that address name, outside comments, strings and `#define`
  lines (unalias): the same code for Clang, and the passes here, which know
  game symbols by their address names, see every definition and call.

Not run on its own: hostgen.py prepares each C file with it before Clang reads it.
"""

from __future__ import annotations

import json
import re
import textwrap
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

from translator.lower import vu0asm

# A C token that can contain the word long without being the keyword.
_SKIP = re.compile(
    r'"(?:\\.|[^"\\])*"'       # string literal (one line)
    r"|'(?:\\.|[^'\\])*'"      # character literal
    r"|/\*.*?\*/"              # block comment
    r"|//[^\n]*",              # line comment
    re.S,
)
_LONG = re.compile(r"\blong\b(\s+(?:long|double)\b)?")
# An integer constant with one L in its suffix (L, UL, LU), not LL.
_LONG_SUFFIX = re.compile(r"\b((?:0[xX][0-9A-Fa-f]+|\d+)(?:[uU]?))([lL])(?![lL])([uU]?)\b")


def widen_long(text: str) -> str:
    """Every `long` that is not part of `long long` or `long double` becomes `long long`."""
    out = []
    pos = 0
    for m in _SKIP.finditer(text):
        out.append(_widen(text[pos:m.start()]))
        out.append(m.group(0))
        pos = m.end()
    out.append(_widen(text[pos:]))
    return "".join(out)


def _widen(code: str) -> str:
    code = _LONG.sub(lambda m: m.group(0) if m.group(1) else "long long", code)
    return _LONG_SUFFIX.sub(lambda m: m.group(1) + m.group(2) * 2 + m.group(3), code)


# `long long` as a type (with its sign and an `int`), not one a mode attribute right after it sizes:
# name_wide_casts takes those.
_LONG_LONG = re.compile(r"\b(?:(unsigned|signed)\s+)?long\s+long\b(?:\s+int\b)?"
                        r"(?!(?:\s+int\b)?\s*__attribute__\s*\(\(\s*mode\b)")


def widen_long_long(text: str, names: tuple[str, ...] = ()) -> str:
    """Every `long long` type becomes openrac_ti (openrac_uti when unsigned): the 128-bit integer
    `long long` is in a unit of the game's own compiler (SN's GCC 2.95.3; rac1/pal's
    docs/LEVERS.md: `long` is 64-bit, `long long` 128-bit). The matching C clears or copies a
    quadword through it (`*(long long *)&b = 0` is `por` + `sq`, all 16 bytes); read as Clang's
    64-bit long long, the copy moved 8 bytes and left z and w as they were. So do NAMES, a header's
    typedefs of it (u64). Comments, strings and integer constants stay. Runs before widen_long,
    which leaves no `long` it could take."""
    typedefs = re.compile(rf"\b(?:{'|'.join(names)})\b") if names else None

    def widen(code: str) -> str:
        code = _LONG_LONG.sub(_quad, code)
        return typedefs.sub(lambda m: "openrac_uti" if m.group(0).startswith("u") else "openrac_ti", code) if typedefs else code

    out = []
    pos = 0
    for m in _SKIP.finditer(text):
        out.append(widen(text[pos:m.start()]))
        out.append(m.group(0))
        pos = m.end()
    out.append(widen(text[pos:]))
    return "".join(out)


def _quad(m: re.Match) -> str:
    return "openrac_uti" if m.group(1) == "unsigned" else "openrac_ti"


def blank_file_scope_asm(text: str) -> str:
    """Blanks `__asm__(...);` statements that start a line at file scope."""
    chars = list(text)
    depth = 0          # braces: file scope is depth 0
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if c == "/" and text.startswith("/*", i):
            end = text.find("*/", i + 2)
            i = n if end < 0 else end + 2
            continue
        if c == "/" and text.startswith("//", i):
            end = text.find("\n", i)
            i = n if end < 0 else end
            continue
        if c in "\"'":
            i = _skip_literal(text, i)
            continue
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
        elif depth == 0 and (i == 0 or text[i - 1] == "\n") and text.startswith("__asm__", i):
            end = _statement_end(text, i)
            if end is not None:
                for j in range(i, end):
                    if chars[j] != "\n":
                        chars[j] = " "
                i = end
                continue
        i += 1
    return "".join(chars)


_DISC_VALUES = re.compile(r'^[ \t]*#[ \t]*include[ \t]*"data_inc/[^"\n]*"', re.M)


def without_disc_values(text: str) -> str:
    """Writes `0` for each `#include "data_inc/<block>.inc"`, the values of a global's initializer.

    A decompilation with its data in C keeps the values out of its repository: its build writes
    these files from the disc, and a checkout has none of them. Clang then refused the whole file
    and its functions were lost with it. The declaration keeps its type and its size, which it
    names itself; the values come from the player's disc. It is `0` whether or not the file is
    there, so a checkout where the decompilation was built gives the same port.

    A `static` one keeps its #include: hostgen reads a static constant's value from the C
    (lower.py _static_constant), and a 0 in its place would be wrong without a word."""
    def value(m: re.Match) -> str:
        declaration = text[text.rfind(";", 0, m.start()) + 1:m.start()]
        return m.group(0) if re.search(r"\bstatic\b", declaration) else "0"

    return _DISC_VALUES.sub(value, text)


_ASM_START = re.compile(r"\b(?:__asm__|__asm|asm)\b(?:\s*(?:__volatile__|volatile))*\s*\(")
_J_CONSTRAINT = re.compile(r'"([=+]?)(&?)j"')
_VF_CLOBBER = re.compile(r'"\$?vf\d+"')


def _vu0_statements(text: str):
    """Yield the start match, statement end and template end for literal VU0 statements."""
    last = 0
    for m in _ASM_START.finditer(text):
        if m.start() < last:
            continue
        end = _statement_end(text, m.start())
        if end is None:
            continue
        stmt = text[m.start():end]
        j, parts = m.end() - m.start(), []
        while True:  # past the instructions
            s = re.compile(r'\s*"((?:[^"\\]|\\.)*)"').match(stmt, j)
            if s is None:
                break
            parts.append(s.group(1))
            j = s.end()
        if not vu0asm.is_vu0("".join(parts).replace("\\n", "\n").replace("\\t", "\t")):
            continue  # another unit's registers (abs.s on "j"): left for Clang to refuse, as before
        last = end
        yield m, end, j


def vu0_register_operands(text: str) -> str:
    """Operands of inline assembly in GCC's "j" class (a VU0 vector register, which Clang does
    not know) are written with "m" instead, the same length (`"=&j"` as `"=m" `): Clang then
    reads the statement, with the operand as the C variable it is, and lower.py writes its VU0
    instructions as C on that variable (vu0asm.py). Only the operand lists of statements with
    VU0 instructions change."""
    if "j\"" not in text:
        return text
    out, last = [], 0
    for m, end, j in _vu0_statements(text):
        stmt = text[m.start():end]
        fixed = stmt[:j] + _J_CONSTRAINT.sub(lambda c: f'"{c.group(1)}m"' + (" " if c.group(2) else ""), stmt[j:])
        out.append(text[last:m.start()])
        out.append(fixed)
        last = end
    out.append(text[last:])
    return "".join(out)


def vu0_register_clobbers(text: str) -> str:
    """Let Clang read vector clobbers as memory barriers; the VU0 instructions still lower to C."""
    if _VF_CLOBBER.search(text) is None:
        return text
    out, last = [], 0
    for match, end, template_end in _vu0_statements(text):
        statement = text[match.start():end]
        at, depth, colons = template_end, 0, 0
        while at < len(statement):
            character = statement[at]
            token = _SKIP.match(statement, at)
            if token is not None:
                at = token.end()
                continue
            if character == "(":
                depth += 1
            elif character == ")":
                if depth == 0:
                    break
                depth -= 1
            elif character == ":" and depth == 0:
                colons += 1
                if colons == 3:
                    # Operand expressions can contain colons of their own; only this list is clobbers.
                    tail = _SKIP.sub(lambda token: '"memory"' if _VF_CLOBBER.fullmatch(token[0])
                                     else token[0], statement[at + 1:])
                    out += [text[last:match.start()], statement[:at + 1], tail]
                    last = end
                    break
            at += 1
    out.append(text[last:])
    return "".join(out)


def _skip_literal(text: str, i: int) -> int:
    quote = text[i]
    i += 1
    while i < len(text) and text[i] != quote:
        i += 2 if text[i] == "\\" else 1
    return i + 1


def _statement_end(text: str, i: int) -> int | None:
    """The index after the `;` that ends the asm statement starting at i."""
    j = text.find("(", i)
    if j < 0:
        return None
    depth = 0
    while j < len(text):
        c = text[j]
        if c in "\"'":
            j = _skip_literal(text, j)
            continue
        if text.startswith("/*", j):  # (an apostrophe in one begins no literal)
            j = text.find("*/", j + 2) + 2
            if j < 2:
                return None
            continue
        if c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
            if depth == 0:
                k = j + 1
                while k < len(text) and text[k] in " \t\r\n":
                    k += 1
                return k + 1 if k < len(text) and text[k] == ";" else j + 1
        j += 1
    return None


def split_multiline_strings(text: str) -> str:
    """Ends a string literal at each line break inside it and reopens it on
    the next line, keeping the newline as \\n."""
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c == "/" and text.startswith("/*", i):
            end = text.find("*/", i + 2)
            end = n if end < 0 else end + 2
            out.append(text[i:end])
            i = end
            continue
        if c == "/" and text.startswith("//", i):
            end = text.find("\n", i)
            end = n if end < 0 else end
            out.append(text[i:end])
            i = end
            continue
        if c == "'":
            end = _skip_literal(text, i)
            out.append(text[i:end])
            i = end
            continue
        if c == '"':
            out.append(c)
            i += 1
            while i < n and text[i] != '"':
                if text[i] == "\\" and i + 1 < n:  # an escape, or a continued line: kept
                    out.append(text[i:i + 2])
                    i += 2
                    continue
                if text[i] == "\n":
                    out.append('\\n"\n"')
                else:
                    out.append(text[i])
                i += 1
            if i < n:
                out.append('"')
                i += 1
            continue
        out.append(c)
        i += 1
    return "".join(out)


# A cast to a record defined on the spot, without a tag: "(struct { ... }".
_CAST_RECORD = re.compile(r"\(\s*(struct|union)\s*\{([^{}]*)\}")
# The first line of a function's definition (clangast's _FUNC_START).
_FUNCTION_START = re.compile(r"^(?:static\s+|extern\s+)?[A-Za-z_][\w\s\*]*\b\w+\s*\(")


_CODE_NOISE = re.compile(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|/\*.*?\*/|//[^\n]*', re.S)


def _function_of_lines(lines: list[str]) -> list[int | None]:
    """For each line, the first line of the function definition it is inside (by brace depth, so a
    `}` in column 0 that closes a block of a case is not taken for the function's end), else None.
    A function written on one line is inside itself (Up Your Arsenal's Aquatos and Kerwan helpers,
    `static inline R30 *rec_of(u8 *st) { return ... + S32(st, 0x334) + 1; }`)."""
    text = _CODE_NOISE.sub(lambda m: re.sub(r"[^\n]", " ", m.group(0)), "\n".join(lines))
    depth, start, out = 0, None, []
    for i, line in enumerate(text.split("\n")):
        if depth == 0 and _FUNCTION_START.match(lines[i]) and not lines[i].rstrip().endswith(";") \
                and not lines[i].lstrip().startswith("#"):
            start = i
        out.append(start if depth > 0 else None)
        for c in line:
            if c == "{":
                depth += 1
            elif c == "}":
                depth = max(0, depth - 1)
        if start is not None and (depth > 0 or (start == i and "{" in line)):
            out[i] = start
    return out


def name_cast_records(text: str) -> str:
    """A record defined inside a cast gets a name (openrac_cast_LINE_N) and its definition goes
    to the start of the first line of the function around it; every line stays where it was."""
    if not _CAST_RECORD.search(text):
        return text
    lines = text.split("\n")
    out = []
    last = 0
    definitions: dict[int, list[str]] = {}
    owner = _function_of_lines(lines)
    for m in _CAST_RECORD.finditer(text):
        line = text.count("\n", 0, m.start())
        start = owner[line]
        if start is None:
            continue  # not in a function (a macro in a header): left as it is
        name = f"openrac_cast_{line + 1}_{len(definitions.get(start, []))}"
        body = " ".join(m.group(2).split())
        definitions.setdefault(start, []).append(f"{m.group(1)} {name} {{ {body} }};")
        # The lines the record ran over are kept, empty.
        out.append(text[last:m.start()] + f"({m.group(1)} {name}" + "\n" * m.group(0).count("\n"))
        last = m.end()
    lines = ("".join(out) + text[last:]).split("\n")
    for start, records in definitions.items():
        lines[start] = " ".join(records) + " " + lines[start]
    return "\n".join(lines)


# A one-line macro of the unit's own: `#define NAME body` or `#define NAME(a, b) body`.
_DEFINE = re.compile(r"^[ \t]*#[ \t]*define[ \t]+(\w+)(?:\(([^()]*)\))?[ \t]+(\S.*?)[ \t]*$")
_UNDEF = re.compile(r"^[ \t]*#[ \t]*undef[ \t]+(\w+)")


def _expand_line(line: str, name: str, params: list[str] | None, body: str) -> str:
    """LINE with every use of the macro NAME written out (outside strings); a use whose
    arguments do not close on this line, or are not as many as the parameters, stays."""
    out, pos = [], 0
    for m in re.finditer(r'"(?:\\.|[^"\\\n])*"|\b' + re.escape(name) + r"\b", line):
        if m.group(0).startswith('"') or m.start() < pos:  # a use inside a use just written out
            continue
        if params is None:
            out.append(line[pos:m.start()] + body)
            pos = m.end()
            continue
        at = m.end()
        while at < len(line) and line[at] in " \t":
            at += 1
        if at >= len(line) or line[at] != "(":
            continue
        depth, end = 0, None
        for i in range(at, len(line)):
            depth += line[i] == "("
            depth -= line[i] == ")"
            if depth == 0:
                end = i
                break
        if end is None:
            continue
        inner = line[at + 1:end]
        cuts = _top_level_commas(inner)
        args = [inner[a + 1:b].strip() for a, b in zip([-1] + cuts, cuts + [len(inner)])]
        if args == [""] and not params:
            args = []
        if len(args) != len(params):
            continue
        given = dict(zip(params, args))
        text = re.sub(r"\b(" + "|".join(map(re.escape, params)) + r")\b",
                      lambda p: given[p.group(1)], body) if params else body
        out.append(line[pos:m.start()] + text)
        pos = end + 1
    return "".join(out) + line[pos:]


_MACRO_NESTING = 8


def _join_cast_macros(lines: list[str]) -> list[str]:
    """A macro continued over several lines, whose body defines a record inside a cast or uses a macro that
    does (`#define DROP(st) do { if (S32(st, 0x318) ...`), on its first line, its other lines left blank:
    every line stays where it was."""
    casts: set[str] = set()  # the names of the macros above whose use defines a record

    def defines_one(body: str) -> bool:
        return _CAST_RECORD.search(body) is not None or not casts.isdisjoint(re.findall(r"\w+", body))

    for i, line in enumerate(lines):
        if not (m := _DEFINE.match(line)):
            continue
        if not line.endswith("\\"):
            if defines_one(m.group(3)):
                casts.add(m.group(1))
            continue
        end = i
        while lines[end].endswith("\\") and end + 1 < len(lines):
            end += 1
        joined = " ".join(part.rstrip("\\").strip() for part in lines[i:end + 1])
        m = _DEFINE.match(joined)
        if m and defines_one(m.group(3)):
            casts.add(m.group(1))
            lines[i:end + 1] = [joined] + [""] * (end - i)
    return lines


def expand_cast_macros(text: str) -> str:
    """A one-line macro of the unit whose body defines a record inside a cast is written out where
    it is used, so name_cast_records finds the record in each function (Clang's JSON leaves a
    record out that a macro defined: rac1/pal's `#define S_I(p, o) (((struct { char _p[o]; int v;
    } *)(p))->v)`). Uses in other macros' bodies are written out too; on other preprocessor lines,
    and after an #undef, they stay as they are; every line stays where it was."""
    if not _CAST_RECORD.search(text) or "define" not in text:
        return text
    lines = _join_cast_macros(text.split("\n"))
    for i, line in enumerate(lines):
        m = _DEFINE.match(line)
        if not m or line.endswith("\\") or not _CAST_RECORD.search(m.group(3)) or "#" in m.group(3):
            continue
        name, body = m.group(1), m.group(3)
        params = None if m.group(2) is None else [p.strip() for p in m.group(2).split(",") if p.strip()]
        if params is not None and any(not re.fullmatch(r"[A-Za-z_]\w*", p) for p in params):
            continue  # variadic
        for j in range(i + 1, len(lines)):
            u = _UNDEF.match(lines[j])
            if u and u.group(1) == name:
                break
            if name not in lines[j]:
                continue
            if lines[j].lstrip().startswith("#"):
                # Another macro written with this one (`#define HERO(T, o) F(D_00189E20, T, o)`) gets it
                # written out in its body, so that it is a cast macro too and its own uses are written
                # out in turn; other preprocessor lines stay as they are.
                d = _DEFINE.match(lines[j])
                if d is None or lines[j].endswith("\\") or d.group(1) == name:
                    continue
            # Again for a use in another's arguments: FLD(FLD(p, char *, 8), int, 4).
            for _ in range(_MACRO_NESTING):
                written = _expand_line(lines[j], name, params, body)
                if written == lines[j]:
                    break
                lines[j] = written
    return "\n".join(lines)


def expand_file_cast_macros(own: str, text: str) -> str:
    """OWN (C hostgen puts at the end of a file) with the file's cast macros written out, as
    expand_cast_macros does for the file's own C: the macros sit in the file, not in OWN, so
    prepare(OWN) alone would keep them and Clang's JSON would leave their records out."""
    defines = [line for line in _join_cast_macros(text.split("\n"))
               if (m := _DEFINE.match(line)) and not line.endswith("\\") and _CAST_RECORD.search(m.group(3))]
    if not any(re.search(r"\b" + _DEFINE.match(d).group(1) + r"\b", own) for d in defines):
        return own
    return expand_cast_macros("\n".join(defines) + "\n" + own).split("\n", len(defines))[-1]


# A 128-bit integer written as a type name: "int __attribute__((mode(TI)))" before a "*" or a ")";
# the mode sets the width whatever integer type it is written on ("unsigned long long", "long"...).
_WIDE_CAST = re.compile(r"\b(?:(unsigned|signed)\s+)?(?:long\s+long|long|int|short|char)(?:\s+int)?"
                        r"\s+__attribute__\(\(mode\(TI\)\)\)(?=\s*[*)])")


def name_wide_casts(text: str) -> str:
    """Clang keeps a mode attribute on a declaration and drops it from a type name, so a copy
    through `*(int __attribute__((mode(TI))) *)p` moved 4 bytes of the 16 (8 through `unsigned long
    long __attribute__((mode(TI)))`). The type is written as openrac_ti / openrac_uti
    (openrac_hostgen.h), which carry the attribute in their typedefs."""
    return _WIDE_CAST.sub(lambda m: "openrac_uti" if m.group(1) == "unsigned" else "openrac_ti", text)


# GCC's cast as an lvalue, written at a statement's start: "((u8 *)q->p[9]) = 0;".
_LVALUE_CAST = re.compile(r"^(\s*)\(\(([\w ]+\*+)\)(.+)\) = (.*;)\s*$", re.M)


def name_lvalue_casts(text: str) -> str:
    """Clang refuses GCC's lvalue cast. It stores in the operand as the cast's type, which C says
    with a pointer to that type."""
    def write(m: re.Match) -> str:
        operand, depth = m.group(3), 0
        for c in operand:
            depth += (c == "(") - (c == ")")
            if depth < 0:
                return m.group(0)  # the closing parenthesis was not the cast's
        return f"{m.group(1)}*({m.group(2)} *)&({operand}) = {m.group(4)}"
    return _LVALUE_CAST.sub(write, text)


_VA_BUILTINS = ("vfprintf", "vprintf", "vsprintf", "vsnprintf", "vfscanf", "vscanf", "vsscanf")
_LABELLED_VA_BUILTIN = re.compile(
    r"\b(" + "|".join(_VA_BUILTINS) + r")\s*\([^;{}]*\)\s*__asm__\(\s*\"(?:FUN|func)_")


def rename_va_builtins(text: str) -> str:
    """A game function that is named like a C library function taking a va_list (the US
    decompilation's `vfprintf(FILE *, const char *, void *) __asm__("FUN_00116da8")`) is renamed
    NAME_game in its file. Clang otherwise takes it for the library's own, gives its definition the
    host's va_list while its body uses the game's pointer, and the translation casts one to the other
    (a struct on Linux on ARM, where it does not compile). The assembler label keeps the symbol. A
    `__typeof__(NAME)` (the file's alias) is renamed too: Clang declares the library's own only where
    the file has a FILE type of that name, so elsewhere the plain name is undeclared."""
    names = set(_LABELLED_VA_BUILTIN.findall(text))
    if not names:
        return text
    word = re.compile(r"\b(" + "|".join(sorted(names)) + r")\b(?=\s*[()])")
    out, pos = [], 0
    for m in _SKIP.finditer(text):
        out.append(word.sub(r"\1_game", text[pos:m.start()]))
        out.append(m.group(0))
        pos = m.end()
    out.append(word.sub(r"\1_game", text[pos:]))
    return "".join(out)


_OWN_VA_LIST = re.compile(r"^[ \t]*typedef[ \t]+(?:char|void)[ \t]*\*[ \t]*va_list[ \t]*;", re.M)
_VA_LIST_WORD = re.compile(r"\bva_list\b")


def own_va_list(text: str) -> str:
    """A file that declares `typedef char *va_list;` (or `void *`) itself (no <stdarg.h>) means the console's
    va_list: a pointer into the caller's argument area, which its C walks itself (newlib's
    _vfprintf_r reads `*(int *)((ap += 8) - 8)`). hostgen takes the name va_list for the host's
    own type, which a game address cannot stand for, so in such a file the name becomes
    game_va_list, a plain pointer typedef."""
    if not _OWN_VA_LIST.search(text) or re.search(r"#[ \t]*include[ \t]*<stdarg\.h>", text):
        return text
    out = []
    pos = 0
    for m in _SKIP.finditer(text):
        out.append(_VA_LIST_WORD.sub("game_va_list", text[pos:m.start()]))
        out.append(m.group(0))
        pos = m.end()
    out.append(_VA_LIST_WORD.sub("game_va_list", text[pos:]))
    return "".join(out)


_BUILTIN_VA_LIST = re.compile(r"^([ \t]*typedef[ \t]+)__builtin_va_list([ \t]+\w+[ \t]*;)", re.M)
_VA_ARG = re.compile(r"\b__builtin_va_arg\(\s*(\w+)\s*,\s*([^()]+?)\s*\)")


def given_va_list(text: str) -> str:
    """A file with a va_list of the compiler's (`typedef __builtin_va_list va_list_124EC8;`, newlib's
    vfscanf in Up Your Arsenal's multiplayer) that starts none is given its callers', which is the
    console's: the address of the arguments, eight bytes each. The type becomes a game pointer and
    each read of it a step. As the host's own type the routine did not compile against its callers."""
    if "va_start" in text or not _BUILTIN_VA_LIST.search(text):
        return text
    return _VA_ARG.sub(r"(*(\2 *)((\1 += 8) - 8))", _BUILTIN_VA_LIST.sub(r"\1char *\2", text))


# What unalias leaves alone: comments, literals and preprocessor definitions; and the words it reads.
_ALIAS_TOKEN = re.compile(
    r'"(?:\\.|[^"\\\n])*"'
    r"|'(?:\\.|[^'\\\n])*'"
    r"|/\*.*?\*/"
    r"|//[^\n]*"
    r"|^[ \t]*#[ \t]*define\b(?:\\\n|[^\n])*"
    r"|\b[A-Za-z_]\w*\b",
    re.S | re.M,
)
_ALIAS_DEFINE = re.compile(r'^[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)[ \t]+((?:D|func)_\w+)[ \t]*$', re.M)
_LOCAL_INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]+"([^"]+)"', re.M)


def read_alias_header(path) -> str:
    """A names header's text and that of the parts it includes (rac1's include/names/*.h)."""
    text = path.read_text(encoding="utf-8", errors="surrogateescape")
    parts = [path.parent / part for part in _LOCAL_INCLUDE.findall(text)]
    return "\n".join([text] + [read_alias_header(part) for part in parts if part.is_file()])


def read_aliases(text: str) -> dict[str, str]:
    """readable name -> address name, from a header of `#define NAME func_ADDR` lines."""
    return {m.group(1): m.group(2) for m in _ALIAS_DEFINE.finditer(text) if m.group(1) != m.group(2)}


_CARRIED = re.compile(r"\br1_(func|D)_(?:L\d\d_)?[0-9A-Fa-f]{8}\b")


def read_carried_aliases(text: str) -> dict[str, str]:
    """carried name -> address name, from a build's table of derived values (JSON, "values":
    {name: "0x00123456"}). Going Commando's C keeps rac1-decomp's names for what it has not
    named yet (`r1_func_0011DB98`, `r1_D_00130420`: rac1's addresses, not this game's); its own
    build reads their values from the retail bytes. Each becomes the address name of its value
    here (`func_0011F818`, `D_00134DB8`)."""
    values = json.loads(text).get("values", {})
    out = {}
    for name, value in values.items():
        m = _CARRIED.fullmatch(name)
        if m and isinstance(value, str):
            out[name] = f"{m.group(1)}_{int(value, 0):08X}"
    return out


def unalias(text: str, aliases: dict[str, str]) -> str:
    """TEXT with each readable name of ALIASES written as its address name (see the top)."""
    if not aliases:
        return text
    undone = {name for name in re.findall(r"^[ \t]*#[ \t]*undef[ \t]+(\w+)", text, re.M) if name in aliases}

    def one(m: re.Match) -> str:
        word = m.group(0)
        if word.lstrip().startswith("#"):
            # A carried name keeps its meaning inside a macro's body too (a `#define SIFCMD`
            # over `r1_D_00158300`); readable names stay as they are there.
            word = _CARRIED.sub(lambda c: aliases.get(c.group(0), c.group(0)), word)
            # A readable name the file defines again as an expression (rac1's loaders.c,
            # `#undef compressed_class_resources` then `#define compressed_class_resources
            # ((int *)((char *)class_resource_ids + 0x60))`) is defined under its address name,
            # as its #undef and its uses are written. Only after an #undef: a readable name the
            # file defines over its own address (`#define is_point_inside_clip_volume ((int
            # (*)(void *, int))func_00215570)`, a cast for the calls) stays a macro of that name.
            own = re.match(r"([ \t]*#[ \t]*define[ \t]+)([A-Za-z_]\w*)(?=[ \t(])(.*)", word, re.S)
            if own and own.group(2) in undone:
                word = own.group(1) + aliases[own.group(2)] + own.group(3)
            return word
        return aliases.get(word, word)
    return _ALIAS_TOKEN.sub(one, text)


def prepare(text: str) -> str:
    """The decompilation's C text with every fix this module makes, in order, for Clang and
    hostgen."""
    text = vu0_register_operands(rename_va_builtins(given_va_list(own_va_list(name_lvalue_casts(name_wide_casts(name_cast_records(expand_cast_macros(widen_long(split_multiline_strings(blank_file_scope_asm(without_disc_values(text))))))))))))
    return vu0_register_clobbers(text)


# The path may be several adjacent strings over as many lines (the NTSC decomp's long paths).
_INCLUDE_ASM = re.compile(r'^[ \t]*(?:INCLUDE_ASM|ASM_FUNC|LINKER_REMNANT)\(\s*(?:"[^"]*"\s*)+,\s*(\w+)\s*\)\s*;?[ \t]*(?:/\*.*?\*/)?[ \t]*$', re.M)


# A file-scope declaration of a game symbol (data or function) with no assembler name of its own.
_GAME_DECL = re.compile(
    r'(?:^|(?<=; /\*hc\*/ ))(?:extern[ \t]+)?[A-Za-z_][\w \t\*]*?[ \t\*]((?:D|func)_\w+)([^;{}=]*);', re.M)
_DEFINED = re.compile(r'^[A-Za-z_][\w \t\*]*?[ \t\*]((?:D|func)_\w+)\s*\([^;{}]*\)\s*\{', re.M)


_MULTI_DECL = re.compile(
    r'^((?:extern[ \t]+)?[A-Za-z_][\w \t]*?)([ \t\*]+(?:D|func)_\w+[^;{}=]*);', re.M)


def _top_level_commas(s: str) -> list[int]:
    depth, at = 0, []
    for i, c in enumerate(s):
        if c in "([":
            depth += 1
        elif c in ")]":
            depth -= 1
        elif c == "," and depth == 0:
            at.append(i)
    return at


def split_declarators(text: str) -> str:
    """One declaration per name: `extern float f(int), g(float);` becomes
    `extern float f(int); /*hc*/ extern float g(float);`, on the same line (the comment marks where
    own_declarations may start a declaration in the middle of a line).

    own_declarations gives each declared name an assembler name after its declarator; with several
    declarators in one statement it would put the first name's assembler name after the last one,
    and every call to one of them would reach another (Batalia's func_L08_002F7318 called the
    int-to-float conversion for sqrt). Commas inside a parameter list stay."""
    def split(m: re.Match) -> str:
        base, rest = m.group(1).rstrip(), m.group(2)
        cuts = _top_level_commas(rest)
        if not cuts:
            return m.group(0)
        parts, last = [], 0
        for c in cuts:
            parts.append(rest[last:c])
            last = c + 1
        parts.append(rest[last:])
        return "; /*hc*/ ".join(base + (p if p[:1] in " \t*" else " " + p) for p in parts) + ";"
    return _MULTI_DECL.sub(split, text)


def own_declarations(text: str, tag: str) -> str:
    """The candidate's declarations of game symbols, under names of its own.

    Several candidates can end up in one file, beside the matched C, and each
    declares what it uses its own way (a table as int * here, as char there).
    C rejects two declarations of one name with different types, so each
    declared name becomes NAME<tag> with the assembler name NAME: the same
    symbol for hostgen, a separate declaration for Clang. Names the candidate
    defines keep theirs."""
    # An assembler name after the symbol's first use is an error, and a host has no small data.
    # `T x SDATA(D_...)` under a name of its own keeps the global through the assembler name
    # (func_L06_00403130's `baselineGP SDATA(D_L06_001B3284)`).
    text = split_declarators(re.sub(r"^(?![ \t]*#).*\bSDATA\(\w+\).*$",
                                    lambda m: re.sub(r"(?<=\b)(?P<n>\w+)(?P<d>(?:\[[^\]]*\])*)[ \t]+SDATA\((\w+)\)",
                                                     lambda k: k.group("n") + k.group("d") + (
                                                         "" if k.group("n") == k.group(3)
                                                         else f' __asm__("{k.group(3)}")'),
                                                     m.group(0)),
                                    text, flags=re.M))
    defined = set(_DEFINED.findall(text))
    names = []
    for m in _GAME_DECL.finditer(text):
        name, tail = m.group(1), m.group(2)
        if name in defined or "__asm__" in tail or "SDATA(" in tail or "__attribute__" in tail or "," in tail.split("(")[0]:
            continue
        if name not in names:
            names.append(name)
    for name in names:
        text = re.sub(r'"(?:\\.|[^"\\\n])*"|\b' + name + r'\b',
                      lambda m: m.group(0) if m.group(0).startswith('"') else name + tag, text)
        # The assembler name goes after the declarator, before attribute macros (MACRO_ADDR).
        text = re.sub(r'(?:^|(?<=; /\*hc\*/ ))((?:extern[ \t]+)?[A-Za-z_][\w \t\*]*?[ \t\*]' + name + tag
                      + r'\b[^;{}=]*?)((?:[ \t]+(?:[A-Z][A-Z0-9_]*(?:\([^;()]*\))?|__attribute__\(\([^;]*?\)\)))*)[ \t]*;',
                      lambda m: f'{m.group(1)} __asm__("{name}"){m.group(2)};', text, flags=re.M)
    return text


_TYPEDEF_RECORD = re.compile(r"\btypedef\s+(?:struct|union)\b[^{;]*\{")
_RECORD_TAG = re.compile(r"^(?:struct|union)[ \t]+(\w+)[ \t]*\{", re.M)
_TYPEDEF_MODE = re.compile(r"(?<![\w ]\n)^typedef\b[^;{(\n]*?\b(\w+)[ \t]+__attribute__\b[^;\n]*;", re.M)


def own_records(text: str, tag: str) -> str:
    """The candidate's typedefs of records, under names of its own.

    Two definitions of one record are two types to C however alike they read, so a candidate
    that defines what its file also defines (`typedef struct { ... } V4;`) cannot sit beside it.
    The same for a record's tag (`struct Slot { ... };`) and a typedef of a mode (`typedef int
    Quad __attribute__((mode(TI)));`). One under a `#define` is its own guard, shared with the file."""
    names = []
    for m in _TYPEDEF_RECORD.finditer(text):
        depth, at = 1, m.end()
        while at < len(text) and depth:
            depth += (text[at] == "{") - (text[at] == "}")
            at += 1
        # `} V4;`, or with attributes first (`} __attribute__((aligned(16))) V4;`, rac3's)
        name = re.match(r"\s*(?:__attribute__\s*\(\((?:[^()]|\([^()]*\))*\)\)\s*)*(\w+)\s*;", text[at:])
        if name:
            names.append(name.group(1))
    names += [m.group(1) for m in _RECORD_TAG.finditer(text)]
    names += [m.group(1) for m in _TYPEDEF_MODE.finditer(text)]
    names = list(dict.fromkeys(names))
    for name in names:
        text = re.sub(r'"(?:\\.|[^"\\\n])*"|(?<!mode\()\b' + name + r'\b',
                      lambda m: m.group(0) if m.group(0).startswith('"') else name + tag, text)
    return text


def own_statics(text: str, tag: str) -> str:
    """The candidate's own file-scope statics (helpers and tables), under names of its own.

    Each candidate is a file of its own in the decompilation, so two may keep a static helper of
    one name (two sky candidates' `sky_sign_set`); put in one file, Clang rejects the second.
    A static is nobody else's symbol, so NAME becomes NAME<tag> wherever the candidate uses it."""
    names = []
    for m in re.finditer(r"^static\b[^;{=(\[]*?\b([A-Za-z_]\w*)[ \t]*[(\[=;]", text, re.M):
        if m.group(1) not in names:
            names.append(m.group(1))
    for name in names:
        text = re.sub(r'"(?:\\.|[^"\\\n])*"|\b' + name + r'\b',
                      lambda m: m.group(0) if m.group(0).startswith('"') else name + tag, text)
    return text


def without_definitions(text: str, names: set[str]) -> str:
    """TEXT without the definitions of the functions NAMES (each from its first line to its closing
    brace), a comment in the place of each.

    One file of the port's own C can hold several functions (hand/): when the decompilation
    matches one of them, the file it is put into for the others would define that one twice, and
    Clang refuses the whole file. The matched C stands; the copy steps aside."""
    for name in names:
        while True:
            span = _definition(text, name)
            if span is None:
                break
            text = (text[:span[0]] + f"/* hostgen: {name} is matched C in this file now; this copy is left out */"
                    + text[span[1]:])
    return text


# The records name_cast_records defined ahead of a function, on its first line. A record's body
# has no braces (_CAST_RECORD), so each record matches one way only: with `.*?` a line of a few
# hundred records (a functional candidate's) had exponentially many ways to fail.
_CAST_RECORDS_AHEAD = r'(?:(?:struct|union) openrac_cast_\d+_\d+ \{[^{}\n]*\}; )*'


# An old-style definition's parameter declarations, between its name list and its body
# (`void f(a) int a; {`).
_OLD_STYLE_PARAMETERS = r'(?:[A-Za-z_][^;{}()]*;\s*)*'


def _definition(text: str, name: str) -> tuple[int, int] | None:
    """Where TEXT defines the function NAME: from its first line (with the cast records
    name_cast_records put ahead of it, which belong to it) to after its closing brace."""
    m = re.search(r'^' + _CAST_RECORDS_AHEAD + r'[A-Za-z_][\w \t\*]*?[ \t\*]' + re.escape(name)
                  + r'\s*\([^;{}]*\)\s*' + _OLD_STYLE_PARAMETERS + r'\{', text, re.M)
    if not m:
        return None
    depth, at = 0, m.end() - 1
    while at < len(text):
        c = text[at]
        if c == '"' or c == "'":            # a brace in a string or a character is not one
            close = at + 1
            while close < len(text) and text[close] != c:
                close += 2 if text[close] == "\\" else 1
            at = close
        elif text.startswith("/*", at):
            at = text.find("*/", at) + 1
        elif text.startswith("//", at):
            at = text.find("\n", at)
        elif c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                break
        at += 1
    return m.start(), at + 1


def _prototype(definition: str, name: str) -> str:
    """The declaration of the function a DEFINITION (from _definition) defines, on one line,
    without the cast records ahead of it (types of its body, not of its signature)."""
    m = re.match(_CAST_RECORDS_AHEAD + r'([A-Za-z_][\w \t\*]*?[ \t\*]' + re.escape(name)
                 + r'\s*)(\([^;{}]*\))\s*(' + _OLD_STYLE_PARAMETERS + r')\{', definition)
    # (An old-style definition is no prototype: its declaration says nothing of its parameters.)
    return " ".join((m.group(1) + ("()" if m.group(3) else m.group(2))).split()) + ";"


_STRINGS_AND_COMMENTS = re.compile(r'"(?:\\.|[^"\\\n])*"|/\*.*?\*/|//[^\n]*', re.S)


def _named_in(text: str, name: str) -> bool:
    """Whether C text names NAME as an identifier (not inside a string, an asm label, or a comment)."""
    return re.search(r'\b' + re.escape(name) + r'\b', _STRINGS_AND_COMMENTS.sub(" ", text)) is not None


def defines(text: str, name: str) -> bool:
    """Whether C TEXT (an override, as written; indented as a whole or not) has a definition of the
    function NAME."""
    return _definition(prepare(textwrap.dedent(text)), name) is not None


def has_definition(text: str, name: str) -> bool:
    """Whether prepared C TEXT defines the function NAME."""
    return name in text and _definition(text, name) is not None


def use_overrides(text: str, overrides: dict[str, str], used: set[str]) -> str:
    """Puts the port's own C in place of matched C (hostgen.json "overrides").

    An override is C for a function the decompilation has as matching C, for what the port has to
    do otherwise: a stack slot retail reads before anything wrote it, a 64-bit value the matching C
    keeps in an int. The matched definition is blanked (its lines stay, so no line of the file
    moves; its prototype stays when the file names the function later, a callback it registers)
    and the override goes at the end of the file, as a candidate does; the decompilation
    itself is never changed. One file of C may override several functions of the file; one it
    defines that is not overridden stands aside for the matched C (without_definitions).

    A `static` helper keeps its place: only its own file sees it, and a static that is called ahead
    of its definition reads as a function of another file. Its C goes on the lines the matched one
    had."""
    names = [n for n in overrides if n in text and _definition(text, n) is not None]
    if not names:
        return text
    tail = []
    added: set[int] = set()
    for name in names:
        span = _definition(text, name)
        # A file that names the function after its definition (a draw callback it registers) needs a
        # declaration there: the override's prototype (its signature may differ from the matched C's:
        # a result the matching C declares void), on the line the matched definition started.
        own = expand_file_cast_macros(overrides[name], text)
        keep = ""
        helper = re.match(r"static\b", text[span[0]:span[1]]) is not None
        if helper:
            mine = _definition(prepare(own), name)
            if mine:
                body = _STRINGS_AND_COMMENTS.sub(
                    lambda m: m.group(0) if m.group(0).startswith('"') else " ", prepare(own)[mine[0]:mine[1]])
                keep = " ".join(body.split())
        elif _named_in(text[span[1]:], name):
            mine = _definition(prepare(own), name)
            keep = _prototype(prepare(own)[mine[0]:mine[1]], name) if mine else _prototype(text[span[0]:span[1]], name)
        text = text[:span[0]] + keep + "\n" * text.count("\n", span[0], span[1]) + text[span[1]:]
        used.add(name)
        if helper:
            continue
        if id(overrides[name]) not in added:   # one file of C for several functions goes in once
            added.add(id(overrides[name]))
            others = set(_DEFINED.findall(text)) - set(names)
            tail.append(f"\n/* hostgen: {name} from the port's own C, not the matched C (overrides) */\n"
                        f"{own_declarations(without_definitions(prepare(own), others), f'_ho{len(added)}')}")
    return text + "".join(tail)


# The functions a file defines in a file-scope asm statement: `".globl NAME\\n"` in its text.
def without_if0(text: str) -> str:
    """TEXT without its `#if 0` blocks (to their own #endif or #else, the #if lines inside them
    counted), each line of one left empty: what the compiler reads of it."""
    out, depth = [], 0
    for line in text.split("\n"):
        word = re.match(r"[ \t]*#[ \t]*(\w+)(?:[ \t]+(\S+))?", line)
        kind = word.group(1) if word else ""
        if depth:
            if kind in ("if", "ifdef", "ifndef"):
                depth += 1
            elif kind == "endif":
                depth -= 1
            elif depth == 1 and kind in ("else", "elif"):
                depth = 0   # what follows is read (its #endif is no definition)
            out.append("")
        elif kind == "if" and word.group(2) == "0":
            depth = 1
            out.append("")
        else:
            out.append(line)
    return "\n".join(out)


_ASM_BODY = re.compile(r'"\s*\.globl\s+(\w+)\s*\\n"')


def read_set_aside(text: str) -> str:
    """TEXT with the C it keeps under `#if 0 /* C version (N diffs) */` read: rac3-decomp's own C of a function whose
    matched form is an asm body, which Clang does not read (hostgen.json "set_aside_c")."""
    return re.sub(r"^#if 0(?=[ \t]+/\*[^\n]*\bC version\b)", "#if 1", text, flags=re.M)


def declare_doubles(text: str, table: dict) -> str:
    """TEXT with the functions of hostgen.json "doubles_as_integers" declared as what they are: those of "results"
    return a double, those of "parameters" take one. The EE has a double in one integer register, so the
    decompilation matches with `s32` for it (`s32 r = to_double(x); sprintf(out, "%.1f", r);`), where the host's
    int would keep the number cut to a whole one. A variable that holds such a result is a double as well."""
    whole = r"\b(?:s32|int)\b"

    def named(key: str) -> str:
        return "(?:" + "|".join("func_0*" + name.removeprefix("func_").lstrip("0") for name in table.get(key, ())) + ")"

    if table.get("parameters"):
        text = re.sub(rf"(\b{named('parameters')}\s*\(\s*){whole}(\s*\w*\s*\)\s*;)", r"\1double\2", text)
    if not table.get("results"):
        return text
    results = named("results")
    text = re.sub(rf"{whole}(\s+(?:\w+\s*=\s*)?{results}\s*\()", r"double\1", text)
    for m in reversed(list(re.finditer(rf"^[ \t]*(\w+)\s*=\s*{results}\s*\(", text, re.M))):
        own = [*re.finditer(rf"\b(?:s32|int|double)(?=\s+{m.group(1)}\s*;)", text[:m.start()])]
        if own:
            text = text[:own[-1].start()] + "double" + text[own[-1].end():]
    return text


VECTOR_SUM = re.compile(r"\bvec_(add|sub)_(?:ab|ba)(?=\()|\"v(?:add|sub)\.xyz %0, %1, %2\"[^;]*?\"[jm]\"(?=\([^;,]*\)\);)")


def keep_the_seconds_w(text: str, table: dict) -> str:
    """TEXT where the vector sums hostgen.json "second_w" lists ({FUNCTION: [its nth sum or difference, from 0]})
    keep the w of the second vector, not the first's: GCC gave the result that one's register, and the store
    writes all four fields. Only the disc's code tells which (vadd.xyz $vf1, $vf2, $vf1)."""
    def second(m: re.Match) -> str:
        # Inline assembly: the second input tied to the output, as GCC had them.
        return f"vec_{m[1]}_w_of_b" if m[1] else re.sub(r'"[jm]"$', '"0"', m[0])

    for name, places in table.items():
        found = re.search(rf"^\w[^\n;{{}}]*\b{name}\([^;{{}}]*\)\s*\{{.*?^\}}", text, re.M | re.S)
        if found is None:
            continue
        body = found[0]
        sums = [*VECTOR_SUM.finditer(body)]
        for place in sorted(places, reverse=True):
            if place >= len(sums):
                raise ValueError(f"second_w: {name} has {len(sums)} vector sums, not a number {place}")
            m = sums[place]
            body = body[:m.start()] + second(m) + body[m.end():]
        text = text[:found.start()] + body + text[found.end():]
    return text


def pass_left_out(text: str, table: dict) -> str:
    """TEXT where the calls that hostgen.json "arguments_left_out" lists ({FUNCTION: {CALLEE: [argument, ...]}})
    pass all these arguments. The C matches with fewer, as `callee()`, when the value is in the register anyway;
    the translator would pass the caller's own argument (report.json "arguments_passed_through")."""
    for name, calls in table.items():
        place = _definition(text, name)
        if place is None:
            continue
        body = text[slice(*place)]
        for callee, arguments in calls.items():
            body, count = re.subn(rf"\b{callee}\s*\((?:[^()]|\([^()]*\))*\)", lambda _, call=f"{callee}({', '.join(arguments)})": call,
                                  body)
            if not count:
                raise ValueError(f"arguments_left_out: {name} does not call {callee}")
        text = text[:place[0]] + body + text[place[1]:]
        for callee in calls:
            # The file's own declaration has the fewer ones.
            text = re.sub(rf"^((?!\s*(?:return|else)\b)[ \t]*\w[\w \t*]*\b{callee}\s*\()[^;{{}}()]*(?=\)[^;{{}}]*;)", r"\1",
                          text, flags=re.M)
    return text


def by_its_own_name(text: str) -> str:
    """TEXT with a function the decompilation defines as NAME_probe, labelled with the assembler name NAME, defined as
    NAME: what reads a file by the functions it defines finds it."""
    label = re.compile(r'^([^\n;{}"]*\b(func_(?:L\d\d_)?[0-9A-F]{8})_probe\s*\([^;{}"]*\))\s*__asm__\s*\("\2"\)\s*;', re.M)
    names = [m.group(2) for m in label.finditer(text)]
    text = label.sub(r"\1;", text)
    for name in names:
        text = re.sub(rf"\b{name}_probe\b", name, text)
    return text


def use_candidates(text: str, candidates: dict[str, str], used: set[str],
                   asm_bodies: list[str] | None = None) -> str:
    """Puts candidate C in place of the assembly stubs it is written for.

    A candidate is C for a function the decompilation still has as assembly:
    a near miss that does what the retail function does without matching its
    bytes. The stub's line is blanked and the candidate goes at the end of the
    file, after every declaration it may rely on, so no line of the file moves."""
    tail = []
    added: set[int] = set()
    # What this file has as C of its own: not what is under `#if 0` (rac3-decomp keeps the best C
    # of a function it matches with an asm body there), which the compiler never reads.
    matched = set(_DEFINED.findall(without_if0(text)))

    def put(name: str) -> None:
        used.add(name)
        text = candidates[name]
        if id(text) not in added:   # one file of C for several functions goes in once
            added.add(id(text))
            suffix = f'_hc{len(added)}'
            tail.append(f"\n/* hostgen: {name} from a candidate, not the matched C */\n"
                        f"{own_records(own_statics(own_declarations(without_definitions(prepare(text), matched), suffix), suffix), suffix)}")

    def blank(m: re.Match) -> str:
        name = m.group(1)
        if name not in candidates:
            return m.group(0)
        put(name)
        return "\n" * m.group(0).count("\n")   # a stub over several lines: the lines stay

    text = _INCLUDE_ASM.sub(blank, text)
    # A whole function written as a file-scope asm body (rac3-decomp's FAKEMATCH asm bodies) is
    # not read at all under M2CTX, so it has no stub to blank: its candidate goes at the end too.
    # ASM_BODIES: the names, read before prepare blanked the file-scope asm statements.
    for name in (_ASM_BODY.findall(text) if asm_bodies is None else asm_bodies):
        if name in candidates and name not in matched:
            put(name)
    return text + "".join(tail)


def use_draft(text: str, guard: str) -> str:
    """Takes a file's own draft in place of its assembly stub: a decompilation that keeps pending
    C under the `#else` of `#ifndef GUARD` around the stub (the NTSC decomp's NON_MATCHING) has
    that branch read. Only where the stub is still there: a candidate that replaced it stands."""
    def swap(m: re.Match) -> str:
        return f"#if 0 /* hostgen: the draft below, not the stub */{m.group(1)}" if _INCLUDE_ASM.search(m.group(1)) else m.group(0)
    return re.sub(r"^#ifndef[ \t]+" + re.escape(guard) + r"\b[^\n]*(\n.*?^#else\b)", swap, text, flags=re.M | re.S)


# C the decompilation compiles after the C before it in its unit (rac3-decomp's config/us/joins.txt), which alone
# lacks what that declares: file -> the lines it needs in front.
_UNIT_HEADS = {
    "src/us/levels/func_L03_003C3B00.c": "extern int D_001CCFD0;",
    "src/us/levels/func_L07_0030FC78.c": '#include "common.h"',
    "src/us/levels/func_L07_003BDB38.c": '#include "common.h"',
}


def apply_decomp_workarounds(rel: str, text: str) -> str:
    """Temporary workarounds for upstream decompilation syntax issues.

    FIXME: These conflicting declarations must be fixed upstream in rac1-decomp.
    This is a temporary workaround so that the native port builds cleanly without
    modifying the decompilation repository. Once fixed upstream, this function should be removed.
    """
    if rel in _UNIT_HEADS:
        text = f"{_UNIT_HEADS[rel]}\n{text}"
    if rel.endswith(("src/pal/game/00280218.c", "src/us2/game/00280380.c")):
        # Going Commando PAL's func_00280A30 (v2.00's func_00280B20) is func_002804A8 (00280550) at
        # scale 1: on the disc it leaves the caller's six arguments in a0..a5 and only sets the
        # scale. Written with no parameters, it drew the text at address 0 with length 0.
        text = re.sub(
            r"extern void (func_(?:PAL_|US2_)?002(?:804A8|80550))\(float\);",
            r"extern void \1(int, unsigned long long, int, int, unsigned long long, int, float);",
            text,
        )
        text = re.sub(
            r"void (func_(?:PAL_|US2_)?00280(?:A30|B20))\(void\) \{\s*(func_(?:PAL_|US2_)?002(?:804A8|80550))\(1\.0f\);",
            r"void \1(int a0, unsigned long long a1, int a2, int a3, unsigned long long a4, int a5) {\n"
            r"    \2(a0, a1, a2, a3, a4, a5, 1.0f);",
            text,
        )
    if rel.endswith("src/us2/levels/shared/L18_00304470-cc.c"):
        # Going Commando v2.00's func_L18_00304470 hands func_0027F1D8 (the release's name by now)
        # its caller's scale, left in $f12 (the disc's code sets only a2); written with two
        # parameters, the scale would be lost. The declaration's result is void or int (the
        # decompilation may give it the definition's int).
        text = re.sub(
            r"extern (void|int) (func_\w+)\(void \*a0, void \*a1, const char \*a2\);",
            r"extern \1 \2(void *a0, void *a1, const char *a2, float a3);",
            text,
        )
        text = re.sub(
            r"void (func_(?:US2_)?L18_00304470)\(void \*a0, void \*a1\) \{\s*(func_\w+)\(a0, a1, (D_\w+)\);",
            r"void \1(void *a0, void *a1, float scale) {\n    \2(a0, a1, \3, scale);",
            text,
        )
    if re.search(r"src/pal/levels/[^/]+/L\d\d_[0-9A-F]+-hero\.c$", rel):
        # Going Commando PAL's hero update (each level's copy): for each moby near the hero, the cases
        # 0x1366 and 0x1367 call their functions with no argument, the moby `m` left in $a0 by the loop
        # (the disc's code: lw $a0, 0($s1) before both). Without it they work on address 0 and corrupt
        # the game's memory (the collision crash of PAL Endako and Joba at frame 1281).
        text = re.sub(r"(case 0x136[67]:\s*\n\s*\w+)\(\);", r"\1(m);", text)
    if rel.endswith("include/asm_functions/executable.h"):
        # A candidate defines func_0020E3D0 with a Moby *: its prototype replaces this header's line
        # (clangast._supersede), so the type must be known here. Same line, so no line moves.
        text = text.replace("/* Functions with no C definition: executable. */",
                            "typedef struct Moby Moby; /* Functions with no C definition: executable. */", 1)

    elif rel.endswith("src/overlays/l13_gemlik/vendor_002EBD00.c"):
        # func_L00_001F2BE8 has conflicting prototypes in local block vs file scope
        idx = text.find("void func_L13_002EE590(")
        end_idx = text.find("extern void func_L00_00251328(", idx) if idx != -1 else -1
        if idx != -1 and end_idx != -1:
            chunk = text[idx:end_idx]
            chunk = re.sub(
                r"extern\s+int\s+func_L00_001F2BE8\s*\(void\s*\*,\s*float,\s*int,\s*void\s*\*,\s*void\s*\);",
                '/* Temporary workaround (FIXME: fix in rac1-decomp) */\n    extern int func_L00_001F2BE8_loc(void *, float, int, void *, void *) __asm__("func_L00_001F2BE8");',
                chunk,
            )
            chunk = chunk.replace("func_L00_001F2BE8(", "func_L00_001F2BE8_loc(")
            text = text[:idx] + chunk + text[end_idx:]

    elif rel.endswith("src/overlays/l14_oltanis/vendor_002E0538.c"):
        # Local declarations in func_L14_002EE990 conflict with file-scope declarations later
        idx = text.find("void func_L14_002EE990(")
        end_idx = text.find("func_001F49B0(func_L14_002EF078", idx) if idx != -1 else -1
        if idx != -1 and end_idx != -1:
            chunk = text[idx:end_idx]
            for sym in ("D_L14_001E00D0", "D_L14_001E0350", "D_L14_001E03A0", "D_L14_001E06A0", "D_L14_00161D40"):
                chunk = re.sub(
                    r"extern\s+([A-Za-z0-9_]+)\s+" + sym + r"(\[[^\]]*\])?(\[[^\]]*\])?(\[[^\]]*\])?;",
                    r'/* Temporary workaround (FIXME: fix in rac1-decomp) */\n    extern \1 ' + sym + r'_loc\2\3\4 __asm__("' + sym + r'");',
                    chunk,
                )
                chunk = re.sub(r"\b" + sym + r"\b(?!_loc|\s*__asm__)", sym + "_loc", chunk)
            text = text[:idx] + chunk + text[end_idx:]

    elif rel.endswith("src/overlays/l18_veldin2/vendor_002F9D48.c"):
        # Local ML_9780 D_L18_0016D2E0 conflicts with ML D_L18_0016D2E0 at line 581
        idx = text.find("void func_L18_002FABE0(")
        end_idx = text.find("extern int func_001FA8A8(", idx) if idx != -1 else -1
        if idx != -1 and end_idx != -1:
            chunk = text[idx:end_idx]
            chunk = re.sub(
                r"extern\s+ML_9780\s+D_L18_0016D2E0;",
                '/* Temporary workaround (FIXME: fix in rac1-decomp) */\n    extern ML_9780 D_L18_0016D2E0_loc __asm__("D_L18_0016D2E0");',
                chunk,
            )
            chunk = re.sub(r"\bD_L18_0016D2E0\b(?!_loc|\s*__asm__)", "D_L18_0016D2E0_loc", chunk)
            text = text[:idx] + chunk + text[end_idx:]

    elif rel.endswith("src/overlays/shared/map_002465F8.c"):
        # Local int D_L00_001842F0[] and char D_00137C80[] conflict with file-scope struct declarations
        idx = text.find("void func_L00_00246EC0(")
        end_idx = text.find("typedef u32 u128", idx) if idx != -1 else -1
        if idx != -1 and end_idx != -1:
            chunk = text[idx:end_idx]
            chunk = re.sub(
                r"extern\s+int\s+D_L00_001842F0\[\];",
                '/* Temporary workaround (FIXME: fix in rac1-decomp) */\n    extern int D_L00_001842F0_loc[] __asm__("D_L00_001842F0");',
                chunk,
            )
            chunk = re.sub(
                r"extern\s+char\s+D_00137C80\[\];",
                '/* Temporary workaround (FIXME: fix in rac1-decomp) */\n    extern char D_00137C80_loc[] __asm__("D_00137C80");',
                chunk,
            )
            chunk = re.sub(r"\bD_L00_001842F0\b(?!_loc|\s*__asm__)", "D_L00_001842F0_loc", chunk)
            chunk = re.sub(r"\bD_00137C80\b(?!_loc|\s*__asm__)", "D_00137C80_loc", chunk)
            text = text[:idx] + chunk + text[end_idx:]

    elif rel.endswith("src/overlays/shared/update_0029B6A0.c"):
        # Local s32 D_L00_00173F00[] conflicts with file-scope struct declaration
        idx = text.find("void func_L00_0029BA20(")
        end_idx = text.find("extern void func_001FFDA0(", idx) if idx != -1 else -1
        if idx != -1 and end_idx != -1:
            chunk = text[idx:end_idx]
            chunk = re.sub(
                r"extern\s+s32\s+D_L00_00173F00\[\];",
                '/* Temporary workaround (FIXME: fix in rac1-decomp) */\n    extern s32 D_L00_00173F00_loc[] __asm__("D_L00_00173F00");',
                chunk,
            )
            chunk = re.sub(r"\bD_L00_00173F00\b(?!_loc|\s*__asm__)", "D_L00_00173F00_loc", chunk)
            text = text[:idx] + chunk + text[end_idx:]

    return text


def readable_names(aliases: dict[str, str], release) -> dict[str, list[str]]:
    """The primary release's address name -> the readable names that stand for it (ALIASES' values
    are the release's names; RELEASE names the primary's)."""
    if not aliases:
        return {}
    if getattr(release, "_readable", None) is None or release._readable[0] is not aliases:
        by_new: dict[str, list[str]] = {}
        for readable, address in aliases.items():
            by_new.setdefault(address, []).append(readable)
        primary: dict[str, list[str]] = {}
        names = {v: k for k, v in release.names.items()}
        for new, readable in by_new.items():
            primary[names.get(new, new)] = readable
        release._readable = (aliases, primary)
    return release._readable[1]


def copy_tree(src: Path, dst: Path, patterns=("*.c", "*.h", "*.inc"),
              candidates: dict[str, str] | None = None, used: set[str] | None = None,
              drafts: tuple[str, set[str]] | None = None, prefix: str = "",
              aliases: dict[str, str] | None = None, long_long_128: dict[str, tuple[str, ...]] | None = None,
              overrides: dict[str, str] | None = None, overridden: set[str] | None = None,
              release=None, jobs: int = 1, set_aside: dict | None = None, doubles: dict | None = None,
              second_w: dict | None = None, left_out: dict | None = None) -> int:
    """Prepares every C file under src into dst; only rewrites what changed.
    aliases (readable name -> address name) are written as their address names first (unalias).
    candidates (function name -> C) replace their assembly stubs (use_candidates);
    the names used are added to used. overrides (function name -> C) replace matched
    definitions (use_overrides); the names replaced are added to overridden. drafts (a guard
    macro, the files it applies to, named from the decompilation's top with prefix as src's own
    name) has those files' own drafts read (use_draft). long_long_128 (files named as drafts'
    are -> typedefs of it) has their own `long long` read as the 128-bit integer it is there (widen_long_long),
    before the candidates and overrides, which are C written for the port, go in. release
    (release.Release) writes another release's names for the address names (release.py).
    set_aside has the C a file sets aside for a function matched by an asm body read (read_set_aside), but in the
    files it has under "except". doubles has functions of doubles declared as such (declare_doubles), second_w
    the vector sums that keep the second vector's w (keep_the_seconds_w), left_out
    the arguments that a call does not write (pass_left_out).
    jobs > 1 prepares the files in that many processes: each file is prepared on its own."""
    options = {"src": src, "dst": dst, "prefix": prefix, "candidates": candidates, "drafts": drafts, "set_aside": set_aside,
               "aliases": aliases, "long_long_128": long_long_128, "overrides": overrides, "release": release,
               "doubles": doubles, "second_w": second_w, "left_out": left_out}
    # One file ("sources" may name a file) is itself: dst is then the copy's own path.
    paths = [src] if src.is_file() else [path for pattern in patterns for path in src.rglob(pattern)]
    if jobs > 1 and len(paths) > 1:
        with ProcessPoolExecutor(jobs, initializer=_set_copy_options, initargs=(options,)) as ex:
            results = list(ex.map(_prepare_file, paths, chunksize=16))
    else:
        _set_copy_options(options)
        results = [_prepare_file(path) for path in paths]
    for file_used, file_overridden in results:
        if used is not None:
            used |= file_used
        if overridden is not None:
            overridden |= file_overridden
    # A file the decompilation moved or removed leaves its old copy behind, which would define
    # its functions a second time.
    if dst.is_dir():
        for pattern in patterns:
            for out in dst.rglob(pattern):
                if not (src / out.relative_to(dst)).exists():
                    out.unlink()
    return len(paths)


_COPY: dict = {}


def _set_copy_options(options: dict) -> None:
    _COPY.clear()
    _COPY.update(options)


def _prepare_file(path: Path) -> tuple[set[str], set[str]]:
    """copy_tree's work on one file; the candidates and overrides it used."""
    o = _COPY
    src, dst, release, aliases = o["src"], o["dst"], o["release"], o["aliases"]
    candidates, overrides, drafts, long_long_128 = o["candidates"], o["overrides"], o["drafts"], o["long_long_128"]
    used: set[str] = set()
    overridden: set[str] = set()
    out = dst / path.relative_to(src)
    rel = (Path(o["prefix"]) / path.relative_to(src)).as_posix()
    text = path.read_text(encoding="utf-8", errors="surrogateescape")
    if release is not None and (release.splices.get(rel) or release.gone) and path.suffix == ".c":
        # The release's own definitions where its code differs (release.py), first: they are
        # the release's C, which every later step reads as it reads the shared C.
        text = release.splice(text, rel, readable_names(aliases or {}, release))
    if o["set_aside"] is not None and rel not in o["set_aside"].get("except", ()):
        text = read_set_aside(text)
    text = by_its_own_name(text)
    if long_long_128 and rel in long_long_128:
        text = widen_long_long(text, long_long_128[rel])
    if release is not None:
        # Another release's names for every address name (release.py), before anything reads
        # them; the aliases' names are the release's already.
        text = release.text(text, rel)
    text = unalias(text, aliases or {})
    if o["doubles"]:
        text = declare_doubles(text, o["doubles"])
    if o["second_w"] and path.suffix == ".c":
        text = keep_the_seconds_w(text, o["second_w"])
    if o["left_out"] and path.suffix == ".c":
        text = pass_left_out(text, o["left_out"])
    asm_bodies = _ASM_BODY.findall(text)   # prepare blanks them (blank_file_scope_asm)
    text = prepare(text)
    if candidates and path.suffix == ".c":
        text = use_candidates(text, candidates, used, asm_bodies)
    if overrides and path.suffix == ".c":
        text = use_overrides(text, overrides, overridden)
    if drafts and rel in drafts[1]:
        text = use_draft(text, drafts[0])
    text = apply_decomp_workarounds(rel, text)
    if not out.exists() or out.read_text(encoding="utf-8", errors="surrogateescape") != text:
        out.parent.mkdir(parents=True, exist_ok=True)
        # LF on every system: Clang's byte offsets must match the text hostgen reads back.
        out.write_text(text, encoding="utf-8", errors="surrogateescape", newline="\n")
    return used, overridden
