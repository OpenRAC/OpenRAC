# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Which bodies of several relocatable modules are one function (module_names.py writes the answer as a table).

Each module of Size Matters is a whole program: the engine, the hero, the weapons and the level's own code. The
same function is in up to 21 of them, at another address. Two bodies are the same function when their code is
the same but for the words that the loader changes. Which of the copies are put together never matters for what
runs, because where each of them goes is in the tables: pairing them well makes fewer functions, and more of
their calls direct.

Several places of one module with the same code stay functions of their own. Which goes with which place of
the next module follows from the order of the modules: they are linked from the same objects in the same order.
"""
from __future__ import annotations

from bisect import bisect_left
from collections import Counter, defaultdict
from collections.abc import Hashable, Mapping, Sequence


def _increasing(pairs: Sequence[tuple[int, int]]) -> list[tuple[int, int]]:
    """The longest run of PAIRS (in order of their first number) whose second numbers grow."""
    ends: list[int] = []    # the last second number of the best run of each length,
    at: list[int] = []      # the pair it is from,
    before: list[int] = []  # and the pair before each one
    for i, (_a, b) in enumerate(pairs):
        n = bisect_left(ends, b)
        if n == len(ends):
            ends.append(b)
            at.append(i)
        else:
            ends[n], at[n] = b, i
        before.append(at[n - 1] if n else -1)
    out, i = [], at[-1] if at else -1
    while i >= 0:
        out.append(pairs[i])
        i = before[i]
    return out[::-1]


def aligned(a: Sequence[Hashable], b: Sequence[Hashable]) -> list[tuple[int, int]]:
    """Which entries of the sequences A and B go together: equal ones from the front and from the back, then those
    that are there once in both and in the same order, and between two of them the same again."""
    out: list[tuple[int, int]] = []
    work = [(0, len(a), 0, len(b))]
    while work:
        a0, a1, b0, b1 = work.pop()
        while a0 < a1 and b0 < b1 and a[a0] == b[b0]:
            out.append((a0, b0))
            a0, b0 = a0 + 1, b0 + 1
        while a0 < a1 and b0 < b1 and a[a1 - 1] == b[b1 - 1]:
            a1, b1 = a1 - 1, b1 - 1
            out.append((a1, b1))
        in_a, in_b = Counter(a[a0:a1]), Counter(b[b0:b1])
        once = {k: j for j, k in enumerate(b[b0:b1], b0) if in_b[k] == 1 and in_a[k] == 1}
        anchors = _increasing([(i, once[k]) for i, k in enumerate(a[a0:a1], a0) if k in once])
        out += anchors
        if anchors:
            for (i, j), (i1, j1) in zip([(a0 - 1, b0 - 1), *anchors], [*anchors, (a1, b1)]):
                work.append((i + 1, i1, j + 1, j1))
    return sorted(out)


def shared(modules: Mapping[int, Mapping[int, Hashable]]) -> list[dict[int, int]]:
    """The functions of MODULES (module -> offset of a body -> its code): for each its offset in each module
    that has it, the modules in the order given."""
    order = {module: sorted(bodies) for module, bodies in modules.items()}
    code = {module: [bodies[at] for at in order[module]] for module, bodies in modules.items()}
    out: list[dict[int, int]] = []
    of: dict[tuple[int, int], dict[int, int]] = {}
    text: dict[int, Hashable] = {}  # the code of each function of `out`, by its place there
    before: list[int] = []
    for module, offsets in order.items():
        # As the modules before this one have them, the first ones first.
        for other in before:
            for i, j in aligned(code[other], code[module]):
                function = of[other, order[other][i]]
                if (module, offsets[j]) not in of and module not in function:
                    function[module] = offsets[j]
                    of[module, offsets[j]] = function
        # What is left, in order: to the functions of the same code that have no place here yet.
        free = defaultdict(list)
        for i, function in enumerate(out):
            if module not in function:
                free[text[i]].append(function)
        for at, key in zip(offsets, code[module]):
            if (module, at) in of:
                continue
            if free[key]:
                function = free[key].pop(0)
            else:
                function = {}
                text[len(out)] = key
                out.append(function)
            function[module] = at
            of[module, at] = function
        before.append(module)
    return out
