# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Which instructions of a function form an address together.

The EE has no instruction for a whole address: a lui gives the high half, and an addiu, ori, load or
store the low one, up to hundreds of instructions later and past branches and calls. address_pairs
follows the registers along every way through the function, so a pair is never guessed from distance.
"""
from __future__ import annotations

from collections.abc import Callable

JR_RA = 0x03E00008
GP = 28
SP = 29
LUI = 0x0F
ORI = 0x0D
# The instructions whose 16-bit field can be the low half of an address.
LOADS = frozenset((*range(0x20, 0x28), 0x37, 0x1E, 0x1A, 0x1B, 0x31, 0x36, 0x35, 0x30, 0x33))
STORES = frozenset((*range(0x28, 0x30), 0x3F, 0x1F, 0x39, 0x3E, 0x3D, 0x2F))
ADDS = frozenset((0x08, 0x09, 0x18, 0x19))
LOW_HALVES = LOADS | STORES | ADDS | {ORI}
# lui and the low halves: the words a linker fills in, apart from jumps.
ADDRESS_OPS = LOW_HALVES | {LUI}
# What a call may change.
_CALLER_SAVED = (*range(1, 16), 24, 25, 31)
# SPECIAL functions with no register result: jr, syscall, break, sync, the moves to hi and lo, traps,
# mtsab; and div, divu.
_NO_RESULT = frozenset((8, 0xC, 0xD, 0xF, 0x11, 0x13, 0x1A, 0x1B, 0x29, *range(0x30, 0x35), 0x36))
_WRITES_RT = ADDS | LOADS - {0x31, 0x36, 0x35, 0x33} | {0x0A, 0x0B, 0x0C, ORI, 0x0E, LUI}
_ADD_LIKE = (0x21, 0x2D, 0x25)     # addu, daddu, or: a base with an index added keeps its high half


def masked(word: int) -> int:
    """An instruction without the bits a linker fills in: two copies of a function are equal so."""
    op = word >> 26
    if op in (2, 3):
        return word & 0xFC000000
    return word & 0xFFFF0000 if op in ADDRESS_OPS else word


def low_half(word: int) -> int:
    """What the instruction adds to the high half."""
    value = word & 0xFFFF
    return value - 0x10000 if value & 0x8000 and word >> 26 != ORI else value


def jump_target(word: int, address: int) -> int:
    """Where a j or jal at ADDRESS goes."""
    return (address + 4) & 0xF0000000 | (word & 0x3FFFFFF) << 2


def result_register(word: int) -> int:
    """The general register an instruction writes, or 0."""
    op, rs, rt, rd = word >> 26, word >> 21 & 31, word >> 16 & 31, word >> 11 & 31
    if op == 0:
        return 0 if word & 63 in _NO_RESULT else rd
    if op == 0x1C:
        return rd
    if op in _WRITES_RT:
        return rt
    if op == 3 or op == 1 and rt in (0x10, 0x11, 0x12, 0x13):
        return 31
    if op == 0x11 and rs in (0, 2) or op == 0x12 and rs in (1, 2) or op == 0x10 and rs == 0:
        return rt
    return 0


def branch(word: int, index: int) -> tuple[int, bool] | None:
    """A branch's (target index, whether its delay slot runs only when taken), or None."""
    op, rs, rt = word >> 26, word >> 21 & 31, word >> 16 & 31
    coprocessor = op in (0x10, 0x11, 0x12) and rs == 8
    if op == 1 and rt in (0, 1, 2, 3, 0x10, 0x11, 0x12, 0x13):
        likely = rt in (2, 3, 0x12, 0x13)
    elif op in (4, 5, 6, 7, 0x14, 0x15, 0x16, 0x17) or coprocessor:
        likely = op >= 0x14 or coprocessor and bool(rt & 2)
    else:
        return None
    offset = word & 0xFFFF
    return index + 1 + (offset - 0x10000 if offset & 0x8000 else offset), likely


class _Flow:
    """The high halves each register holds at each block's start: register -> the lui instructions."""

    def __init__(self, words: list[int], base: int, cases: dict[int, list[int]]):
        self.words, self.cases = words, cases
        self.pairs: dict[int, tuple[int, ...]] = {}
        self.base = base
        self.entry: dict[int, dict] = {0: {}}
        self.todo = [0]
        self.leaders = self._leaders()

    def _jump(self, word: int, index: int) -> int:
        return (jump_target(word, self.base + 4 * index) - self.base) >> 2

    def _leaders(self) -> set[int]:
        leaders = {0}
        for i, word in enumerate(self.words):
            if (to := branch(word, i)) is not None:
                leaders |= {to[0], i + 2}
            elif word >> 26 == 2:
                leaders |= {self._jump(word, i), i + 2}
            elif word >> 26 == 0 and word & 63 == 8:
                leaders.add(i + 2)
        for targets in self.cases.values():
            leaders.update(targets)
        return {i for i in leaders if 0 <= i < len(self.words)}

    def run(self) -> None:
        while True:
            if not self.todo:
                # Code that no branch reaches: a switch whose table was not read.
                rest = self.leaders - self.entry.keys()
                if not rest:
                    return
                self.entry[min(rest)] = {}
                self.todo.append(min(rest))
            self._block(self.todo.pop())

    def _reach(self, index: int, state: dict) -> None:
        if not 0 <= index < len(self.words):
            return
        known = self.entry.get(index)
        merged = dict(state) if known is None else {
            reg: high if state[reg] == high else high | state[reg] for reg, high in known.items() if reg in state}
        if merged != known:
            self.entry[index] = merged
            self.todo.append(index)

    def _block(self, i: int) -> None:
        state, first = dict(self.entry[i]), i
        while i < len(self.words):
            if i != first and i in self.leaders:
                self._reach(i, state)
                return
            word = self.words[i]
            op, to = word >> 26, branch(word, i)
            register_jump = op == 0 and word & 63 in (8, 9)
            if to is None and op not in (2, 3) and not register_jump:
                self._step(i, state)
                i += 1
                continue
            before = state if to is None else dict(state)
            if i + 1 < len(self.words):
                self._step(i + 1, before)
            if op == 3 or register_jump and word & 63 == 9:
                for reg in _CALLER_SAVED:
                    state.pop(reg, None)
                i += 2
                continue
            if to is not None:
                self._reach(to[0], before)
                always = op == 4 and word >> 21 & 31 == word >> 16 & 31
                if not always:
                    self._reach(i + 2, state if to[1] else before)
            elif op == 2:
                self._reach(self._jump(word, i), state)
            else:
                for target in self.cases.get(i, ()):
                    self._reach(target, state)
            return

    def _step(self, i: int, state: dict) -> None:
        word = self.words[i]
        op, rs, rt, rd = word >> 26, word >> 21 & 31, word >> 16 & 31, word >> 11 & 31
        if op == LUI:
            state[rt] = frozenset((i,))
            return
        if op in LOW_HALVES:
            if rs in state:
                self.pairs[i] = tuple(sorted(state[rs]))
            elif rs == GP and op != ORI:
                self.pairs[i] = ()
            elif rs == SP and self._stack(word, op, rt, state):
                return
        elif op == 0 and word & 63 in _ADD_LIKE and rd and (rs in state) != (rt in state):
            state[rd] = state[rs if rs in state else rt]
            return
        state.pop(result_register(word), None)

    @staticmethod
    def _stack(word: int, op: int, rt: int, state: dict) -> bool:
        """A high half kept on the stack for a while. True when it comes back."""
        slot = "stack", word & 0xFFFF
        if op in (0x2B, 0x3F, 0x1F):
            if rt in state:
                state[slot] = state[rt]
            else:
                state.pop(slot, None)
        elif op in (0x23, 0x37, 0x1E) and slot in state:
            state[rt] = state[slot]
            return True
        return False


def address_pairs(words: list[int], base: int, word_at: Callable[[int], int | None]) -> dict[int, tuple[int, ...]]:
    """The low halves of a function's addresses: instruction index -> the lui instructions whose high
    half it can get, none for an offset from $gp. WORD_AT reads the function's program (a switch's
    table of cases)."""
    flow = _Flow(words, base, {})
    flow.run()
    cases = _switches(words, base, flow.pairs, word_at)
    if cases:
        flow = _Flow(words, base, cases)
        flow.run()
    return flow.pairs


def _switches(words: list[int], base: int, pairs: dict, word_at: Callable[[int], int | None]) -> dict[int, list[int]]:
    """Each jump through a table of cases: its index -> the cases' indexes."""
    out = {}
    end = base + 4 * len(words)
    for i, word in enumerate(words):
        if word >> 26 or word & 63 != 8 or word >> 21 & 31 == 31:
            continue
        for low in sorted((at for at, high in pairs.items() if at < i and high), reverse=True)[:8]:
            table = formed(words, low, pairs[low][0])
            targets: list[int] = []
            while (to := word_at(table + 4 * len(targets))) is not None and not to & 3 and base <= to < end:
                targets.append((to - base) >> 2)
            if len(targets) > 1:
                out[i] = targets
                break
    return out


def formed(words, low: int, high: int) -> int:
    """The address that the instructions at LOW and HIGH form."""
    top = (words[high] & 0xFFFF) << 16
    return (top | words[low] & 0xFFFF if words[low] >> 26 == ORI else top + low_half(words[low])) & 0xFFFFFFFF
