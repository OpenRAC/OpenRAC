"""Optional dimensions of the original shrub billboard records, in world units."""

import json
import math
from pathlib import Path

from formats import FormatError, unpack
from gltf import Gltf
from lod_source import file_hash
from shrubs import billboard_mesh


def write_optional_billboard(level, directory: Path, class_id: int) -> dict | None:
    """Refresh a billboard absent from an older export while preserving its baked-scene assets."""
    texture = level.textures.get(("billboard", class_id))
    if texture is None:
        return None
    image = directory / "textures" / f"billboard_{class_id}.lod"
    target = directory / "shrubs" / f"billboard_{class_id}.lod"
    image.write_bytes(texture.png())
    mesh = billboard_mesh(class_id)
    gltf = Gltf()
    material = gltf.material(f"billboard_{class_id:04}", f"../textures/{image.name}",
                             cutout=texture.cutout, clamp=3)
    gltf.node(mesh.name, gltf.mesh(mesh, {key: material for key in mesh.faces}))
    target.write_bytes(gltf.glb())
    return {"billboard_hash": file_hash(target), "texture_hash": file_hash(image)}


def write_shrub_lods(level, directory: Path) -> None:
    if level.game not in ("rac1", "rac2"):
        return
    models = {}
    for entry in level.table(0x28, 48):
        start, class_id = unpack("<II", entry)
        model = directory / "shrubs" / f"shrub_{class_id}.glb"
        billboard = directory / "shrubs" / f"billboard_{class_id}.glb"
        if not start or not model.is_file():
            continue
        try:
            blob = level.block(start)
        except FormatError:
            continue
        if len(blob) < 0x24:
            continue
        offset, scale = unpack("<if", blob, 0x1c)
        if offset <= 0 or offset + 16 > len(blob) or not math.isfinite(scale) or scale <= 0:
            continue
        fade, width, height, bottom = unpack("<4f", blob, offset)
        if not all(math.isfinite(x) for x in (fade, width, height, bottom)) or width <= 0 or height <= 0:
            continue
        optional = {} if billboard.is_file() else write_optional_billboard(level, directory, class_id)
        if optional is not None:
            models[model.name] = {"hash": file_hash(model), "fade": int(fade) & 0xff,
                                  "dimensions": [x * scale / 1024 for x in (width, height, bottom)], **optional}
    if models:
        (directory / "shrub-lods.lod").write_text(json.dumps({"version": 1, "models": models},
                                                           separators=(",", ":")), encoding="utf-8", newline="\n")
