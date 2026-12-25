"""A small reader for the C the decompilation is written in: tokens and struct layouts, enough
for the behaviour catalogue (sdk/tools/catalogue.py, which imports it from this folder) and the
pvar fields of the level editor (gamedata.py) to know each struct's fields, offsets and types. It is
not a C compiler.
"""

import re
from dataclasses import dataclass, field


class ParseError(ValueError):
    """A declaration this reader does not understand."""


TOKEN = re.compile(r"""
    (?P<num>0[xX][0-9a-fA-F]+[uUlL]*|(?:\d+\.\d*|\.\d+)(?:[eE][-+]?\d+)?[fF]?|\d+[eE][-+]?\d+[fF]?|\d+[uUlL]*)
  | (?P<id>[A-Za-z_]\w*)
  | (?P<str>"(?:\\.|[^"\\])*")
  | (?P<chr>'(?:\\.|[^'\\])+')
  | (?P<op><<=|>>=|\.\.\.|->|\+\+|--|<<|>>|<=|>=|==|!=|&&|\|\||[-+*/%&|^]=|[-+*/%&|^~!<>=?:;,.(){}\[\]])
""", re.X)

BASE = {"u8": ("u8", 1), "s8": ("s8", 1), "char": ("s8", 1), "u16": ("u16", 2), "s16": ("s16", 2), "short": ("s16", 2),
        "u32": ("u32", 4), "s32": ("s32", 4), "int": ("s32", 4), "f32": ("f32", 4), "float": ("f32", 4),
        "u64": ("u64", 8), "s64": ("s64", 8), "f64": ("f64", 8), "double": ("f64", 8), "void": ("void", 1),
        "u128": ("u128", 16)}
ALIGNED = re.compile(r"__aligned_(\d+)")
TYPE_WORDS = {"const", "volatile", "unsigned", "signed", "struct", "union", "enum", "short", "long", "int", "char",
              "float", "double", "void", "register", "static", "extern", "inline", "__inline__"}
STORAGE = {"register", "static", "extern", "inline", "__inline__", "const", "volatile"}


def strip(text: str) -> str:
    """Comments, preprocessor lines and compiler attributes removed."""
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    text = re.sub(r"//[^\n]*", " ", text)
    text = re.sub(r"^[ \t]*#(?:[^\n\\]|\\\n)*", " ", text, flags=re.M)
    text = re.sub(r"__attribute__\s*\(\((?:[^()]|\([^()]*\))*\)\)", " ", text)
    text = re.sub(r"__asm__\s*\([^)]*\)", " ", text)
    return re.sub(r"\b(?:SDATA|SBSS)\s*\([^)]*\)", " ", text)


def conditionals(text: str) -> str:
    """TEXT as the compiler reads it with no macro defined: the branches of `#if` that are not taken are
    left out (rac1's headers and C have other releases' forms behind VERSION_...). An expression this
    does not read counts as 0, which an undefined name is."""
    if not re.search(r"^[ \t]*#[ \t]*if", text, re.M):
        return text

    def true(expression: str) -> bool:
        expression = re.sub(r"/\*.*?\*/|//.*", " ", expression)
        expression = re.sub(r"\bdefined\s*(?:\(\s*\w+\s*\)|\w+)", "0", expression)
        expression = re.sub(r"\b[A-Za-z_]\w*", "0", expression)
        expression = re.sub(r"!(?!=)", " not ", expression.replace("&&", " and ").replace("||", " or "))
        try:
            return bool(eval(expression.strip(), {"__builtins__": {}}))
        except (SyntaxError, ValueError, TypeError, ZeroDivisionError):
            return False

    out: list[str] = []
    open_: list[list[bool]] = []  # per open #if: whether its branch is read, and whether one was already
    for line in text.split("\n"):
        m = re.match(r"[ \t]*#[ \t]*(ifdef|ifndef|if|elif|else|endif)\b(.*)", line)
        if m is None:
            out.append(line if all(read for read, _ in open_) else "")
            continue
        word, rest = m.groups()
        if word in ("if", "ifdef", "ifndef"):
            read = word == "ifndef" or (word == "if" and true(rest))
            open_.append([read, read])
        elif word == "endif":
            if open_:
                open_.pop()
        elif open_:
            read = not open_[-1][1] and (word == "else" or true(rest))
            open_[-1] = [read, open_[-1][1] or read]
        comment = rest.rfind("/*")
        out.append(rest[comment:] if comment > rest.rfind("*/") else "")  # one that goes on in the next line
    return "\n".join(out)


def mark_attributes(text: str) -> str:
    """The two attributes that move fields, as words the reader keeps: `aligned(16)` -> `__aligned_16`, and a
    typedef with `mode(TI)` as the 16-byte integer it is."""
    text = re.sub(r"(\btypedef\s+)(?:u32|int|unsigned int|unsigned)(\s+\w+\s*)__attribute__\s*\(\(\s*mode\(TI\)[^;]*;",
                  r"\1u128\2;", text)
    return re.sub(r"__attribute__\s*\(\(\s*aligned\s*\(\s*(\d+)\s*\)\s*\)\)", r" __aligned_\1 ", text)


def split_marks(toks: list[str]) -> tuple[list[str], int]:
    """TOKS without the words of mark_attributes, and the largest alignment they ask for (1: none)."""
    marks = [int(m.group(1)) for m in map(ALIGNED.fullmatch, toks) if m]
    return ([t for t in toks if not ALIGNED.fullmatch(t)], max(marks)) if marks else (toks, 1)


def lex(text: str) -> list[str]:
    return [m.group(0) for m in TOKEN.finditer(strip(text))]


@dataclass(frozen=True)
class CType:
    """A C type: base ('u8', 'f32', 'void' or a struct name), pointer depth and array dimensions."""
    base: str
    ptr: int = 0
    dims: tuple = ()

    @property
    def is_pointer(self):
        return self.ptr > 0

    @property
    def is_float(self):
        return self.base in ("f32", "f64") and not self.ptr and not self.dims

    def deref(self):
        if self.dims:
            return CType(self.base, self.ptr, self.dims[1:])
        return CType(self.base, max(self.ptr - 1, 0))


@dataclass
class Field:
    name: str
    ctype: CType
    offset: int
    size: int


@dataclass
class Struct:
    name: str
    fields: list = field(default_factory=list)
    size: int = 0
    align: int = 1
    exact: bool = True  # False once a member of unknown size (a nested union) was met

    def at(self, offset: int):
        return next((f for f in self.fields if f.offset == offset), None)

    def named(self, name: str):
        return next((f for f in self.fields if f.name == name), None)


class Types:
    """Struct layouts and typedefs read from C text."""

    def __init__(self):
        self.structs: dict[str, Struct] = {}
        self.aliases: dict[str, CType] = {}
        self.constants: dict[str, int] = {}  # enum members and `#define NAME number`, for array dimensions
        self._unnamed = 0  # how many structs without a tag were read
        self.symbols: dict[str, str] = {}  # `extern f_alias(...) __asm__("f")`: alias -> real symbol

    def size_align(self, t: CType) -> tuple[int, int]:
        count = 1
        for d in t.dims:
            count *= d
        if t.ptr:
            return 4 * count, 4
        if t.base in self.structs:
            s = self.structs[t.base]
            return s.size * count, s.align
        size = next((n for b, n in BASE.values() if b == t.base), 4)
        return size * count, size

    def resolve(self, name: str) -> CType:
        return self.aliases.get(name, CType(name))

    def is_type_name(self, tok: str) -> bool:
        return tok in TYPE_WORDS or tok in BASE or tok in self.structs or tok in self.aliases

    def read(self, text: str) -> None:
        """Add the constants, typedefs and structs in TEXT."""
        self._read_constants(text)
        for alias, real in re.findall(r'\b(\w+)\s*(?:\([^;{}]*\)|\[\])?\s*__asm__\s*\(\s*"(\w+)"\s*\)', text):
            self.symbols[alias] = real
        toks = lex(mark_attributes(text))
        i = 0
        while i < len(toks):
            if toks[i] == "typedef":
                i = self._typedef(toks, i + 1)
            elif toks[i] in ("struct", "union") and i + 2 < len(toks) and toks[i + 2] == "{":
                i = self._struct_body(toks, i, toks[i + 1])[0]
            else:
                i += 1

    def _read_constants(self, text: str) -> None:
        text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
        text = re.sub(r"//[^\n]*", " ", text)
        for name, value in re.findall(r"^[ \t]*#[ \t]*define[ \t]+(\w+)[ \t]+([^\n\\\"']+)$", text, re.M):
            number = self._number(value.split())
            if number is not None:
                self.constants[name] = number
        for body in re.findall(r"\benum\b\s*\w*\s*\{([^{}]*)\}", text):
            number = -1
            for member in body.split(","):
                name, _, value = member.partition("=")
                if not re.fullmatch(r"\s*[A-Za-z_]\w*\s*", name):
                    continue
                stated = self._number(value.split()) if value.strip() else number + 1
                if stated is None:
                    break  # the members after it count on from a value this does not know
                number = self.constants[name.strip()] = stated

    def _number(self, words: list[str]) -> int | None:
        """The value of a constant expression, or None."""
        text = re.sub(r"\b(0[xX][0-9a-fA-F]+|\d+)[uUlL]+\b", r"\1", " ".join(words))
        if re.search(r"\d\.|\.\d", text) or not text:
            return None
        try:
            value = eval(text, {"__builtins__": {}}, self.constants)
        except Exception:
            return None
        return int(value) if isinstance(value, (int, float)) else None

    def _typedef(self, toks, i):
        if toks[i] in ("struct", "union"):
            tag = toks[i + 1] if toks[i + 1] != "{" else None
            j = i + (2 if tag else 1)
            if j < len(toks) and toks[j] == "{":
                end, s = self._struct_body(toks, i, tag)
                start = end
                while end < len(toks) and toks[end] != ";":
                    end += 1
                tail, align = split_marks(toks[start:end])
                names = [t for t in tail if re.match(r"\w", t)]
                unnamed = s.name
                s.align = max(s.align, align)
                s.size = (s.size + s.align - 1) // s.align * s.align
                for n in names:
                    if tag is None:
                        s.name = n
                    self.structs[n] = s
                if tag is None:
                    self.structs.pop(unnamed, None)
                return end + 1
        j = i
        while j < len(toks) and toks[j] != ";":
            j += 1
        chunk = split_marks(toks[i:j])[0]
        if "(" in chunk and chunk.index("(") + 2 < len(chunk) and chunk[chunk.index("(") + 1] == "*":
            self.aliases[chunk[chunk.index("(") + 2]] = CType("void", 1)  # typedef R (*Name)(...)
        elif "(" not in chunk and len(chunk) >= 2:
            t, k = self.parse_type(chunk, 0)
            if k < len(chunk):
                name, ptr, dims = self.parse_declarator(chunk, k)[:3]
                self.aliases[name] = CType(t.base, t.ptr + ptr, dims or t.dims)
        return j + 1

    def _struct_body(self, toks, i, tag):
        """Parse struct/union TOKS[i] ... {...}; return the index after the closing brace, and the struct."""
        union = toks[i] == "union"
        j = i + 1 + (1 if toks[i + 1] != "{" else 0)
        assert toks[j] == "{"
        j += 1
        if tag is None:
            self._unnamed += 1
        s = Struct(tag or f"<anon@{self._unnamed}>")
        off = 0
        while j < len(toks) and toks[j] != "}":
            if toks[j] in ("struct", "union") and (toks[j + 1] == "{" or (j + 2 < len(toks) and toks[j + 2] == "{")):
                nested_tag = toks[j + 1] if toks[j + 1] != "{" else None
                j2, inner = self._struct_body(toks, j, nested_tag)
                end = toks.index(";", j2)
                tail, more = split_marks(toks[j2:end])
                j = end + 1
                align = max(inner.align, more)
                s.exact = s.exact and inner.exact
                declared = []
                k = 0
                while k < len(tail):
                    name, ptr, dims, k = self.parse_declarator(tail, k)
                    declared.append((name, CType(inner.name, ptr, dims)))
                    k += 1  # the comma
                for n, t in declared or [(None, CType(inner.name))]:
                    size = self.size_align(t)[0]
                    off = (off + align - 1) // align * align
                    if n:
                        s.fields.append(Field(n, t, off, size))
                    else:  # without a name: its members are read as this struct's own
                        s.fields += [Field(f.name, f.ctype, off + f.offset, f.size) for f in inner.fields]
                    off = max(off, off + size) if not union else 0
                    s.size = max(s.size, off + (size if union else 0))
                    s.align = max(s.align, align)
                continue
            k = j
            while toks[k] != ";":
                k += 1
            decl, more = split_marks(toks[j:k])
            j = k + 1
            if not decl:
                continue
            if "(" in decl:  # a function pointer member: `void (*update)(struct Moby *)`
                k = decl.index("(")
                if k + 2 < len(decl) and decl[k + 1] == "*":
                    off = (off + 3) // 4 * 4
                    s.fields.append(Field(decl[k + 2], CType("void", 1), off, 4))
                    off += 4
                    s.align = max(s.align, 4)
                continue
            base, m = self.parse_type(decl, 0)
            while m < len(decl):
                name, ptr, dims, m = self.parse_declarator(decl, m)
                if m < len(decl) and decl[m] == ":":  # bit field: not modelled
                    s.exact = False
                    break
                t = CType(base.base, base.ptr + ptr, dims or base.dims)
                size, align = self.size_align(t)
                align = max(align, more)
                if not t.ptr and t.base in self.structs and not self.structs[t.base].exact:
                    s.exact = False
                if not union:
                    off = (off + align - 1) // align * align
                s.fields.append(Field(name, t, 0 if union else off, size))
                if union:
                    s.size = max(s.size, size)
                else:
                    off += size
                s.align = max(s.align, align)
                if m < len(decl) and decl[m] == ",":
                    m += 1
        if not union:
            s.size = (off + s.align - 1) // s.align * s.align
        s.size = (s.size + s.align - 1) // s.align * s.align
        self.structs[s.name] = s
        return j + 1, s

    def parse_type(self, toks, i) -> tuple[CType, int]:
        """The type specifier at TOKS[i:] (no declarator): (CType without pointer, next index)."""
        unsigned, long_count, base = False, 0, None
        while i < len(toks):
            t = toks[i]
            if t in STORAGE:
                i += 1
            elif t == "unsigned":
                unsigned = True
                i += 1
            elif t == "signed":
                i += 1
            elif t in ("struct", "union", "enum"):
                base = CType(toks[i + 1]) if t != "enum" else CType("s32")
                i += 2
            elif t == "long":
                long_count += 1
                i += 1
            elif t in BASE and base is None:
                base = CType(BASE[t][0])
                i += 1
                if t == "short" and toks[i:i + 1] == ["int"]:
                    i += 1
            elif t in self.aliases and base is None:
                base = self.aliases[t]
                i += 1
            elif t in self.structs and base is None:
                base = CType(self.structs[t].name if t in self.structs else t)
                i += 1
            else:
                break
        if long_count and (base is None or base.base == "s32"):
            base = CType("s64")
        if base is None:
            base = CType("s32") if (unsigned or long_count) else None
        if base is None:
            raise ParseError(f"no type at {toks[i:i + 3]}")
        if unsigned and not base.ptr:
            base = CType({"s8": "u8", "s16": "u16", "s32": "u32", "s64": "u64"}.get(base.base, base.base), base.ptr, base.dims)
        return base, i

    def parse_declarator(self, toks, i):
        ptr = 0
        while i < len(toks) and toks[i] in ("*", "const", "volatile"):
            ptr += toks[i] == "*"
            i += 1
        name = toks[i]
        i += 1
        dims = []
        while i < len(toks) and toks[i] == "[":
            j = i + 1
            while toks[j] != "]":
                j += 1
            dims.append(self.const_int(toks[i + 1:j]))
            i = j + 1
        return name, ptr, tuple(dims), i

    def const_int(self, toks) -> int:
        """A constant array dimension such as 0x138 - 0x70, 4 or HERO_ITEMS (1 when it is not constant)."""
        number = self._number(toks)
        return 1 if number is None else number
