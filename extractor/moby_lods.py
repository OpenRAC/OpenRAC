"""Export the retail mobys' second mesh list as optional render-only assets."""

import json
import struct
from pathlib import Path

import games
import gltf_read
from formats import FormatError, unpack
from gltf import Gltf
from lod_source import file_hash
from moby_class import moby_class


def export_lod(path: Path, blob: bytes, remap: bytes, fmt: games.Format) -> dict:
    high = moby_class(blob, remap, path.stem, sequences=[], fmt=fmt, joints=False)
    low = moby_class(blob, remap, path.stem, sequences=[], fmt=fmt, joints=False, low_lod=True)
    if high.mesh is None or low.mesh is None or low.mesh.triangles >= high.mesh.triangles:
        return {}
    if high.metal is not None:
        # The shared metal pass needs a separate LOD-compatible replacement.
        return {}
    if any(v < -1 for v in high.mesh.light_slots) != any(v < -1 for v in low.mesh.light_slots):
        return {}
    document = gltf_read.read(path)
    primitives = document.list("meshes")[0]["primitives"]
    if len(document.list("meshes")) != 1 or len(primitives) != len(high.mesh.faces):
        return {}
    material = {}
    for number, (key, faces) in enumerate(high.mesh.faces.items()):
        primitive = primitives[number]
        if len(document.accessor(primitive["indices"])) != 3 * len(faces):
            return {}
        positions = document.accessor(primitive["attributes"]["POSITION"])
        used = list(dict.fromkeys(v for face in faces for v in face))
        if len(positions) != len(used) or any(struct.pack("<3f", *position) !=
                struct.pack("<3f", *high.mesh.positions[v]) for position, v in zip(positions, used)):
            return {}
        material[key] = (number, primitive["material"])
    if any(key not in material for key in low.mesh.faces):
        return {}

    # Reuse the exact material and sampler definitions of the high mesh. The game joint names
    # are the stable IDs used by the renderer; the high model still owns the actual skeleton.
    gltf = Gltf()
    for key in ("materials", "textures", "images", "samplers"):
        gltf.doc[key] = document.list(key)
    skinned = "JOINTS_0" in primitives[0]["attributes"]
    if skinned:
        low.mesh.skins = low.skins
    mesh = gltf.mesh(low.mesh, {key: material[key][1] for key in low.mesh.faces})
    if skinned:
        identity = [1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1.]
        joints = [gltf.node(f"joint_{i:03}") for i in range(high.joint_count)]
        skin = gltf.skin(joints, [identity] * len(joints))
        gltf.node(low.mesh.name, mesh, skin=skin)
    else:
        gltf.node(low.mesh.name, mesh)
    path.with_suffix(".lod").write_bytes(gltf.glb())
    return {"hash": file_hash(path), "distance": blob[0xe],
            "materials": [material[key][0] for key in low.mesh.faces]}


def write_moby_lods(level, directory: Path) -> None:
    fmt = games.of(level)
    if fmt not in (games.RAC1, games.RAC2):
        return
    models = {}
    for entry in level.table(0x18, 32):
        start, class_id = unpack("<ii", entry)
        path = directory / "mobys" / f"moby_{class_id}.glb"
        if start <= 0 or class_id == 0 or not path.is_file():
            continue
        try:
            blob = level.block(start)
            if len(blob) < 0x48 or not blob[5] or not blob[0xe]:
                continue
            record = export_lod(path, blob, entry[16:32], fmt)
            if record:
                models[path.name] = record
        except (FormatError, KeyError, IndexError, struct.error, gltf_read.GltfError):
            continue
    if models:
        (directory / "moby-lods.lod").write_text(json.dumps({"version": 1, "models": models},
                                                          separators=(",", ":")), encoding="utf-8", newline="\n")
