#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Lists the stubs translated code calls, from a build's gen/report.json (report-only stub guard).

A stub is a function hostgen gives an empty body (gen/stubs.c): one it could not translate from
its assembly ("assembly_unsupported"), one whose C it could not lower ("stubbed"), or one with
neither C nor assembly ("without_c_or_assembly"). A call to one does nothing but log
openrac_guest_reach. upstream's hostgen stub_guard (rac3's checks/stub_allow.tsv) fails the build
on a new one; this is the same rule run on report.json after the build, as a WARNING only:

    python port/tools/hostgen/stub_report.py --report port/build/release/games/rac4-ntsc/gen/report.json \\
        --allow port/game/rac4-ntsc/checks/stub_allow.tsv [--write-allow]

It prints every called stub with its callers and reason, marks the ones the allow table
(stub<TAB>reason) does not list as NEW and the table's rows nothing calls any more as GONE, and
exits 0 whatever it finds (--strict: exit 1 on NEW, for a later guard). --write-allow writes the
table from today's list, keeping the reasons of the rows it already has.
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path


def called_stubs(report: dict) -> dict[str, tuple[list[str], str]]:
    """stub -> (its callers, why hostgen stubs it)."""
    s = report.get("summary", report)
    unsupported = s.get("assembly_unsupported", {})
    stubbed = s.get("stubbed", {})
    stubs = set(unsupported) | set(stubbed) | set(s.get("without_c_or_assembly", []))
    out: dict[str, set[str]] = {}
    for caller, callees in s.get("call_graph", {}).items():
        for callee in callees:
            if callee in stubs and callee != caller:
                out.setdefault(callee, set()).add(caller)
    return {k: (sorted(v), unsupported.get(k) or stubbed.get(k) or "no C and no assembly")
            for k, v in out.items()}


def read_allow(path: Path) -> dict[str, str]:
    rows: dict[str, str] = {}
    if path is None or not path.is_file():
        return rows
    for line in path.read_text(encoding="utf-8").splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        name, _, reason = line.partition("\t")
        rows[name.strip()] = reason.strip()
    return rows


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--report", type=Path, required=True)
    ap.add_argument("--allow", type=Path)
    ap.add_argument("--write-allow", action="store_true")
    ap.add_argument("--strict", action="store_true", help="exit 1 when a called stub is not in --allow")
    ap.add_argument("--quiet", action="store_true", help="print only NEW and GONE")
    a = ap.parse_args(argv)
    if not a.report.is_file():
        print(f"stub_report: no {a.report}; build first", file=sys.stderr)
        return 77
    found = called_stubs(json.loads(a.report.read_text(encoding="utf-8")))
    allow = read_allow(a.allow)
    new = sorted(k for k in found if k not in allow)
    gone = sorted(k for k in allow if k not in found)
    for name, (callers, why) in sorted(found.items(), key=lambda kv: (-len(kv[1][0]), kv[0])):
        tag = "NEW " if a.allow and name in new else ""
        if a.quiet and not tag:
            continue
        print(f"{tag}{name}\t{len(callers)}\t{why}\t{', '.join(callers[:4])}{' ...' if len(callers) > 4 else ''}")
    for name in gone:
        print(f"GONE {name}\tno translated code calls it any more: remove its row")
    print(f"stub_report: {len(found)} called stubs, {sum(len(c) for c, _ in found.values())} callers"
          + (f", {len(new)} not in {a.allow.name}, {len(gone)} rows unused" if a.allow else ""), file=sys.stderr)
    if a.write_allow and a.allow:
        lines = ["# Stubs (empty bodies in gen/stubs.c) that translated code calls, and why that is accepted for now.",
                 "# stub<TAB>reason. Checked by port/tools/hostgen/stub_report.py (warn only; see work notes STUBS_CALLED.md)."]
        lines += [f"{k}\t{allow.get(k) or found[k][1]}" for k in sorted(found)]
        a.allow.parent.mkdir(parents=True, exist_ok=True)
        a.allow.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return 1 if a.strict and new else 0


if __name__ == "__main__":
    sys.exit(main())
