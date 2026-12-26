# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""C++ sources of a decompilation as C, for hostgen, which reads C.

Size Matters' decompilation has C++ sources among its levels' bodies where the console's compiler needed
C++ for the same code. Most are C with a little C++: a linkage block, bool, a tag as a type's name, a
reference parameter, a small template or an object whose constructor is empty. convert() writes such a
source as C, by its tokens and, for templates and functions that share a name, by what Clang says it
instantiates. What it does not know raises NotC: such a body stands in hostgen.json's "skip" and is
translated from the disc. What it writes is read by Clang as every unit is.

Not run on its own: modules.py imports it.
"""
from __future__ import annotations

import json
import re
import subprocess
from pathlib import Path

from translator.csource import clangast

_TARGET = ["--target=mipsel-linux-gnu", "-fsigned-char", "-nostdinc", "-w"]
_TOKEN = re.compile(
    r"/\*.*?\*/|//[^\n]*|\"(?:\\.|[^\"\\\n])*\"|'(?:\\.|[^'\\\n])*'"
    r"|[A-Za-z_$][\w$]*|0[xX][0-9A-Fa-f]+\w*|\.?\d(?:[eE][+-]|[\w.])*|\s+|::|->|&&|\|\||[-+*/%&|^=!<>]=|<<|>>|\+\+|--|.", re.S)
_WORD = re.compile(r"[A-Za-z_$][\w$]*\Z")
_SCALARS = {"float", "int", "unsigned", "short", "char", "long", "bool", "signed", "double"}


class NotC(Exception):
    """The source uses more of C++ than this converts."""


def lex(text: str) -> list[str]:
    """The tokens of TEXT, blanks and comments among them."""
    return _TOKEN.findall(text)


def code(tokens: list[str], at: int, step: int = 1) -> int:
    """The next token at or after `at` (before it with step -1) that is code; len or -1 past the end."""
    while 0 <= at < len(tokens) and (tokens[at].isspace() or tokens[at].startswith(("/*", "//"))):
        at += step
    return at


def close(tokens: list[str], at: int) -> int:
    """The index of the bracket that closes the one at `at`."""
    pairs = {"(": ")", "{": "}", "[": "]"}
    want, depth = pairs[tokens[at]], 0
    for i in range(at, len(tokens)):
        if tokens[i] == tokens[at]:
            depth += 1
        elif tokens[i] == want:
            depth -= 1
            if not depth:
                return i
    raise NotC("a bracket with no end")


def split_commas(tokens: list[str]) -> list[list[str]]:
    """The tokens between the commas that are in no bracket."""
    out, depth = [[]], 0
    for t in tokens:
        if t in "([{" and len(t) == 1:
            depth += 1
        elif t in ")]}" and len(t) == 1:
            depth -= 1
        if t == "," and not depth:
            out.append([])
        else:
            out[-1].append(t)
    return out


def linkage(text: str) -> str:
    """extern "C" blocks and declarations: C's own linkage."""
    tokens = lex(text)
    i = 0
    while i < len(tokens):
        if tokens[i] == "extern":
            q = code(tokens, i + 1)
            if q < len(tokens) and tokens[q] == '"C"':
                b = code(tokens, q + 1)
                tokens[q] = ""
                if b < len(tokens) and tokens[b] == "{":
                    end = close(tokens, b)
                    tokens[i] = tokens[b] = tokens[end] = ""
        i += 1
    return "".join(tokens)


def overloaded(text: str) -> bool:
    """Whether one name has two definitions at file scope."""
    tokens = lex(text)
    names = [tokens[n] for n, _s, _e, body in functions(tokens) if body >= 0]
    return len(set(names)) != len(names)


def instantiate(text: str, path: Path) -> str:
    """Each function template as the functions Clang instantiates from it, and each of the functions
    that share one name, called by names of their own."""
    if not re.search(r"\btemplate\b", text) and not overloaded(text):
        return text
    data = text.encode()
    path.write_bytes(data)  # Clang's offsets are of these bytes
    run = subprocess.run([clangast.clang_binary(), *_TARGET, "-x", "c++", "-std=gnu++98", "-fsyntax-only", "-Xclang", "-ast-dump=json",
                          str(path)], capture_output=True, text=True)
    # An extern object of an unnamed type has no linkage in C++98: the console's compiler took it.
    errors = [e for e in re.findall(r"error: (.*)", run.stderr) if "is used but not defined in this translation unit" not in e]
    if run.returncode and (errors or not run.stdout):
        raise NotC("Clang refuses the C++: " + first_error(run.stderr))
    tree = json.loads(run.stdout)
    names: dict[str, str] = {}              # an instantiation's id -> its name in C
    edits: list[tuple[int, int, str]] = []
    top = tree.get("inner", ())
    templates = []
    for node in top:
        if node.get("kind") != "FunctionTemplateDecl":
            continue
        inner = node.get("inner", ())
        params = [p.get("name") for p in inner if p.get("kind") == "TemplateTypeParmDecl"]
        if any(p.get("kind") == "NonTypeTemplateParmDecl" for p in inner) or not params:
            raise NotC("a template on a value")
        bodies = [f for f in inner if f.get("kind") == "FunctionDecl"]
        made = [f for f in bodies[1:] if any(c.get("kind") == "CompoundStmt" for c in f.get("inner", ()))]
        templates.append((node, params, bodies[0], made))
    # A name each: the first of a name keeps it.
    versions: dict[str, dict[str, list[dict]]] = {}
    for node in top:
        found = ([node] if node.get("kind") == "FunctionDecl" and node.get("name") and not node.get("isImplicit") else
                 next((made for n, _p, _b, made in templates if n is node), []))
        for f in found:
            versions.setdefault(f["name"], {}).setdefault(f["type"]["qualType"] + str(node.get("kind")), []).append(f)
    renamed: list[dict] = []
    for name, kinds in versions.items():
        for index, nodes in enumerate(kinds.values()):
            for f in nodes:
                names[f["id"]] = f"{name}_{index + 1}" if index else name
                renamed += [f] if index else []

    def calls(node: dict, out: dict[int, tuple[int, str]]) -> dict[int, tuple[int, str]]:
        """Where NODE names one of these functions: offset -> (length with its arguments, name)."""
        if node.get("kind") == "DeclRefExpr" and (node.get("referencedDecl") or {}).get("id") in names:
            new, at, end = names[node["referencedDecl"]["id"]], node["range"]["begin"], node["range"]["end"]
            if "offset" in at:
                out[at["offset"]] = (end.get("offset", at["offset"]) + end.get("tokLen", at["tokLen"]) - at["offset"], new)
            elif new != node["referencedDecl"].get("name"):
                raise NotC("such a function called in a macro")
        for child in node.get("inner", ()):
            calls(child, out)
        return out

    for node, params, pattern, made in templates:
        begin, end = node["range"]["begin"]["offset"], node["range"]["end"]["offset"] + node["range"]["end"]["tokLen"]
        start = pattern["range"]["begin"]["offset"]
        copies = []
        for f in made:
            types = [a["type"]["qualType"] for a in f.get("inner", ()) if a.get("kind") == "TemplateArgument" and "type" in a]
            if len(types) != len(params):
                raise NotC("a template argument that is no type")
            inside, body, at = calls(f, {}), [], start
            while at < end:
                if at in inside:
                    body.append(inside[at][1])
                    at += inside[at][0]
                    continue
                t = lex(data[at:end].decode())[0]
                body.append(types[params.index(t)] if t in params else names[f["id"]] if at == pattern["loc"].get("offset") else t)
                at += len(t.encode())
            copies.append("".join(body))
        edits.append((begin, end, "\n\n".join(copies)))
    for f in renamed:
        if any(f in made for _n, _p, _b, made in templates):
            continue
        if "offset" not in f["loc"]:
            raise NotC("a function named in a macro")
        edits.append((f["loc"]["offset"], f["loc"]["offset"] + f["loc"]["tokLen"], names[f["id"]]))
    for node in top:
        if node.get("kind") != "FunctionTemplateDecl":
            edits += [(at, at + length, new) for at, (length, new) in calls(node, {}).items()]
    for begin, end, new in sorted(set(edits), reverse=True):
        data = data[:begin] + new.encode() + data[end:]
    return data.decode()


def empty_special_members(text: str) -> str:
    """Constructors and destructors with nothing in them, taken out of their records."""
    tokens = lex(text)
    for i, t in enumerate(tokens):
        if t not in ("struct", "class"):
            continue
        n = code(tokens, i + 1)
        b = code(tokens, n + 1)
        if b >= len(tokens) or tokens[b] != "{" or not _WORD.match(tokens[n]):
            continue
        name, end, k = tokens[n], close(tokens, b), b + 1
        removed = False
        while k < end:
            tilde = tokens[k] == "~"
            w = code(tokens, k + 1) if tilde else k
            if tokens[w] == name:
                p = code(tokens, w + 1)
                if p < end and tokens[p] == "(":
                    q = close(tokens, p)
                    o = code(tokens, q + 1)
                    if tokens[o] != "{" or "".join(tokens[o + 1:close(tokens, o)]).strip():
                        raise NotC("a constructor or destructor that does something")
                    if "".join(tokens[p + 1:q]).strip() not in ("", "void"):
                        raise NotC("a constructor with arguments")
                    last = close(tokens, o)
                    tokens[k:last + 1] = [""] * (last + 1 - k)
                    removed = True
            k += 1
        if removed and not "".join(tokens[b + 1:end]).strip():
            tokens[b] = "{ char openrac_empty;"       # C++ gives an empty record one byte
        if t == "class":
            raise NotC("class")
    return "".join(tokens)


def functions(tokens: list[str]) -> list[tuple[int, int, int, int]]:
    """File-scope functions: (name, open parenthesis, close parenthesis, open brace or -1)."""
    out, i, depth = [], 0, 0
    while i < len(tokens):
        t = tokens[i]
        if t in ("{",):
            i = close(tokens, i) + 1
            continue
        if t == "(" and not depth:
            n = code(tokens, i - 1, -1)
            e = close(tokens, i)
            after = code(tokens, e + 1)
            if n >= 0 and _WORD.match(tokens[n]) and after < len(tokens) and tokens[after] in ("{", ";", "__asm__"):
                body = after if tokens[after] == "{" else -1
                out.append((n, i, e, body))
                i = close(tokens, body) + 1 if body >= 0 else after
                continue
            i = e + 1
            continue
        i += 1
    return out


_WRITES = re.compile(r"(?:->\s*\w+(?:\s*\[[^\]]*\])*|\]|\*\s*\w+)\s*(?:[-+*/|&^]?=(?!=)|\+\+|--)")


def references(text: str) -> str:
    """Reference parameters: a pointer, or the value itself for a scalar that is only read."""
    tokens = lex(text)
    by_name: dict[str, list] = {}
    for name, start, end, body in functions(tokens):
        params = split_commas(tokens[start + 1:end])
        plan = []
        for param in params:
            words = [t for t in param if t.strip() and not t.startswith("/*")]
            if "&" not in words:
                plan.append(None)
                continue
            at = words.index("&")
            if words.count("&") > 1 or (at != len(words) - 2 and at != len(words) - 1):
                raise NotC("a reference of another form")
            kinds = [w for w in words[:at] if w != "const"]
            text_of_body = "".join(tokens[body:close(tokens, body) + 1]) if body >= 0 else ""
            value = "const" in words[:at] and all(w in _SCALARS for w in kinds) and body >= 0 and not _WRITES.search(text_of_body)
            plan.append(("value" if value else "pointer", words[-1] if at == len(words) - 2 else ""))
        previous = by_name.get(tokens[name])
        shape = [p and p[0] for p in plan]
        if previous is not None and previous != shape:
            if any(shape) or any(previous):
                raise NotC("one name with and without references")
        by_name[tokens[name]] = shape
        # The declaration and, in a definition, what the body says.
        new = []
        for param, what in zip(params, plan):
            if what is not None:
                param = [("*" if what[0] == "pointer" else " ") if t == "&" else
                         "" if t == "const" and what[0] == "value" else t for t in param]
            new.append("".join(param))
        inside = {w[1] for w in plan if w is not None and w[0] == "pointer" and w[1]}
        if body >= 0 and inside:
            last = close(tokens, body)
            for k in range(body, last):
                if tokens[k] in inside and tokens[code(tokens, k - 1, -1)] not in (".", "->"):
                    tokens[k] = f"(*{tokens[k]})"
        tokens[start + 1:end] = [",".join(new)] + [""] * (end - start - 2) if end - start > 1 else []
        # A result by reference to something constant is that value.
        k = code(tokens, name - 1, -1)
        if k >= 0 and tokens[k] == "&":
            j = k
            while j >= 0 and tokens[j] not in (";", "}", ")"):
                j -= 1
            head = tokens[j + 1:k]
            if "const" not in head:
                raise NotC("a result by reference")
            tokens[k] = " "
    shapes = {n: s for n, s in by_name.items() if "pointer" in s}
    if shapes:
        tokens = lex("".join(tokens))
        heads = {n for n, _s, _e, _b in functions(tokens)}
        for i in range(len(tokens) - 1, -1, -1):
            if tokens[i] not in shapes or i in heads:
                continue
            p = code(tokens, i + 1)
            if p >= len(tokens) or tokens[p] != "(":
                raise NotC("the address of a function with a reference parameter")
            e = close(tokens, p)
            args = split_commas(tokens[p + 1:e])
            for k, kind in enumerate(shapes[tokens[i]]):
                if kind == "pointer" and k < len(args):
                    arg = "".join(args[k]).strip()
                    if not re.search(r"[\w\])]\Z", arg) or re.match(r"[-!~\d]|\(\s*\w+\s*\)\s*\w", arg) or re.search(
                            r"\w\s*\([^()]*\)\Z", arg):
                        raise NotC("a reference to a value")
                    args[k] = [f"&{arg}" if re.fullmatch(r"[\w.\->\[\]]+", arg) else f"&({arg})"]
            tokens[p + 1:e] = [",".join("".join(a) for a in args)]
    out = "".join(tokens)
    # A local reference.
    if re.search(r"[;{]\s*(?:const\s+)?\w+\s*&\s*\w+\s*=", re.sub(r"/\*.*?\*/", "", out, flags=re.S)):
        raise NotC("a local reference")
    return re.sub(r"&\(\*(\w+)\)(?![\w.\[]|->)", r"\1", out)


def loop_variables(text: str) -> str:
    """`for (int i = 0; ...)`: the variable before the loop, in a block of their own."""
    tokens = lex(text)
    for i in range(len(tokens) - 1, -1, -1):
        if tokens[i] != "for":
            continue
        p = code(tokens, i + 1)
        first = code(tokens, p + 1)
        if tokens[first] not in ("int", "unsigned", "float", "const", "char", "short") and not (
                _WORD.match(tokens[first]) and _WORD.match(tokens[code(tokens, first + 1)])):
            continue
        end = close(tokens, p)
        semi = next(k for k in range(first, end) if tokens[k] == ";")
        declaration = "".join(tokens[first:semi + 1])
        last = code(tokens, end + 1)
        if tokens[last] == "{":
            last = close(tokens, last)
        elif tokens[last] in ("for", "if", "while", "do", "switch"):
            raise NotC("a loop variable before a statement without braces")
        else:
            while tokens[last] != ";":
                last = close(tokens, last) + 1 if tokens[last] in "({[" else last + 1
        tokens[first:semi] = [""] * (semi - first)
        tokens[last] += " }"
        tokens[i] = "{ " + declaration + " for"
        tokens = lex("".join(tokens))
    return "".join(tokens)


def tags(text: str) -> str:
    """A tag is a type's name in C++: a typedef for each."""
    bare = "".join(t for t in lex(text) if not t.startswith(("/*", "//", '"')))
    lines = []
    for word, name in dict.fromkeys(re.findall(r"\b(struct|union)\s+([A-Za-z_]\w*)", bare)):
        lines.append(f"typedef {word} {name} {name};")
    out = text
    for name in dict.fromkeys(re.findall(r"\benum\s+([A-Za-z_]\w*)\s*\{", bare)):
        out = re.sub(rf"(\benum\s+{name}\s*\{{[^}}]*\}}\s*;)", rf"\1\ntypedef enum {name} {name};", out, count=1)
    if not lines:
        return out
    # Behind the comment that heads the file.
    head = re.match(r"(?:\s*/\*.*?\*/)*", out, re.S).end()
    return out[:head] + "\n" + "\n".join(lines) + out[head:]


def simple(text: str) -> str:
    """bool and its two values, casts written as calls, // comments, `inline` (in C++ no other file
    sees such a function; in GNU C89 it would be one of the program's)."""
    tokens = lex(text)
    depth = 0
    for i, t in enumerate(tokens):
        depth += (t == "{") - (t == "}")
        if t in ("inline", "__inline__", "__inline") and not depth:
            k = code(tokens, i - 1, -1)
            m = code(tokens, i + 1)
            if (k < 0 or tokens[k] not in ("static", "extern")) and tokens[m] != "static":
                tokens[i] = "static " + t
        if t in ("bool", "true", "false"):
            tokens[i] = {"bool": "_Bool", "true": "1", "false": "0"}[t]
        elif t.startswith("//"):
            tokens[i] = "/*" + t[2:].replace("*/", "* /") + " */"
        elif t in ("static_cast", "reinterpret_cast", "const_cast", "template", "operator", "virtual", "throw", "try",
                   "class", "::", "this", "new", "delete", "namespace"):
            raise NotC(t)
        elif t in ("float", "int", "unsigned", "char", "short"):
            p = code(tokens, i + 1)
            before = tokens[code(tokens, i - 1, -1)] if code(tokens, i - 1, -1) >= 0 else ";"
            if p == i + 1 and p < len(tokens) and tokens[p] == "(" and before in ("=", "(", ",", "+", "-", "*", "/", "return",
                                                                                "<", ">", "?", ":", "&&", "||", "=="):
                q = code(tokens, p + 1)
                if tokens[q] != "*":
                    tokens[i] = f"({t})"
    return "".join(tokens)


def convert(text: str, scratch: Path) -> str:
    """The C++ TEXT as C; NotC with the reason when it uses more than this knows."""
    for step in (lambda t: instantiate(linkage(t), scratch), empty_special_members, references, loop_variables, tags, simple):
        text = step(text)
    return text


def first_error(stderr: str) -> str:
    """What Clang says is wrong first."""
    found = re.search(r"error: (.*)", stderr)
    return found.group(1)[:120] if found else stderr[:120]
