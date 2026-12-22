"""Authored terrain LOD index lists with the full-detail fragment boundary retained."""

from collections import defaultdict
import json
import math
from pathlib import Path
import struct

import gltf_read
from formats import FormatError, unpack
from lod_source import file_hash
from terrain import terrain


def edges(mesh):
    found = defaultdict(list)
    for material, faces in mesh.faces.items():
        for face in faces:
            for a, b in zip(face, face[1:] + face[:1]):
                p, q = mesh.positions[a], mesh.positions[b]
                if p != q:
                    found[tuple(sorted((p, q)))].append((material, a, b))
    return {edge: records[0] for edge, records in found.items() if len(records) == 1}


def boundary_chains(high, low, parents):
    """Follow the authored parent links to assign each fine boundary edge to its coarse edge."""
    fine, coarse = edges(high), edges(low)
    base = {low.positions[v] for faces in low.faces.values() for face in faces for v in face}

    def roots(point):
        if point in base or point not in parents:
            return {point}
        a, b = parents[point]
        return roots(a) | roots(b)

    groups = defaultdict(list)
    for (a, b), record in fine.items():
        ancestry = roots(a) | roots(b)
        candidates = [edge for edge in coarse if ancestry.issubset(edge)]
        if len(candidates) != 1 or record[0] != coarse[candidates[0]][0]:
            raise FormatError("terrain LOD boundary cannot be stitched")
        groups[candidates[0]].append(record)

    chains = {}
    for edge, (material, a, b) in coarse.items():
        adjacency = defaultdict(list)
        for _, v, w in groups[edge]:
            adjacency[high.positions[v]].append((v, w))
            adjacency[high.positions[w]].append((w, v))
        start, end = low.positions[a], low.positions[b]
        point, previous, chain, visited = start, None, [], set()
        while point != end:
            if point in visited:
                raise FormatError("terrain LOD boundary loops")
            visited.add(point)
            candidates = [(v, w) for v, w in adjacency[point] if high.positions[w] != previous]
            if len(candidates) != 1:
                raise FormatError("terrain LOD boundary is not a chain")
            v, w = candidates[0]
            if chain and high.uvs[chain[-1]] != high.uvs[v]:
                raise FormatError("terrain LOD boundary crosses a texture seam")
            if not chain:
                chain.append(v)
            chain.append(w)
            previous, point = point, high.positions[w]
        if len(visited) != len(groups[edge]) or not chain or high.uvs[chain[0]] != low.uvs[a] \
                or high.uvs[chain[-1]] != low.uvs[b]:
            raise FormatError("terrain LOD boundary endpoints changed")
        chains[(material, a, b)] = chain
        chains[(material, b, a)] = chain[::-1]
    return chains


def triangulate(polygon, corners):
    """Triangulate a coarse triangle whose outer edges may contain additional fine vertices."""
    if len(polygon) == 3:
        return [tuple(polygon)]
    ab = [corners[1][i] - corners[0][i] for i in range(3)]
    ac = [corners[2][i] - corners[0][i] for i in range(3)]
    normal = [ab[(i + 1) % 3] * ac[(i + 2) % 3] - ab[(i + 2) % 3] * ac[(i + 1) % 3]
              for i in range(3)]
    axis = max(range(3), key=lambda i: abs(normal[i]))
    x, y = (axis + 1) % 3, (axis + 2) % 3
    sign = 1 if normal[axis] > 0 else -1

    def cross(a, b, c):
        p, q, r = a[0], b[0], c[0]
        return sign * ((q[x] - p[x]) * (r[y] - p[y]) - (q[y] - p[y]) * (r[x] - p[x]))

    result = []
    while len(polygon) > 3:
        for i in range(len(polygon)):
            a, b, c = polygon[i - 1], polygon[i], polygon[(i + 1) % len(polygon)]
            if cross(a, b, c) <= 1e-10:
                continue
            if any(cross(a, b, p) >= -1e-10 and cross(b, c, p) >= -1e-10 and cross(c, a, p) >= -1e-10
                   for j, p in enumerate(polygon) if j not in (i - 1 if i else len(polygon) - 1,
                                                                 i, (i + 1) % len(polygon))):
                continue
            result.append((a, b, c))
            del polygon[i]
            break
        else:
            raise FormatError("terrain LOD boundary cannot be triangulated")
    if cross(*polygon) <= 1e-10:
        raise FormatError("degenerate terrain LOD boundary")
    result.append(tuple(polygon))
    return result


def stitched_faces(high, low, parents):
    chains = boundary_chains(high, low, parents)
    result = defaultdict(list)
    for material, faces in low.faces.items():
        for face in faces:
            polygon = []
            for a, b in zip(face, face[1:] + face[:1]):
                polygon.append((low.positions[a], low.uvs[a]))
                for v in chains.get((material, a, b), ())[1:-1]:
                    polygon.append((high.positions[v], high.uvs[v]))
            result[material].extend(triangulate(polygon, [low.positions[v] for v in face]))
    return result


def point_key(position, uv):
    return struct.pack("<5f", *position, *uv)


def morph_records(high, parents, tiers, available, positions_by_primitive):
    """Authored refinement links, with fragment boundaries held at full detail.

    Nodes are in parent-first order. A node contains its position, refinement tier and two
    earlier node indices; fixed nodes have tier zero and no parent indices.
    """
    boundary = {point for edge in edges(high) for point in edge}
    nodes, lookup = [], {}

    def tier(point):
        value = tiers.get(point, 0)
        if point in boundary or value == 1 and 2 not in available:
            return 0
        return value

    def node(point):
        if point not in lookup:
            value = tier(point)
            pair = parents.get(point)
            if not pair or any(tier(parent) >= value for parent in pair):
                value = 0
            links = [node(parent) for parent in pair] if value else [-1, -1]
            lookup[point] = len(nodes)
            nodes.append([*point, value, *links])
        return lookup[point]

    mapping = []
    for positions in positions_by_primitive:
        entries = []
        for index, point in enumerate(positions):
            point = tuple(point)
            if tier(point):
                ref = node(point)
                if nodes[ref][3]:
                    entries.append([index, ref])
        mapping.append(entries)
    return nodes, mapping


def fragment_record(document, offset, primitives, high, alternatives, parents, distance, tiers=None):
    if len(primitives) != len(high.faces):
        return None
    mapping = {}
    records = []
    positions_by_primitive = []
    for number, (material, faces) in enumerate(high.faces.items()):
        primitive = primitives[number]
        attributes = primitive["attributes"]
        positions = document.accessor(attributes["POSITION"])
        positions_by_primitive.append(positions)
        uvs = document.accessor(attributes["TEXCOORD_0"])
        lookup = {}
        for i, (position, uv) in enumerate(zip(positions, uvs)):
            lookup.setdefault(point_key(position, uv), i)
        if any(point_key(high.positions[v], high.uvs[v]) not in lookup for face in faces for v in face):
            return None
        source_count = len(document.accessor(primitive["indices"])) if "indices" in primitive else len(positions)
        if source_count != len(faces) * 3:
            return None
        mapping[material] = (number, lookup)
        records.append({"primitive": offset + number, "vertices": len(positions), "source_count": source_count})
    for lod, low in alternatives.items():
        if low is None or low.triangles >= high.triangles:
            continue
        try:
            stitched = stitched_faces(high, low, parents)
            lists = [[] for _ in records]
            for material, faces in stitched.items():
                number, lookup = mapping[material]
                lists[number] = [lookup[point_key(*vertex)] for face in faces for vertex in face]
        except (FormatError, KeyError, RecursionError):
            continue
        if sum(map(len, lists)) >= high.triangles * 3 or not any(lists):
            continue
        for record, indices in zip(records, lists):
            record[f"lod{lod}"] = indices
    if not any("lod1" in record or "lod2" in record for record in records):
        return None
    morph_nodes = []
    if tiers:
        available = {lod for lod in (1, 2) if f"lod{lod}" in records[0]}
        morph_nodes, morph_mapping = morph_records(high, parents, tiers, available,
                                                   positions_by_primitive)
        for record, entries in zip(records, morph_mapping):
            if entries:
                record["morph"] = entries
    low, high = high.bounds()
    centre = [(a + b) * .5 for a, b in zip(low, high)]
    radius = math.sqrt(sum((b - a) ** 2 for a, b in zip(low, high))) * .5
    result = {"centre": centre, "radius": radius, "distance": distance, "primitives": records}
    if morph_nodes:
        result["morph_nodes"] = morph_nodes
    return result


def write_terrain_lods(level, directory: Path) -> None:
    path = directory / "terrain.glb"
    if level.game not in ("rac1", "rac2") or not path.is_file() or getattr(level, "no_terrain", False):
        return
    start, = unpack("<I", level.index, 0x08)
    blocks = [(0, level.block(start))] + [(chunk, tfrags) for chunk, tfrags, _ in level.chunks if tfrags]
    document = gltf_read.read(path)
    nodes = {}
    offset = 0
    for node in document.list("nodes"):
        if "mesh" in node:
            primitives = document.list("meshes")[node["mesh"]]["primitives"]
            nodes[node["name"]] = (offset, primitives)
            offset += len(primitives)
    records = []
    for chunk, block in blocks:
        distance, = unpack("<f", block, 8)
        if not math.isfinite(distance) or distance <= 0:
            continue
        parents, tiers = {}, {}
        full = terrain(block, 0, problems=[], parents=parents, tiers=tiers)
        alternatives = {lod: {mesh.name: mesh for mesh in terrain(block, lod, problems=[])} for lod in (1, 2)}
        for mesh in full:
            name = mesh.name if chunk == 0 else f"Terrain_c{chunk}_{mesh.name.removeprefix('Terrain_')}"
            if name not in nodes:
                continue
            offset, primitives = nodes[name]
            record = fragment_record(document, offset, primitives, mesh,
                                     {lod: meshes.get(mesh.name) for lod, meshes in alternatives.items()},
                                     parents[mesh.name], distance, tiers[mesh.name])
            if record:
                records.append(record)
    if records:
        (directory / "terrain-lods.lod").write_text(json.dumps({"version": 1, "hash": file_hash(path),
                                                               "fragments": records}, separators=(",", ":")),
                                                    encoding="utf-8", newline="\n")
