# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
The functions translated from the retail program (asmc.py) as a part of their own, built where the
player's disc is: the port's build gives them no bodies, only the signatures the disc gave them
(the "interface", a file kept with the port), and calls each through a pointer that the part built
from the disc fills when the game starts. An installed launcher, which has no compiler of the
port's own, builds that part from the player's image (asmdev.py, tools/asm_part.py) and the game
loads it.

What the interface keeps: for every function whose signature or place the assembly stage changed,
its signature after it, whether it was translated (unit "<asm>"), and the parameters it gave a
function with C past what its C names ("extra": the disc's code reads them, and the definition
hands them on); the static functions' too; and a fingerprint of the program it was made from
(before the assembly stage) and of the stage's settings (hostgen.json "asm"), which a build without
the disc compares with its own: a program or settings changed since (the decompilation, the port's
tables, a signature given in "asm") need the interface written again with the disc, or the part
built from it would not fit. Names, addresses and C types only: nothing of the retail program's
bytes.

The part defines each translation under its own C name (the definition a "wrap" row's host C calls
is NAME__game), hidden in the part, so the translations call each other there; the program fills
its slots from them through one function of its own (fill_name), not through a symbol of its own
for each slot: a Windows program exports at most 65535 names, and Up Your Arsenal's multiplayer
game has some 60000 functions in assembly.

Not run on its own: hostgen.py writes the interface with it, and asmdev.py builds the part.
"""

from __future__ import annotations

import hashlib
import json
import re
from pathlib import Path

import ctype
import program as program_module
from program import Function, Program, Signature, cname, prototype

FORMAT = 4
# The unit of a function whose body the part built from the disc has (asmext.trampoline).
EXTERNAL = "<asm-ext>"


def type_json(t):
    """A C type (ctype) as JSON, for the interface file."""
    if isinstance(t, ctype.Base):
        return {"b": t.name, "q": sorted(t.quals)}
    if isinstance(t, ctype.Ptr):
        return {"p": type_json(t.to), "q": sorted(t.quals)}
    if isinstance(t, ctype.Arr):
        return {"a": type_json(t.of), "n": t.size, "vla": t.vla}
    if isinstance(t, ctype.Func):
        return {"f": type_json(t.ret), "ps": [type_json(p) for p in t.params], "v": t.variadic, "pr": t.prototyped}
    raise TypeError(f"no form for {t!r}")


def type_of(j):
    """The C type (ctype) of its JSON form."""
    if "b" in j:
        return ctype.Base(j["b"], frozenset(j["q"]))
    if "p" in j:
        return ctype.Ptr(type_of(j["p"]), frozenset(j["q"]))
    if "a" in j:
        return ctype.Arr(type_of(j["a"]), j["n"], j["vla"])
    return ctype.Func(type_of(j["f"]), tuple(type_of(p) for p in j["ps"]), j["v"], j["pr"])


def sig_json(s: Signature):
    """A signature as JSON, for the interface file."""
    return type_json(ctype.Func(s.ret, tuple(s.params), s.variadic, s.prototyped))


def sig_of(j) -> Signature:
    """The signature of its JSON form."""
    return Signature.of(type_of(j))


# What of hostgen.json "asm" changes nothing the assembly stage translates: where its inputs are
# (they differ between a build with the disc and one without), the interface itself, and the
# guards that judge the translation afterwards.
_NOT_TRANSLATION = ("interface", "interface_path", "source", "files", "signature_check", "signature_allow")
_WHERE = ("image", "exe", "dump")


def settings(a: dict) -> dict:
    """hostgen.json "asm" A as far as it changes what the assembly stage translates."""
    out = {k: v for k, v in a.items() if k not in _NOT_TRANSLATION}
    if isinstance(out.get("retail"), dict):
        out["retail"] = {k: v for k, v in out["retail"].items() if k not in _WHERE}
    return out


def snapshot(program: Program, asm: dict | None = None) -> dict:
    """What the assembly stage may change, before it runs, and what it is told (hostgen.json
    "asm" ASM, its settings)."""
    return {"functions": {k: (f.sig, f.unit, f.inherits, tuple(f.extra)) for k, f in program.functions.items()},
            "statics": {k: (f.sig, f.inherits) for k, f in program.statics.items()},
            "settings": settings(asm or {})}


def fingerprint(before: dict) -> str:
    """A digest of a program as BEFORE (snapshot) has it: every function's signature, unit,
    inheritance and parameters added past its C, the static functions', and the assembly stage's
    settings (a signature given in hostgen.json "asm" changes the translation as a decompilation's
    does)."""
    functions = sorted([k, sig_json(sig), unit, inherits, [type_json(t) for t in extra]]
                       for k, (sig, unit, inherits, extra) in before["functions"].items())
    statics = sorted([unit, name, sig_json(sig), inherits] for (unit, name), (sig, inherits) in before["statics"].items())
    text = json.dumps([functions, statics, before.get("settings", {})], sort_keys=True, separators=(",", ":"))
    return hashlib.sha256(text.encode()).hexdigest()


def interface(program: Program, before: dict) -> dict:
    """The assembly stage's changes to PROGRAM since BEFORE (snapshot), as the interface file holds them."""
    functions = {}
    for k, f in sorted(program.functions.items()):
        was = before["functions"].get(k)
        translated = f.unit == "<asm>"
        # Parameters the stage gave a function with C, which its C leaves out and hands on
        # (asmc's signature check reads them in the disc's code): its definition takes them too.
        extra = was is not None and tuple(f.extra) != was[3]
        if was is None or was[0] != f.sig or was[2] != f.inherits or translated or extra:
            functions[k] = {"sig": sig_json(f.sig), "asm": translated, "new": was is None, "inherits": f.inherits}
            if extra:
                functions[k]["extra"] = [type_json(t) for t in f.extra]
    statics = [[unit, name, sig_json(f.sig), f.inherits] for (unit, name), f in sorted(program.statics.items())
               if before["statics"].get((unit, name)) != (f.sig, f.inherits)]
    return {"format": FORMAT, "program": fingerprint(before), "functions": functions, "statics": statics}


def stale(data: dict, before: dict) -> bool:
    """Whether interface DATA was made from another program than BEFORE (snapshot)."""
    return data.get("program") != fingerprint(before)


def write(path: Path, data: dict) -> None:
    """DATA as JSON with one function (and one static) on each line: a sync's diff shows the
    functions that changed, and Up Your Arsenal's multiplayer program (62,000 functions) is about
    10 MB, not the 19 of one value a line."""
    def compact(value) -> str:
        return json.dumps(value, sort_keys=True, separators=(",", ":"))
    fields = []
    for key in sorted(data):
        value = data[key]
        if isinstance(value, dict) and value:
            rows = ",\n".join(f"  {json.dumps(k)}: {compact(v)}" for k, v in sorted(value.items()))
            fields.append(f" {json.dumps(key)}: {{\n{rows}\n }}")
        else:
            fields.append(f" {json.dumps(key)}: {compact(value)}")
    text = "{\n" + ",\n".join(fields) + "\n}\n"
    if not path.exists() or path.read_text(encoding="utf-8") != text:
        path.write_text(text, encoding="utf-8", newline="\n")


def with_type_names(base: dict, named: dict) -> dict:
    """Keep both disc-verified spellings of an interface during a decompilation rename.

    A typedef can have different names in different units. Store only the affected
    signatures, by function, with the second program's exact fingerprint. Refuse
    differences outside the base names in the C types (type_json's "b").
    """
    def same_shape(a, b) -> bool:
        if a == b:
            return True
        if isinstance(a, dict) and isinstance(b, dict) and a.keys() == b.keys():
            if a.keys() == {"b", "q"}:
                # A typedef's name, or a tag with its keyword ("struct Hero").
                (kind_a, _, name_a), (kind_b, _, name_b) = (t["b"].rpartition(" ") for t in (a, b))
                return (a["q"] == b["q"] and kind_a == kind_b and kind_a in ("", "struct", "union", "enum")
                        and all(n.isidentifier() and n not in ctype.BUILTIN_WORDS for n in (name_a, name_b)))
            return all(same_shape(v, b[k]) for k, v in a.items())
        if isinstance(a, list) and isinstance(b, list) and len(a) == len(b):
            return all(same_shape(x, y) for x, y in zip(a, b))
        return False

    if base == named:
        return base
    if not all(same_shape(base[k], named[k]) for k in ("functions", "statics")):
        raise ValueError("the two assembly interfaces differ beyond C type names")
    out = dict(base, named_program=named["program"])
    changed = {key: row for key, row in named["functions"].items() if row != base["functions"][key]}
    if changed:
        out["named_functions"] = changed
    if named["statics"] != base["statics"]:
        out["named_statics"] = named["statics"]
    return out


def read(path: Path, *, named: bool = False) -> dict:
    """Read the matching C spellings before applying or checking the interface."""
    data = json.loads(path.read_text())
    if data.get("format") != FORMAT:
        raise ValueError(f"{path}: interface format {data.get('format')}, this hostgen reads {FORMAT}")
    program = data.pop("named_program", None)
    functions = data.pop("named_functions", {})
    statics = data.pop("named_statics", data["statics"])
    if named and program is not None:
        data["program"] = program
        data["functions"].update(functions)
        data["statics"] = statics
    return data


def apply(program: Program, data: dict) -> list[str]:
    """The interface's signatures given to PROGRAM, as the assembly stage would have, and its
    translated functions placed outside the build (EXTERNAL). Returns those functions' names."""
    external = []
    for k, e in data["functions"].items():
        f = program.functions.get(k)
        if f is None:
            f = program.functions[k] = Function(k, sig_of(e["sig"]), None, asm=True)
        f.sig = sig_of(e["sig"])
        f.inherits = e["inherits"]
        if "extra" in e:
            f.extra = tuple(type_of(t) for t in e["extra"])
        if e["asm"]:
            f.unit = EXTERNAL
            external.append(k)
    for unit, name, s, inherits in data["statics"]:
        f = program.statics.get((unit, name))
        if f is not None:
            f.sig = sig_of(s)
            f.inherits = inherits
    program.index_places()
    return sorted(external)


def differences(a: dict, b: dict) -> list[str]:
    """Where interfaces A (the port's) and B (made from a disc now) differ, by name."""
    out = []
    for k in sorted(set(a["functions"]) | set(b["functions"])):
        if a["functions"].get(k) != b["functions"].get(k):
            out.append(k)
    if a["statics"] != b["statics"]:
        out.append("(static functions)")
    return out


def slot(sym: str) -> str:
    """The C name of the pointer slot a symbol is called through."""
    return f"openrac_asmx_{cname(sym)}"


def fill_name() -> str:
    """The program's function the part fills its slots through (slots_text), after the program's
    prefix (mp_openrac_asm_fill in Up Your Arsenal's multiplayer game)."""
    return f"{program_module.NAME_PREFIX}openrac_asm_fill"


def slots_text(external: list[str]) -> str:
    """The program's side of the part (a build without the disc): each EXTERNAL function's slot by
    its name, and fill_name, which fills one and says whether the program has it."""
    names = sorted(external)
    decls = "".join(f"extern void *{slot(n)};\n" for n in names)
    rows = "".join(f"    {{\"{n}\", &{slot(n)}}},\n" for n in names)
    return (f"#include <string.h>\n{decls}\n"
            f"static const struct {{ const char *name; void **slot; }} openrac_asm_slots[] = {{\n{rows}}};\n\n"
            f"int {fill_name()}(const char *name, void *fn) {{\n"
            "    size_t low = 0, high = sizeof openrac_asm_slots / sizeof openrac_asm_slots[0];\n"
            "    while (low < high) {\n"
            "        size_t mid = low + (high - low) / 2;\n"
            "        int order = strcmp(name, openrac_asm_slots[mid].name);\n"
            "        if (order == 0) {\n"
            "            *openrac_asm_slots[mid].slot = fn;\n"
            "            return 0;\n"
            "        }\n"
            "        if (order < 0)\n"
            "            high = mid;\n"
            "        else\n"
            "            low = mid + 1;\n"
            "    }\n"
            "    return -1;\n"
            "}\n")


def stale_exports(text: str, external: list[str], program: Program) -> list[str]:
    """Where a Windows program's list of exports for the part (tools/asm_part.py exports, written
    from the disc) no longer fits PROGRAM built without the disc, whose EXTERNAL functions the part
    fills: the function it fills them through left out, a slot listed (a list from before the part
    filled them through it), and a function the list exports that the program no longer has.
    Either stops the Windows link of the program or of the part. Empty when the list fits."""
    entries = {line.split()[0] for line in text.splitlines()[1:] if line.strip()}
    functions = {cname(s) for s in program.functions}
    out = [f"{fill_name()}: the part fills the slots through it, the list leaves it out"] \
        if external and fill_name() not in entries else []
    out += [f"{e}: a slot, which the part now fills through {fill_name()}" for e in sorted(entries)
            if e.startswith("openrac_asmx_")]
    # A game function by its C name: func_..., or game_... for the others, after the program's
    # prefix (cname: mp_func_... in Up Your Arsenal's multiplayer game).
    out += [f"{e}: no such function in the program" for e in sorted(entries)
            if e.startswith((cname("func_"), cname(""))) and e not in functions]
    return out


def defined_name(program: Program, sym: str) -> str:
    """The C name a translation is defined under: NAME__game for a function the port wraps
    (a "wrap" row: its host C is NAME and calls NAME__game)."""
    return f"{cname(sym)}__game" if sym in program.wrap else cname(sym)


def trampoline(f: Function, typedefs=None, wrapped: bool = False) -> str:
    """The port's build's body for an EXTERNAL function: a call through its slot, which the part
    built from the disc fills (register_text, through slots_text's fill_name)."""
    proto = prototype(f, typedefs)
    if proto is None or f.sig.variadic:
        raise ValueError(f"{f.symbol}: no call through a pointer for its signature")
    if not f.sig.prototyped:
        # Declared with no parameter list; its translation takes none (asmc writes it "(void)").
        proto = proto[:-2] + "(void)"
    head, params = proto.split("(", 1)
    params = params[:-1]
    names = [] if params == "void" else [p.rsplit(" ", 1)[1] for p in params.split(", ")]
    types = "void" if params == "void" else ", ".join(p.rsplit(" ", 1)[0] for p in params.split(", "))
    ret = head[: -len(cname(f.symbol))].strip()
    if wrapped:
        proto = proto.replace(f" {cname(f.symbol)}(", f" {cname(f.symbol)}__game(", 1)
    call = f"(({ret} (*)({types}))openrac_asm_external({slot(f.symbol)}, \"{f.symbol}\"))({', '.join(names)})"
    body = f"{call};" if ret == "void" else f"return {call};"
    return f"void *{slot(f.symbol)};\n{proto} {{\n    {body}\n}}\n"


# The part's entry, which the game calls on loading it (program/asm_part.cpp); the only name the
# part exports (tools/asm_part.py builds it with its other names hidden).
ENTRY = "openrac_asm_register"
_ENTRY_EXPORT = ("#ifdef _WIN32\n#define OPENRAC_PART_ENTRY __declspec(dllexport)\n#else\n"
                 "#define OPENRAC_PART_ENTRY __attribute__((visibility(\"default\")))\n#endif\n")
# On Android the game's runtime globals are its own (guest.h OPENRAC_PART_GLOBALS): the part
# asks the game where they are, once for the whole part.
_ANDROID = ("#if defined(__ANDROID__) && defined(OPENRAC_ASM_PART)\n#include \"openrac/guest.h\"\n"
            "void *openrac_asm_global(const char *name);\n"
            "#define OPENRAC_PART_DEFINE(type, name) type *openrac_part_##name;\n"
            "OPENRAC_PART_GLOBALS(OPENRAC_PART_DEFINE)\n#endif\n")
_FIND = ("#if defined(__ANDROID__) && defined(OPENRAC_ASM_PART)\n"
         "#define OPENRAC_PART_FIND(type, name) \\\n"
         "    if (!(openrac_part_##name = (type *)openrac_asm_global(\"openrac_\" #name))) return -1;\n"
         "    OPENRAC_PART_GLOBALS(OPENRAC_PART_FIND)\n#endif\n")


def register_text(functions: list[tuple[str, str]], entry: str = ENTRY) -> str:
    """The part's entry: each of FUNCTIONS (its name and the C name its translation is defined
    under, defined_name) given to the program's slot for it, through fill_name; how many, or -1
    when the program has no slot for one (the game calls it on loading the part). With another
    ENTRY, one program's of a part that holds several (part_entry_text calls it)."""
    fill = fill_name()
    decls = f"int {fill}(const char *name, void *fn);\n" + "".join(f"void {c}(void);\n" for _, c in functions)
    rows = "".join(f"        {{\"{s}\", (void *){c}}},\n" for s, c in functions)
    fills = (f"    static const struct {{ const char *name; void *fn; }} fills[] = {{\n{rows}    }};\n"
             "    for (size_t k = 0; k < sizeof fills / sizeof fills[0]; k++)\n"
             f"        if ({fill}(fills[k].name, fills[k].fn) != 0)\n"
             "            return -1;\n") if functions else ""
    if entry != ENTRY:
        return f"#include <stddef.h>\n{decls}\nint {entry}(void) {{\n{fills}    return {len(functions)};\n}}\n"
    return (f"#include <stddef.h>\n{_ENTRY_EXPORT}{_ANDROID}{decls}\nOPENRAC_PART_ENTRY int {ENTRY}(void) {{\n"
            f"{_FIND}{fills}    return {len(functions)};\n}}\n")


def part_entry_text(entries: list[str]) -> str:
    """The entry of a part that holds several programs (Up Your Arsenal's game and its multiplayer
    game): the runtime's globals found once, then each program's ENTRIES (register_text); how many
    slots they filled in all, or -1."""
    decls = "".join(f"int {e}(void);\n" for e in entries)
    calls = "".join(f"    if ((filled = {e}()) < 0)\n        return -1;\n    count += filled;\n" for e in entries)
    return (f"{_ENTRY_EXPORT}{_ANDROID}{decls}\nOPENRAC_PART_ENTRY int {ENTRY}(void) {{\n    int count = 0, filled;\n"
            f"{_FIND}{calls}    return count;\n}}\n")
