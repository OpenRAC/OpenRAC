#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""abicheck: calls through a code address whose type is not the type of the function there.

    python3 port/trespasser/translator/checks/abicheck.py port/build/release/games/rac1-ntsc/gen [--all]

hostgen writes a direct call as a call to the callee's definition (game_protos.h), so the host
compiler checks it. A call through a code address (GFN: a folded name's place, a level's copy,
another level's function) is a cast to the type the call site gives, and the function the
address finds was compiled with its own. On the EE, System V x86-64 and AArch64 integers and
floats travel in registers of their own, each kind in order, so `f(float, void *, void *)`
reaching `f(void *, void *, float)` works there; on Windows x64 an argument's position decides
its register whatever its type, and the callee reads its pointers from registers nobody set
(rac1/ntsc's Rilgar, 0.8.0: a write at 0x3FBE0000). A float result read where an integer is
returned, or the other way round, is wrong on every host.

This reads what hostgen wrote: the functions at each code address (functions.c), their
definitions (game_protos.h), and every GFN in the generated C whose address is known when it is
written (OPENRAC_LCODE, OPENRAC_CODE, a literal, openrac_folded_call's places,
the canonical target of openrac_call_in_copy, openrac_code_in_copy or openrac_code_formed).
With --disc, also follow the executable's hook calls into each registered level copy.
For each, the call's parameter at every position both have must be of the definition's
kind (integer or pointer, float, double), an integer the definition takes
in 64 bits must be passed in 64 (the host leaves a 32-bit argument's upper half unset), and a
result the call reads must be of the kind the definition returns. It exits 1 when one is not. Calls through an address
the program computes (tables of update functions) are not known here and are not checked; the
assembly's translation calls those through each function's thunk where position decides
(guest.h, OPENRAC_REGS_THUNKS).
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

INT_WORDS = {"int", "unsigned", "signed", "char", "short", "long", "gaddr", "uint8_t", "uint16_t", "uint32_t",
             "uint64_t", "int8_t", "int16_t", "int32_t", "int64_t", "openrac_u64", "openrac_s64", "size_t",
             "_Bool", "s8", "u8", "s16", "u16", "s32", "u32", "s64", "u64", "openrac_ti", "openrac_uti",
             "__int128"}

PROTO = re.compile(r"^(?P<ret>[\w\s\*]+?)\s*\b(?P<name>\w+)\((?P<params>[^()]*)\);\s*$")
ENTRY = re.compile(r'\{0x([0-9A-Fa-f]+)u, \(openrac_host_fn\)(\w+), "\w+"\}')
TABLE = re.compile(r"static const openrac_fn_entry k_(exe|overlay_(\d+))\[\]")
FN_TYPE = re.compile(r"^(?P<ret>.+?)\s*\(\*\)\((?P<params>.*)\)$", re.S)
DEFINITION = re.compile(r"^(?:static\s+)?[\w\s\*]+?\b(\w+)\([^;]*\)\s*$")
HEX = r"(?:\(gaddr\))?\(?0x([0-9A-Fa-f]+)u?\)?"


def kind(t: str) -> str:
    """The register kind of a parameter or result type as the host passes it: i, f, d, v (void),
    r (a record by value), ? (unknown)."""
    t = re.sub(r"\b(const|volatile|restrict|__restrict)\b", " ", t).strip()
    if not t or t == "void":
        return "v"
    if "*" in t:
        return "i"
    if t == "float" or t == "f32":
        return "f"
    if t in ("double", "f64", "long double"):
        return "d"
    if t.startswith(("struct ", "union ")):
        return "r"
    if all(w in INT_WORDS for w in t.split()):
        return "i"
    return "?"


WIDE_INTS = {"long long", "long long int", "unsigned long long", "unsigned long long int", "signed long long",
             "long", "unsigned long", "long int", "unsigned long int", "s64", "u64", "openrac_u64", "openrac_s64",
             "uint64_t", "int64_t"}


def wide(t: str) -> bool:
    """An integer of 64 bits as hostgen writes it (the EE's long and long long)."""
    t = " ".join(re.sub(r"\b(const|volatile|restrict|__restrict)\b", " ", t).split())
    return t in WIDE_INTS


def split_params(text: str) -> list[str]:
    """The parameters of a C parameter list, split at the commas outside brackets ("void" is
    none)."""
    text = text.strip()
    if text in ("", "void"):
        return []
    out, depth, cur = [], 0, ""
    for ch in text:
        if ch == "," and depth == 0:
            out.append(cur)
            cur = ""
            continue
        depth += ch in "(["
        depth -= ch in ")]"
        cur += ch
    out.append(cur)
    params = []
    for p in out:
        p = p.strip()
        if p == "...":
            params.append("...")
            continue
        # Drop a parameter's name (game_protos.h: `gaddr a0`).
        m = re.match(r"^(.*?[\s\*])(\w+)$", p)
        if m and m.group(2) not in INT_WORDS and m.group(2) not in ("float", "double", "void"):
            p = m.group(1)
        params.append(p.strip())
    return params


def read_protos(path: Path) -> dict[str, tuple[str, list[str]]]:
    """The prototypes of game_protos.h: return type and parameters by function name."""
    protos = {}
    for line in path.read_text().splitlines():
        m = PROTO.match(line)
        if m and not line.startswith(("#", "typedef", "/*")):
            protos[m.group("name")] = (m.group("ret").strip(), split_params(m.group("params")))
    return protos


def read_tables(path: Path) -> tuple[dict[tuple[int, int], list[str]], dict[str, set[int]]]:
    """(overlay, address) -> the functions there; and each function's overlays."""
    at: dict[tuple[int, int], list[str]] = {}
    where: dict[str, set[int]] = {}
    overlay = None
    for line in path.read_text().splitlines():
        t = TABLE.search(line)
        if t:
            overlay = -1 if t.group(1) == "exe" else int(t.group(2))
            continue
        if line.startswith("}"):
            overlay = None
            continue
        e = ENTRY.search(line)
        if e and overlay is not None:
            addr = int(e.group(1), 16)
            at.setdefault((overlay, addr), [])
            if e.group(2) not in at[(overlay, addr)]:
                at[(overlay, addr)].append(e.group(2))
            where.setdefault(e.group(2), set()).add(overlay)
    return at, where


def _balanced(text: str, start: int) -> int:
    """The index just past the parenthesis closing the one at text[start]."""
    depth = 0
    i = start
    n = len(text)
    while i < n:
        ch = text[i]
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 0:
                return i + 1
        elif ch == '"':
            i += 1
            while i < n and text[i] != '"':
                i += 2 if text[i] == "\\" else 1
        i += 1
    return -1


def _split_top(text: str) -> list[str]:
    out, depth, cur = [], 0, ""
    for ch in text:
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
            continue
        depth += ch in "([{"
        depth -= ch in ")]}"
        cur += ch
    out.append(cur.strip())
    return out


def targets(expr: str, own: set[int]) -> list[tuple[int, int]] | None:
    """The places a GFN's address can be, or None when the program computes it."""
    expr = expr.strip()
    while expr.startswith("(") and _balanced(expr, 0) == len(expr):
        expr = expr[1:-1].strip()
    m = re.fullmatch(r"OPENRAC_LCODE\((\d+),\s*" + HEX + r"\)", expr)
    if m:
        return [(int(m.group(1)), int(m.group(2), 16))]
    m = re.fullmatch(r"OPENRAC_CODE\(" + HEX + r"\)", expr)
    if m:
        return [(-1, int(m.group(1), 16))]
    m = re.fullmatch(HEX, expr)
    if m:
        addr = int(m.group(1), 16)
        return [(o, addr) for o in sorted(own or {-1})]
    m = re.match(r"openrac_folded_call\(\(const uint32_t\[\]\)\{([^}]*)\}", expr)
    if m:
        out = []
        for v in m.group(1).split(","):
            v = int(v.strip().rstrip("uU"), 16)
            out.append(((v >> 24) - 1, v & 0xFFFFFF))
        return out
    m = re.match(r"openrac_link(_copy)?\(\(const uint32_t\[\]\)\{([^}]*)\}(?:, \(const uint32_t\[\]\)\{([^}]*)\})?", expr)
    if m:
        places = [int(v.strip().rstrip("uU"), 16) for v in m.group(2).split(",")]
        to = [int(v.strip().rstrip("uU"), 16) for v in m.group(3).split(",")] if m.group(1) else places
        return [((place >> 24) - 1, address & 0xFFFFFF) for place, address in zip(places, to)]
    # All three helpers take the caller's program and the canonical target in
    # arguments one and five. code_formed also takes a fallback in argument six.
    m = re.fullmatch(r"openrac_(call_in_copy|code_in_copy|code_formed)\((.*)\)", expr, re.S)
    if m:
        helper = m.group(1)
        a = _split_top(m.group(2))
        if len(a) == (6 if helper == "code_formed" else 5) and re.fullmatch(r"-?\d+", a[0]):
            target = re.fullmatch(HEX, a[4])
            if target:
                return [(int(a[0]), int(target.group(1), 16))]
            if helper == "call_in_copy":
                # The callee may itself be a folded name's places (openrac_folded_call).
                return targets(a[4], own)
    return None


def hook_targets(expr: str, at: dict, disc) -> list[tuple[int, int]] | None:
    """Follow the same jal as guest.cpp's kth_hook, including merged calls."""
    m = re.fullmatch(r"openrac_hook_in_copy\((.*)\)", expr, re.S)
    if not m or disc is None:
        return None
    args = _split_top(m.group(1))
    if len(args) != 6 or not all(re.fullmatch(r"(?:0x[\da-fA-F]+|\d+)u?", a) for a in args):
        return None
    exe, size, home, caller, stub, k = (int(a.rstrip("u"), 0) for a in args)
    names = at.get((home, caller))
    if not names or not size or size % 4:
        return None
    offsets = []
    for i in range(0, size, 4):
        word = disc.word(-1, exe + i)
        if word is None:
            return None
        if word == (3 << 26) | ((stub >> 2) & 0x03FFFFFF):
            offsets.append(i)
            if len(offsets) > k:
                break
    if not offsets:
        return None
    offset = offsets[k] if k < len(offsets) else offsets[0]
    copies = {}
    for (level, address), functions in at.items():
        if level >= 0 and functions[0] == names[0]:
            if level in copies:
                return None  # A name alone does not select one copy here.
            copies[level] = address
    out = []
    for level, address in copies.items():
        word = disc.word(level, address + offset)
        if word is None:
            return None
        # hook_in_copy uses the executable stub if relocation returned the home
        # address in another level, or if the instruction there is not a jal.
        if (level != home and address == caller) or word >> 26 != 3:
            place = (-1, stub)
        else:
            target = (word & 0x03FFFFFF) << 2
            place = (level, target) if (level, target) in at else (-1, target)
        if place not in at:
            return None
        out.append(place)
    return out or None


def compare(call_ret: str, call_params: list[str], def_ret: str, def_params: list[str],
            used: bool) -> list[str]:
    """What differs between a call's type and the definition it reaches, as the host passes them."""
    what = []
    cp = [kind(p) for p in call_params if p != "..."]
    dp = [kind(p) for p in def_params if p != "..."]
    cw = [p for p in call_params if p != "..."]
    dw = [p for p in def_params if p != "..."]
    for k in range(min(len(cp), len(dp))):
        if cp[k] != dp[k] and "?" not in (cp[k], dp[k]):
            what.append(f"argument {k + 1} is {'an integer' if cp[k] == 'i' else cp[k]} for "
                        f"{'an integer' if dp[k] == 'i' else dp[k]}")
            break
        if cp[k] == dp[k] == "i" and wide(dw[k]) and not wide(cw[k]) and "*" not in cw[k]:
            # 32 bits passed where the callee reads 64: the upper half is whatever the host's
            # register held (the EE's register carried all 64).
            what.append(f"argument {k + 1} is {cw[k]} for {dw[k]}")
            break
    rc, dc = kind(call_ret), kind(def_ret)
    # A result the callee does not return is whatever the register held, on the EE as on any host
    # (hostgen's report); a result of the other kind is in the other register file.
    if used and rc in ("i", "f", "d") and dc in ("i", "f", "d") and rc != dc:
        what.append(f"reads a {call_ret} result, returns {def_ret}")
    return what


def passes_more(call_params: list[str], def_params: list[str]) -> bool:
    """Whether a call passes more arguments of a kind than the definition takes: through a place of a
    folded wrapper, a call to another function, which the wrapper there passes them on to (hostgen's
    lower.py, _call_as_defined: such a call keeps the call site's type)."""
    cp = [kind(p) for p in call_params if p != "..."]
    dp = [kind(p) for p in def_params if p != "..."]
    return any(cp.count(k) > dp.count(k) for k in ("i", "f", "d"))


STACK_ARGS = 4  # asmc.py's: the doublewords at 0($sp) up a call through an address hands on


def registers_form(params: list[str]) -> bool:
    """Whether a call's parameters are the assembly's registers as they are: the eight integer
    argument registers, the eight float ones when it passes them, then the doublewords the caller
    keeps at 0($sp) up (asmc.py's call through an address). Position decides nothing there: the
    host reaches the callee through its thunk (guest.h, OPENRAC_REGS_THUNKS)."""
    ints, stack = ["openrac_u64"] * 8, ["openrac_u64"] * STACK_ARGS
    return params in (ints + stack, ints + ["float"] * 8 + stack)


def check(gen: Path, include_all: bool = False, *, disc=None,
          show_unknown: bool = False) -> tuple[list[str], dict]:
    """Check every call through a code address in GEN: the problems found and the call counts."""
    protos = read_protos(gen / "game_protos.h")
    at, where = read_tables(gen / "functions.c")
    problems: list[str] = []
    stats = {"calls": 0, "known": 0, "unknown": 0}
    units = gen / "units.txt"
    if units.exists():
        # What the build compiles (a file hostgen no longer writes may still be there).
        paths = [gen / u.strip() for u in units.read_text().splitlines() if u.strip()]
        paths += [gen / n for n in ("stubs.c", "libraries.c") if (gen / n).exists()]
    else:
        paths = sorted(gen.rglob("*.c"))
    for path in paths:
        rel = path.relative_to(gen)
        if rel.parts[0] == "prep" or rel.name in ("functions.c",) or not path.exists():
            continue
        text = path.read_text(errors="replace")
        if "GFN(" not in text:
            continue
        # Each definition's start, for the overlays a literal address is in.
        starts = []
        for m in re.finditer(r"^(?:static\s+)?[A-Za-z_][\w\s\*]*?\b(\w+)\([^;{]*\)\s*\n\{", text, re.M):
            starts.append((m.start(), m.group(1)))
        # A static of the file (a helper the console's compiler inlined, frontbin's TextA_3EB728)
        # has no place of its own in the tables: it is in the file's program, where its other
        # definitions are.
        file_own = {o for _, name in starts for o in where.get(name.removesuffix("__game"), set())}
        for m in re.finditer(r"\bGFN\(", text):
            if text[max(0, m.start() - 8):m.start()].endswith("define "):
                continue
            end = _balanced(text, m.end() - 1)
            if end < 0:
                continue
            inside = text[m.end():end - 1]
            parts = _split_top(inside)
            if len(parts) != 2:
                continue
            ftype, expr = parts
            ft = FN_TYPE.match(ftype)
            if not ft:
                continue
            params = split_params(ft.group("params"))
            if params.count("openrac_u64") == 8 or registers_form(params):
                continue  # the assembly's registers as they are (thunked where position decides)
            stats["calls"] += 1
            caller = None
            for s, name in starts:
                if s < m.start():
                    caller = name
                else:
                    break
            # A wrapped or hooked function's C is <name>__game: its places are <name>'s.
            own = where.get((caller or "").removesuffix("__game"), set()) or file_own
            hook = expr.startswith("openrac_hook_in_copy(")
            places = hook_targets(expr, at, disc) if hook else targets(expr, own)
            if places is None:
                stats["unknown"] += 1
                if show_unknown:
                    line = text.count("\n", 0, m.start()) + 1
                    print(f"{rel}:{line}: {caller or '?'}: unresolved {expr}")
                continue
            stats["known"] += 1
            # A result the call uses: anything but a statement of its own.
            close = _balanced(text, end) if text[end:end + 1] == "(" else -1
            before = text[:m.start()].rstrip()
            used = not (before.endswith((";", "{", "}", ":")) and close > 0
                        and text[close:].lstrip().startswith(";"))
            line = text.count("\n", 0, m.start()) + 1
            for place in places:
                # The runtime keeps the first function the table has at an address (guest.cpp).
                for fn in at.get(place, [])[:None if include_all else 1]:
                    if fn not in protos:
                        continue
                    dret, dparams = protos[fn]
                    if expr.lstrip().startswith("openrac_folded_call(") and passes_more(params, dparams):
                        continue
                    what = compare(ft.group("ret"), params, dret, dparams, used)
                    if what:
                        problems.append(f"{rel}:{line}: {caller or '?'} calls {fn} at "
                                        f"{'exe' if place[0] < 0 else f'L{place[0]:02d}'}:{place[1]:#010x} as "
                                        f"{ftype}: {'; '.join(what)}")
                if not include_all and not hook:
                    break
    return problems, stats


HOST_DECL = re.compile(r"^(?!return\b|typedef\b|static\s+inline\b)(?P<ret>[A-Za-z_][\w\s\*]*?)\s*\b"
                       r"(?P<name>func_\w+)\s*\((?P<params>[^;{}()]*)\)\s*[;{]", re.M)


def check_host(host: Path, protos: dict[str, tuple[str, list[str]]]) -> list[str]:
    """The game's hand-written host C (port/game/<id>/host) declaring or defining a game function
    with its own parameter list, not through game_protos.h: the host compiler cannot compare them,
    and on Windows x64 a kind at another position reads the wrong register (host/font.c called
    func_0027F640 as (float, float, float, int, ...) for (float, float, u64, gaddr, int, float, ...):
    the title's menus read their text through the colour, 0.10.1)."""
    problems = []
    for path in sorted(host.rglob("*.c")):
        text = re.sub(r"/\*.*?\*/|//[^\n]*", lambda c: "\n" * c.group(0).count("\n"),
                      path.read_text(errors="replace"), flags=re.S)
        for m in HOST_DECL.finditer(text):
            name = m.group("name")
            if name not in protos or not protos[name][1]:
                continue  # the port's own function, or one game_protos.h leaves unprototyped
            params = split_params(m.group("params"))
            if any(kind(p) == "?" for p in params):
                continue
            def_ret, def_params = protos[name]
            ret = m.group("ret").strip()
            if m.group(0).endswith("{"):
                # The port's own definition in the game function's place: the game's C calls it
                # as game_protos.h has it.
                what = compare(def_ret, def_params, ret, params, True)
            else:
                what = compare(ret, params, def_ret, def_params, True)
            if len(params) != len([p for p in def_params if p != "..."]) and "..." not in def_params:
                what.append(f"{len(params)} parameters for {len(def_params)}")
            if what:
                line = text.count("\n", 0, m.start()) + 1
                problems.append(f"{path.name}:{line}: {name}: {'; '.join(what)} "
                                f"(game_protos.h: {def_ret} ({', '.join(def_params)}))")
    return problems


# One place's spellings: the release's func_<place>, the primary's C under the release's name for it
# (FUN_<place>, F<hash>_FUN_<place>, game_ in front where hostgen renames), a level's L<nn>_, six digits.
PLACE = re.compile(r"^(?:game_)?(?:F[0-9a-f]+_)?(?:FUN|func)_(L\d\d_)?([0-9A-Fa-f]{6,8})$")
SPELLED = re.compile(r"\b(?:game_)?(?:F[0-9a-f]+_)?(?:FUN|func)_(L\d\d_)?([0-9A-Fa-f]{6,8})\b")
# A definition as hostgen writes it: the head on one line, the body to the first "}" in column 0.
DEFINED = re.compile(r"^(?![#\s{}])[^;=\n]*?\b(\w+)\(([^;\n]*)\)\s?\{\n.*?^\}", re.M | re.S)
# hostgen's stub for a function without C (stubs.c): it only reports the call.
NO_C = re.compile(r"\{\s*static openrac_reach_site site_ = \{\"\w+\", \"no-c\"[^}]*\};\s*openrac_guest_reach\(&site_\);\s*\}\s*$")
COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)


def place(name: str) -> str | None:
    """The func_ place name a function name stands for (func_, FUN_ or a family name), or None."""
    m = PLACE.match(name)
    return f"func_{m.group(1) or ''}{m.group(2).upper().zfill(8)}" if m else None


def definitions(gen: Path, names: set[str]) -> dict[str, list[str]]:
    """Each of NAMES's definitions in the generated C (not prep/'s sources)."""
    out: dict[str, list[str]] = {}
    for path in sorted(gen.rglob("*.c")):
        if "prep" in path.relative_to(gen).parts or path.name == "functions.c":
            continue
        for m in DEFINED.finditer(path.read_text(errors="replace")):
            if m.group(1) in names:
                out.setdefault(m.group(1), []).append(m.group(0))
    return out


def code(definition: str) -> str:
    """A definition as code alone: without its name, comments, layout and parameter names, every
    spelling of a place written alike."""
    head, body = re.split(r"\s?\{\n", definition, maxsplit=1)
    params = head[head.index("(") + 1:head.rindex(")")]
    text = head[:head.index("(")].rsplit(None, 1)[0] + "(" + params + "){" + body
    text = SPELLED.sub(lambda m: f"func_{m.group(1) or ''}{m.group(2).upper().zfill(8)}", COMMENT.sub(" ", text))
    for i, p in enumerate(params.split(",")):
        m = re.search(r"(\w+)\s*(?:\[[^\]]*\])*\s*$", p)
        if m and m.group(1) != "void":
            text = re.sub(rf"\b{m.group(1)}\b", f"_p{i}", text)
    return " ".join(text.split())


def does_nothing(definition: str) -> str | None:
    """"no-c" for hostgen's stub of a function without C, "empty" for a void function without a
    statement, "zero" for one that only returns an integer 0: two such of one kind run the same
    either way, whatever their parameters."""
    if NO_C.search(definition):
        return "no-c"
    head, body = re.split(r"\s?\{\n", definition, maxsplit=1)
    body = COMMENT.sub(" ", body).strip(" \n}")
    if re.match(r"^(?:static\s+)?void\s", head) and not body:
        return "empty"
    m = re.fullmatch(r"return\b(.*);", body, re.S)
    if m and not re.search(r"\b(?:float|double|void)\b", head[:head.index("(")]):
        value = m.group(1)
        while True:  # casts and brackets aside
            shorter = re.sub(r"\(\s*[A-Za-z_][\w\s]*\**\s*\)|\(\s*([^()]*?)\s*\)", r"\1", value)
            if shorter == value:
                break
            value = shorter
        if re.fullmatch(r"\s*0[uUlL]*\s*", value):
            return "zero"
    return None


def two_bodies(at: dict[tuple[int, int], list[str]], defs: dict[str, list[str]] | None = None) -> list[str]:
    """Addresses where two spellings of one place have C of their own (the primary's C under the
    release's name beside the release's own, or two names of one function the release merged).
    The runtime keeps the first, so the other is never run: only the same code is safe. With DEFS
    (definitions()), spellings whose one definition each is the same code, or each does nothing
    alike (does_nothing), are left out."""
    out = []
    for (overlay, addr), fns in sorted(at.items()):
        spellings: dict[str, list[str]] = {}
        for fn in fns:
            if place(fn):
                spellings.setdefault(place(fn), []).append(fn)
        for names in spellings.values():
            if len(names) < 2:
                continue
            bodies = [(defs or {}).get(n, []) for n in names]
            if defs is not None and all(len(b) == 1 for b in bodies):
                if len({code(b[0]) for b in bodies}) == 1:
                    continue
                kinds = {does_nothing(b[0]) for b in bodies}
                if len(kinds) == 1 and None not in kinds:
                    continue
            where = "exe" if overlay == -1 else f"overlay {overlay}"
            out.append(f"functions.c: {where} 0x{addr:08X}: {' and '.join(names)} are not the same code; "
                       f"the runtime runs {names[0]}")
    return out


def strict_twins(host: Path | None) -> bool:
    """Two bodies fail the check for a release whose table says what the decompilation placed
    (release.py build: "placed"); before, they are reported. A table with "gone_in" alone (rac3's)
    is not such a build."""
    config = host.parent / "hostgen.json" if host else None
    if config is None or not config.is_file():
        return False
    release = json.loads(config.read_text()).get("release") or {}
    table = config.parent / release.get("table", "")
    if not release.get("table") or not table.is_file():
        return False
    keys = json.loads(table.read_text())
    return "placed" in keys


def main(argv: list[str] | None = None) -> int:
    """Check the generated folder, print the problems and return the exit code (77 when not generated
    yet)."""
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("gen", type=Path, help="a game's generated directory (port/build/<preset>/games/<id>/gen)")
    ap.add_argument("--disc", type=Path, help="resolve the level hooks using the game's disc")
    ap.add_argument("--show-unknown", action="store_true", help="list calls without a static target")
    ap.add_argument("--all", action="store_true",
                    help="check every place a folded call can reach, not only the first")
    ap.add_argument("--host", type=Path,
                    help="the game's host C (port/game/<id>/host): its own declarations of game functions too")
    args = ap.parse_args(argv)
    if not (args.gen / "functions.c").exists():
        # A game this build does not make (CI builds some games only): skipped, not failed.
        print(f"abicheck: no functions.c in {args.gen} (not generated yet): skipped", file=sys.stderr)
        return 77
    disc = None
    if args.disc:
        from translator.disc import retail
        disc = retail.Retail.from_image(args.disc, low=0)
    problems, stats = check(args.gen, args.all, disc=disc, show_unknown=args.show_unknown)
    for p in problems:
        print(p)
    print(f"abicheck: {stats['calls']} calls through a code address, {stats['known']} to a known one, "
          f"{stats['unknown']} unresolved, {len(problems)} whose type is not the definition's", file=sys.stderr)
    host_problems = []
    if args.host is not None and args.host.is_dir():
        host_problems = check_host(args.host, read_protos(args.gen / "game_protos.h"))
        for p in host_problems:
            print(p)
        print(f"abicheck: {len(host_problems)} host declarations whose type is not the definition's",
              file=sys.stderr)
    at = read_tables(args.gen / "functions.c")[0]
    spelled = {n for fns in at.values() for n in fns
               if place(n) and sum(place(o) == place(n) for o in fns) > 1}
    twins = two_bodies(at, definitions(args.gen, spelled))
    strict = strict_twins(args.host)
    if twins:
        if strict:
            for t in twins:
                print(t)
        print(f"abicheck: {len(twins)} addresses with two bodies of one place "
              f"({'failed' if strict else 'reported until the release table is rebuilt'}; first: {twins[0]})",
              file=sys.stderr)
    return 1 if problems or host_problems or (twins and strict) else 0


if __name__ == "__main__":
    sys.exit(main())
