"""Build index-only tie LODs from the games' authored lower-detail packets."""

import json
import math
import struct
from pathlib import Path

import games
import gltf_read
from formats import FormatError, unpack
from gc_tie_colours import vertex_slot_refs
from lod_source import file_hash
from ties import tie_mesh


def vertex_key(position, uv, slot, refs=None):
    # Going Commando's colour indices are local to an LOD; match the authored slot expression
    # instead of the index so the same colour can be taken from the high mesh's instance data.
    # A reflection's slot is no index (ties.REFLECTION_SLOT).
    colour = (int(slot),) if refs is None or slot < 0 else refs[int(slot)]
    return struct.pack("<5f", *position, *uv), colour


def model_lods(path: Path, blob: bytes, remap: bytes, fmt: games.Format) -> dict:
    morph = [] if fmt is games.RAC1 else None
    high = tie_mesh(blob, remap, path.stem, fmt, morph=morph)
    high_refs = vertex_slot_refs(blob) if fmt.tie_header.vertex_colours else None
    document = gltf_read.read(path)
    primitives = document.list("meshes")[0]["primitives"]
    if len(primitives) != len(high.faces):
        raise FormatError(f"{path.name}: high LOD primitives changed")
    lookups = {}
    descriptors = []
    for number, (texture, faces) in enumerate(high.faces.items()):
        primitive = primitives[number]
        attributes = primitive["attributes"]
        positions = document.accessor(attributes["POSITION"])
        uvs = document.accessor(attributes["TEXCOORD_0"])
        slots = document.accessor(attributes["_LIGHT_SLOT"])
        lookup = {}
        copies = {}
        for index, (position, uv, (slot,)) in enumerate(zip(positions, uvs, slots)):
            key = vertex_key(position, uv, slot, high_refs)
            lookup.setdefault(key, index)
            copies.setdefault(key, []).append(index)
        if any(vertex_key(high.positions[v], high.uvs[v], high.light_slots[v], high_refs) not in lookup
               for face in faces for v in face):
            raise FormatError(f"{path.name}: high LOD vertices changed")
        indices = document.accessor(primitive["indices"]) if "indices" in primitive else positions
        descriptors.append({"vertices": len(positions), "source_count": len(indices)})
        lookups[texture] = (number, lookup, copies)

    distances = unpack("<3f", blob, 0x10) if fmt is games.RAC1 else unpack("<2f", blob, 0x14)
    lods = []
    source_mesh, source_morph = high, morph
    for lod in (1, 2):
        distance = distances[lod] if fmt is games.RAC1 else distances[lod - 1]
        if not blob[fmt.tie_header.packet_count + lod] or not math.isfinite(distance) or distance <= 0:
            continue
        if fmt is games.RAC1 and (len(lods) != lod - 1 or not 0 <= distances[lod - 1] < distance):
            continue
        next_morph = [] if morph is not None else None
        mesh = tie_mesh(blob, remap, path.stem, fmt, lod=lod, morph=next_morph)
        refs = vertex_slot_refs(blob, lod) if high_refs is not None else None
        if mesh.triangles >= high.triangles:
            continue
        indices = [[] for _ in primitives]
        try:
            for texture, faces in mesh.faces.items():
                number, lookup, _ = lookups[texture]
                indices[number].extend(lookup[vertex_key(mesh.positions[v], mesh.uvs[v], mesh.light_slots[v], refs)]
                                       for face in faces for v in face)
        except (KeyError, IndexError):
            continue
        if any(indices):
            record = {"distance": distance, "indices": indices}
            if source_morph is not None:
                mappings = [{} for _ in primitives]
                try:
                    for texture, faces in source_mesh.faces.items():
                        number, _, copies = lookups[texture]
                        for v in {v for face in faces for v in face}:
                            vertices = copies[vertex_key(source_mesh.positions[v], source_mesh.uvs[v],
                                                         source_mesh.light_slots[v], high_refs)]
                            delta, c1, c2, normal = source_morph[v]
                            target_normal = normal or (source_mesh.normals[v] if source_mesh.normals else (0., 0., 0.))
                            active = any(delta) or c1 != source_mesh.light_slots[v] or c2 != source_mesh.light_slots[v]
                            value = (*delta, c1, c2, *target_normal, active)
                            for i in vertices:
                                if mappings[number].setdefault(i, value) != value:
                                    raise FormatError("conflicting tie morph vertex")
                except (KeyError, IndexError, FormatError):
                    continue
                record["morph_start"] = distances[lod - 1]
                record["morph"] = [[[i, *value[:-1]] for i, value in mapping.items() if value[-1]]
                                   for mapping in mappings]
            lods.append(record)
            source_mesh, source_morph = mesh, next_morph
    lods.sort(key=lambda lod: lod["distance"])
    return {"hash": file_hash(path), "primitives": descriptors, "lods": lods}


def write_tie_lods(level, directory: Path):
    fmt = games.of(level)
    if fmt not in (games.RAC1, games.RAC2):
        return
    models = {}
    for entry in level.table(0x20, 32):
        start, class_id = unpack("<II", entry)
        path = directory / "ties" / f"tie_{class_id}.glb"
        if not start or not path.is_file():
            continue
        try:
            record = model_lods(path, level.block(start), entry[16:32], fmt)
            if record["lods"]:
                models[path.name] = record
        except (FormatError, KeyError, IndexError, struct.error, gltf_read.GltfError):
            # A replacement or unsupported class retains its full-detail mesh.
            continue
    if models:
        (directory / "tie-lods.lod").write_text(json.dumps({"version": 1, "models": models},
                                                         separators=(",", ":")), encoding="utf-8", newline="\n")
