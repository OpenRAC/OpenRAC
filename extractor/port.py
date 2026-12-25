"""Write extracted levels for the native port's level viewer (port/viewer).

Each level goes to OUT/level_NN/, with the meshes and textures the editor's
export writes (godot.py), in the same files, and two JSON files the viewer
reads in place of the editor's scene:

    manifest.json      format 1: the level, its files, its classes (mesh,
                       moby class scale and name), bounds and counts
    placements.json    ties, shrubs and mobys: class, 4x4 matrix
                       (column-major, game units and axes, Z up) and the
                       fields the game stores per instance
    terrain.glb        one node per terrain fragment
    collision.glb      the collision mesh, coloured by surface type
    ties/tie_<class>.glb, shrubs/shrub_<class>.glb
    mobys/moby_<class>.glb   mesh, skeleton (bind pose) and animations
    sky.glb            the sky's shells, one node each in drawing order,
                       with vertex colours (alpha 0x80 = 1.0, as 0..1)
    sky.png            the sky as a panorama, as for the editor
    textures/*.png     shared by every mesh
    probe-bake.json    matching authored lighting profile, when one exists
    probe-emission.json matching shared runtime/bake emission profile, when one exists
    water-boundaries.json matching authored water outlets, when one exists
    bake-inputs/overlay.bin raw Novalis NTSC water tables for automatic preparation

A moby placement's matrix is the instance's own (position, rotation, scale);
the class scale in the manifest multiplies in when the class mesh is drawn,
as the game does. Nothing here is ever committed (docs/policy/SOURCING.md).
"""

import json
import math
import struct
from pathlib import Path

from enhanced.bake_inputs import write_bake_inputs
from enhanced.profiles import write_bake_profile
from formats import png, unpack
import games
import gc_tie_colours
from gltf import Gltf
from levelwrite import PANORAMA, STORED_W, LevelWriter, chunk_terrain, problem_summary
from level import CLANK_TEXTURE, SHIP_TEXTURE, Level
from lighting import light_bank, light_shrub_instance, light_tie_instance
from mesh import Mesh
from moby_class import BANGLE_CLASSES, MobyClass, moby_classes
from mobys import moby_class_names, moby_instances
from shrubs import billboard_mesh, shrub_billboard_fades, shrub_class_normals, shrub_classes, shrub_instances
from sky import Sky, level_sky, panorama
from terrain import STORED, terrain
from occlusion import export_pvs
from render_features import level_features
from ties import tie_classes, tie_instances, tie_slot_normals
from tie_lods import write_tie_lods
from moby_lods import write_moby_lods
from terrain_lods import write_terrain_lods
from shrub_lods import write_shrub_lods

# The export's format: the port reads only its own (polaris/features/scene/level.h kManifestFormat), and its level
# check names the format in the stamp the launcher waits for, so levels exported before a change
# are read from the disc again. 2: the mobys' metal packets and the chrome and glass maps. 3: the
# gadget classes whose bind pose collapses a joint (the Blaster, the Pyrocitor). 4: the textures the
# game clamps (terrain, ties, shrubs, the sky) have clamping samplers.
FORMAT = 4
# A game whose export moved on alone: a bump here reads only that game's levels again, as the other
# games' files are the same. The layout is the shared one. Going Commando, 5: Ratchet's mesh and
# textures from the disc's hero pack. 6: the flights to a planet as levels 95 to 98. 7: what he
# holds, from the banks the game loads it from, the wrench from its pack, his other looks as classes
# of their own, and the picture on his ship. 8: the chrome and glass maps, from the texture data.
# 9: the mobys' glow vertices and their light sets. 10: the ties' vertex colours. 11: the classes'
# bangles as classes of their own (the broken crates' and destroyed enemies' pieces). 12: the
# terrain's vertex colours and the shrubs' colours, lit as the game lights them at level load. 13: his
# ship's hulls in every level, as the game loads them on each level's load, not only in the flights.
# 14: the chrome and glass maps from the GS RAM lump's stash, where the game takes them (8 read the
# texture data's first picture). 15: every paint job of his ship ("ship_paints"), not only the first.
# 16: each tie's slots before lighting and each tie class's scale, slot normals, slot positions
# and vertex makeup ("relight"), for the ties the game moves and the point lights light again.
# 17: each shrub class's 24 normals ("relight"), for the shrubs a point light reaches.
# 18: the gameplay copy the probe baker plans enhanced lighting from (bake-inputs/gameplay.bin,
# manifest bake_inputs).
# 19: the reviewed emission catalog's textures resolved into probe-emission.json, the level sky
# and sun profiles (probe-bake.json) the baker reads, from port/polaris/enhanced/lighting/profiles/rac2-ntsc.
# 20: the liquid surfaces the baker lights from (bake-inputs/liquids.json and their effect textures,
# manifest bake_inputs "liquids").
# Up Your Arsenal, 5: Ratchet's mesh and textures from his first pack (wads.RAC3_PAL), where 4 had
# none for class 0. 6: the terrain and shrubs lit as the game lights them at level load, by the
# normal table in each level's program (lighting.program_normal_table), and the ties' vertex colours
# (tie_vertex_colours), as Going Commando's. 7: his wrench (class 71), the banks of what he holds
# and his ship's hulls and paint jobs (class 3412), from the disc as Going Commando's 7, 13 and 15.
# 8: the chrome and glass maps from the GS RAM lump's stash, as Going Commando's 14 (they were grey).
# 9: the mobys' glow vertices, their light sets and their bangles as classes of their own, as Going
# Commando's 9 and 11. 10: his other 30 looks (his armours and skins) as classes of their own, as
# Going Commando's 7. 11: the gameplay copy the probe baker plans enhanced lighting from
# (bake-inputs/gameplay.bin, manifest bake_inputs), as Going Commando's 18. 12: the reviewed
# catalog of glowing textures (materials/version, port/polaris/enhanced/lighting/profiles/rac3-pal) and the
# levels' sun sets (probe-bake.json), as Going Commando's 19. 13: the loading screen's ship scene
# as level 97 (level.load_wad_loading). 14: the liquid surfaces the baker lights from
# (bake-inputs/liquids.json, manifest bake_inputs "liquids": the class 6576 strips), as Going
# Commando's 20. 15: the pictures the class loader binds at load by a class entry's word +8 (his
# ship's on the ship's parts, Clank's on Clank; manifest "clank_skins"), as Going Commando's 15.
# 16: the moby classes the level's scenes load (level.scene_classes: Clank in a scene, the gun the
# Ranger hands over on Veldin). 17: the loading screen's sky (level 97's: the stars and the galaxy,
# level.load_wad_loading), drawn natively and wide in place of the game's 4:3 packets. 18: the tie
# materials the game blends opaque whatever their texels' alpha (ALPHA_1 0x20; glTF extras "opaque",
# ties.tie_mesh): the dropship's hull, see-through before.
# Going Commando 21: the flight's flagged ship parts follow the selected paint, including occupied
# texture slots. 22: his other looks in the flights too, so he wears his armour there.
# Up Your Arsenal 19: the moby classes' other palettes (manifest "moby_palettes"; moby_class.
# class_palettes): the multiplayer troopers in their team's colour, not all in palette 0's blue.
# 20: the bangles of the classes he holds (level.items, from the item banks), as the level classes'
# (9): the parts a gun adds by its level, such as the Shock Blaster's from V2. 21: the loading
# screen's chrome and glass maps (level 97's metal parts: his armour, Clank, the ship's trim and
# canopy), grey before: the chrome map from its pack, the glass map from the first level's. 22: the
# loading screens of the trips to and from levels 16, 20, 26, 27, 28 and 29 (levels 92 to 96), which
# had the ship's stars, without what flies there. 23: the gameplay copy (11) from NTSC-U too: the
# probe baker and the online menu's live maps read it.
# Going Commando 23: the skeleton of a class whose bind pose has a sheared joint (the arms of Barlow's
# turning platforms), drawn as one stiff mesh before. 24: the ties' second pass where it covers their
# faces (ties.multipass_layer): Hrugis Cloud's red and yellow strut lamps, missing before.
# Rac1 and Going Commando, 25: the authored terrain, tie, shrub and moby LODs.
# Going Commando 26: that second pass's normals, for the reflection it is; read as STs before, it
# drew stripes over Feltzin's stations.
GAME_FORMATS = {"rac1": 25, "rac2": 26, "rac3": 23}


def levels_format(game: str) -> int:
    """The format of GAME's exported levels."""
    return GAME_FORMATS.get(game, FORMAT)


def sky_glb(data: Sky, texture_uri) -> bytes:
    """The shells as a GLB: one node per shell, in drawing order; one
    primitive per texture with POSITION, TEXCOORD_0 and COLOR_0 (RGBA 0..1).
    Textured faces get a blended material with the texture at
    texture_uri(index); untextured faces a blended material without one,
    so the vertex colour alone shows."""
    gltf = Gltf()
    untextured = None
    for shell in data.shells:
        primitives = []
        for key, faces in shell.faces.items():
            corners = [v for face in faces for v in face]
            if not corners:
                continue
            if key is None:
                if untextured is None:
                    gltf.doc["materials"].append({"name": "sky_untextured", "doubleSided": True, "alphaMode": "BLEND",
                                                  "pbrMetallicRoughness": {"metallicFactor": 0}})
                    untextured = len(gltf.doc["materials"]) - 1
                material = untextured
            else:
                # The GS draws the sky's textures clamped (SHRUB_SKY.md, section 7).
                material = gltf.material(f"sky_{key[1]:04}", texture_uri(key[1]), clamp=3)
                gltf.doc["materials"][material]["alphaMode"] = "BLEND"
            attributes = {"POSITION": gltf.floats([shell.positions[v] for v in corners], bounds=True),
                          "TEXCOORD_0": gltf.floats([shell.uvs[v] for v in corners]),
                          "COLOR_0": gltf.floats([shell.colours[v] for v in corners])}
            primitives.append({"attributes": attributes, "material": material, "mode": 4})
        if primitives:
            gltf.doc["meshes"].append({"name": shell.name, "primitives": primitives})
            gltf.node(shell.name, len(gltf.doc["meshes"]) - 1)
    return gltf.glb()


def finite(fields: dict) -> dict:
    """A moby's fields as JSON can hold them: a float that is not finite (Going Commando stores
    infinity for some rooted distances) becomes the string "inf", "-inf" or "nan"."""
    return {k: (str(v) if isinstance(v, float) and not math.isfinite(v) else v) for k, v in fields.items()}


def placement(p: dict) -> dict:
    """A tie or shrub placement: class and matrix first, then the stored
    fields; matrix_w only where the game stores something other than 0.01."""
    out = {"index": p["index"], "class": p["class_id"], "matrix": p["matrix"]}
    out.update({k: v for k, v in p.items() if k not in ("index", "class_id", "matrix", "stored_w", "ambient")})
    if p["stored_w"] != STORED_W:
        out["matrix_w"] = p["stored_w"]
    return out


class PortLevelWriter(LevelWriter):
    """The editor writer's meshes and textures, with JSON instead of a scene.

    The terrain, tie, shrub and collision meshes come from LevelWriter
    unchanged (it still builds its scene text in memory; only these files
    are written). Mobys and the sky have writers of their own here: the port
    needs the class table and the shells, not the editor's marker scenes.
    """

    editable_collision = False
    godot_scales = False

    def __init__(self, out: Path, level: Level, normals=None):
        super().__init__(out, level)
        # Going Commando's tie classes' relighting data (colour_tie_vertices), by class.
        self.tie_relight = {}
        self.shrub_relight = {}
        self.dir = out / self.name
        # The executable's (cos, sin) table: with it the terrain is lit as the game lights it.
        self.normals = normals
        self.classes = {"tie": {}, "shrub": {}, "moby": {}}
        self.placements = {"format": levels_format(self.fmt.game), "ties": [], "shrubs": [], "mobys": []}
        self.sky = None
        # The moby classes' other palettes (write_mobys): manifest "moby_palettes".
        self.moby_palettes = []

    def write(self, lod: int) -> dict:
        level, fmt = self.level, self.fmt
        self.dir.mkdir(parents=True)
        problems = level.problems if fmt.lenient else None
        self.write_environment(level_sky(level, fmt))
        # The game's lighting at level load needs the executable's normal table (Ratchet &
        # Clank's disc.Version.normal_table, the later games' wads.Version.normal_table). Going
        # Commando's terrain and shrubs are lit so (world_lighting); its ties have a reader of
        # their own, and the games with no table go out unlit, their vertex colours left to the
        # renderer's defaults.
        lights = (light_bank(level.gameplay), self.normals) if self.normals is not None and fmt.lighting else None
        terrain_lights = (lights if lights is not None or not fmt.world_lighting or self.normals is None
                          else (light_bank(level.gameplay), self.normals))
        stored = getattr(level, "terrain_as_stored", False)
        if stored:
            terrain_lights = None
        # The terrain block (usually at the core's start, offset 0); the flight world has none.
        tfrags, = unpack("<I", level.index, 0x08)
        has_terrain = not getattr(level, "no_terrain", False)
        self.write_terrain(terrain(level.block(tfrags), lod, STORED if stored else terrain_lights, problems)
                           + chunk_terrain(level, lod, terrain_lights, problems)
                           if has_terrain else [], lod)
        if has_terrain and lod == 0:
            write_terrain_lods(level, self.dir)
        ties = tie_classes(level)
        tie_placements = tie_instances(level.instances, ties, fmt, problems)
        if lights is not None:
            # Each instance's 64 colours as LightTies leaves them at level load, RGBA bytes
            # packed little-endian (0x80 = 1.0); a vertex takes the one of its light slot.
            normals = tie_slot_normals(level)
            for p in tie_placements:
                lit = light_tie_instance(normals[p["class_id"]], p["matrix"], p["ambient"],
                                         p["directional_lights"], lights[0])
                p["colours"] = [r | g << 8 | b << 16 | a << 24 for r, g, b, a in lit]
        elif fmt.tie_header.vertex_colours:
            self.colour_tie_vertices(tie_placements, set(ties))
        self.write_objects("tie", ties, tie_placements)
        write_tie_lods(level, self.dir)
        shrubs = shrub_classes(level)
        shrub_placements = shrub_instances(level.instances, shrubs, fmt, problems)
        if terrain_lights is not None:
            # Each instance's 24 colours as LightShrubs leaves them at level load, one per
            # class normal; a vertex takes the one of its normal (_LIGHT_SLOT).
            normals = shrub_class_normals(level)
            # What the port lights a shrub again from when a point light reaches it or the game
            # moves it (format 17): the class's 24 normals, with their fourth word.
            self.shrub_relight = {c: {"normals": [v for j in range(24) for v in unpack(
                "<4h", level.block(start), unpack("<I", level.block(start), 0x2c)[0] + 8 * j)]}
                for start, c in (unpack("<II", e) for e in level.table(0x28, 48))
                if c in shrubs and fmt.world_lighting}
            for p in shrub_placements:
                lit = light_shrub_instance(normals[p["class_id"]], p["matrix"], p["colour"],
                                           p["directional_lights"], terrain_lights[0])
                p["colours"] = [r | g << 8 | b << 16 | a << 24 for r, g, b, a in lit]
        self.write_objects("shrub", shrubs, shrub_placements)
        fades = shrub_billboard_fades(level)
        self.write_shrub_billboards(fades)
        write_shrub_lods(level, self.dir)
        # The level's own classes, and the ones the loader adds (the ships, spaceships.py).
        mobys = {**getattr(level, "extra_moby_classes", {}), **moby_classes(level)}
        self.write_mobys(moby_instances(level.gameplay, fmt), mobys)
        write_moby_lods(level, self.dir)
        # What the feature inventory reads (port/tools/render_features).
        self.stats["render_features"] = level_features(ties, fades, mobys)
        collision, = unpack("<I", level.index, 0x14)
        if collision:  # the title world has none
            self.write_collision(level.block(collision), [block for _, _, block in level.chunks if block])
        return self.finish()

    def colour_tie_vertices(self, placements: list[dict], exported: set[int]) -> None:
        """Each instance's colour per vertex of its class (Going Commando): the gameplay file's
        colour entry lit by the instance's directional light set, as the game's vertex colour
        cache holds it (gc_tie_colours); a vertex's light slot is its place in that list."""
        level = self.level
        entries = gc_tie_colours.colour_entries(level.gameplay)
        bank = [[list(struct.unpack("<4f", struct.pack("<4I", *v))) for v in s]
                for s in light_bank(level.gameplay)]
        blobs = {}
        for entry in level.table(0x20, 32):
            start, class_id = unpack("<II", entry)
            if class_id in exported:
                blobs[class_id] = level.block(start)
        coloured = 0
        for p in placements:
            entry, blob = entries.get(p["index"]), blobs.get(p["class_id"])
            if entry is None or blob is None:
                continue
            try:
                p["colours"] = gc_tie_colours.vertex_colours(
                    entry, blob, p["matrix"], bank[p["directional_lights"] & 0xF])
                # What the game lights again when it moves the instance (format 15): its slots
                # before lighting, and its class's slot normals and vertex makeup (relight).
                count, = unpack("<H", blob, 0x38)
                p["slots"] = [r | g << 8 | b << 16 | a << 24
                              for r, g, b, a in gc_tie_colours.decode_slots(entry, count)]
                if p["class_id"] not in self.tie_relight:
                    flat = gc_tie_colours.flat_colour(blob)
                    self.tie_relight[p["class_id"]] = {
                        "scale": gc_tie_colours.class_scale(blob),
                        "slot_normals": gc_tie_colours.slot_normal_codes(blob),
                        "slot_positions": gc_tie_colours.slot_positions(blob),
                        "vertex_slots": [x for ref in gc_tie_colours.vertex_slot_refs(blob) for x in ref],
                        **({"flat_colour": flat} if flat is not None else {})}
            except (struct.error, IndexError) as exc:
                if level.problems is not None:
                    level.problems.append(f"tie instance {p['index']}: colours not read ({exc})")
                continue
            coloured += 1
        self.stats["tie_vertex_colours"] = coloured

    def write_objects(self, family: str, classes: dict[int, Mesh], placements: list[dict]) -> None:
        super().write_objects(family, classes, placements)
        relight = self.tie_relight if family == "tie" else self.shrub_relight if family == "shrub" else {}
        self.classes[family] = {str(c): {"mesh": f"{family}s/{family}_{c}.glb",
                                         **({"relight": relight[c]} if c in relight else {})}
                                for c in sorted(classes)}
        self.placements[f"{family}s"] = [placement(p) for p in placements]

    def write_shrub_billboards(self, fades: dict[int, int]) -> None:
        """Each shrub class's billboard fade distance in the class table ("billboard_fade", -1 for
        none): with the instances' draw distances, how far the game draws the class (its loader
        raises a billboard class's to F + 24), for the port's Draw distance."""
        for class_id, entry in self.classes["shrub"].items():
            entry["billboard_fade"] = fades.get(int(class_id), -1)
            # The sprite the game draws in place of the far instances, when it has a texture.
            if fades.get(int(class_id), -1) >= 0 and ("billboard", int(class_id)) in self.level.textures:
                path = f"shrubs/billboard_{class_id}.glb"
                self.glb(path, [billboard_mesh(int(class_id))], 1)
                entry["billboard"] = {"mesh": path}
        self.stats["shrub_billboards"] = sum(1 for f in fades.values() if f >= 0)

    def write_mobys(self, placements: list[dict], classes: dict[int, MobyClass | None]) -> None:
        """One GLB per class with a mesh, and the class table: mesh (or null
        for a class the viewer draws as a box), class scale and name."""
        names = moby_class_names() if self.fmt.class_names else {}
        placed = {p["class_id"] for p in placements}
        models = {}
        for class_id in sorted(set(classes) | placed):
            moby = classes.get(class_id)
            entry = {"mesh": None, "scale": moby.scale if moby is not None else 1.0}
            if moby is not None and moby.mesh is not None:
                self.moby_glb(f"mobys/moby_{class_id}.glb", moby)
                entry["mesh"] = f"mobys/moby_{class_id}.glb"
                models[class_id] = moby
            if class_id in names:
                entry["name"] = names[class_id]
            self.classes["moby"][str(class_id)] = entry
        # Up Your Arsenal's palettes (moby_class.class_palettes): each palette's textures beside the
        # class's own, and the images to swap on the class's model and its bangles' for a moby that
        # picks it (the port copies those models: polaris/features/scene/level.cpp, read_moby_palettes).
        for class_id, moby in models.items():
            parts = [class_id] + [BANGLE_CLASSES + class_id * 16 + b for b in range(16)
                                  if BANGLE_CLASSES + class_id * 16 + b in models]
            for palette, textures in sorted(moby.palettes.items()):
                swaps = {}
                for number, texture in sorted(textures.items()):
                    name = f"moby_palette_{class_id}_{palette}_{number:04}"
                    self.textures[name] = texture
                    swaps[f"textures/moby_{number:04}.png"] = f"textures/{name}.png"
                self.moby_palettes.append({"classes": parts, "palette": palette, "textures": swaps})
        self.placements["mobys"] = [
            {"index": p["index"], "class": p["class_id"], "matrix": p["matrix"], "rotation": list(p["rotation"]),
             "scale": p["scale"], "colour": p["fields"].get("colour"), "fields": finite(p["fields"])}
            for p in placements]
        animated = [m.skeleton for m in models.values() if m.skeleton is not None]
        self.stats["mobys"] = {"classes": len(set(classes) | placed), "instances": len(placements),
                               "model_classes": len(models),
                               "class_triangles": sum(m.mesh.triangles for m in models.values()),
                               "animated_classes": len(animated),
                               "animations": sum(len(s.animations) for s in animated)}

    def write_environment(self, data: Sky | None) -> None:
        """sky.png as for the editor, sky.glb with the shells, and the background."""
        if data is None:
            return
        width, height = PANORAMA
        (self.dir / "sky.png").write_bytes(png(width, height, 2, panorama(data, width, height)))
        for i, texture in enumerate(data.textures):
            self.textures[f"sky_{i:04}"] = texture
        (self.dir / "sky.glb").write_bytes(sky_glb(data, lambda i: f"textures/sky_{i:04}.png"))
        self.sky = {"mesh": "sky.glb", "panorama": "sky.png", "background": list(data.background)}
        self.stats["sky"] = {"shells": len(data.shells), "triangles": sum(m.triangles for m in data.shells),
                             "textures": len(data.textures), "panorama": [width, height]}

    def finish(self) -> dict:
        """Textures, placements.json and manifest.json."""
        export_pvs(self.level, self.dir)
        # His ship's paint jobs (Going Commando): the faces that wear the ship's picture are
        # exported with paint 0; the port draws them with the one the game loaded.
        ship = f"moby_{SHIP_TEXTURE:04}"
        paints = []
        if self.level.ship_paints and ship in self.textures:
            for number, texture in enumerate(self.level.ship_paints):
                name = ship if number == 0 else f"ship_paint_{number:02}"
                self.textures[name] = texture
                paints.append(f"textures/{name}.png")
        # Clank's skins (Up Your Arsenal), as the ship's paint jobs: the faces that wear his picture
        # are exported with skin 0; the others go out beside it for the port to bind.
        clank = f"moby_{CLANK_TEXTURE:04}"
        skins = []
        if self.level.clank_skins and clank in self.textures:
            for number, texture in enumerate(self.level.clank_skins):
                name = clank if number == 0 else f"clank_skin_{number:02}"
                self.textures[name] = texture
                skins.append(f"textures/{name}.png")
        (self.dir / "textures").mkdir(parents=True, exist_ok=True)
        for name, texture in sorted(self.textures.items()):
            (self.dir / "textures" / f"{name}.png").write_bytes(texture.png())
        self.stats["textures"] = len(self.textures)
        # LevelWriter keeps corners in the editor's axes, (x, z, -y).
        corners = [(x, 0.0 - z, y) for x, y, z in self.corners]  # 0.0 - z: never -0.0
        bounds = ([min(p[i] for p in corners) for i in range(3)],
                  [max(p[i] for p in corners) for i in range(3)]) if corners else ([0, 0, 0], [0, 0, 0])
        self.stats["bounds"] = [list(bounds[0]), list(bounds[1])]
        if self.fmt.lenient:
            self.stats["problems"] = problem_summary(self.level.problems)
        manifest = {"format": levels_format(self.fmt.game), "game": self.fmt.game, "version": self.level.version, "level": self.level.id,
                    "axes": "game units, Z up; matrices column-major",
                    "terrain": "terrain.glb" if (self.dir / "terrain.glb").exists() else None,
                    "collision": "collision.glb" if (self.dir / "collision.glb").exists() else None,
                    "sky": self.sky, "classes": self.classes, "placements": "placements.json",
                    "textures": sorted(f"textures/{name}.png" for name in self.textures),
                    "bounds": self.stats["bounds"], "stats": self.stats}
        if paints:
            manifest["ship_paints"] = {"texture": f"textures/{ship}.png", "paints": paints}
        if skins:
            manifest["clank_skins"] = {"texture": f"textures/{clank}.png", "skins": skins}
        if self.moby_palettes:
            manifest["moby_palettes"] = self.moby_palettes
        bake_inputs = write_bake_inputs(self.level, self.dir)
        write_bake_profile(self.level, self.dir)
        if bake_inputs:
            manifest["bake_inputs"] = bake_inputs
        if self.fmt.lenient:
            # Early access: what the editor and the overrides packs can use, and what not yet.
            manifest["early_access"] = {"playable": False, "packable": False, "lit": False}
        if self.fmt.tie_header.vertex_colours:
            # A tie placement's "colours" are one per vertex of its class, and a vertex's light
            # slot is its place in that list (not one of 64 slot colours).
            manifest["tie_vertex_colours"] = True
        if self.fmt.moby_lights or (self.normals is not None and self.fmt.lighting):
            # The 16 directional light sets the level loader copies from the gameplay file
            # (colour A with its back factor in w, direction A, colour B, direction B): what
            # the game lights its mobys with.
            manifest["lights"] = [[list(struct.unpack("<4f", struct.pack("<4I", *v))) for v in s]
                                  for s in light_bank(self.level.gameplay)]
        (self.dir / "placements.json").write_text(json.dumps(self.placements, indent=1, allow_nan=False) + "\n", encoding="utf-8", newline="\n")
        (self.dir / "manifest.json").write_text(json.dumps(manifest, indent=2, allow_nan=False) + "\n", encoding="utf-8", newline="\n")
        return self.stats
