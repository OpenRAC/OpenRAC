#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
The layout of OpenRAC's own C++ (docs/CODING_CONVENTIONS.md, sections 5 and 12).

  python3 tools/cpp_style.py                    list the files that need formatting; exit 1 if any
  python3 tools/cpp_style.py --fix              rewrite them
  python3 tools/cpp_style.py [--fix] PATH...    only these files, or the C++ under these folders
  python3 tools/cpp_style.py --comments [PATH...]
                                                list control blocks with no comment above them
                                                (report only: it never changes a file, never fails)
  python3 tools/cpp_style.py --report-only      the check, but always exit 0 (CI uses it for now)
  python3 tools/cpp_style.py --trees            print the folders it covers

Two passes. First clang-format with port/.clang-format (the one the port's CI pins), which
places braces, wraps lines and sorts includes. Then the blank lines clang-format has no option
for: a control block (if, for, while, switch, do, try) gets a blank line before it and after its
closing brace, except when it is the first or the last thing in the block around it or sits
between `}` and its `else`. Comment lines right above a block stay with it, so the blank line
goes above them. A run of declarations in a body gets a blank line after it, and a function's
final `return` one before it when more than three lines come before it (5.4). Between the passes
nothing else is touched: comments are never rewrapped.

Scope: the C, C++ and Objective-C++ that git tracks (or would track) under port/ and sdk/. Never
games/ (the decompilations), a game's hand C (port/game/*/hand/), a generated file (a "Do not
edit" in its first two lines), or a region a file fences with `// clang-format off` and `// clang-format on`.
Objective-C++ (.mm) is covered; plain C (.c) only where it is the port's own (section 1.1 of
CODING_CONVENTIONS.md: game/common, game/*/host, tests, android/compat).
"""
import argparse
import fnmatch
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path
from typing import List, Optional, Sequence, Tuple

ROOT = Path(__file__).resolve().parent.parent
STYLE = ROOT / "port" / ".clang-format"

# The folders (relative to the repository root) whose C++ this tool covers.
TREES = ("port", "sdk")
SUFFIXES = {".cpp", ".cc", ".hpp", ".inl", ".h", ".mm"}
# Plain C is covered only where it is the port's own (CODING_CONVENTIONS.md, 1.1); the rest is a
# game's C or generated.
OWN_C = ("port/game/common/lib/*.c", "port/game/common/*.c", "port/game/*/host/*.c", "port/tests/*.c",
         "port/android/compat/*.c")
# A path with one of these parts is never covered: a game's own C, build output, vendored code.
SKIPPED_PARTS = {"hand", "build", "third_party", "node_modules"}

# A line that begins a control block, and a line that carries one on (`} else {`, `} while (x);`).
CONTROL = re.compile(r"^\s*(?:if|for|while|switch|do|try)\b")
CARRIES_ON = re.compile(r"^\s*\}\s*(?:else|catch|while)\b")
# A line after which a block needs no blank line above it: it opens a block or is a label.
OPENING = re.compile(r"(?:\{|(?<!:):)$")
# A line a blank line is never put before: the end of the enclosing block, a label, a directive.
ENDS_BLOCK = re.compile(r"^\s*(?:\}|case\b|default\b|public:|private:|protected:|#)")
# A plain null check, for --comments: `if (name)`, `if (!name)`, `if (name == nullptr)`.
NULL_CHECK = re.compile(r"^\s*if \((?:!)?(\w+)(?: [!=]= nullptr)?\) \{")

# A declaration on one line: a type, a name, then `=`, braces, parentheses or nothing, then `;`.
DECLARATION = re.compile(
    r"^(?:(?:const|constexpr|static|volatile|unsigned|signed|thread_local)\s+)*"
    r"[A-Za-z_][\w:]*(?:<[^;()]*>)?[\s*&]+[A-Za-z_]\w*(?:\[[^\]]*\])?\s*(?:=[^=].*|\{.*\}|\(.*\))?;$"
)
# A statement that starts with a keyword is never a declaration, though the shape above may match.
NOT_A_TYPE = re.compile(r"^(?:return|delete|throw|goto|case|co_return|co_yield|co_await|else|new|using|typedef)\b")
# The line a function's body opens on: its parameters' `)` (and qualifiers) then `{`.
FUNCTION_OPEN = re.compile(r"\)\s*(?:(?:const|noexcept|override|final|mutable)\s*|->\s*[\w:<>*&, ]+)*\{$")

FORMAT_OFF = re.compile(r"//\s*clang-format off\b")
FORMAT_ON = re.compile(r"//\s*clang-format on\b")


def find_clang_format() -> Optional[List[str]]:
    """The command that runs clang-format: $CLANG_FORMAT, one on PATH, or Xcode's on macOS.

    CI pins clang-format 21.1.8; Xcode's 21.0.0 lays out every port file the same way
    (CODING_CONVENTIONS.md, section 2). When two versions disagree the pinned one decides."""
    env = os.environ.get("CLANG_FORMAT")
    if env:
        return [env]

    found = shutil.which("clang-format")
    if found:
        return [found]

    xcrun = shutil.which("xcrun")
    if xcrun:
        probe = subprocess.run([xcrun, "--find", "clang-format"], capture_output=True, text=True)
        path = probe.stdout.strip()
        if probe.returncode == 0 and path:
            return [path]

    return None


def is_generated(text: str) -> bool:
    """True when one of the first two lines says the file is generated."""
    return any("do not edit" in line.lower() for line in text.split("\n", 2)[:2])


def in_scope(path: Path) -> bool:
    """Whether the tool may touch this file: a C++ source under a covered tree, outside games/."""
    try:
        parts = path.resolve().relative_to(ROOT).parts
    except ValueError:
        return False

    if not parts or parts[0] not in TREES or SKIPPED_PARTS.intersection(parts[:-1]):
        return False

    if path.suffix == ".c":
        return any(fnmatch.fnmatchcase("/".join(parts), pattern) for pattern in OWN_C)

    if path.suffix not in SUFFIXES:
        return False

    return not SKIPPED_PARTS.intersection(parts[:-1])


def tracked(folder: Path) -> List[Path]:
    """The files git tracks or would track (untracked, not ignored) under a folder."""
    out = subprocess.run(
        ["git", "ls-files", "--cached", "--others", "--exclude-standard", "--", str(folder)],
        cwd=ROOT,
        capture_output=True,
        text=True,
        check=True,
    ).stdout

    return [ROOT / line for line in out.split("\n") if line]


def sources(paths: Sequence[Path]) -> List[Path]:
    """The files to look at: the given files, or the covered files under the given folders."""
    roots = [p.resolve() for p in paths] or [ROOT / tree for tree in TREES]
    found = set()

    for root in roots:
        candidates = tracked(root) if root.is_dir() else [root]
        found.update(p for p in candidates if p.is_file() and in_scope(p))

    return sorted(found)


def code_of(line: str) -> str:
    """A line's code only: string and character literals emptied, the // comment cut, trimmed."""
    code = re.sub(r'"(?:\\.|[^"\\])*"', '""', line)
    code = re.sub(r"'(?:\\.|[^'\\])+'", "''", code)

    return code.split("//", 1)[0].strip()


def scan(lines: Sequence[str]) -> List[Optional[str]]:
    """Each line's code, or None for a line the spacing pass must leave alone.

    None marks the inside of a block comment or a raw string, a preprocessor directive with its
    continuation lines, and everything between `// clang-format off` and `// clang-format on`."""
    result: List[Optional[str]] = []
    in_comment = False
    raw_end: Optional[str] = None
    in_directive = False
    fenced = False

    for line in lines:
        stripped = line.strip()

        if FORMAT_OFF.search(stripped):
            fenced = True
        elif FORMAT_ON.search(stripped):
            fenced = False
            result.append(None)
            continue

        if fenced or in_directive:
            in_directive = in_directive and stripped.endswith("\\")
            result.append(None)
            continue

        if in_comment:
            in_comment = "*/" not in stripped
            result.append(None)
            continue

        if raw_end is not None:
            if raw_end in stripped:
                raw_end = None
            result.append(None)
            continue

        if stripped.startswith("#"):
            in_directive = stripped.endswith("\\")
            result.append(None)
            continue

        if stripped.startswith("/*"):
            in_comment = "*/" not in stripped
            result.append(None)
            continue

        raw = re.search(r'R"([^(\s]*)\(', stripped)
        if raw and f"){raw.group(1)}\"" not in stripped[raw.end():]:
            raw_end = f"){raw.group(1)}\""
            result.append(None)
            continue

        result.append(code_of(line))

    return result


def starts_block(line: str) -> bool:
    """True when the line begins a control block (not the `else` or `while` that carries one on)."""
    return bool(CONTROL.match(line)) and not CARRIES_ON.match(line)


def space_blocks(text: str) -> str:
    """The text with a blank line before each control block and after its closing brace."""
    lines = text.split("\n")
    codes = scan(lines)
    out: List[str] = []
    # scan()'s code for each line of out; a blank line put in has "".
    out_codes: List[Optional[str]] = []

    # One entry per open brace: does it belong to a control block?
    braces: List[bool] = []
    parens = 0
    # A control statement has begun and its `{` has not come yet (a wrapped condition).
    pending = False
    # The previous line closed a control block that nothing carries on.
    blank_due = False

    for line, code in zip(lines, codes):
        if code is None:
            out.append(line)
            out_codes.append(code)
            blank_due = False
            continue

        stripped = line.strip()
        carries_on = bool(CARRIES_ON.match(line))
        begins = starts_block(line)

        if blank_due and stripped and not carries_on and not ENDS_BLOCK.match(line):
            out.append("")
            out_codes.append("")

        blank_due = False

        if begins:
            # The comment lines right above a block belong to it: the blank line goes above them.
            top = len(out)

            while top > 0 and comment_only(out[top - 1], out_codes[top - 1]):
                top -= 1

            above = out[top - 1].strip() if top > 0 else ""

            if above and not OPENING.search(code_of(above)) and not above.startswith("#"):
                out.insert(top, "")
                out_codes.insert(top, "")

        out.append(line)
        out_codes.append(code)

        if begins or carries_on:
            pending = True

        closed_control = False

        for char in code:
            if char == "(":
                parens += 1
            elif char == ")":
                parens = max(parens - 1, 0)
            elif char == "{":
                braces.append(pending and parens == 0)
                pending = pending and parens != 0
                closed_control = False
            elif char == "}" and braces:
                closed_control = braces.pop()
            elif char == ";" and parens == 0:
                # A control statement with no body (`while (x);`) has no brace to wait for.
                pending = False

        blank_due = closed_control and not pending

    return "\n".join(out)


def is_declaration(code: str) -> bool:
    """True when a line's code is a whole declaration on its own: `const int count = 3;`."""
    return bool(DECLARATION.match(code)) and not NOT_A_TYPE.match(code)


def brace_kinds(lines: Sequence[str], codes: Sequence[Optional[str]]) -> List[List[Tuple[str, int]]]:
    """For each line, the braces open before it, innermost last: (kind, line index of the `{`).

    The kind is "control" (if, for, while, switch, do, try), "function" (a function's body) or
    "other" (a namespace, a class, a lambda, an initialiser)."""
    stack: List[Tuple[str, int]] = []
    result = []
    parens = 0
    pending = False

    for index, (line, code) in enumerate(zip(lines, codes)):
        result.append(list(stack))

        if code is None:
            continue

        if starts_block(line) or CARRIES_ON.match(line):
            pending = True

        for char in code:
            if char == "(":
                parens += 1
            elif char == ")":
                parens = max(parens - 1, 0)
            elif char == "{":
                if pending and parens == 0:
                    kind = "control"
                elif FUNCTION_OPEN.search(code) and "](" not in code and parens == 0:
                    kind = "function"
                else:
                    kind = "other"

                stack.append((kind, index))
                pending = pending and parens != 0
            elif char == "}" and stack:
                stack.pop()
            elif char == ";" and parens == 0:
                pending = False

    return result


def space_steps(text: str) -> str:
    """The text with the blank lines of 5.4 that are not about control blocks: after a run of
    declarations in a body, and before a function's final `return` when more than three lines come
    before it."""
    lines = text.split("\n")
    codes = scan(lines)
    kinds = brace_kinds(lines, codes)
    after = set()
    before = set()

    for index, (line, code) in enumerate(zip(lines, codes)):
        if not code:
            continue

        stack = kinds[index]
        in_body = bool(stack) and stack[-1][0] in ("function", "control") and any(k == "function" for k, _ in stack)

        if not in_body:
            continue

        # The next line that is not a comment: the step after this one.
        following = index + 1

        while following < len(lines) and comment_only(lines[following], codes[following]):
            following += 1

        if following >= len(lines) or codes[following] is None or not lines[following].strip():
            continue

        next_line = lines[following]

        if is_declaration(code) and not is_declaration(codes[following]) and not ENDS_BLOCK.match(next_line) \
                and not starts_block(next_line):
            after.add(index)

        # A function's final return, after more than three lines of its body.
        kind, opening = stack[-1]

        if kind != "function" or not re.match(r"^return\b.*;$", code) or lines[index + 1].strip() != "}":
            continue

        body = [k for k in range(opening + 1, index) if lines[k].strip()]
        top = index

        while top > 0 and comment_only(lines[top - 1], codes[top - 1]):
            top -= 1

        above = lines[top - 1].strip() if top > 0 else ""

        if len(body) > 3 and above and not OPENING.search(code_of(above)):
            before.add(top)

    out: List[str] = []

    for index, line in enumerate(lines):
        if index in before and out and out[-1].strip():
            out.append("")

        out.append(line)

        if index in after:
            out.append("")

    return "\n".join(out)


def comment_only(line: str, code: Optional[str]) -> bool:
    """True when the line is only a comment: `code` is scan()'s for it, "" for a // line and None
    inside a /* */ one (C files keep that form, section 6.1), where a directive is None too."""
    stripped = line.strip()

    if not stripped:
        return False

    return code == "" or (code is None and stripped.startswith(("/*", "*")))


def uncommented(text: str) -> List[int]:
    """Line numbers (1-based) of control blocks with no comment on the line above.

    A plain null check of what the line before assigned is the one exception: `x = find();` and
    then `if (!x) {`."""
    lines = text.split("\n")
    codes = scan(lines)
    found = []

    for number, (line, code) in enumerate(zip(lines, codes)):
        if code is None or not starts_block(line):
            continue

        above = lines[number - 1].strip() if number > 0 else ""

        if number > 0 and comment_only(lines[number - 1], codes[number - 1]):
            continue

        check = NULL_CHECK.match(line)

        if check and re.search(rf"\b{check.group(1)}\b\s*=[^=]", above):
            continue

        found.append(number + 1)

    return found


def formatted(command: List[str], path: Path) -> str:
    """The file as it should be: clang-format first, then the blank lines around control blocks."""
    done = subprocess.run(
        command + [f"--style=file:{STYLE}", str(path)], capture_output=True, check=True
    )

    return space_steps(space_blocks(done.stdout.decode("utf-8")))


def relative(path: Path) -> str:
    return path.relative_to(ROOT).as_posix()


def report_comments(files: Sequence[Path]) -> None:
    """Prints each control block without a comment above it, and the total."""
    total = 0

    for path in files:
        for number in uncommented(path.read_text(encoding="utf-8")):
            print(f"{relative(path)}:{number}: control block without a comment above it")
            total += 1

    print(f"{total} control blocks without a comment above them in {len(files)} files")


def run_layout(files: Sequence[Path], fix: bool, report_only: bool) -> int:
    """Checks (or with fix, rewrites) each file's layout. Returns the exit status."""
    command = find_clang_format()

    if not command:
        print("clang-format not found: pip install clang-format==21.1.8, or set CLANG_FORMAT", file=sys.stderr)
        return 2

    changed: List[Tuple[Path, str]] = []

    for path in files:
        original = path.read_text(encoding="utf-8")

        # A generated file is never rewritten, whatever the tool would make of it.
        if is_generated(original):
            continue

        try:
            text = formatted(command, path)
        except subprocess.CalledProcessError as error:
            print(f"clang-format failed on {relative(path)}: {error.stderr.decode('utf-8').strip()}", file=sys.stderr)
            return 2

        if text != original:
            changed.append((path, text))

    if fix:
        for path, text in changed:
            path.write_text(text, encoding="utf-8")

        print(f"formatted {len(changed)} of {len(files)} files")
        return 0

    for path, _ in changed:
        print(f"needs formatting: {relative(path)}")

    print(f"{len(changed)} of {len(files)} files need formatting: python3 tools/cpp_style.py --fix PATH")

    return 1 if changed and not report_only else 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--fix", action="store_true", help="rewrite the files in place")
    parser.add_argument("--comments", action="store_true", help="list control blocks with no comment above them")
    parser.add_argument("--report-only", action="store_true", help="report what would change but exit 0")
    parser.add_argument("--trees", action="store_true", help="print the folders this tool covers")
    parser.add_argument("paths", nargs="*", type=Path, help="files or folders (default: every covered tree)")
    args = parser.parse_args(argv)

    if args.trees:
        for tree in TREES:
            print(f"{tree}/")

        return 0

    files = sources(args.paths)

    if args.comments:
        report_comments(files)
        return 0

    return run_layout(files, args.fix, args.report_only)


if __name__ == "__main__":
    sys.exit(main())
