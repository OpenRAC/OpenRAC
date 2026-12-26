# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Compare retail copies that still share an implementation after Hostgen's splits."""
from __future__ import annotations

from collections import Counter, defaultdict
import struct

from translator.disc import asm
from translator.catalogue.program import Program
from translator.disc.retail import RAM, Retail


# A short address calculation only. Do not infer a register value across control
# flow, or through an instruction whose effect on the register is unknown.
FORMS = {"addiu", "daddiu", "ori"}
MEMORY = {"lb", "lbu", "lh", "lhu", "lw", "lwu", "ld", "lq", "lwc1", "lqc2",
          "sb", "sh", "sw", "sd", "sq", "swc1", "sqc2"}
WRITES_RT = FORMS | {"lui", "andi", "xori", "slti", "sltiu",
                     "lb", "lbu", "lh", "lhu", "lw", "lwu", "ld", "lq"}
WRITES_RD = {"addu", "daddu", "subu", "dsubu", "or", "xor", "and", "sll", "srl", "sra"}
STORES = {"sb", "sh", "sw", "sd", "sq", "swc1", "sqc2"}
LOOKBACK = 6


def _body(parts, base, size):
    if size <= 0 or (size | base) & 3:
        return None
    part = next((p for p in parts if p.holds(base, size)), None)
    if part is None:
        return None
    # The catalogue can end on jr ra, leaving its delay slot outside the size.
    if part.word(base + size - 4) == 0x03E00008:
        size += 4
        if not part.holds(base, size):
            return None
    return struct.unpack_from(f"<{size // 4}I", part.data, base - part.base)


def _upper(body, i, reg):
    for j in range(i - 1, max(-1, i - LOOKBACK - 1), -1):
        ins = asm.decode(body[j], j * 4)
        if ins.op == "lui" and ins.rt == reg:
            # A likely branch annuls its delay slot on the fall-through path.
            # In RAC1's predict_throw_landing this would invent a resident address.
            if j:
                prev = asm.decode(body[j - 1], (j - 1) * 4)
                if prev.likely or prev.op in ("j", "jal", "jr", "jalr"):
                    return None
            return j
        # A return transfers control after its delay slot, so an address
        # calculation can start just before jr and finish in that slot.
        if ins.op == "jr" and j == i - 1:
            continue
        if ins.op == "nop" or ins.op in STORES:
            continue
        if ins.op in WRITES_RT and ins.rt != reg:
            continue
        if ins.op in WRITES_RD and ins.rd != reg:
            continue
        return None
    return None


def _operand(body, i, gp):
    ins = asm.decode(body[i], i * 4)
    if ins.op not in FORMS | MEMORY:
        return None
    if not ins.rs:
        return ins.imm & 0xFFFFFFFF
    if ins.rs == 28 and gp is not None and ins.op != "ori":
        return (gp + ins.imm) & 0xFFFFFFFF
    j = _upper(body, i, ins.rs)
    if j is None:
        return None
    return ((body[j] << 16) + ins.imm) & 0xFFFFFFFF


def _describe(word):
    ins = asm.decode(word, 0)
    if ins.op == "nop":
        return "nop"
    if word >> 26 in (0, 0x1C):
        return f"{ins.op} rd={ins.rd} rs={ins.rs} rt={ins.rt} sa={ins.sa}"
    return f"{ins.op} rs={ins.rs} rt={ins.rt} imm={ins.imm}"


def _group(places, values):
    groups = defaultdict(list)
    for (level, address), value in zip(places, values, strict=True):
        groups[value].append(f"{level:02d}:{address:08X}")
    return dict(sorted(groups.items()))


def _calls(program, code, owners, hooks, name, places, words, i, size):
    # Compare the identities at the destinations. The same address may name
    # different routines in two programs, or one routine may move between them.
    targets = [((w & 0x03FFFFFF) << 2) for w in words]
    if all(0 <= target - address < size for (_, address), target in zip(places, targets)):
        offsets = [target - address for (_, address), target in zip(places, targets)]
        if len(set(offsets)) == 1:
            return None
        return "internal_jump", [f"+0x{x:X}" for x in offsets]
    names = [owners.get((lv if a >= code.low else -1, a)) for (lv, _), a in zip(places, targets)]
    if None in names:
        return ("unknown_target", []) if len(set(targets)) > 1 else None
    if len(set(names)) == 1:
        return None
    # A table row is evidence that this pair was considered, not a proof of which
    # copy runs. In particular a caller may have the same address in two levels.
    seen = {}
    for (_, address), target in zip(places, names):
        if seen.setdefault(address, target) != target:
            return "same_caller_address", names
    calls = getattr(program, "call_copy_callees", {}).get(name, ())
    if calls:
        listed = {callee for callee, sites in calls if sites is None or i in sites}
        # One address can have both an executable and a level spelling.
        table = getattr(program, "call_copies", {})
        unrestricted = all(sites is None for _, sites in calls)
        if all(target in listed or (unrestricted and (name, lv, addr) in table)
               for (lv, _), addr, target in zip(places, targets, names)):
            return "listed_call", []
    if hooks and words[0] >> 26 == 3:
        for lv, address in program.code_places(name):
            if lv == -1 and code.word(-1, address + i * 4) in hooks:
                return "level_hook", []
    return ("direct_call" if words[0] >> 26 == 3 else "direct_jump"), names


def scan(program: Program, code: Retail, gp: int | None) -> dict:
    """Read each level's own code and group differences by function and byte offset.

    No changes to names, signatures, the tables or the instructions. In particular
    a different literal is evidence for review, not a replacement for a C value.
    """
    parts = {lv: code.code_parts(lv) for lv in code.levels}
    owners = dict(program.by_place)
    bounds = {}
    for name, locations in program.places.items():
        size = program.sizes.get(name)
        for place in locations:
            # Respect the registered function. Without one, conflicting names
            # at the same address do not identify a unique target.
            if place not in program.by_place and owners.setdefault(place, name) != name:
                owners[place] = None
            if size:
                bounds[place] = min(bounds.get(place, size), size)
    hooks = {(3 << 26) | (a >> 2) for sym in getattr(program, "level_hooks", ())
             for lv, a in program.code_places(sym) if lv == -1}
    groups = {"host": program.host, "wrap": program.wrap, "hook": program.hook,
              "split": program.split_parent, "level_hook": getattr(program, "level_hooks", ()),
              "call_table": getattr(program, "call_copy_callees", {})}
    counts = Counter()
    findings = []
    for name, locations in sorted(program.places.items()):
        places = sorted(set(p for p in locations if p[0] >= 0))
        if len(places) < 2:
            continue
        # more_places can point into a shorter catalogue entry. Compare the
        # common extent only: the following function is not part of the copy.
        size = program.sizes.get(name, 0)
        common = min(bounds.get(p, size) for p in places)
        if common < size:
            counts["shortened_families"] += 1
            size = common
        bodies = [_body(parts.get(lv, ()), address, size) for lv, address in places]
        if None in bodies or len({len(b) for b in bodies}) != 1:
            counts["incomplete_families"] += 1
            continue
        counts["families"] += 1
        counts["copies"] += len(places)
        sites = []
        last_high = -LOOKBACK - 1
        for i, words in enumerate(zip(*bodies)):
            first = words[0]
            different = words.count(first) != len(words)
            if first >> 26 in (2, 3) and all(w >> 26 == first >> 26 for w in words):
                call = _calls(program, code, owners, hooks, name, places, words, i, size)
                if call is None:
                    continue
                kind, values = call
                if not values:
                    counts[kind] += 1
                    continue
            elif different and (first >> 26 in (0, 0x1C) or any(w >> 16 != first >> 16 for w in words)):
                kind = "return_delay" if i and all(b[i - 1] == 0x03E00008 for b in bodies) else "instruction"
                values = [_describe(w) for w in words]
            elif different and first >> 26 == 15:
                if not i or any(b[i - 1] != 0x03E00008 for b in bodies):
                    last_high = i
                    continue
                kind = "return_delay"
                values = [_describe(w) for w in words]
            elif different or i - last_high <= LOOKBACK:
                ins = asm.decode(first, 4 * i)
                if ins.op in FORMS | MEMORY:
                    # Only combine low halves that use the same opcode and
                    # registers. A preceding high half can differ on its own.
                    values = [_operand(b, i, gp) for b in bodies]
                    if None in values:
                        if different:
                            counts["unresolved_operands"] += 1
                        continue
                    if len(set(values)) == 1:
                        continue
                    if all(code.low <= v < RAM[1] for v in values):
                        counts["overlay_operands"] += 1
                        continue
                    if all(RAM[0] <= v < code.low for v in values):
                        kind = "resident"
                    elif all(v < RAM[0] or v >= RAM[1] for v in values):
                        kind = "literal"
                    else:
                        kind = "mixed_address"
                    values = [f"0x{v:08X}" for v in values]
                elif different:
                    kind = "branch" if ins.is_branch else "immediate"
                    values = [f"0x{word & 0xFFFF:04X}" for word in words]
                else:
                    continue
            else:
                continue
            counts[kind] += 1
            sites.append({"offset": 4 * i, "kind": kind, "op": asm.decode(first, i * 4).op,
                          "variants": _group(places, values)})
        if sites:
            tags = [label for label, members in groups.items() if name in members]
            findings.append({"function": name, "tags": tags, "sites": sites})
    return {"counts": dict(sorted(counts.items())), "findings": findings}


def _examples(site):
    """Show the actual pair that shares a caller address, not two unrelated levels."""
    groups = site["variants"]
    if site["kind"] == "same_caller_address":
        seen = {}
        for target, places in groups.items():
            for place in places:
                address = place.split(":")[1]
                if address in seen:
                    return f"{seen[address]}, {place} -> {target}"
                seen[address] = f"{place} -> {target}"
    return ", ".join(f"{places[0]} -> {value}" for value, places in list(groups.items())[:2])


def markdown(report):
    """Keep the complete per-place evidence in report.json."""
    counts = report["counts"]
    lines = ["## Differences between level copies", "",
             f"Compared {counts.get('copies', 0)} copies in {counts.get('families', 0)} families. "
             f"Incomplete families skipped: {counts.get('incomplete_families', 0)}. "
             f"Families compared up to the shorter size: {counts.get('shortened_families', 0)}.",
             f"Additional direct calls and jumps in the JSON report: "
             f"{counts.get('direct_call', 0) + counts.get('direct_jump', 0)}. "
             f"Unresolved operands: {counts.get('unresolved_operands', 0)}. "
             f"Unknown targets: {counts.get('unknown_target', 0)}.",
             "Differences may be intentional. See level_variants in report.json for each finding.", ""]
    rows = []
    for item in report["findings"]:
        for site in item["sites"]:
            if site["kind"] not in ("direct_call", "direct_jump"):
                rows.append(f"| {item['function']} | 0x{site['offset']:X} | {site['kind']} "
                            f"| {len(site['variants'])} | {_examples(site)} |")
    if rows:
        lines.extend(["| Function | Byte offset | Difference | Variants | Examples (level:caller -> value) |",
                      "|---|---:|---|---:|---|", *rows, ""])
    return lines
