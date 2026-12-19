# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Read-only summaries of completed native lighting bakes, without inferring GI support."""
from pathlib import Path
import gzip
import json
import math
import re
import subprocess

from seed_regions import coarse_header


def document(directory, name):
    value = json.loads((directory / name).read_text(encoding="utf-8-sig"))
    return _object(value, name)


def _object(value, name):
    """Validate the object shape shared by plain and compressed reports."""
    if not isinstance(value, dict):
        raise ValueError(f"expected an object in {name}")
    return value


def report_path(directory, name):
    """Use a compressed report when present, retaining support for plain reports."""
    compressed = directory / (name + ".gz")
    return compressed if compressed.is_file() else directory / name


def report_bytes(directory, name):
    """Read the original report bytes regardless of their storage format."""
    path = report_path(directory, name)
    with (gzip.open(path, "rb") if path.suffix == ".gz" else path.open("rb")) as stream:
        return stream.read()


def optional_report(directory, name, version_key="version", versions=(1,)):
    if not report_path(directory, name).exists():
        return None
    value = _object(json.loads(report_bytes(directory, name)), name)
    if value.get(version_key) not in versions:
        raise ValueError(f"unsupported {name} version")
    return value


def asset(directory, name, pattern):
    if not isinstance(name, str) or not re.fullmatch(pattern, name):
        raise ValueError(f"invalid registered asset name: {name!r}")
    path = directory / name
    if path.resolve().parent != directory.resolve() or not path.is_file() or not path.stat().st_size:
        raise ValueError(f"missing, empty or external registered asset: {name}")
    return path


def scene_uses_sparse_baseline(stamp):
    """The scene uses sparse GI globally and can still have local dense hints."""
    return bool(stamp and stamp.get("profile", {}).get("strategy") == "scene"
                and stamp.get("regions", {}).get("enabled") is False)


def audit_bake(directory, baker=None, gi_receivers=None):
    """Trust only the published registry; optional native-assisted headers are not payload checks."""
    directory = Path(directory)
    result = document(directory, "bake-result.json")
    if result.get("version") != 1 or result.get("verified") is not True:
        raise ValueError("audit requires a verified version 1 bake-result.json")
    brick_lookup = result.get("brick_lookup")
    if brick_lookup is not None:
        asset(directory, brick_lookup, r"probe-bricks(?:-standalone)?\.orpb")
        if gi_receivers is not None:
            raise ValueError("GI audit cannot sample the packaged brick lookup; use the full authoring bake for a regional GI audit")
    names = result.get("regions")
    if (not isinstance(names, list) or not all(isinstance(name, str) for name in names)
            or len(set(names)) != len(names)):
        raise ValueError("invalid or duplicate registered dense regions")
    registry = document(directory, "sparse.orpg.regions.json")
    if registry.get("regions") != names:
        raise ValueError("final region registry disagrees with bake-result.json")
    sparse = asset(directory, result["sparse"], r"sparse\.orpg")
    paths = [sparse, *(asset(directory, name, r"region-[0-9]+\.orpg") for name in names)]
    environment = result.get("environment")
    if environment is not None:
        asset(directory, environment, r"environment\.orpe")
    if environment and result.get("environment_unavailable"):
        raise ValueError("contradictory reflection availability in bake-result.json")

    stamp = document(directory, "openrac-bake.json") if (directory/"openrac-bake.json").exists() else None
    scene_mode = scene_uses_sparse_baseline(stamp)
    expected_support = "sparse" if scene_mode else "dense"
    warnings = []
    if brick_lookup is not None:
        expected_support = "bricks"
        warnings.append("Registered probe grids describe the fallback; this audit cannot sample the packaged brick lookup.")
    islands = optional_report(directory, "placement-islands.json")
    watershed = optional_report(directory, "spatial-watershed.json", versions=(3,))
    if islands is not None and islands.get("method") != "layered_watershed":
        raise ValueError("unsupported placement-islands method")
    if watershed is not None and (watershed.get("experimental") is not False
                                  or watershed.get("placement_source") != "layered_watershed"):
        raise ValueError("watershed audit requires production placement, not an experimental preview")
    if scene_mode:
        warnings.append("The scene expects sparse GI globally; floor watershed basin coverage is not applicable.")
    elif islands is None or watershed is None:
        warnings.append("Production watershed evidence is incomplete; basin coverage is unavailable.")

    structure = None
    if (report_name := result.get("structure_placement")) is not None:
        path = asset(directory, report_name, r"structure-placement\.json")
        report = document(directory, path.name)
        if report.get("version") != 1 or report.get("method") != "spatial_watershed":
            raise ValueError("unsupported structure placement report")
        baked_grids = report["baked_grids"]
        registered = {grid["asset"] for grid in baked_grids}
        if len(registered) != len(baked_grids) or not registered.issubset(names):
            raise ValueError("structure placement grids disagree with the final region registry")
        structure = {"report": path.name, "baked_grids": baked_grids, "coverage": report["coverage"]}
        warnings.append("Structure receiver coverage is measured during baking and reported separately from native GI sampling.")
    elif scene_mode and names:
        warnings.append("Local dense grids are registered; structure receiver coverage evidence is unavailable.")

    grids = []
    for path in paths:
        grid = {"name": path.name, "stored_bytes": path.stat().st_size}
        if islands is not None:
            owners = islands.get("volumes", {}).get(path.name)
            grid["basins"] = owners if isinstance(owners, list) else ([] if owners is None else [owners])
        if baker is not None:
            header = coarse_header(path, Path(baker))
            if (header["game_version"], header["level"]) != (result["game_version"], result["level"]):
                raise ValueError(f"registered grid identity disagrees: {path.name}")
            if (header["probe_format_version"], header["bake_version"]) != (
                result["probe_format_version"], result["bake_version"]
            ):
                raise ValueError(f"registered grid format disagrees: {path.name}")
            if (not all(n > 0 for n in header["dimensions"])
                    or not all(n > 0 for n in header["spacing"])
                    or not all(math.isfinite(n) for key in ("origin", "spacing", "orientation", "pitch", "roll")
                               for n in header[key])):
                raise ValueError(f"invalid registered grid dimensions or spacing: {path.name}")
            grid["header"] = header
        grids.append(grid)

    reflections = {"registered": environment is not None,
                   "unavailable": result.get("environment_unavailable", False),
                   "receivers": None, "surfaces": None}
    placement = optional_report(directory, "environment-placement-report.json", versions=(2,))
    if placement is not None and environment is not None:
        reflections["receivers"] = {
            "placement_source": placement.get("placement_source"),
            "validation_samples": placement.get("validation_samples"),
            **{key: len(placement[key]) if key in placement else None
               for key in ("uncovered", "uncovered_owners", "placement_conflicts", "tolerated_misses")},
        }
        surfaces = placement.get("surface_coverage")
        if surfaces is not None:
            if surfaces.get("version") != 3:
                raise ValueError("unsupported reflection surface coverage version")
            reflections["surfaces"] = {key: surfaces.get(key) for key in (
                "version", "read_only", "relevant_area", "covered_area", "weak_area",
                "uncovered_area", "sample_count", "budget_limited")}
    else:
        warnings.append("Reflection receiver and surface evidence is unavailable.")

    support = None
    if gi_receivers is not None:
        if baker is None:
            raise ValueError("native GI sampling requires --baker")
        completed = subprocess.run([str(Path(baker).resolve()), "--audit-gi", str(directory.resolve()),
                                    "--receivers", str(Path(gi_receivers).resolve())],
                                   capture_output=True, text=True, check=True)
        support = json.loads(completed.stdout)
        if (support.get("version"), support.get("game_version"), support.get("level")) != (
            1, result["game_version"], result["level"]
        ) or str(support.get("scene_hash")) != str(result["scene_hash"]):
            raise ValueError("native GI support report identity disagrees")
        warnings.append("GI support applies only to the supplied receivers and five reference views; camera culling is not simulated.")
    else:
        warnings.append("GI support is unmeasured: registration and grid headers do not establish usable lighting.")
    warnings.append("Reflection receiver coverage and surface coverage are separate measurements.")
    return {
        "version": 1,
        "identity": {key: result[key] for key in ("game_version", "level", "scene_hash")},
        "verification": {"baker_marked_verified": True, "registered_files_present": True,
                         "grid_headers_inspected": baker is not None, "payloads_reverified": False},
        "gi": {"registered_dense_grids": len(names), "grids": grids, "usable_support": support,
               "structure_placement": structure,
               "expected_support": expected_support},
        "watershed": None if watershed is None else {
            "basins": len(watershed["basins"]), "portals": len(watershed["portals"]),
            "placement_source": watershed.get("placement_source"),
            "representation": watershed.get("representation"),
            "rejected_spans": watershed.get("rejected_spans"),
            "ownership_samples": None if islands is None else len(islands["samples"]),
        },
        "reflections": reflections,
        "warnings": warnings,
    }
