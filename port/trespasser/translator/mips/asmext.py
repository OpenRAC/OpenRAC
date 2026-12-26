# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
What the disc's code says of a program's functions, kept with the port (the "interface",
hostgen.json "asm" "interface"), so that a build without the disc gives them the same signatures.

What the interface keeps: for every function whose signature the assembly stage (asmc.py) changed,
its signature after it, and the parameters it gave a function with C past what its C names
("extra": the disc's code reads them, and the definition hands them on); the static functions'
too; and a fingerprint of the program it was made from (before the assembly stage) and of the
stage's settings (hostgen.json "asm"), which a build without the disc compares with its own: a
program or settings changed since (the decompilation, the port's tables, a signature given in
"asm") need the interface written again with the disc. Names, addresses and C types only: nothing
of the retail program's bytes.

Not run on its own: hostgen.py writes the interface with it, and asmc.py reads it.
"""

from __future__ import annotations

import hashlib
import json
from pathlib import Path

from translator.csource import ctype
from translator.catalogue.program import Function, Program, Signature

FORMAT = 5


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
        # Parameters the stage gave a function with C, which its C leaves out and hands on
        # (asmc's signature check reads them in the disc's code): its definition takes them too.
        extra = was is not None and tuple(f.extra) != was[3]
        if was is None or was[0] != f.sig or was[2] != f.inherits or f.unit == "<asm>" or extra:
            functions[k] = {"sig": sig_json(f.sig), "new": was is None, "inherits": f.inherits}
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


def apply(program: Program, data: dict) -> None:
    """The interface's signatures given to PROGRAM, as the assembly stage would have."""
    for k, e in data["functions"].items():
        f = program.functions.get(k)
        if f is None:
            f = program.functions[k] = Function(k, sig_of(e["sig"]), None, asm=True)
        f.sig = sig_of(e["sig"])
        f.inherits = e["inherits"]
        if "extra" in e:
            f.extra = tuple(type_of(t) for t in e["extra"])
    for unit, name, s, inherits in data["statics"]:
        f = program.statics.get((unit, name))
        if f is not None:
            f.sig = sig_of(s)
            f.inherits = inherits
    program.index_places()
