# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Bounded static-surface diagnostics for scene-wide GI without walkable floor basins."""
import hashlib
import heapq
import math
from pathlib import Path

from lighting_audit import document
from moby_seeds import Ground


def triangle_geometry(a, b, c):
    """Return the winding normal and area of a nondegenerate triangle."""
    u, v = ([p[k] - a[k] for k in range(3)] for p in (b, c))
    n = [u[1]*v[2] - u[2]*v[1], u[2]*v[0] - u[0]*v[2], u[0]*v[1] - u[1]*v[0]]
    length = math.sqrt(sum(q*q for q in n))
    if not length > 1e-6:
        return None
    return [q/length for q in n], length*.5


def static_surfaces(level, manifest, hashes):
    """Terrain and transformed tie instances; retain hashes of every geometry input."""
    level = Path(level).resolve()
    cache = {}

    def mesh(name):
        path = (level/name).resolve()
        if not path.is_relative_to(level) or path.suffix != ".glb":
            raise ValueError("scene receiver mesh must be a GLB inside the export")
        if name not in cache:
            hashes[name] = hashlib.sha256(path.read_bytes()).hexdigest()
            cache[name] = Ground.read_triangles(path)
        return cache[name]

    for index, triangle in enumerate(mesh(manifest["terrain"])):
        yield dict(source="terrain", triangle=index), triangle
    placements = document(level, "placements.json")
    hashes["placements.json"] = hashlib.sha256((level/"placements.json").read_bytes()).hexdigest()
    for instance, placement in enumerate(placements.get("ties", [])):
        name = manifest["classes"]["tie"][str(placement["class"])]["mesh"]
        matrix = placement["matrix"]
        if len(matrix) != 16 or not all(math.isfinite(x) for x in matrix):
            raise ValueError("invalid static tie transform")
        for index, triangle in enumerate(mesh(name)):
            transformed = [[sum(matrix[4*k+a]*p[k] for k in range(3))+matrix[12+a]
                            for a in range(3)] for p in triangle]
            yield dict(source="tie", instance=instance, mesh=name, triangle=index), transformed


def select_scene_receivers(surfaces, budget=1024):
    """Fixed-hash weighted reservoir, proportional to triangle area, with both face normals."""
    if type(budget) is not int or not 2 <= budget <= 16384 or budget % 2:
        raise ValueError("--scene-samples must be an even number from 2 through 16384")
    chosen = []
    total = 0
    area = 0.0
    for index, (provenance, triangle) in enumerate(surfaces):
        if not all(math.isfinite(x) for p in triangle for x in p):
            raise ValueError("nonfinite scene surface")
        geometry = triangle_geometry(*triangle)
        if geometry is None:
            continue
        normal, triangle_area = geometry
        total += 1
        area += triangle_area
        unit = (int.from_bytes(hashlib.sha256(str(index).encode("ascii")).digest()[:8], "little")+.5)/2**64
        score = -math.log(max(unit, 1e-20))/triangle_area
        receiver = dict(provenance, position=[sum(axis)/3 for axis in zip(*triangle)], normal=normal)
        item = (-score, index, receiver)
        if len(chosen) < budget//2:
            heapq.heappush(chosen, item)
        elif item[:2] > chosen[0][:2]:
            heapq.heapreplace(chosen, item)
    if not chosen:
        raise ValueError("no static scene surfaces found; GI support remains unmeasured")
    receivers = []
    for _, _, receiver in sorted(chosen, key=lambda item: item[1]):
        receivers.append(dict(receiver, side="winding"))
        receivers.append(dict(receiver, normal=[-q for q in receiver["normal"]], side="opposite"))
    selection = dict(method="scene_static_surface_area_sample", expected_support="sparse",
                     algorithm=1, maximum_receivers=budget, candidate_triangles=total,
                     candidate_area=area, sampled_triangles=len(chosen),
                     total_basins=None, basins_with_receivers=None, unvisited_basins=None,
                     limitation="Terrain and static ties only; both face sides include hidden surfaces. "
                                "No visibility, alpha-cutout, flight-path, moving-ship or runtime residency validation.")
    return receivers, selection
