#!/usr/bin/env python3
"""Overrides packs: replacement textures, models and level edits the native
port loads on top of the extracted levels, without reading the disc again.

  overrides.py check SOURCE                      what a pack (.zip or folder) holds, and what is wrong with it
  overrides.py add SOURCE --into OVERRIDES       copy a pack in (the source is never changed)
  overrides.py list --into OVERRIDES [--json]    the packs, in the order they apply
  overrides.py enable|disable ID --into OVERRIDES
  overrides.py move ID up|down|first|last --into OVERRIDES
  overrides.py remove ID --into OVERRIDES        delete the copy `add` made
  overrides.py stack --into OVERRIDES --out MODS --levels LEVELS [--packed PACKED]
                                                 the folder the port's --mods reads, for the
                                                 levels it plays (either disc's)
  overrides.py zip ID OUT.zip --into OVERRIDES   a pack as a .zip to share
  overrides.py preview MODS --projects PROJECTS [--undo]
                                                 show a stacked mods folder's (or a pack's) textures
                                                 in OpenRAC Editor's level projects, at their own size

A pack is a folder, or a .zip of one, with openrac-mod.json at its root (or
in the zip's one top folder) and files laid out as the extracted levels are:

  openrac-mod.json                  {"format": 1, "game": "rac1" (or "rac2", "rac3", "rac4"),
                                     "version": "pal" or "ntsc" (the others: "ntsc"),
                                     "name": ..., "author": ..., "description": ...,
                                     "levels_format": 3, "replaces": {...}, "originals": {...}}
  level_NN/textures/<name>.png      a texture, any size of the same shape
  level_NN/mobys/moby_<class>.glb   a class's model, as the port reads it
  level_NN/ties/tie_<class>.glb, level_NN/shrubs/shrub_<class>.glb
  level_NN/terrain.glb              the level's terrain, as the port reads it (any vertex count)
  level_NN/placements.json         ties and shrubs placed again (the level packer's)
  level_NN/gameplay_<version>.wad, patches.tsv   a packed level (the level packer's)
  audio/<key>.wav                   a sound of the game, replaced (audio.py)
  README*, LICENSE*, *.txt, *.md    read by people only

The files are named as the levels of the disc the pack was made from
("version") name them. "originals" says what each texture and model
replaces, so that a pack applies to the other disc's levels too, where
the same textures have other names: for a texture, {"sha256": the
original picture's PNG hash} (or {"new": true} for a model's own
picture); for a model, {"kind", "class", "vertices": a hash of the
original's vertex positions, "textures": {name: hash of each level
texture it draws with}}; for the terrain, the same with "kind": "terrain".

Going Commando's, Up Your Arsenal's and Deadlocked's packs (game rac2, rac3, rac4; early access)
hold textures and models only: their levels are not packed back yet, so a level edit in one is
left out. A pack is stacked only for levels of its own game.

An OVERRIDES folder holds the packs that were added (packs/<id>/) and
overrides.json, their order and which are on: {"format": 1, "packs":
[{"id": ..., "enabled": true}, ...]}; a later pack wins over an earlier one.
The launcher reads and changes the same file (launcher/core/src/overrides.rs).

`stack` puts the level packer's output (PACKED) and every enabled pack, in
order, into MODS: the folder `--mods` names. A pack made from the levels of
the disc LEVELS were read from goes in as it is. One made from the other
disc's goes where it matches (cross_disc): each texture wherever LEVELS have
the same original picture, each model where the level has its class with
the same skeleton (or, without one, the same vertices), the terrain where
the level's has the same vertices (both discs' levels have the same
terrain), their textures named as LEVELS name them; what belongs to one disc's data (a packed gameplay
file, patches.tsv, placements.json) or has no match is left out and listed. The port draws each level's
files from MODS/level_NN/ where they are there, and from the extracted
levels otherwise (port/polaris/features/scene/level.cpp), and reads the disc sectors
patches.tsv lists from the files beside it (port/game/common/lib/cdvd.c).

The sound is not by level or by disc: a pack names a sound by its key, a hash of what it is
(audio.py), so its WAV files go in as they are for either disc. One for a sound the disc played does
not have does nothing.
"""

import argparse
import hashlib
import json
import math
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import struct
import sys
import tempfile
import zipfile

sys.path.insert(1, str(next(p for p in Path(__file__).resolve().parents if (p / "tools/openrac_common").is_dir()) / "tools"))
from openrac_common import digest, files as file_ops  # noqa: E402

import audio  # noqa: E402
import disc  # noqa: E402
import games  # noqa: E402
from port import FORMAT  # noqa: E402
import util  # noqa: E402
from util import sha256  # noqa: E402

MANIFEST = "openrac-mod.json"
STATE = "overrides.json"
MARKER = ".openrac-stack"
PACK_FORMAT = 1
MAP_PACK_FORMAT = 3  # map packs must be refused by builds that only replace campaign levels
DESTINATION_PACK_FORMAT = 4  # separate worlds, never merged into campaign level files
AUDIO_RECIPE_PACK_FORMAT = 5  # older tools must refuse recipes rather than install an empty pack
GAME = "rac1"  # the game of a pack whose manifest does not say
VERSIONS = tuple(v.key for v in disc.VERSIONS)  # Ratchet & Clank's discs: pal, ntsc, pal1, jp (games.VERSIONS for every game)
LEVELS_FORMAT = FORMAT
# The oldest levels format whose models a pack's models are drawn with: 2 gave the mobys their
# metal packets and chrome and glass maps; 3 only added classes, 4 the clamped textures' samplers (a
# pack's older models still draw, repeating them) (port.py FORMAT).
MODELS_SINCE = 2
FILES = re.compile(r"^(?:patches\.tsv|virtual\.tsv|audio/[0-9a-f]{16}\.wav|level_\d{2}/(?:textures/[A-Za-z0-9_.-]+\.png|(?:mobys|ties|shrubs)/"
                   r"[A-Za-z0-9_.-]+\.glb|terrain\.glb|placements\.json|gameplay_(?:" + "|".join(VERSIONS) + r")\.wad"
                   r"|(?:core|index|data)_(?:" + "|".join(VERSIONS) + r")\.bin"
                   r"|header_(?:" + "|".join(VERSIONS) + r")\.bin"
                   # The editor's own models beside the placements: spinning props and moby skins
                   # (port/polaris/features/scene/level.cpp, moby_skin.cpp), each in a folder named by its hash.
                   r"|(?:animated|skins)\.json|(?:animated|skins)/[0-9a-f]{24}/(?:model\.glb|textures/[A-Za-z0-9_.-]+\.(?:png|jpg))"
                   r"))$")
TEXTURE = re.compile(r"^level_(\d{2})/textures/([A-Za-z0-9_.-]+)\.png$")
MODEL = re.compile(r"^level_(\d{2})/(moby|tie|shrub)s/\2_(\d+)\.glb$")
TERRAIN = re.compile(r"^level_(\d{2})/terrain\.glb$")
IMAGE = re.compile(r"((?:\.\./)?textures/)([A-Za-z0-9_.-]+)\.png")  # a port GLB's image: a level texture
AUDIO = re.compile(r"^audio/")
# The games whose ports play a pack's audio/<key>.wav in place of the disc's stream (sound_engine.cpp).
AUDIO_GAMES = ("rac1", "rac2", "rac3")
PACKED = "packed.json"  # the level packer's note of the disc it packed (OpenRAC Editor's tools/pack.py)
# The packed levels' format this OpenRAC plays (packed.json's "format"; extractor_api.json's
# packed_format, which the editor's packer writes).
PACKED_FORMAT = json.loads((Path(__file__).with_name("extractor_api.json")).read_text(encoding="utf-8"))["packed_format"]
PEOPLE = re.compile(r"^(?:[^/]+\.(?:txt|md)|(?:README|LICENSE|CREDITS)[^/]*)$", re.IGNORECASE)
MAX_FILES = 200_000


class PackError(ValueError):
    """A pack that cannot be used, said so its user can act on it."""


def map_settings(manifest: dict) -> dict | None:
    """A map is one named world in a data pack, started separately from the campaign."""
    if "map" not in manifest:
        if manifest.get("format") in (MAP_PACK_FORMAT, DESTINATION_PACK_FORMAT):
            raise PackError('a map pack needs "map" settings')
        return None
    if manifest.get("format") not in (MAP_PACK_FORMAT, DESTINATION_PACK_FORMAT):
        raise PackError('map packs use "format": 3; older builds must not install them as level replacements')
    value = manifest["map"]
    if manifest.get("game") != "rac1" or not isinstance(value, dict):
        raise PackError('"map" must be an object in a Ratchet & Clank pack')
    if not games.known("rac1", manifest.get("version")):
        raise PackError(f'map packs must name their disc version ({", ".join(games.VERSIONS["rac1"])})')
    if manifest.get("format") == DESTINATION_PACK_FORMAT and "export" in manifest:
        identity = manifest["export"]
        if not isinstance(identity, str) or not identity.startswith("destination:") or len(identity) > 132:
            raise PackError('a destination update needs the identity written by map_mod.py --map-id')
    name = manifest.get("name")
    if not isinstance(name, str) or not name.strip() or len(name.encode("utf-8")) > 120:
        raise PackError('map "name" must contain up to 120 UTF-8 bytes of text')
    if any(ord(c) < 32 for c in name):
        raise PackError('map "name" must not contain control characters')
    level = value.get("level")
    if type(level) is not int or not 0 <= level < 19:
        raise PackError('map "level" must be an integer from 0 to 18')
    spawn = value.get("spawn")

    def number(n):
        return type(n) in (int, float) and abs(n) <= 3.4028234663852886e38 and math.isfinite(n)

    if not isinstance(spawn, list) or len(spawn) != 3 or not all(number(n) for n in spawn):
        raise PackError('map "spawn" must contain three finite coordinates')
    heading = value.get("heading", 0.0)
    if not number(heading):
        raise PackError('map "heading" must be a finite angle in radians')
    skip_movies = value.get("skip_movies", True)
    if type(skip_movies) is not bool:
        raise PackError('map "skip_movies" must be true or false')
    skip_cutscenes = value.get("skip_cutscenes", True)
    if type(skip_cutscenes) is not bool:
        raise PackError('map "skip_cutscenes" must be true or false')
    return {"level": level, "spawn": spawn, "heading": heading, "skip_movies": skip_movies,
            "skip_cutscenes": skip_cutscenes}


def describe(files) -> dict:
    """What a pack's files replace, per level: textures, models, and level edits."""
    out = {}
    for path in sorted(files):
        parts = path.split("/")
        if len(parts) < 2 or not parts[0].startswith("level_"):
            continue
        level = out.setdefault(parts[0], {})
        if parts[1] == "textures":
            level.setdefault("textures", []).append(parts[2][:-4])
        elif parts[1] in ("mobys", "ties", "shrubs"):
            level.setdefault("models", []).append(parts[2][:-4])
        elif parts[1] == "terrain.glb":
            level.setdefault("models", []).append("terrain")
        else:
            level.setdefault("level", []).append(parts[1])
    return out


def is_map(manifest) -> bool:
    """Whether a layer's manifest (a dict, or the disc's name for packed levels) is a map's."""
    return isinstance(manifest, dict) and "map" in manifest


def read_manifest(data: bytes, where: str) -> dict:
    try:
        manifest = json.loads(data.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise PackError(f"{where}: {MANIFEST} is not readable JSON ({exc})") from None
    if not isinstance(manifest, dict):
        raise PackError(f"{where}: {MANIFEST} is not a JSON object")
    if manifest.get("format") not in (PACK_FORMAT, MAP_PACK_FORMAT, DESTINATION_PACK_FORMAT, AUDIO_RECIPE_PACK_FORMAT):
        raise PackError(f"{where}: pack format {manifest.get('format')!r}; this OpenRAC reads data packs "
                        f"{PACK_FORMAT}, map packs {MAP_PACK_FORMAT}, destination packs {DESTINATION_PACK_FORMAT} "
                        f"and audio recipes {AUDIO_RECIPE_PACK_FORMAT}")
    version = manifest.get("disc_version") if manifest.get("format") == AUDIO_RECIPE_PACK_FORMAT else manifest.get(
        "version", "pal" if manifest.get("game") == GAME else None)
    if not games.known(manifest.get("game"), version):
        raise PackError(f"{where} is not a pack for a game OpenRAC reads ({manifest.get('game')}/"
                        f"{version})")
    name = manifest.get("name")
    if not isinstance(name, str) or not name.strip() or len(name) > 120:
        raise PackError(f"{where}: {MANIFEST} needs a \"name\" (up to 120 characters)")
    for key in ("author", "description"):
        if key in manifest and not isinstance(manifest[key], str):
            raise PackError(f"{where}: \"{key}\" in {MANIFEST} must be text")
    map_settings(manifest)
    if manifest.get("format") == AUDIO_RECIPE_PACK_FORMAT:
        import audio_recipe
        try:
            audio_recipe.settings(manifest)
        except ValueError as error:
            raise PackError(str(error)) from error
    elif "audio_recipe" in manifest:
        raise PackError('audio recipes require "format": 5')
    return manifest


class Source:
    """A pack's files, from a folder or a zip: relative path -> how to read it."""

    def __init__(self, path: Path):
        self.path = Path(path)
        self.zip = None
        if self.path.is_dir():
            root = self.path
            if not (root / MANIFEST).is_file():
                inner = [d for d in root.iterdir() if d.is_dir() and (d / MANIFEST).is_file()]
                if len(inner) != 1:
                    raise PackError(f"{self.path} has no {MANIFEST}: it is not an overrides pack")
                root = inner[0]
            self.root = root
            self.files = {}
            for file in sorted(root.rglob("*")):
                if file.is_symlink() or not file.is_file():
                    continue
                self.files[file.relative_to(root).as_posix()] = file
        elif self.path.is_file() and zipfile.is_zipfile(self.path):
            self.zip = zipfile.ZipFile(self.path)
            names = [i for i in self.zip.infolist() if not i.is_dir()]
            if len(names) > MAX_FILES:
                raise PackError(f"{self.path.name} holds {len(names)} files; too many for a pack")
            for info in names:
                name = info.filename
                if name.startswith(("/", "\\")) or "\\" in name or ".." in PurePosixPath(name).parts \
                        or re.match(r"^[A-Za-z]:", name):
                    raise PackError(f"{self.path.name} has a file outside its folder ({name}); not opened")
            prefix = ""
            top = {n.filename for n in names}
            if MANIFEST not in top:
                found = [n for n in top if n.endswith("/" + MANIFEST) and n.count("/") == 1]
                if len(found) != 1:
                    raise PackError(f"{self.path.name} has no {MANIFEST} at its root: it is not an overrides pack")
                prefix = found[0][:-len(MANIFEST)]
            self.files = {i.filename[len(prefix):]: i for i in names if i.filename.startswith(prefix)}
        else:
            raise PackError(f"{self.path} is neither a folder nor a .zip file")

    def read(self, rel: str) -> bytes:
        item = self.files[rel]
        return self.zip.read(item) if self.zip is not None else item.read_bytes()

    def close(self) -> None:
        if self.zip is not None:
            self.zip.close()


def check(path: Path) -> tuple[dict, list[str], list[str], list[str]]:
    """A pack's manifest, the files it would use, the files it ignores, and its problems
    (a file that cannot be read, a model with joints the port cannot map). Raises PackError when
    it cannot be used at all."""
    import gltf_read
    import pngio
    source = Source(path)
    try:
        manifest = read_manifest(source.read(MANIFEST), source.path.name)
        used, ignored, problems = [], [], []
        if manifest.get("format") == AUDIO_RECIPE_PACK_FORMAT:
            # A distributable recipe contains no recordings, even if an author drops WAVs beside it.
            extra = [r for r in source.files if r != MANIFEST and not PEOPLE.match(r)]
            return manifest, [], [], [f"{r}: audio recipes contain metadata only" for r in extra]
        for rel in sorted(source.files):
            if rel == MANIFEST:
                continue
            if not FILES.match(rel):
                if not PEOPLE.match(rel):
                    ignored.append(rel)
                continue
            if manifest["game"] not in AUDIO_GAMES and AUDIO.match(rel):
                # A stream is known by its own bytes, but only these games' ports read the packs' sounds.
                ignored.append(rel)
                problems.append(f"{rel}: {games.title(manifest['game'])}'s sound cannot be changed yet")
                continue
            if manifest["game"] != GAME and not (TEXTURE.match(rel) or MODEL.match(rel) or TERRAIN.match(rel)
                                                 or AUDIO.match(rel)):
                # Early access: the later games' levels are not packed back, so only textures and
                # models of theirs are used.
                ignored.append(rel)
                problems.append(f"{rel}: a level edit; {games.title(manifest['game'])}'s levels are not packed "
                                "back yet, so only its textures and models are used")
                continue
            data = source.read(rel)
            try:
                if rel.endswith(".png"):
                    width, height = pngio.size(data)
                    if not 0 < width <= 8192 or not 0 < height <= 8192:
                        raise ValueError(f"{width} x {height} is larger than 8192 on a side")
                elif rel.endswith(".glb"):
                    with tempfile.TemporaryDirectory() as scratch:
                        file = Path(scratch) / "model.glb"
                        file.write_bytes(data)
                        document = gltf_read.read(file)
                        if TERRAIN.match(rel):
                            if document.list("skins"):
                                raise ValueError("a skinned mesh; the terrain has no bones")
                            if not any(p.get("mode", 4) == 4 for node in document.list("nodes") if "mesh" in node
                                       for p in document.list("meshes")[node["mesh"]]["primitives"]):
                                raise ValueError("no triangles")
                        # A moby skin (skins/) plays its own skeleton, so its joints keep their names.
                        own_rig = rel.split("/")[1] == "skins"
                        for skin in [] if own_rig else document.list("skins"):
                            for j in skin["joints"]:
                                name = document.list("nodes")[j].get("name", "")
                                if not re.match(r"^joint_\d{3}(?:_post)?$", name):
                                    raise ValueError(f"a joint named {name!r}; the port numbers joints joint_NNN")
                elif rel.endswith(".wav"):
                    audio.check_wav(data)
                elif rel.endswith(".json"):
                    json.loads(data.decode("utf-8"))
                elif rel == "patches.tsv":
                    for line in data.decode("utf-8").splitlines():
                        if line and not line.startswith("#") and len(line.split("\t")) != 3:
                            raise ValueError(f"the line {line!r} is not sector, count, file")
                elif rel == "virtual.tsv":
                    ranges = []
                    for line in data.decode("utf-8").splitlines():
                        if not line or line.startswith("#"):
                            continue
                        fields = line.split("\t")
                        if len(fields) not in (3, 7):
                            raise ValueError(f"the line {line!r} is not sector, count, file")
                        first, count = int(fields[0]), int(fields[1])
                        target = fields[2]
                        if first < 0 or count <= 0 or first + count > 0xffffffff:
                            raise ValueError(f"the line {line!r} has an invalid virtual sector range")
                        if not FILES.fullmatch(target) or target not in source.files:
                            raise ValueError(f"the line {line!r} names a missing or invalid file")
                        if len(source.read(target)) < count * 2048:
                            raise ValueError(f"{target} is shorter than its declared virtual sector range")
                        if len(fields) == 7:
                            level, slot, original_first, original_count = map(int, fields[3:])
                            if not 0 <= level < 19 or not 0 <= slot < 4 or original_first < 0 or original_count <= 0:
                                raise ValueError(f"the line {line!r} has invalid header-range metadata")
                            if not target.startswith(f"level_{level:02}/"):
                                raise ValueError(f"the line {line!r} maps a file from another level")
                            header_rel = f"level_{level:02}/header_{manifest['version']}.bin"
                            patch_source = source.read("patches.tsv").decode("utf-8") if "patches.tsv" in source.files else ""
                            if not any(row.split("\t")[-1] == header_rel for row in patch_source.splitlines()
                                       if row and not row.startswith("#")):
                                raise ValueError(f"the line {line!r} has no matching level-header patch")
                        ranges.append((first, first + count))
                    ranges.sort()
                    if any(ranges[i][0] < ranges[i - 1][1] for i in range(1, len(ranges))):
                        raise ValueError("virtual sector ranges overlap")
            except (ValueError, pngio.PngError, gltf_read.GltfError, UnicodeDecodeError, struct.error) as exc:
                problems.append(f"{rel}: {exc}")
                continue
            used.append(rel)
        made = manifest.get("levels_format", LEVELS_FORMAT)
        if (not isinstance(made, int) or made < MODELS_SINCE) and any(r.endswith(".glb") for r in used):
            problems.append(f"its models were made for levels of format {made}, and these are {LEVELS_FORMAT}: "
                            "they may not fit; ask its author for a new version")
        if not used:
            raise PackError(f"{source.path.name} replaces nothing: it has no file laid out as the levels are "
                            "(level_NN/textures/*.png, level_NN/mobys/*.glb, audio/*.wav...)")
        return manifest, used, ignored, problems
    finally:
        source.close()


# ---- the overrides folder -----------------------------------------------------------------


def ensure(folder: Path) -> Path:
    folder = Path(folder)
    (folder / "packs").mkdir(parents=True, exist_ok=True)
    return folder


def load_state(folder: Path) -> dict:
    path = Path(folder) / STATE
    if not path.is_file():
        return {"format": 1, "packs": []}
    try:
        state = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise PackError(f"{path} cannot be read ({exc})") from None
    if state.get("format") != 1 or not isinstance(state.get("packs"), list):
        raise PackError(f"{path} is not an overrides list this OpenRAC reads")
    # Packs whose folder went away drop out; folders not listed are not used.
    state["packs"] = [p for p in state["packs"] if isinstance(p, dict) and isinstance(p.get("id"), str)
                      and (Path(folder) / "packs" / p["id"] / MANIFEST).is_file()]
    return state


def save_state(folder: Path, state: dict) -> None:
    path = Path(folder) / STATE
    temporary = path.with_suffix(".json.tmp")
    temporary.write_text(json.dumps(state, indent=1) + "\n", encoding="utf-8", newline="\n")
    file_ops.replace(temporary, path)


def pack_id(name: str, taken) -> str:
    base = re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-")[:48] or "pack"
    candidate, n = base, 2
    while candidate in taken:
        candidate, n = f"{base}-{n}", n + 1
    return candidate


def export_pack(folder: Path, export: str) -> str | None:
    """The pack in FOLDER made from this export, if there is one."""
    existing = None
    for entry in load_state(folder)["packs"]:
        try:
            other = json.loads((Path(folder) / "packs" / entry["id"] / MANIFEST).read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            continue
        if other.get("export") == export:
            existing = entry["id"]
    return existing


def install(staged: Path, folder: Path, replace_export: str | None = None) -> str:
    """Move a checked pack folder (STAGED) into FOLDER's packs and list it, enabled, last. A pack
    made from the same export (REPLACE_EXPORT) takes the place of the older one, keeping its
    place and state."""
    folder = ensure(folder)
    manifest = json.loads((staged / MANIFEST).read_text(encoding="utf-8"))
    state = load_state(folder)
    taken = {p.name for p in (folder / "packs").iterdir()}
    existing = export_pack(folder, replace_export) if replace_export else None
    if existing:
        if manifest.get("format") == AUDIO_RECIPE_PACK_FORMAT:
            previous = read_json(folder / "packs" / existing / MANIFEST)
            if previous.get("format") != AUDIO_RECIPE_PACK_FORMAT or previous.get("id") != manifest["id"]:
                raise PackError("a different pack already uses this recipe identity")
        old = folder / "packs" / f".{existing}-old"
        file_ops.rename(folder / "packs" / existing, old)
        file_ops.rename(staged, folder / "packs" / existing)
        shutil.rmtree(old)
        save_state(folder, state)
        return existing
    if manifest.get("format") == AUDIO_RECIPE_PACK_FORMAT:
        import audio_recipe
        new = manifest.get("id")
        if not isinstance(new, str) or len(new) > 64 or not audio_recipe.ID.fullmatch(new):
            raise PackError("audio recipe needs a safe mod id")
        if new in taken:
            raise PackError(f"a different pack already uses the id {new}")
    else:
        new = pack_id(manifest["name"], taken)
    file_ops.rename(staged, folder / "packs" / new)
    state["packs"].append({"id": new, "enabled": True})
    save_state(folder, state)
    return new


def add(source_path: Path, folder: Path) -> tuple[str, list[str], list[str]]:
    """Check a pack and copy it in. Returns its id, the files ignored and its problems."""
    manifest, used, ignored, problems = check(source_path)
    if manifest.get("format") == AUDIO_RECIPE_PACK_FORMAT and problems:
        raise PackError("; ".join(problems))
    folder = ensure(folder)
    source = Source(source_path)
    try:
        with tempfile.TemporaryDirectory(prefix=".add-", dir=folder / "packs") as scratch:
            staged = Path(scratch) / "pack"
            for rel in [MANIFEST] + [r for r in source.files if PEOPLE.match(r)] + used:
                target = staged / rel
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(source.read(rel))
            identity = manifest.get("export") if manifest.get("format") == DESTINATION_PACK_FORMAT else None
            if manifest.get("format") == AUDIO_RECIPE_PACK_FORMAT:
                identity = "audio-recipe:" + manifest["id"]
                (staged / MANIFEST).write_text(json.dumps(dict(manifest, export=identity), indent=1) + "\n", encoding="utf-8", newline="\n")
            new = install(staged, folder, replace_export=identity)
    finally:
        source.close()
    return new, ignored, problems


def move(state: dict, pack: str, where: str) -> None:
    ids = [p["id"] for p in state["packs"]]
    if pack not in ids:
        raise PackError(f"no pack {pack}")
    at = ids.index(pack)
    entry = state["packs"].pop(at)
    to = {"up": max(0, at - 1), "down": min(len(ids) - 1, at + 1), "first": 0, "last": len(ids) - 1}[where]
    state["packs"].insert(to, entry)


def remove(folder: Path, pack: str) -> None:
    state = load_state(folder)
    if pack not in [p["id"] for p in state["packs"]]:
        raise PackError(f"no pack {pack}")
    state["packs"] = [p for p in state["packs"] if p["id"] != pack]
    save_state(folder, state)
    shutil.rmtree(Path(folder) / "packs" / pack)


# ---- stacking ---------------------------------------------------------------------------------


def place(source: Path, target: Path) -> None:
    """A hard link where the file system allows one, else a copy."""
    target.parent.mkdir(parents=True, exist_ok=True)
    try:
        os.link(source, target)
    except OSError:
        shutil.copy2(source, target)


def layer_files(root: Path) -> dict[str, Path]:
    return {p.relative_to(root).as_posix(): p for p in sorted(root.rglob("*"))
            if p.is_file() and not p.is_symlink() and FILES.match(p.relative_to(root).as_posix())}


# ---- the other disc --------------------------------------------------------------------------


def glb_parts(data: bytes) -> tuple[dict, bytes]:
    """A GLB's JSON and binary chunk."""
    import gltf_read
    if data[:4] != struct.pack("<I", gltf_read.GLB_MAGIC):
        raise PackError("not a .glb file")
    at, doc, binary = 12, None, b""
    while at + 8 <= len(data):
        size, kind = struct.unpack_from("<2I", data, at)
        if kind == gltf_read.JSON_CHUNK:
            doc = json.loads(data[at + 8:at + 8 + size].decode("utf-8"))
        elif kind == gltf_read.BIN_CHUNK:
            binary = data[at + 8:at + 8 + size]
        at += 8 + size + (-size % 4)
    if doc is None:
        raise PackError("a .glb file without its JSON")
    return doc, binary


def glb_join(doc: dict, binary: bytes) -> bytes:
    text = json.dumps(doc, separators=(",", ":"), allow_nan=False).encode()
    text += b" " * (-len(text) % 4)
    binary += bytes(-len(binary) % 4)
    return (struct.pack("<3I", 0x46546C67, 2, 28 + len(text) + len(binary))
            + struct.pack("<I4s", len(text), b"JSON") + text + struct.pack("<I4s", len(binary), b"BIN\0") + binary)


def model_textures(doc: dict) -> list[str]:
    """The level textures a port GLB draws with: its images' ../textures/<name>.png (a class model's)
    or textures/<name>.png (the terrain's)."""
    names = []
    for image in doc.get("images", []):
        found = IMAGE.fullmatch(image.get("uri", ""))
        if found and found.group(2) not in names:
            names.append(found.group(2))
    return names


def vertices(path: Path) -> str:
    """A hash of a model's vertex positions, in the order the file has them."""
    import gltf_read
    document = gltf_read.read(path)
    hasher = hashlib.sha256()
    for node in document.list("nodes"):
        if "mesh" in node:
            for primitive in document.list("meshes")[node["mesh"]]["primitives"]:
                for position in document.accessor(primitive["attributes"]["POSITION"]):
                    hasher.update(struct.pack("<3f", *position))
    return hasher.hexdigest()


def skeleton(path: Path) -> dict[int, tuple]:
    """A model's joints by game number (nodes named joint_NNN) -> inverse bind matrix."""
    import gltf_read
    document = gltf_read.read(path)
    if not document.list("skins"):
        return {}
    skin = document.list("skins")[0]
    matrices = document.accessor(skin["inverseBindMatrices"]) if "inverseBindMatrices" in skin else []
    out = {}
    for slot, j in enumerate(skin["joints"]):
        found = re.fullmatch(r"joint_(\d{3})", document.list("nodes")[j].get("name", ""))
        if found and slot < len(matrices):
            out.setdefault(int(found.group(1)), matrices[slot])
    return out


def same_skeleton(pack: dict, level: dict) -> bool:
    """A pack's model fits a level's class: the level's joints, each with its bind pose."""
    return bool(level) and all(n in pack and all(abs(a - b) < 1e-4 for a, b in zip(pack[n], m))
                               for n, m in level.items())


def class_textures(levels: Path, level: int) -> dict[tuple[str, int], list[str]]:
    """Each class model of a level, and its terrain (("terrain", 0)) -> the level textures it draws
    with, in its file's order."""
    manifest = read_json(levels / f"level_{level:02}" / "manifest.json")
    out = {}
    terrain = manifest.get("terrain")
    if isinstance(terrain, str) and (levels / f"level_{level:02}" / terrain).is_file():
        out[("terrain", 0)] = model_textures(glb_parts((levels / f"level_{level:02}" / terrain).read_bytes())[0])
    for kind, classes in manifest.get("classes", {}).items():
        for number, entry in classes.items():
            mesh = entry.get("mesh") if isinstance(entry, dict) else None
            if mesh and (levels / f"level_{level:02}" / mesh).is_file():
                out[(kind, int(number))] = model_textures(glb_parts((levels / f"level_{level:02}" / mesh)
                                                                    .read_bytes())[0])
    return out


def originals(files, levels: Path) -> dict:
    """What each texture and model among FILES (pack paths -> bytes) replaces in LEVELS, the levels
    they were made from: the "originals" a pack records so that it applies to the other disc too.

    The two discs differ a little in some pictures (Ratchet's own skin among them), so a texture also
    records where the level's models use it ("used_by": kind, class, place in the model's list of
    textures, the list's length) and its size, and a model the textures its class has: on the other
    disc the same class's model names its version of each picture in the same place."""
    out, used = {}, {}
    for rel in sorted(files):
        texture, model, terrain = TEXTURE.match(rel), MODEL.match(rel), TERRAIN.match(rel)
        if terrain:
            # The terrain: matched on the other disc by its vertices (the two discs' are the same).
            level = levels / f"level_{terrain.group(1)}"
            original = level / (read_json(level / "manifest.json").get("terrain") or "terrain.glb")
            if not original.is_file():
                continue
            doc, _ = glb_parts(files[rel])
            names = {name: digest.sha256(level / "textures" / f"{name}.png") for name in model_textures(doc)
                     if (level / "textures" / f"{name}.png").is_file()}
            out[rel] = {"kind": "terrain", "class": None, "vertices": vertices(original), "textures": names,
                        "class_textures": model_textures(glb_parts(original.read_bytes())[0])}
        elif texture:
            level = int(texture.group(1))
            original = levels / f"level_{level:02}" / "textures" / f"{texture.group(2)}.png"
            if not original.is_file():
                out[rel] = {"new": True}
                continue
            import pngio
            data = original.read_bytes()
            if level not in used:
                used[level] = class_textures(levels, level)
            out[rel] = {"sha256": sha256(data), "size": list(pngio.size(data)),
                        "used_by": [[kind, number, names.index(texture.group(2)), len(names)]
                                    for (kind, number), names in sorted(used[level].items())
                                    if texture.group(2) in names]}
        elif model:
            level = levels / f"level_{model.group(1)}"
            original = level / rel.split("/", 1)[1]
            if not original.is_file():
                continue
            doc, _ = glb_parts(files[rel])
            names = {}
            for name in model_textures(doc):
                picture = level / "textures" / f"{name}.png"
                if picture.is_file():         # a level texture (the model's own pictures are not)
                    names[name] = digest.sha256(picture)
            out[rel] = {"kind": model.group(2), "class": int(model.group(3)), "vertices": vertices(original),
                        "textures": names, "class_textures": model_textures(glb_parts(original.read_bytes())[0])}
    return out


class Target:
    """The levels a stack is for: their disc, and each level's textures by picture."""

    def __init__(self, levels: Path):
        import assets
        self.index = assets.LevelsIndex(Path(levels))
        if not self.index.manifests:
            raise PackError(f"{levels} holds no levels this OpenRAC reads: get the levels ready first")
        self.levels = self.index.levels
        self.version = self.index.version
        self.game = self.index.game or GAME
        self._names = None

    @property
    def names(self) -> dict[tuple[int, str], str]:
        """(level, name) -> picture hash. Made when first asked for: it hashes every level texture
        (27,000 files for rac3), and a stack with no textures to place, as Play's with no mods on,
        must not wait for that."""
        if self._names is None:
            self._names = {place: picture for picture, places in self.index.by_hash().items() for place in places}
        return self._names

    def places(self, picture: str) -> list[tuple[int, str]]:
        return self.index.by_hash().get(picture, [])

    def in_level(self, level: int, picture: str) -> str | None:
        return next((n for lv, n in self.places(picture) if lv == level), None)

    def model(self, level: int, kind: str, class_id: int | None) -> str | None:
        """A class model's file in a level (kind "terrain": the level's terrain), or None."""
        if kind == "terrain":
            terrain = self.index.manifests.get(level, {}).get("terrain")
            return terrain if isinstance(terrain, str) else None
        entry = self.index.manifests.get(level, {}).get("classes", {}).get(kind, {}).get(str(class_id))
        return entry.get("mesh") if entry else None

    def textures_of(self, level: int, kind: str, class_id: int) -> list[str]:
        """The level textures a class model here draws with, in its file's order."""
        mesh = self.model(level, kind, class_id)
        path = self.levels / f"level_{level:02}" / mesh if mesh else None
        return model_textures(glb_parts(path.read_bytes())[0]) if path is not None and path.is_file() else []

    def size(self, level: int, name: str) -> list[int] | None:
        import pngio
        path = self.levels / f"level_{level:02}" / "textures" / f"{name}.png"
        return list(pngio.size(path.read_bytes())) if path.is_file() else None

    def counterpart(self, level: int, entry: dict) -> str | None:
        """The texture here that takes the place of a picture the other disc has a version of its
        own of: the one its class models name where the original's name it (one answer only), of
        the original's size."""
        found = set()
        for kind, number, at, count in entry.get("used_by", []):
            names = self.textures_of(level, kind, number)
            if len(names) == count:
                found.add(names[at])
        if len(found) != 1:
            return None
        name = found.pop()
        return name if self.size(level, name) == entry.get("size") else None


def cross_disc(root: Path, manifest: dict, target: Target) -> tuple[dict, list[str]]:
    """A pack made from the other disc's levels, for TARGET: target path -> a file or bytes, and what
    was left out, each with why."""
    files = layer_files(root)
    recorded = manifest.get("originals") if isinstance(manifest.get("originals"), dict) else {}
    out, skipped = {}, []
    # Textures: wherever the target has the original picture.
    edited = {}                               # original picture -> {level: replacement}
    unknown = {}                              # replacement's hash -> [(level, name, file)]: no original recorded
    for rel, path in files.items():
        texture = TEXTURE.match(rel)
        if not texture:
            continue
        entry = recorded.get(rel, {})
        if entry.get("new") or "_ovr_" in texture.group(2):
            continue                          # a model's own picture: it goes with the model
        if isinstance(entry.get("sha256"), str):
            edited.setdefault(entry["sha256"], {})[int(texture.group(1))] = path
        else:
            unknown.setdefault(digest.sha256(path), []).append((int(texture.group(1)), texture.group(2), path))
    for picture, by_level in edited.items():
        places = target.places(picture)
        for lv, name in places:
            out[f"level_{lv:02}/textures/{name}.png"] = by_level.get(lv) or next(iter(by_level.values()))
        if places:
            continue
        # This disc's version of the picture differs: where the same class models use it instead.
        for lv, path in sorted(by_level.items()):
            name = target.counterpart(lv, recorded.get(f"level_{lv:02}/textures/{path.stem}.png", {}))
            if name is not None:
                out[f"level_{lv:02}/textures/{name}.png"] = path
            else:
                skipped.append(f"level_{lv:02}/textures/{path.stem}.png (no level here has that picture)")
    for group in unknown.values():
        # A pack from before originals were recorded: the names it replaces must be one picture here.
        pictures = {target.names.get((lv, name)) for lv, name, _ in group}
        if len(pictures) == 1 and None not in pictures:
            edited.setdefault(pictures.pop(), {}).update({lv: path for lv, _, path in group})
            for lv, name in target.places(target.names[(group[0][0], group[0][1])]):
                out[f"level_{lv:02}/textures/{name}.png"] = group[0][2]
        else:
            skipped += [f"level_{lv:02}/textures/{name}.png (not the same picture here)" for lv, name, _ in group]
    # Models: by class, where the level has it with the same skeleton; the terrain where the level's
    # has the same vertices.
    for rel, path in files.items():
        model, terrain = MODEL.match(rel), TERRAIN.match(rel)
        if model:
            level, kind, class_id = int(model.group(1)), model.group(2), int(model.group(3))
        elif terrain:
            level, kind, class_id = int(terrain.group(1)), "terrain", None
        else:
            continue
        mesh = target.model(level, kind, class_id)
        if not mesh:
            skipped.append(f"{rel} (the level has no " + ("terrain" if terrain else "such class") + " here)")
            continue
        entry = recorded.get(rel, {})
        theirs = skeleton(target.levels / f"level_{level:02}" / mesh)
        if theirs:
            fits = same_skeleton(skeleton(path), theirs)
        else:
            fits = entry.get("vertices") == vertices(target.levels / f"level_{level:02}" / mesh)
        if not fits:
            skipped.append(f"{rel} (" + ("the level's terrain is another" if terrain else "the class is another model")
                           + " here)")
            continue
        doc, binary = glb_parts(path.read_bytes())
        names, missing = {}, []
        for name in model_textures(doc):
            own = files.get(f"level_{level:02}/textures/{name}.png")
            if name.startswith("metal_"):
                names[name] = name            # each level's own chrome and glass maps
            elif own is not None and (recorded.get(own.relative_to(root).as_posix(), {}).get("new")
                                      or "_ovr_" in name):
                out[f"level_{level:02}/textures/{name}.png"] = own
                names[name] = name
            else:
                picture = entry.get("textures", {}).get(name) \
                    or recorded.get(f"level_{level:02}/textures/{name}.png", {}).get("sha256")
                if picture is None and not recorded and target.names.get((level, name)):
                    names[name] = name        # a pack from before originals: by name
                    continue
                here = target.in_level(level, picture) if picture else None
                theirs = target.textures_of(level, kind, class_id)
                ours = entry.get("class_textures", [])
                if here is None and name in ours and len(ours) == len(theirs):
                    here = theirs[ours.index(name)]   # this disc's version of the class's picture
                if here is not None:
                    names[name] = here
                elif picture in edited:       # not in this level here, but the pack has its picture
                    data = next(iter(edited[picture].values())).read_bytes()
                    names[name] = f"{kind}_ovr_{sha256(data)[:16]}"
                    out[f"level_{level:02}/textures/{names[name]}.png"] = data
                else:
                    missing.append(name)
        if missing:
            skipped.append(f"{rel} (draws with {', '.join(missing)}, a picture this level does not have here)")
            continue
        if any(old != new for old, new in names.items()):
            for image in doc.get("images", []):
                found = IMAGE.fullmatch(image.get("uri", ""))
                if found and found.group(2) in names:
                    image["uri"] = f"{found.group(1)}{names[found.group(2)]}.png"
            for material in doc.get("materials", []):
                if material.get("name") in names:
                    material["name"] = names[material["name"]]
            out[f"level_{level:02}/{mesh}"] = glb_join(doc, binary)
        else:
            out[f"level_{level:02}/{mesh}"] = path
    for rel, path in files.items():
        if AUDIO.match(rel):
            out[rel] = path                   # known by what it is, on either disc
        elif not TEXTURE.match(rel) and not MODEL.match(rel) and not TERRAIN.match(rel):
            skipped.append(f"{rel} (it belongs to the other disc's level data)")
    return out, skipped


# What a pack changes of the game itself, not only of how it looks: the level's own files, and the
# lists that put them on the disc. A party has to agree on these (the multiplayer mod compares them);
# textures, models and terrain draw in the port only, and are each player's own.
GAMEPLAY_FILES = re.compile(r"(?:level_\d{2}/(?:gameplay_\w+\.wad|(?:core|index|header)_\w+\.bin)|patches\.tsv|virtual\.tsv)")


def layer_record(name: str, ident: str, root: Path, manifest, changes_game: bool) -> dict:
    """A layer as stack.json says it. A digest is of what the pack holds, not of what this disc took
    of it, so one pack is one number on either disc; only a pack that changes the game has one."""
    record = {"id": ident, "name": name, "gameplay": changes_game}
    if isinstance(manifest, dict) and isinstance(manifest.get("pack_version"), str):
        record["version"] = manifest["pack_version"]
    if changes_game:
        hasher = hashlib.sha256()
        if isinstance(manifest, dict) and "map" in manifest:
            hasher.update(json.dumps(manifest["map"], sort_keys=True).encode())
        for rel, path in sorted(layer_files(root).items()):
            if GAMEPLAY_FILES.fullmatch(rel):
                hasher.update(f"{rel} {digest.sha256(path)}\n".encode())
        record["digest"] = hasher.hexdigest()
    return record


def write_layers(layers, target, temporary: Path) -> dict:
    """Compose one isolated world from ordered layers; no destination shares an output folder."""
    temporary.mkdir(parents=True, exist_ok=True)
    owners, patches, virtuals, notes, skipped = {}, {}, {}, [], {}
    next_virtual = 0x10000000

    def allocate_virtual(count: int) -> int:
        nonlocal next_virtual
        first = next_virtual
        while True:
            end = first + count
            if count <= 0 or end > 0xffffffff:
                raise PackError("stacked virtual sectors exceed the game's 32-bit sector address space")
            overlaps = [(row[0], row[1]) for row in virtuals.values()
                        if first < row[0] + row[1] and row[0] < end]
            if not overlaps:
                break
            first = max(old_first + old_count for old_first, old_count in overlaps)
        next_virtual = first + count
        return first

    def supersede_expanded_stream(rel: str, version: str) -> None:
        found = re.fullmatch(r"level_(\d{2})/(?:gameplay_(?:pal|ntsc)\.wad|(?:core|index)_(?:pal|ntsc)\.bin)", rel)
        if not found:
            return
        level = int(found.group(1))
        slot = 1 if "/gameplay_" in rel else 0
        previous = virtuals.pop((level, slot), None)
        if previous is None:
            return
        first, count, file, owner, logical_level, logical_slot, original_first, original_count = previous
        header_rel = f"level_{level:02}/header_{version}.bin"
        header_path = temporary / header_rel
        if header_path.is_file():
            header = bytearray(header_path.read_bytes())
            struct.pack_into("<II", header, 8 + slot * 8, original_first, original_count)
            header_path.write_bytes(header)
        if not any(k[0] == level for k in virtuals if isinstance(k, tuple) and len(k) == 2):
            for patch_key, (patch_rel, _) in list(patches.items()):
                if patch_rel == header_rel:
                    del patches[patch_key]
            header_path.unlink(missing_ok=True)
            owners.pop(header_rel, None)

    def reconcile_headers() -> None:
        """Reapply every active virtual range after a layer replaces a level header."""
        for _, (header_rel, _) in list(patches.items()):
            found = re.fullmatch(r"level_(\d{2})/header_(?:pal|ntsc)\.bin", header_rel)
            if not found:
                continue
            level = int(found.group(1))
            path = temporary / header_rel
            if not path.is_file():
                continue
            header = bytearray(path.read_bytes())
            changed = False
            for first, count, _, _, logical_level, slot, _, _ in virtuals.values():
                if logical_level == level and slot is not None:
                    struct.pack_into("<II", header, 8 + slot * 8, first, count)
                    changed = True
            if changed:
                path.write_bytes(header)
    for name, ident, root, manifest in layers:
        made = manifest if isinstance(manifest, str) else manifest.get("version", "pal")
        game = GAME if isinstance(manifest, str) else manifest.get("game", GAME)
        if target is not None and game != target.game:
            # Another game's textures and models never fit these levels.
            skipped[ident] = sorted(layer_files(root))
            notes.append(f"{name} is a pack for {games.title(game)}, not for {games.title(target.game)}: left out")
            continue
        if target is None or made == target.version:
            files = layer_files(root)
        elif ident == "packed":
            skipped[ident] = sorted(layer_files(root))
            notes.append("your packed levels were packed from the other disc's levels, so they are left "
                         "out: pack them again")
            continue
        else:
            files, skipped[ident] = cross_disc(root, manifest, target)
            if skipped[ident]:
                shown = skipped[ident][:6]
                notes.append(f"{name} was made from the other disc's levels; left out, with no match here: "
                             + "; ".join(shown) + (f"; and {len(skipped[ident]) - 6} more" if
                                                   len(skipped[ident]) > 6 else ""))
        for rel, source in files.items():
            if rel == "patches.tsv":
                for line in source.read_text(encoding="utf-8").splitlines():
                    fields = line.split("\t")
                    if line.startswith("#") or len(fields) != 3:
                        continue
                    key = (int(fields[0]), int(fields[1]))
                    supersede_expanded_stream(fields[2], made)
                    if key in patches and patches[key][1] != ident:
                        notes.append(f"{name} replaces the level file {patches[key][1]} put at sector {key[0]}")
                    patches[key] = (fields[2], ident)
                continue
            if rel == "virtual.tsv":
                for line in source.read_text(encoding="utf-8").splitlines():
                    fields = line.split("\t")
                    if line.startswith("#") or len(fields) not in (3, 7):
                        continue
                    first, count = int(fields[0]), int(fields[1])
                    if first < 0 or count <= 0 or first + count > 0xffffffff:
                        raise PackError(f"{name}: invalid virtual sector range {fields[:2]}")
                    if not FILES.fullmatch(fields[2]) or fields[2] not in files:
                        raise PackError(f"{name}: virtual sector file {fields[2]!r} is missing or invalid")
                    if len(fields) == 7:
                        level, slot, original_first, original_count = map(int, fields[3:])
                        if not (0 <= level < 19 and 0 <= slot < 4 and original_first >= 0
                                and original_count > 0):
                            raise PackError(f"{name}: invalid logical range metadata in virtual.tsv")
                        key = (level, slot)
                        if key in virtuals:
                            previous = virtuals.pop(key)
                            if previous[3] != ident:
                                notes.append(f"{name} replaces the expanded level {level:02} range from {previous[3]}")
                        first = allocate_virtual(count)
                        header_rel = f"level_{level:02}/header_{made}.bin"
                        header_path = temporary / header_rel
                        if not header_path.is_file():
                            raise PackError(f"{name}: virtual range has no {header_rel} header patch")
                        header = bytearray(header_path.read_bytes())
                        struct.pack_into("<II", header, 8 + slot * 8, first, count)
                        header_path.write_bytes(header)
                    else:
                        level = slot = original_first = original_count = None
                        key = ("range", first, count)
                    end = first + count
                    for old, previous in list(virtuals.items()):
                        old_first, old_count = previous[0], previous[1]
                        if first < old_first + old_count and old_first < end:
                            if level is not None or previous[4] is not None:
                                raise PackError(f"{name}: virtual sector ranges overlap without a safe header remap")
                            if previous[3] != ident:
                                notes.append(f"{name} replaces overlapping virtual sectors from {previous[3]}")
                            del virtuals[old]
                    virtuals[key] = (first, count, fields[2], ident, level, slot, original_first, original_count)
                continue
            if rel in owners and owners[rel] != ident:
                notes.append(f"{rel}: {name} wins over {owners[rel]}")
            if (temporary / rel).exists():
                (temporary / rel).unlink()
            if isinstance(source, bytes):
                (temporary / rel).parent.mkdir(parents=True, exist_ok=True)
                (temporary / rel).write_bytes(source)
            else:
                place(source, temporary / rel)
            owners[rel] = ident
        reconcile_headers()
    (temporary / "patches.tsv").write_text(
        "# first sector\tsectors\tfile (beside this list)\n"
        + "".join(f"{first}\t{count}\t{file}\n" for (first, count), (file, _) in sorted(patches.items())), encoding="utf-8", newline="\n")
    (temporary / "virtual.tsv").write_text(
        "# first sector\tsectors\tfile (beside this list)\n"
        + "".join(f"{first}\t{count}\t{file}"
                 + (f"\t{level}\t{slot}\t{original_first}\t{original_count}" if level is not None else "") + "\n"
                 for first, count, file, _, level, slot, original_first, original_count in
                 sorted(virtuals.values(), key=lambda row: row[0])), encoding="utf-8", newline="\n")
    changing = {owner for rel, owner in owners.items() if GAMEPLAY_FILES.fullmatch(rel)}
    changing |= {owner for _, owner in patches.values()}
    changing |= {row[3] for row in virtuals.values()}
    summary = {"format": 1, "version": target.version if target else None,
               "layers": [layer_record(name, ident, root, manifest, ident in changing or is_map(manifest))
                          for name, ident, root, manifest in layers],
               "files": dict(sorted(owners.items())), "notes": notes,
               "skipped": {k: v for k, v in skipped.items() if v}}
    (temporary / "stack.json").write_text(json.dumps(summary, indent=1) + "\n", encoding="utf-8", newline="\n")

    return summary


def stack(folder: Path | None, out: Path, packed: Path | None = None, levels: Path | None = None,
          iso: Path | None = None) -> dict:
    """Write MODS (out) from the packer's output and the enabled packs, for LEVELS (the levels the
    game will play; without them every pack goes in as it is); returns what it holds."""
    out = Path(out).resolve()
    if out.exists() and not (out / MARKER).is_file():
        raise PackError(f"{out} exists and was not made by this tool; name another folder")
    target = Target(levels) if levels is not None else None
    layers = []
    if packed is not None and Path(packed).is_dir():
        note = read_json(Path(packed) / PACKED) if (Path(packed) / PACKED).is_file() else {}
        if note.get("format", 1) > PACKED_FORMAT:
            raise PackError(f"{packed} was packed by a newer OpenRAC Editor (format {note['format']}); "
                            "update OpenRAC to play it")
        layers.append(("your packed levels", "packed", Path(packed),
                       {"game": note.get("game", GAME), "version": note.get("version", "pal")}))
    if folder is not None and Path(folder).is_dir():
        for entry in load_state(folder)["packs"]:
            if entry.get("enabled", True):
                root = Path(folder) / "packs" / entry["id"]
                manifest = read_json(root / MANIFEST)
                layers.append((manifest.get("name", entry["id"]), entry["id"], root, manifest))
    resolved = []
    for name, ident, root, manifest in layers:
        if isinstance(manifest, dict) and manifest.get("format") == AUDIO_RECIPE_PACK_FORMAT:
            import audio_recipe
            if target is not None and target.game != GAME:
                resolved.append((name, ident, root, manifest))
                continue
            if iso is None:
                raise PackError(f"{name}: the original disc is needed to prepare this audio recipe")
            try:
                root, version = audio_recipe.materialize(manifest, iso, Path(folder) / "audio-cache",
                                                         target.version if target is not None else None)
            except (OSError, ValueError) as error:
                raise PackError(f"{name}: {error}") from error
            manifest = dict(manifest, version=version, pack_version=manifest["version"])
        resolved.append((name, ident, root, manifest))
    layers = resolved
    requested_layers = list(layers)
    maps, destinations = [], []
    for name, ident, root, manifest in layers:
        if not isinstance(manifest, dict):
            continue
        settings = map_settings(manifest)
        if settings is None:
            continue
        if target is not None and (target.game != manifest.get("game")
                                   or target.version != manifest.get("version", "pal")):
            raise PackError(f'{name}: this map was made for another disc; turn it off or pack it for this disc')
        entry = {"format": 1, "id": ident, "name": name, "game": manifest["game"],
                 "version": manifest.get("version", "pal"), **settings}
        if manifest.get("format") == DESTINATION_PACK_FORMAT:
            destinations.append((entry, (name, ident, root, manifest)))
        else:
            maps.append(entry)
    if destinations and maps:
        raise PackError("Standalone maps cannot be enabled with ship destinations")
    if len(destinations) > 256:
        raise PackError("At most 256 ship destinations fit the reserved menu text IDs")
    if destinations:
        destination_ids = {entry["id"] for entry, _ in destinations}
        # Raw authoring output must not accidentally replace the original template planet.
        layers = [layer for layer in layers if layer[1] != "packed" and layer[1] not in destination_ids]
    if len(maps) > 1:
        raise PackError("Choose one map at a time: " + ", ".join(m["name"] for m in maps))
    if (out.parent / MARKER).is_file():
        # Validate the selection before replacing the legacy flat stack too.
        shutil.rmtree(out.parent)
    out.parent.mkdir(parents=True, exist_ok=True)
    temporary = Path(tempfile.mkdtemp(prefix=f".{out.name}-", dir=out.parent))
    try:
        summary = write_layers(layers, target, temporary)
        if maps:
            (temporary / "map.json").write_text(json.dumps(maps[0], indent=1, allow_nan=False) + "\n", encoding="utf-8", newline="\n")
        if destinations:
            entries = []
            for entry, layer in sorted(destinations, key=lambda pair: pair[0]["id"]):
                write_layers(layers + [layer], target, temporary / "destinations" / entry["id"])
                entries.append(entry)
            versions = {entry["version"] for entry in entries}
            if len(versions) != 1:
                raise PackError("Ship destinations must all be made for the same disc")
            registry = {"format": 1, "game": "rac1", "version": versions.pop(), "destinations": entries}
            (temporary / "destinations.json").write_text(json.dumps(registry, indent=1, allow_nan=False) + "\n", encoding="utf-8", newline="\n")
            summary["destinations"] = [{"id": m["id"], "name": m["name"]} for m in entries]
            kept = {layer["id"]: layer for layer in summary["layers"]}
            summary["layers"] = [kept.get(ident) or layer_record(name, ident, root, manifest, True)
                                 for name, ident, root, manifest in requested_layers if ident != "packed"]
            summary["notes"].append(f"{len(entries)} added ship destination(s) prepared separately from the campaign")
            (temporary / "stack.json").write_text(json.dumps(summary, indent=1) + "\n", encoding="utf-8", newline="\n")
        (temporary / MARKER).write_text("made by extractor/overrides.py stack; it is replaced each time\n", encoding="utf-8", newline="\n")
        if out.exists():
            old = Path(tempfile.mkdtemp(prefix=f".{out.name}-old-", dir=out.parent))
            file_ops.rename(out, old / out.name)
            file_ops.rename(temporary, out)
            shutil.rmtree(old)
        else:
            file_ops.rename(temporary, out)
    finally:
        if temporary.exists():
            shutil.rmtree(temporary)
    return summary


def read_json(path: Path) -> dict:
    value = util.read_json(path, lambda p, exc: PackError(f"{p} cannot be read ({exc})"))
    return value if isinstance(value, dict) else {}


ORIGINALS = ".originals"  # beside a project's textures: the extractor's own, while a preview is on


def project_textures(projects: Path, level: str) -> Path | None:
    """A level's textures folder in OpenRAC Editor's level projects: one project per level
    (projects/level_NN/levels/level_NN) or one for every level (projects/levels/level_NN)."""
    for folder in (projects / level / "levels" / level / "textures", projects / "levels" / level / "textures"):
        if folder.is_dir():
            return folder
    return None


def preview(mods: Path, projects: Path, undo: bool = False) -> dict[str, int]:
    """Shows the textures of MODS (a stacked mods folder, stack(), or one pack) in the editor's
    level projects: each level texture a pack replaces, at the pack's size, in place of the
    extractor's, which goes to textures/.originals/ (a folder the editor does not import) to come
    back with UNDO. A pack's pictures that replace no level texture (a model's own) have no place
    there and are left out. Returns {"shown", "restored", "left_out"}."""
    counts = {"shown": 0, "restored": 0, "left_out": 0}
    levels = sorted({p.name for p in projects.glob("level_*")} | {p.name for p in projects.glob("levels/level_*")})
    import progress_line
    for level in progress_line.counted("textures", levels, lambda name: int(name[6:8]) if name[6:8].isdigit() else None):
        folder = project_textures(projects, level)
        if folder is None:
            continue
        kept = folder / ORIGINALS
        if undo:
            for original in sorted(kept.glob("*.png")) if kept.is_dir() else []:
                shutil.copyfile(original, folder / original.name)
                original.unlink()
                counts["restored"] += 1
            if kept.is_dir() and not any(kept.iterdir()):
                kept.rmdir()
            continue
        for picture in sorted((mods / level / "textures").glob("*.png")):
            target = folder / picture.name
            if not target.is_file():
                counts["left_out"] += 1
                continue
            kept.mkdir(exist_ok=True)
            if not (kept / picture.name).is_file():
                shutil.copyfile(target, kept / picture.name)
            shutil.copyfile(picture, target)
            counts["shown"] += 1
    return counts


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("check").add_argument("source", type=Path)
    shown = commands.add_parser("preview", help="show a stacked mods folder's (or a pack's) textures in the "
                                                "editor's level projects; --undo puts the extractor's back")
    shown.add_argument("mods", type=Path, nargs="?")
    shown.add_argument("--projects", type=Path, required=True, help="OpenRAC Editor's level projects (a folder of "
                                                                     "per-level projects, or one project)")
    shown.add_argument("--undo", action="store_true")
    for name in ("add", "list", "enable", "disable", "move", "remove", "stack", "zip"):
        command = commands.add_parser(name)
        if name == "add":
            command.add_argument("source", type=Path)
        if name in ("enable", "disable", "move", "remove", "zip"):
            command.add_argument("id")
        if name == "move":
            command.add_argument("where", choices=("up", "down", "first", "last"))
        if name == "zip":
            command.add_argument("zip", type=Path)
        command.add_argument("--into", type=Path, required=True, help="the overrides folder")
        if name == "list":
            command.add_argument("--json", action="store_true")
        if name == "stack":
            command.add_argument("--out", type=Path, required=True, help="the folder the port's --mods reads")
            command.add_argument("--lighting-disc", type=Path, help="decode the stacked level inputs for lighting")
            command.add_argument("--disc", type=Path, help="generate audio recipes from this original disc")
            command.add_argument("--packed", type=Path, help="the level packer's output, beneath the packs")
            command.add_argument("--levels", type=Path, required=True,
                                 help="the levels the game plays (either disc's): packs made from the other "
                                      "disc's go where they match")
    args = parser.parse_args(argv)
    try:
        if args.command == "preview":
            if not args.undo and args.mods is None:
                parser.error("preview needs the mods folder (or --undo)")
            counts = preview(args.mods, args.projects, args.undo)
            if args.undo:
                print(f"Put back {counts['restored']} texture(s) the extractor wrote: {args.projects.resolve()}")
            else:
                print(f"Showing {counts['shown']} texture(s) of {args.mods} in {args.projects.resolve()}"
                      + (f"; {counts['left_out']} replace no level texture (a model's own) and are left out"
                         if counts["left_out"] else "") + ". OpenRAC Editor reimports them when its window has focus.")
            print(f"openrac-output: {args.projects.resolve()}")
            return 0
        if args.command == "check":
            manifest, used, ignored, problems = check(args.source)
            print(f"{manifest['name']}" + (f" by {manifest['author']}" if manifest.get("author") else ""))
            for level, what in describe(used).items():
                print(f"  {level}: " + ", ".join(f"{len(v)} {k}" for k, v in what.items()))
            for rel in ignored:
                print(f"  ignored: {rel} (not a file the game reads)")
            for problem in problems:
                print(f"  problem: {problem}")
            return 1 if problems else 0
        if args.command == "add":
            new, ignored, problems = add(args.source, args.into)
            for rel in ignored:
                print(f"ignored: {rel} (not a file the game reads)")
            for problem in problems:
                print(f"left out: {problem}")
            entries = load_state(args.into)["packs"]
            position = next(i for i, entry in enumerate(entries) if entry["id"] == new)
            enabled = "on" if entries[position].get("enabled", True) else "off"
            print(f"Installed {args.source.name} as {new}, {enabled}, position {position + 1} of {len(entries)}.")
            return 0
        if args.command == "stack":
            summary = stack(args.into, args.out, args.packed, args.levels, args.disc or args.lighting_disc)
            if args.lighting_disc is not None:
                from enhanced.mod_inputs import prepare_mod_inputs
                try:
                    prepare_mod_inputs(args.lighting_disc, args.out, args.levels)
                except ValueError as error:
                    raise PackError(f"cannot decode the packed lighting inputs: {error}") from error
            for note in summary["notes"]:
                print(f"note: {note}")
            added = len(summary.get('destinations', []))
            print(f"Stacked {len(summary['layers'])} layer(s), {len(summary['files'])} campaign file(s), "
                  f"{added} added destination(s): {args.out.resolve()}")
            return 0
        state = load_state(args.into)
        if args.command == "list":
            if args.json:
                print(json.dumps(state, indent=1))
            for i, entry in enumerate(state["packs"], 1):
                manifest = json.loads((args.into / "packs" / entry["id"] / MANIFEST).read_text(encoding="utf-8"))
                print(f"{i}. {entry['id']}: {manifest['name']} ({'on' if entry.get('enabled', True) else 'off'})")
            return 0
        if args.command == "remove":
            remove(args.into, args.id)
            print(f"Removed {args.id}.")
            return 0
        if args.command == "zip":
            root = args.into / "packs" / args.id
            if not (root / MANIFEST).is_file():
                raise PackError(f"no pack {args.id}")
            if args.zip.exists():
                raise PackError(f"{args.zip} already exists")
            with zipfile.ZipFile(args.zip, "w", zipfile.ZIP_DEFLATED) as z:
                for path in sorted(root.rglob("*")):
                    if path.is_file():
                        z.write(path, path.relative_to(root).as_posix())
            print(f"Wrote {args.zip}: share it only with people who own the game.")
            return 0
        if args.id not in [p["id"] for p in state["packs"]]:
            raise PackError(f"no pack {args.id}")
        if args.command == "move":
            move(state, args.id, args.where)
        else:
            for entry in state["packs"]:
                if entry["id"] == args.id:
                    entry["enabled"] = args.command == "enable"
        save_state(args.into, state)
        return 0
    except (PackError, OSError, zipfile.BadZipFile) as exc:
        import errors
        errors.say(exc, code=None if isinstance(exc, OSError) else "pack-invalid")
        print(f"overrides: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
