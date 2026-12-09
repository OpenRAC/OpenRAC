# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Sequential, read-only lighting audits with durable per-level results."""
from collections import Counter
import hashlib
import json
from pathlib import Path
import re
import subprocess

from lighting_audit import audit_bake, document
from lighting_receivers import make_receivers


def write_json(path, value):
    with path.open("x", encoding="utf-8", newline="\n") as stream:
        json.dump(value, stream, indent=2, allow_nan=False)
        stream.write("\n")


def discover(levels, bakes, selected):
    if selected:
        if any(type(n) is not int or not 0 <= n <= 255 for n in selected):
            raise ValueError("--level must be between 0 and 255")
        return [f"level_{n:02}" for n in sorted(set(selected))]
    names = {p.name for root in (levels, bakes) for p in root.iterdir()
             if p.is_dir() and re.fullmatch(r"level_[0-9]{2,3}", p.name)}
    batch = bakes / "bake-all-result.json"
    if batch.exists():
        report = document(bakes, batch.name)
        if report.get("version") != 1 or not isinstance(report.get("levels"), list):
            raise ValueError("unsupported bake-all-result.json")
        for entry in report["levels"]:
            name = entry["level"]
            if not isinstance(name, str) or not re.fullmatch(r"level_[0-9]{2,3}", name):
                raise ValueError("invalid batch level name")
            names.add(name)
    if not names:
        raise ValueError("no exported or baked levels found")
    return sorted(names, key=lambda name: (int(name[6:]), name))


def audit_level(level, bake, output, baker, per_basin, scene_samples=1024):
    manifest = document(level, "manifest.json")
    result = document(bake, "bake-result.json")
    if manifest["level"] != int(level.name[6:]):
        raise ValueError("exported level identity disagrees with directory")
    if result.get("version") != 1 or result.get("verified") is not True:
        raise ValueError("batch audit requires a verified bake")
    if result.get("empty") is True:
        stamp = document(bake, "openrac-bake.json")
        if (manifest.get("stats", {}).get("triangles") != 0 or stamp.get("modded")
                or stamp.get("manifest_sha256") != hashlib.sha256((level/"manifest.json").read_bytes()).hexdigest()):
            raise ValueError("empty bake does not match a zero-geometry export")
        return dict(status="empty", reason="Verified zero-geometry scene; GI support is not applicable.")
    request = make_receivers(level, bake, per_basin, scene_samples)
    output.mkdir()
    receiver_path = output / "receivers.json"
    write_json(receiver_path, request)
    audit = audit_bake(bake, baker, receiver_path)
    write_json(output / "audit.json", audit)
    support = audit["gi"]["usable_support"]
    if len(support["samples"]) != len(request["receivers"]):
        raise ValueError("native GI audit returned an unexpected sample count")
    expected = audit["gi"].get("expected_support", "dense")
    review_kinds = ("missing",) if expected == "sparse" else ("missing", "sparse")
    issues = []
    for index, (receiver, sample) in enumerate(zip(request["receivers"], support["samples"], strict=True)):
        if sample["index"] != index:
            raise ValueError("native GI audit returned inconsistent receiver indices")
        if any(v["support"] in review_kinds for v in sample["views"]):
            issues.append(dict(receiver_index=index, **receiver, views=sample["views"]))
    findings = dict(identity=audit["identity"], issues=issues,
                    expected_gi_support=expected,
                    unvisited_basins=request["selection"]["unvisited_basins"],
                    reflections=audit["reflections"], warnings=audit["warnings"])
    if (structure := audit["gi"].get("structure_placement")) is not None:
        findings["structure_coverage"] = structure["coverage"]
    write_json(output / "findings.json", findings)
    return dict(status="audited", identity=audit["identity"], receivers=len(request["receivers"]),
                expected_gi_support=expected, sampling_method=request["selection"].get("method"),
                sampling_limitations=request["selection"].get("limitation"),
                total_basins=request["selection"]["total_basins"],
                sampled_basins=request["selection"]["basins_with_receivers"],
                unvisited_basins=findings["unvisited_basins"],
                gi_counts=support["counts"], gi_review_receivers=len(issues),
                reflections=audit["reflections"], report=f"{output.name}/audit.json",
                findings=f"{output.name}/findings.json")


def audit_batch(levels, bakes, output, baker, selected=None, per_basin=32, progress=print, scene_samples=1024):
    """Keep going after level failures; exclusively own a new report directory."""
    levels, bakes, output, baker = (Path(p).resolve() for p in (levels, bakes, output, baker))
    if not levels.is_dir() or not bakes.is_dir() or not baker.is_file():
        raise ValueError("batch audit requires existing export/bake directories and a native baker")
    if type(per_basin) is not int or not 1 <= per_basin <= 16384:
        raise ValueError("--per-basin must be between 1 and 16384")
    if type(scene_samples) is not int or not 2 <= scene_samples <= 16384 or scene_samples % 2:
        raise ValueError("--scene-samples must be an even number from 2 through 16384")
    names = discover(levels, bakes, selected)
    if any(output == root or output.is_relative_to(root) or root.is_relative_to(output)
           for root in (levels, bakes)):
        raise ValueError("batch output must be separate from export and bake directories")
    output.mkdir()  # Refuse all existing directories, even empty ones.
    summary = dict(version=1, complete=False, exports=str(levels), bakes=str(bakes), baker=str(baker),
                   baker_sha256=hashlib.sha256(baker.read_bytes()).hexdigest(), per_basin=per_basin,
                   scene_samples=scene_samples,
                   levels=[dict(level=name, status="pending") for name in names],
                   limitations=["Audited means measurement completed, not visual approval.",
                                "Surface proxies and five reference views are bounded GI evidence.",
                                "Reflection coverage is reported separately; source/cache freshness is not revalidated."])

    def checkpoint():
        summary["statuses"] = dict(Counter(row["status"] for row in summary["levels"]))
        counts = Counter()
        grouped = {}
        for row in summary["levels"]:
            counts.update(row.get("gi_counts", {}))
            if "gi_counts" in row:
                grouped.setdefault(row.get("expected_gi_support", "unknown"), Counter()).update(row["gi_counts"])
        summary["gi_counts"] = dict(counts)
        summary["gi_counts_by_expected_support"] = {kind: dict(values) for kind, values in grouped.items()}
        temporary = output / "summary.pending.json"
        write_json(temporary, summary)
        temporary.replace(output / "summary.json")

    checkpoint()
    for row in summary["levels"]:
        name = row["level"]
        progress(f"Auditing {name}")
        try:
            row.update(audit_level(levels/name, bakes/name, output/name, baker, per_basin, scene_samples))
        except (OSError, ValueError, KeyError, TypeError, IndexError, subprocess.CalledProcessError) as error:
            detail = error.stderr if isinstance(error, subprocess.CalledProcessError) else str(error)
            row.update(status="failed", error=str(detail or error)[-4000:])
        checkpoint()
        progress(f"{name}: {row['status']}")
    summary["complete"] = True
    checkpoint()
    return summary
