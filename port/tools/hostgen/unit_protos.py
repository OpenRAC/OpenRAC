# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Each generated C file's own prototypes: <name>.protos.h beside <name>.c.

game_protos.h declares every function of the program (22,000 lines for Deadlocked). When every
generated file included it, one changed signature changed the text every file reads: the build
compiled all of them again (thousands, half an hour) and the compiler cache could not help, since
the preprocessed text differed. So a generated file includes `<name>.protos.h` instead: the lines
of game_protos.h that declare a name its text uses, in game_protos.h's order, after the same head.
A signature edit then changes the headers of the files that use that function, and only those
compile again. Each header is written only when its text changes.

The declarations a file gets are those of every name in its text, so a name it calls, takes the
address of or defines is declared as before; a name it does not mention it cannot use (the macros
the generated C uses come from the runtime's headers, not from game_protos.h). The code compiled
is the same: only the debug information names another header.

game_protos.h stays as it is, whole, for the game's host C, the checks and the tools.
OPENRAC_HOSTGEN_WHOLE_PROTOS=1 writes the files with game_protos.h as before (a run's inputs
digest does not see it: delete the generated folder's inputs.sha256 to switch an existing tree).
"""
from __future__ import annotations

import os
import re
from pathlib import Path

WHOLE = '#include "game_protos.h"\n'
_NAME = re.compile(r"[A-Za-z_]\w*")
_DECLARED = re.compile(r"(\w+)\(")


def enabled() -> bool:
    return os.environ.get("OPENRAC_HOSTGEN_WHOLE_PROTOS", "") != "1"


def header_name(c_name: str) -> str:
    """`game/003F1020.c` -> `game/003F1020.protos.h`."""
    return c_name[:-2] + ".protos.h" if c_name.endswith(".c") else c_name + ".protos.h"


def listed(c_names: list[str]) -> list[str]:
    """The headers a run writes beside the C files it lists (none with the whole header)."""
    if not enabled():
        return []
    return [header_name(n) for n in c_names if n.endswith(".c")]


def localize(path: Path, text: str) -> str:
    """The text a generated C file is written with: its own header in place of game_protos.h."""
    if not enabled() or path.suffix != ".c" or WHOLE not in text:
        return text
    return text.replace(WHOLE, f'#include "{path.stem}.protos.h"\n', 1)


def _declarations(protos: str) -> tuple[list[str], dict[str, list[int]], list[str], list[str]] | None:
    """game_protos.h as head lines, declarations (one per line, `type name(params);`) and tail
    lines; None when anything else stands between two declarations (then every file gets it all)."""
    head: list[str] = []
    body: list[str] = []
    tail: list[str] = []
    names: dict[str, list[int]] = {}
    for line in protos.split("\n"):
        m = _DECLARED.search(line) if line.endswith(";") and not line.startswith(("#", "/*", " *")) else None
        if m is None:
            (tail if body else head).append(line)
            continue
        if tail:
            return None
        names.setdefault(m.group(1), []).append(len(body))
        body.append(line)
    return head, names, body, tail


def write_headers(out: Path, c_names: list[str]) -> int:
    """Writes `<name>.protos.h` beside every listed C file under `out` (game_protos.h's encoding and
    line ends, as hostgen writes it); returns how many changed."""
    if not enabled():
        return 0
    protos = (out / "game_protos.h").read_text()
    parts = _declarations(protos)
    changed = 0
    for c_name in c_names:
        if not c_name.endswith(".c"):
            continue
        try:
            text = (out / c_name).read_text()
        except FileNotFoundError:
            text = ""
        if parts is None:
            header = protos
        else:
            head, names, body, tail = parts
            used = sorted({i for n in set(_NAME.findall(text)) for i in names.get(n, ())})
            header = "\n".join(head + [body[i] for i in used] + tail)
        target = out / header_name(c_name)
        try:
            old = target.read_text()
        except FileNotFoundError:
            old = None
        if old != header:
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(header)
            changed += 1
    return changed