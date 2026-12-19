# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Bounded surface receiver selection for production GI audits."""
from collections import defaultdict
import hashlib
import json
import math
from pathlib import Path

from lighting_audit import document, report_bytes, scene_uses_sparse_baseline
from lighting_scene_receivers import select_scene_receivers, static_surfaces, triangle_geometry
from moby_seeds import Ground


def normal(a, b, c):
    geometry = triangle_geometry(a, b, c)
    return geometry[0] if geometry else None


def evenly(group, budget):
    count = min(len(group), budget)
    return [group[i*len(group)//count] for i in range(count)]


def select_receivers(triangles, islands, watershed, per_basin=32):
    """Sample nearby triangle centres, then collision-verified floors in unvisited basins."""
    if type(per_basin) is not int or not 1 <= per_basin <= 16384:
        raise ValueError("--per-basin must be between 1 and 16384")
    if (islands.get("version") != 1 or islands.get("method") != "layered_watershed"
            or watershed.get("version") != 3 or watershed.get("experimental") is not False
            or watershed.get("placement_source") != "layered_watershed"):
        raise ValueError("receiver selection requires production watershed placement reports")
    basins = set(range(len(watershed["basins"])))
    tiles = defaultdict(list)
    for floor in islands["samples"]:
        if (len(floor) < 4 or not all(math.isfinite(x) for x in floor[:3])
                or floor[3] not in basins):
            raise ValueError("invalid watershed ownership sample")
        tiles[math.floor(floor[0]/8), math.floor(floor[1]/8)].append(floor)
    candidates = defaultdict(list)
    for index, triangle in enumerate(triangles):
        if not all(math.isfinite(x) for p in triangle for x in p):
            continue
        p = [sum(axis)/3 for axis in zip(*triangle)]
        x, y = math.floor(p[0]/8), math.floor(p[1]/8)
        nearby = [f for dx in (-1, 0, 1) for dy in (-1, 0, 1)
                  for f in tiles.get((x+dx, y+dy), ())
                  if abs(f[0]-p[0]) <= 8 and abs(f[1]-p[1]) <= 8 and -.5 <= p[2]-f[2] <= 8]
        if not nearby:
            continue
        floor = min(nearby, key=lambda f: sum((p[i]-f[i])**2 for i in range(3)))
        n = normal(*triangle)
        if n is None:
            continue
        toward = [floor[0]-p[0], floor[1]-p[1], floor[2]+1-p[2]]
        if sum(a*b for a, b in zip(n, toward)) < 0:
            n = [-a for a in n]
        candidates[floor[3]].append(dict(position=p, normal=n, triangle=index, basin=floor[3]))
    receivers = [r for basin in sorted(candidates) for r in evenly(candidates[basin], per_basin)]

    cells = defaultdict(list)
    for cell in watershed["cells"]:
        if cell[4] not in basins or not 0 <= cell[3] < len(watershed["spans"]):
            raise ValueError("invalid watershed cell basin or span")
        if cell[4] not in candidates:
            cells[cell[4]].append(cell)
    ground = Ground(triangles)
    supplemental = []
    for basin in sorted(basins - candidates.keys()):
        spans = sorted({cell[3] for cell in cells[basin]})
        matched = []
        for span in spans:
            # Cell Z is an air sample. The span's floor is the surface reference.
            x, y, z = watershed["spans"][span]["floor"]
            if not all(math.isfinite(q) for q in (x, y, z)):
                raise ValueError("invalid watershed span floor")
            hits = []
            for a, u, v, det in ground.tiles.get((math.floor(x/ground.cell), math.floor(y/ground.cell)), ()):
                dx, dy = x-a[0], y-a[1]
                s, t = (dx*v[1]-dy*v[0])/det, (u[0]*dy-u[1]*dx)/det
                h = a[2]+s*u[2]+t*v[2]
                if s >= -1e-6 and t >= -1e-6 and s+t <= 1+1e-6 and abs(h-z) < .3:
                    n = normal(a, [a[i]+u[i] for i in range(3)], [a[i]+v[i] for i in range(3)])
                    if n is None:
                        continue
                    if n[2] < 0:
                        n = [-q for q in n]
                    hits.append((abs(h-z), h, n))
            if hits:
                _, height, n = min(hits)
                matched.append(dict(position=[x, y, height], normal=n, basin=basin, span=span,
                                    source="watershed span floor projected onto collision triangle"))
        selected = evenly(matched, per_basin)
        receivers.extend(selected)
        supplemental.append(dict(basin=basin, cells=len(cells[basin]), spans=len(spans),
                                 collision_floor_matches=len(matched), added_receivers=len(selected)))
    if not receivers:
        raise ValueError("no collision-surface receivers found; GI support remains unmeasured")
    if len(receivers) > 16384:
        raise ValueError("selection exceeds native 16384 receiver limit; reduce --per-basin")
    sampled = {r["basin"] for r in receivers}
    selection = dict(method="collision_centroids_near_watershed_floors",
                     normals="geometric, oriented toward nearest floor plus one unit; supplemental floors face up",
                     total_triangles=len(triangles), candidate_triangles=sum(map(len, candidates.values())),
                     basins_with_candidates=len(candidates), maximum_per_basin=per_basin,
                     supplemental=supplemental, basins_with_receivers=len(sampled),
                     total_basins=len(basins), unvisited_basins=sorted(basins-sampled),
                     limitation="Collision surfaces are proxies; this is not complete rendered-surface coverage.")
    return receivers, selection


def make_receivers(level, bake, per_basin=32, scene_samples=1024):
    """Bind selection to a verified bake and its matching exported manifest."""
    level, bake = Path(level), Path(bake)
    manifest = document(level, "manifest.json")
    result = document(bake, "bake-result.json")
    stamp = document(bake, "openrac-bake.json")
    manifest_hash = hashlib.sha256((level / "manifest.json").read_bytes()).hexdigest()
    if (result.get("version") != 1 or result.get("verified") is not True
            or result["game_version"] != f"{manifest['game']}-{manifest['version']}"
            or result["level"] != manifest["level"]
            or stamp.get("manifest_sha256") != manifest_hash or stamp.get("modded")):
        raise ValueError("receiver selection requires a matching, unmodded verified export and bake")
    if scene_uses_sparse_baseline(stamp):
        hashes = {}
        receivers, selection = select_scene_receivers(static_surfaces(level, manifest, hashes), scene_samples)
        selection["geometry_sha256"] = hashes
    else:
        if manifest.get("collision") != "collision.glb":
            raise ValueError("watershed receiver selection requires the exported collision.glb")
        collision = level / "collision.glb"
        watershed = report_bytes(bake, "spatial-watershed.json")
        receivers, selection = select_receivers(
            Ground.read_triangles(collision), document(bake, "placement-islands.json"),
            json.loads(watershed), per_basin)
        selection.update(
            collision_sha256=hashlib.sha256(collision.read_bytes()).hexdigest(),
            placement_sha256=hashlib.sha256((bake / "placement-islands.json").read_bytes()).hexdigest(),
            watershed_sha256=hashlib.sha256(watershed).hexdigest())
    selection.update(manifest_sha256=manifest_hash, scene_hash=result["scene_hash"])
    return dict(version=1, game_version=result["game_version"], level=result["level"],
                normal_bias=.5, view_bias=.5, selection=selection, receivers=receivers)
