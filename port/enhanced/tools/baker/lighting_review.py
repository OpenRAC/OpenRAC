#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Draft and audit interior lighting from native bake reports.

Usage: lighting_review.py draft BAKE_DIR OUTPUT --region ID [--region ID ...]
       lighting_review.py audit BAKE_DIR [--baker EXECUTABLE]
       lighting_review.py receivers LEVEL_DIR BAKE_DIR OUTPUT [--per-basin N]
       lighting_review.py batch LEVELS_DIR BAKES_DIR OUTPUT --baker EXECUTABLE [--level N ...]
       lighting_review.py compare BASELINE_DIR CANDIDATE_DIR [--authoring FILE] [--baker EXECUTABLE]

BAKE_DIR is a single baked level directory. Keep outputs with local bake data.
"""
import argparse
from collections import defaultdict
import hashlib
import json
import math
from pathlib import Path
import subprocess

from lighting_audit import audit_bake, report_bytes
from lighting_batch import audit_batch
from lighting_receivers import make_receivers


SKY_LIMIT = 0.2  # Match the native interior source planner.


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def read_inference(directory):
    report = json.loads(report_bytes(directory, "interior-inference.json"))
    if report["format"] != 1:
        raise ValueError("unsupported interior inference report")
    return report


def room_suggestions(report, include_labelled=False, near=None):
    """Find interior seed candidates and nearby original transition references."""
    rooms = defaultdict(list)
    for *position, room, sky in report["cells"]:
        if sky <= SKY_LIMIT:
            rooms[room].append(position)

    transitions = {transition["id"]: transition for transition in report["transitions"]}
    endpoints = [
        seed for seed in report["seeds"]
        if seed["cell"] >= 0 and report["cells"][seed["cell"]][4] <= SKY_LIMIT
    ]
    suggestions = []
    for room in report["regions"]:
        points = rooms[room["id"]]
        if not points or (not include_labelled and len(room["labels"]) == 1):
            continue
        centroid = [sum(axis) / len(points) for axis in zip(*points)]
        position = min(points, key=lambda point: (math.dist(point, centroid), point)).copy()
        position[2] += report["height"] * 0.5
        # Prefer nearby endpoints from the room's existing conflicting moods when available.
        references = [seed for seed in endpoints if seed["label"] in room["labels"]] or endpoints
        nearby = []
        for seed in sorted(references, key=lambda item: math.dist(item["target"], position))[:3]:
            transition = transitions[seed["transition"]]
            side = seed["side"]
            nearby.append({
                "distance": round(math.dist(seed["target"], position), 2),
                "transition": seed["transition"],
                "side": side,
                "light": transition["light"][side],
                "ambient": transition["ambient"][side],
            })
        suggestions.append({
            "region": room["id"], "low_sky_cells": len(points), "labels": room["labels"],
            "position": position, "references": nearby,
        })
    if near is not None:
        def distance(room):
            nearest = min(math.dist(point, near) for point in rooms[room["region"]])
            return nearest, room["region"]

        return sorted(suggestions, key=distance)
    return sorted(suggestions, key=lambda room: (-room["low_sky_cells"], room["region"]))


def cell_samples(report, regions):
    """Index cells by world position because barriers can renumber room IDs."""
    labels = {room["id"]: tuple(room["labels"]) for room in report["regions"]}
    bounds = [region["bounds"] for region in regions] if regions is not None else None
    samples = {}
    authored = report.get("authored_cell_labels", {})
    for index, (x, y, z, room, sky) in enumerate(report["cells"]):
        override = authored[index] if authored else None
        effective = labels[room] if override is None else tuple(override)
        body = z + report["height"] * 0.5
        dense = None if bounds is None else any(
            a <= x <= d and b <= y <= e and c <= body <= f
            for a, b, c, d, e, f in bounds)
        samples[x, y, z] = (effective, sky <= SKY_LIMIT, dense)
    return samples


def load_run(directory, baker=None):
    report = read_inference(directory)
    plan = read_json(directory / "seed-plan.json")
    lights = read_json(directory / "interior-lights-report.json")
    if (plan["game_version"], plan["level"]) != (report["game"], report["level"]):
        raise ValueError(f"seed plan and inference report disagree in {directory}")

    modern = plan.get("placement_algorithm", 0) >= 5 or (directory / "placement-islands.json").exists()
    audit = audit_bake(directory, baker) if modern else None
    if audit and (audit["identity"]["game_version"], audit["identity"]["level"]) != (
        report["game"], report["level"]
    ):
        raise ValueError("final registry and inference report disagree")

    return {
        "identity": (report["game"], report["level"], report["source_sha256"]),
        "generation": report.get("generation_sha256"),
        "samples": cell_samples(report, None if modern else plan["regions"]),
        "regions": audit["gi"]["registered_dense_grids"] if audit else len(plan["regions"]),
        "dense_bytes": None if modern else plan["dense_resident_bytes"],
        "audit": audit,
        "emitters": plan["emission"],
        "lights": lights["lights"],
    }


def nearest_lights(lights, position):
    return [
        {"receiver": light["receiver"], "radiance": light["radiance"],
         "distance": round(math.dist(light["receiver"], position), 2)}
        for light in sorted(lights, key=lambda item: math.dist(item["receiver"], position))[:3]
    ]


def compare_runs(before, after, authoring=None):
    if before["identity"] != after["identity"]:
        raise ValueError("compare requires the same game, level and collision/gameplay inputs")
    old, new = before["samples"], after["samples"]
    common = old.keys() & new.keys()

    covered = [point for point in common if new[point][2] and not old[point][2]]
    lost = [point for point in common if old[point][2] and not new[point][2]]
    result = {
        "identity": after["identity"],
        "before_generation": before["generation"],
        "after_generation": after["generation"],
        "matched_cells": len(common),
        "unmatched_cells": {"baseline_only": sorted(old.keys() - new.keys()),
                            "candidate_only": sorted(new.keys() - old.keys())},
        "low_sky_cells_with_one_label": [
            sum(run[point][1] and len(run[point][0]) == 1 for point in common)
            for run in (old, new)
        ],
        "dense_bounds": None if before.get("audit") or after.get("audit") else {
            "regions": [before["regions"], after["regions"]],
            "resident_bytes": [before["dense_bytes"], after["dense_bytes"]],
            "covered": [sum(sample[2] for sample in run.values()) for run in (old, new)],
            "newly_covered": sorted(covered),
            "lost_coverage": sorted(lost),
            "remaining_low_sky_gaps": sorted(point for point, (_, low, dense) in new.items()
                                              if low and not dense),
        },
        "emission": [before["emitters"], after["emitters"]],
        "ceiling_lights": [len(before["lights"]), len(after["lights"])],
    }
    if before.get("audit") or after.get("audit"):
        result["dense_bounds"] = None
        result["placement"] = [before.get("audit"), after.get("audit")]
        result["warnings"] = ["Watershed GI support is unmeasured; no bounds-based coverage verdict is emitted."]
    else:
        result["warnings"] = ["Legacy dense bounds are nominal containment, not usable GI support."]
    if authoring:
        data = read_json(authoring)
        result["authoring_sha256"] = hashlib.sha256(authoring.read_bytes()).hexdigest()
        result["sources"] = [
            {"source": source, "before": nearest_lights(before["lights"], source["position"]),
             "after": nearest_lights(after["lights"], source["position"])}
            for source in data["sources"]
        ]
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    batch = commands.add_parser("batch", help="generate receivers and audit a set of completed levels")
    batch.add_argument("levels", type=Path)
    batch.add_argument("bakes", type=Path)
    batch.add_argument("output", type=Path, help="new report directory; existing directories are preserved")
    batch.add_argument("--baker", type=Path, required=True)
    batch.add_argument("--level", type=int, action="append", help="audit only these level IDs (repeatable)")
    batch.add_argument("--per-basin", type=int, default=32)
    batch.add_argument("--scene-samples", type=int, default=1024, help="static-surface budget for scene strategy")
    receivers = commands.add_parser("receivers", help="sample collision surfaces across watershed basins")
    receivers.add_argument("level", type=Path, help="matching exported level directory")
    receivers.add_argument("bake", type=Path, help="verified baked level directory")
    receivers.add_argument("output", type=Path, help="new receiver JSON; existing files are preserved")
    receivers.add_argument("--per-basin", type=int, default=32, help="receiver budget per basin (default: 32)")
    receivers.add_argument("--scene-samples", type=int, default=1024, help="static-surface budget for scene strategy")
    suggest = commands.add_parser("suggest", help="print candidate seeds and nearby original moods")
    suggest.add_argument("bake", type=Path)
    suggest.add_argument("--near", nargs=3, type=float, metavar=("X", "Y", "Z"),
                         help="include labelled rooms and sort by distance to a picked point")
    draft = commands.add_parser("draft", help="write a source sidecar for explicitly chosen rooms")
    draft.add_argument("bake", type=Path)
    draft.add_argument("output", type=Path)
    draft.add_argument("--region", type=int, action="append", required=True)
    compare = commands.add_parser("compare", help="compare verified level bake reports")
    compare.add_argument("baseline", type=Path)
    compare.add_argument("candidate", type=Path)
    compare.add_argument("--authoring", type=Path)
    compare.add_argument("--baker", type=Path)
    audit = commands.add_parser("audit", help="inspect final registered placement and separate reflection evidence")
    audit.add_argument("bake", type=Path)
    audit.add_argument("--baker", type=Path, help="inspect grid headers, using the native LZ4 reader when needed")
    audit.add_argument("--gi-receivers", type=Path, help="sample explicit positions/normals with the native GI reference")
    audit.add_argument("--output", type=Path, help="write a new UTF-8 JSON report (existing files are preserved)")
    args = parser.parse_args()

    try:
        if args.command == "batch":
            result = audit_batch(args.levels, args.bakes, args.output, args.baker, args.level, args.per_basin,
                                 progress=lambda message: print(message, flush=True), scene_samples=args.scene_samples)
            print(f"Wrote batch audit: {args.output / 'summary.json'}")
            parser.exit(1 if result["statuses"].get("failed") else 0)
        if args.command == "receivers":
            if args.output.exists():
                raise FileExistsError(f"output already exists: {args.output}")
            result = make_receivers(args.level, args.bake, args.per_basin, args.scene_samples)
        elif args.command == "audit":
            result = audit_bake(args.bake, args.baker, args.gi_receivers)
        elif args.command == "compare":
            result = compare_runs(load_run(args.baseline, args.baker),
                                  load_run(args.candidate, args.baker), args.authoring)
        else:
            near = getattr(args, "near", None)
            if near is not None and not all(map(math.isfinite, near)):
                raise ValueError("--near requires finite coordinates")
            suggestions = room_suggestions(
                read_inference(args.bake),
                include_labelled=near is not None or args.command == "draft",
                near=near,
            )
            result = suggestions
            if args.command == "draft":
                by_id = {room["region"]: room for room in suggestions}
                sources = []
                for region in sorted(set(args.region)):
                    room = by_id.get(region)
                    if not room or not room["references"]:
                        raise ValueError(f"region {region} has no suggested seed and original mood")
                    reference = room["references"][0]
                    sources.append({key: reference[key] for key in ("light", "ambient")}
                                   | {"position": room["position"]})
                result = {"version": 1, "barriers": [], "sources": sources}
                with args.output.open("x", encoding="utf-8", newline="\n") as stream:
                    json.dump(result, stream, indent=2)
                    stream.write("\n")
        text = json.dumps(result, indent=2, allow_nan=False)
        if args.command == "receivers" or (args.command == "audit" and args.output is not None):
            with args.output.open("x", encoding="utf-8", newline="\n") as stream:
                stream.write(text + "\n")
            print(f"Wrote lighting {args.command}: {args.output}")
        else:
            print(text)
    except subprocess.CalledProcessError as error:
        parser.exit(1, f"lighting review: native command failed: {error.stderr or error}\n")
    except (OSError, ValueError, KeyError, TypeError) as error:
        parser.exit(1, f"lighting review: {error}\n")


if __name__ == "__main__":
    main()
