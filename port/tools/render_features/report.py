#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
Reports which render features the port does not draw yet, per game and level.

  report.py LEVELS...           report on the extracted levels (folders with a manifest.json)
  report.py --check LEVELS...   and exit 1 when a level uses a feature features.tsv does not list

The extractor counts the features each level's data uses (manifest "stats", "render_features";
extractor/render_features.py). features.tsv says how far the port draws each one. Features a game
proc or a GS rule makes (no per-level count) are listed for every game they belong to. Exits 2
when features.tsv is wrong or a folder is not an extracted level.
"""
import argparse
import json
import sys
from dataclasses import dataclass
from pathlib import Path

HERE = Path(__file__).resolve().parent
SOURCES = {"data", "proc", "gs"}
STATUSES = {"drawn", "partial", "missing", "off", "unknown"}
# Statuses the report lists: everything the port does not draw as the PS2 does, or has not checked.
OPEN = ("missing", "partial", "unknown")


@dataclass(frozen=True)
class Feature:
    """One row of features.tsv."""
    game: str
    feature: str
    source: str
    status: str
    where: str


def read_table(path: Path) -> list[Feature]:
    """The rows of features.tsv; ValueError names the first wrong one."""
    rows = []
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        fields = line.split("\t")
        if len(fields) != 5:
            raise ValueError(f"{path.name}:{number}: expected 5 tab-separated fields")
        row = Feature(*fields)
        if row.source not in SOURCES or row.status not in STATUSES:
            raise ValueError(f"{path.name}:{number}: unknown source or status")
        rows.append(row)
    return rows


def lookup(table: list[Feature], game: str, feature: str) -> Feature | None:
    """The row of `feature` for `game`, or its row for every game ("all")."""
    for wanted in (game, "all"):
        for row in table:
            if row.game == wanted and row.feature == feature:
                return row
    return None


def level_counts(levels: list[Path]) -> dict[str, dict[str, list[int]]]:
    """Game -> feature -> the levels whose data uses it. A level without counts adds nothing."""
    used: dict[str, dict[str, list[int]]] = {}
    for folder in levels:
        if not (folder / "manifest.json").is_file():
            raise ValueError(f"{folder}: no manifest.json (not an extracted level folder)")
        manifest = json.loads((folder / "manifest.json").read_text(encoding="utf-8"))
        counts = manifest.get("stats", {}).get("render_features", {})
        for feature in counts:
            used.setdefault(manifest["game"], {}).setdefault(feature, []).append(manifest["level"])
    return used


def report(table: list[Feature], levels: list[Path]) -> tuple[list[str], list[str]]:
    """The report's lines, and the features levels use that the table does not list."""
    used = level_counts(levels)
    games = sorted(set(used) | {row.game for row in table if row.game != "all"})
    lines, unlisted = [], []
    for game in games:
        open_rows = []
        for feature, numbers in sorted(used.get(game, {}).items()):
            row = lookup(table, game, feature)
            if row is None:
                unlisted.append(f"{game} {feature}")
            elif row.status in OPEN:
                levels_text = ", ".join(str(n) for n in sorted(set(numbers)))
                open_rows.append(f"  {feature}: {row.status} (levels {levels_text}; {row.where})")
        for row in table:
            # Proc and GS features have no per-level count: they belong to the game, or to all.
            if row.source != "data" and row.game in (game, "all") and row.status in OPEN:
                open_rows.append(f"  {row.feature}: {row.status} ({row.where})")
        lines.append(f"{game}: {len(open_rows)} features not drawn as the PS2 does, or not checked")
        lines.extend(open_rows)
    return lines, unlisted


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
    parser.add_argument("levels", nargs="*", type=Path, help="extracted level folders")
    parser.add_argument("--check", action="store_true", help="fail on a feature not in the table")
    parser.add_argument("--table", type=Path, default=HERE / "features.tsv")
    args = parser.parse_args(argv)
    try:
        table = read_table(args.table)
        lines, unlisted = report(table, args.levels)
    except ValueError as error:
        print(f"render_features: {error}", file=sys.stderr)
        return 2
    print("\n".join(lines))
    for entry in unlisted:
        print(f"render_features: {entry}: not in features.tsv", file=sys.stderr)
    return 1 if args.check and unlisted else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
