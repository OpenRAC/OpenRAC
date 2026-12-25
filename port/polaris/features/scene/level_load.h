// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the files that load a level share (level.cpp).

#pragma once

#include <array>
#include <cgltf.h>
#include <map>
#include <vector>

#include "assets/world/gameplay.h"
#include "common/json.h"
#include "materials/catalog.h"
#include "polaris/core/settings/atmosphere_settings.h"
#include "polaris/features/scene/gltf_file.h"
#include "polaris/features/scene/level.h"
#include "polaris/features/scene/level_read_ahead.h"

namespace openrac::scene {

namespace fs = std::filesystem;

// A class's model, its scale, and whether the model is the stand-in box.
struct ClassModel {
    std::uint32_t model;
    float scale;
    bool box;
};

// What the steps of load_level share: the level's files, and what its classes gave.
struct LevelLoad {
    // A load of the level in `level_dir` into `level`, with a mod's placements file
    // `mod_placements` (empty for none); `why` says why it failed.
    LevelLoad(
        const fs::path& level_dir,
        const fs::path& mod_placements,
        LevelData& level,
        std::string& why
    )
        : dir(level_dir),
          edited(mod_placements),
          out(level),
          error(why) {}

    // The level's folder.
    const fs::path& dir;
    // A mod's placements file; empty for none.
    const fs::path& edited;
    // The level being read.
    LevelData& out;
    // Why the load failed.
    std::string& error;
    // The level's manifest.
    json::Value manifest;
    // A rac1 level's pvs.json as parsed; null when there is none.
    json::Value pvs;
    // The tie, shrub and moby classes, by class number.
    std::map<int, ClassModel> ties;
    std::map<int, ClassModel> shrubs;
    std::map<int, ClassModel> mobys;
    // The tie classes' relighting data (format 16), by class: their entry in tie_relight_classes;
    // the shrub classes' normals (format 17): their entry in shrub_relight_classes.
    std::map<int, int> tie_relight_class;
    std::map<int, int> shrub_relight_class;
    // The shrub classes' billboard fade distances ("billboard_fade", -1 none), and whether every
    // class has one.
    std::map<int, int> billboard_fades;
    bool fades_known = true;
    // The shrub classes' billboard sprites (a "billboard" with a "mesh"), by class.
    std::map<int, std::uint32_t> billboard_models;
    // The box model every class without a mesh shares, once one is added.
    std::optional<std::uint32_t> box;
    // probe-emission.json, and the moby classes it opts into the bake as static scenery.
    json::Value emission_edits;
    std::vector<int> emission_statics;
    assets::DobboBuildingScenery dobbo_buildings;
    // The level's placements file and what it holds, then the mod's placements.
    std::string placements_file;
    json::Value placements;
    json::Value edits;
};

// A level file's path, or a mod's file in its place: the same path under one of
// LevelData::mod_roots, then under LevelData::overrides, when the file is there. `overridden`
// counts the files taken.
fs::path override_of(const fs::path& path, const LevelData& level, int* overridden);

// With a texture pack: the level's textures looked up in it all at once, on several threads, so
// that its big pictures are decoded side by side, not one after another while the level loads.
// A PCSX2 pack's pictures stay in its cache until release_held() (load_level), however full.
void read_pack_pictures_ahead(const fs::path& dir);

// Returns the index in LevelData::images of the texture at `requested` (or a mod's in its place),
// reading it the first time and adding its pack picture, identity and translucency. -1 when it
// cannot be read.
int image_index(const fs::path& requested, LevelData& level);

// Returns the index of a material of `level` equal to `m`, emission intent and slot included;
// -1 when there is none.
int find_material(const LevelData& level, const Material& m);

// Shares equivalent decoded materials only when their exported slot identities agree.
int material_index(
    const cgltf_primitive& primitive, const cgltf_data& data, const fs::path& base, LevelData& level
);

// Returns the primitive's first accessor of `type` (set 0), or null when it has none.
const cgltf_accessor* attribute(const cgltf_primitive& p, cgltf_attribute_type type);

// Reads a placement's 16-number matrix from `value` into `out`. False when it does not have 16
// numbers.
bool read_matrix(const json::Value& value, Mat4& out);

// A colour per class number, for boxes: the golden-ratio hue walk the
// OpenRAC Editor's level export uses for its markers.
std::array<float, 4> class_colour(int class_id);

// Grows the box from `low` to `high` to hold `p`.
void grow(Vec3& low, Vec3& high, const Vec3& p);

// A tie's or shrub's draw distance as Ratchet & Clank's loader and renderer leave it
// (LevelData::draw_distances): `stored` is the placement's, `fade` the shrub class's billboard fade
// distance (-1 none). A placement without one is drawn as far as any.
float game_draw_distance(Layer layer, const json::Value& stored, int fade);

// Reads the level's atmosphere.json, or null when there is none or it is malformed (logged).
std::shared_ptr<const renderer::AtmosphereSettings> read_atmosphere(const fs::path& path);

// The tie, shrub and moby class tables of `load`, by their key in the manifest's "classes".
std::array<std::pair<const char*, std::map<int, ClassModel>*>, 3> class_families(LevelLoad& load);

// Starts `out` afresh for `dir`, with the native mods' folders in `mod_roots` that exist and the
// folder of a mod's placements file `edited` as the override folder, all as absolute paths.
void start_level(
    LevelData& out,
    const fs::path& dir,
    const fs::path& edited,
    const std::vector<fs::path>& mod_roots
);

// Reads directional-lighting.json, when the level or a mod has one: the two lights' defaults.
void read_lighting(const fs::path& dir, LevelData& out);

// Going Commando's gameplay loader reads radial gravity and its centre from the world header.
// The first section pointer locates that header. Older exports may omit the gameplay file.
void read_gravity_centre(const fs::path& dir, LevelData& out);

// The review camera evaluates the same authored fog and hero-light volumes as the game.
void read_environment_transitions(const fs::path& dir, LevelData& out, std::string_view version);

// Use the stock gameplay that the stock placement indices refer to.
bool read_destructible_scenery(LevelLoad& load);

// Whether `format`, the manifest format of the level in `dir`, is one this build reads; when it is
// not, `error` says why.
bool format_read(int format, const fs::path& dir, std::string& error);

// Reads a rac1 level's PVS grid, only when pvs.json matches this export's game, version and level.
// Optional extension: older exports remain readable and draw conservatively.
void read_pvs(LevelLoad& load);

// Reads the light sets: per set four vectors (two colours, two directions) of four numbers.
// Anything but 16 sets of 16 numbers is not the game's light sets, and is left out.
void read_light_sets(const json::Value& manifest, LevelData& out);

// Reads the sky: its panorama, its background colour and its shells' mesh. False, with the error
// set, when the mesh cannot be read.
bool read_sky(LevelLoad& load);

// Reads the terrain, one model with one primitive per fragment. False, with the error set, when it
// cannot be read.
bool read_terrain(LevelLoad& load);

// Loads every tie, shrub and moby class the manifest lists. False, with the error set, when a mesh
// cannot be read.
bool read_classes(LevelLoad& load);

// Reads each mod's classes.json (its assets' level_NN, MODS.md section 3): it adds classes, or
// replaces the level's of the same id, in the manifest's "classes" form; its meshes are read from
// the mod's folder by the same path. The last mod in the list first, so the first wins. False,
// with the error set, when a file or a class cannot be read.
bool read_mod_classes(LevelLoad& load);

// Imports the moby classes the level takes from other levels (the editor's classes.tsv beside the
// edited placements, "class<TAB>level" lines; rac1/host/foreign_class.c runs them): each class's
// model as its own level's manifest has it.
void import_classes(LevelLoad& load);

// Reads the level's placements and a mod's placements file, whose lists stand for the level's
// own. False, with the error set, when either does not parse.
bool read_placements(LevelLoad& load);

// Reads the mod's animated.json: creator-authored spinning scenery lives in the mod folder; the
// retail manifests and placements do not know about this optional, mod-only stream. False, with
// the error set, when the file or one of its objects is not valid.
bool read_animated(LevelLoad& load);

// Places the instances of each family, from the mod's list when it has one. False, with the
// error set, when a placement has no 4 x 4 matrix.
bool place_instances(LevelLoad& load);

}  // namespace openrac::scene
