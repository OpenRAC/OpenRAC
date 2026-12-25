// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The parts of a level's file: its light, sky, terrain, scenery and moby classes, with the classes of
// mods.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <format>
#include <fstream>
#include <limits>
#include <map>
#include <stb_image.h>
#include <vector>

#include "assets/world/gameplay.h"
#include "common/json.h"
#include "common/log.h"
#include "materials/catalog.h"
#include "polaris/core/settings/atmosphere_settings.h"
#include "polaris/core/settings/shadow_settings.h"
#include "polaris/features/scene/level.h"
#include "polaris/features/scene/level_load.h"

namespace openrac::scene {

namespace fs = std::filesystem;

namespace {

// Reads a light's vector `value` into `output`: three numbers each between `min` and 1. True
// when it is absent (`output` keeps its default) or read; false when it is malformed.
bool read_light_vector(const json::Value& value, std::optional<Vec3>& output, double min) {
    // An absent vector keeps the default.
    if (value.is_null()) {
        return true;
    }

    // A vector is three numbers.
    if (!value.is_array() || value.items().size() != 3) {
        return false;
    }

    Vec3 vector{};

    // Each component has to lie between `min` and 1.
    for (unsigned i = 0; i < vector.size(); ++i) {
        const auto component = value[i].number(-2);

        // A component out of range, or not a number, fails the light.
        if (!(component >= min && component <= 1)) {
            return false;
        }

        vector[i] = static_cast<float>(component);
    }

    output = vector;

    return true;
}

// Makes a light's `direction`, when it has one, a unit vector; false when it is of about zero
// length.
bool normalise_direction(std::optional<Vec3>& direction) {
    // A light without a direction keeps the default.
    if (!direction) {
        return true;
    }

    const float norm = std::sqrt(renderer::dot(*direction, *direction));

    // A direction of about zero length has no direction.
    if (norm < 1e-4f) {
        return false;
    }

    // Divide each component by the length.
    for (float& component : *direction) {
        component /= norm;
    }

    return true;
}

// Reads one light of directional-lighting.json. An absent light gives the defaults; an empty result
// when a field is out of range or malformed.
std::optional<DirectionalLightDefaults> read_directional_light(const json::Value& light) {
    DirectionalLightDefaults result;

    // A light the file leaves out keeps every default.
    if (light.is_null()) {
        return result;
    }

    // Anything but an object is malformed.
    if (!light.is_object()) {
        return std::nullopt;
    }

    const auto& intensity = light["intensity"];
    const double gain = intensity.is_null() ? 1. : intensity.number(-1);

    // The intensity, colour and direction have to be in range.
    if (!(gain >= 0 && gain <= DirectionalLightDefaults::kMaxIntensity)
        || !read_light_vector(light["colour"], result.colour, 0)
        || !read_light_vector(light["direction"], result.direction, -1)) {
        return std::nullopt;
    }

    // A direction is made a unit vector; one of about zero length has no direction.
    if (!normalise_direction(result.direction)) {
        return std::nullopt;
    }

    result.intensity = static_cast<float>(gain);

    // A shadow distance, when given, has to lie in the renderer's range.
    if (const auto& shadow = light["shadow_distance"]; !shadow.is_null()) {
        const auto distance = shadow.number();

        // A distance out of range fails the light.
        if (!(distance >= renderer::kMinDirectionalShadowDistance
              && distance <= renderer::kMaxDirectionalShadowDistance)) {
            return std::nullopt;
        }

        result.shadow_distance = static_cast<float>(distance);
    }

    return result;
}

// Reads atmosphere profile `doc`'s quality and skybox colour into `result`; false, logged against
// `path`, when one is invalid.
bool read_atmosphere_choices(
    const json::Value& doc, const fs::path& path, renderer::AtmosphereSettings& result
) {
    // The quality, when given, is one of the renderer's quality names.
    if (const auto& quality = doc["quality"]; !quality.is_null()) {
        const auto& keys = renderer::kVolumetricQualityKeys;

        const auto match = std::ranges::find_if(keys, [&](std::string_view key) {
            return key == quality.string();
        });

        // An unknown name fails the profile.
        if (match == std::end(keys)) {
            log::warn("{}: invalid atmosphere quality", path.string());
            return false;
        }

        result.quality = static_cast<renderer::VolumetricQuality>(match - std::begin(keys));
    }

    // skybox_colour, when given, is a boolean.
    if (const auto& colour = doc["skybox_colour"]; !colour.is_null()) {
        // Anything but a boolean fails the profile.
        if (colour.type() != json::Value::Type::Bool) {
            log::warn("{}: skybox_colour must be a boolean", path.string());
            return false;
        }

        result.skybox_colour = colour.boolean();
    }

    return true;
}

// Reads atmosphere profile `doc`'s numbers into `result`; false, logged against `path`, when one
// is out of its range.
bool read_atmosphere_numbers(
    const json::Value& doc, const fs::path& path, renderer::AtmosphereSettings& result
) {
    const struct {
        const char* key;
        float& output;
        float min, max;
    } fields[] = {
        {"haze", result.haze, 0, 4},
        {"distance", result.distance, 10, 2000},
        {"depth_falloff", result.depth_falloff, 0, 8},
        {"height_density", result.height_density, 0, 1},
        {"base_height", result.base_height, -100'000, 100'000},
        {"height_falloff", result.height_falloff, 0, 4},
        {"sun_strength", result.sun_strength, 0, 1},
        {"jitter_size", result.jitter_size, 0, 1},
        {"anisotropy", result.anisotropy, -.8f, .8f},
    };

    // Each number the file gives has to lie in its field's range.
    for (const auto& field : fields) {
        const auto& entry = doc[field.key];

        // A field the file leaves out keeps its default.
        if (entry.is_null()) {
            continue;
        }

        const double number = entry.number(std::numeric_limits<double>::quiet_NaN());

        // A number out of range, or not a number, fails the profile.
        if (!(number >= field.min && number <= field.max)) {
            log::warn("{}: invalid atmosphere {}", path.string(), field.key);
            return false;
        }

        field.output = static_cast<float>(number);
    }

    return true;
}

}  // namespace

std::shared_ptr<const renderer::AtmosphereSettings> read_atmosphere(const fs::path& path) {
    std::error_code ignored;

    // A level without the file has no atmosphere profile.
    if (!fs::is_regular_file(path, ignored)) {
        return {};
    }

    json::Value doc;
    std::string error;

    // A file that does not parse is logged and ignored.
    if (!json::parse_file(path.string(), doc, error)) {
        log::warn("{}: {}", path.string(), error);
        return {};
    }

    // Only version 1 of the profile is read.
    if (doc["version"].number() != 1) {
        log::warn("{}: expected atmosphere profile version 1", path.string());
        return {};
    }

    renderer::AtmosphereSettings result;

    // The quality and skybox colour, then each number, when given, must be valid.
    if (!read_atmosphere_choices(doc, path, result)
        || !read_atmosphere_numbers(doc, path, result)) {
        return {};
    }

    log::info("loaded atmosphere profile {}", path.string());

    return std::make_shared<const renderer::AtmosphereSettings>(result);
}

std::array<std::pair<const char*, std::map<int, ClassModel>*>, 3> class_families(LevelLoad& load) {
    return {{{"tie", &load.ties}, {"shrub", &load.shrubs}, {"moby", &load.mobys}}};
}

namespace {

// Loads the model a manifest entry names (or a mod's in its place); empty, with the error set, when
// it cannot be read.
std::optional<std::uint32_t> model_at(LevelLoad& load, const json::Value& file) {
    // An entry that is not a file name names no model.
    if (!file.is_string()) {
        return std::nullopt;
    }

    return load_model(
        override_of(load.dir / file.string(), load.out, &load.out.overridden_models),
        load.out,
        load.error
    );
}

}  // namespace

void start_level(
    LevelData& out,
    const fs::path& dir,
    const fs::path& edited,
    const std::vector<fs::path>& mod_roots
) {
    out = LevelData{};
    out.dir = dir;

    // Keep the native mods' folders that exist, as absolute paths.
    for (const fs::path& root : mod_roots) {
        std::error_code ignored;

        // A mod without a folder for this level adds nothing.
        if (fs::is_directory(root, ignored)) {
            out.mod_roots.push_back(fs::absolute(root, ignored));
        }
    }

    // A mod's placements file makes its folder the level's override folder.
    if (!edited.empty()) {
        std::error_code ignored;

        // Only when that folder exists.
        if (fs::is_directory(edited.parent_path(), ignored)) {
            out.overrides = fs::absolute(edited.parent_path(), ignored);
        }
    }
}

namespace {

// Sets the bake and fill switches and the main and fill lights' defaults from `lighting`, a good
// directional-lighting.json at `path`; a light that does not read is logged and keeps the defaults.
void read_lighting_defaults(const json::Value& lighting, const fs::path& path, LevelData& out) {
    out.fill_light = lighting["fill_light"].boolean();
    out.bake_directional_lights = true;
    out.ship_shadows = lighting["ship_shadows"].boolean(out.fill_light);

    if (const auto& cascades = lighting["shadow_cascades"]; !cascades.is_null()) {
        const double main = cascades["main"].number(-1);
        const double fill = cascades["fill"].number(-1);

        if (main >= 1 && fill >= 0 && main + fill <= renderer::kDirectionalCascadeSlots
            && std::floor(main) == main && std::floor(fill) == fill) {
            out.directional_shadow_cascades =
                renderer::DirectionalShadowCascades{static_cast<int>(main), static_cast<int>(fill)};
        } else {
            log::warn("{}: invalid shadow cascade allocation", path.string());
        }
    }

    constexpr std::array kNames{"main", "fill"};

    // The main light, then the fill light.
    for (unsigned i = 0; i < kNames.size(); ++i) {
        // A light that reads keeps its settings; a bad one is logged and keeps the defaults.
        if (auto light = read_directional_light(lighting[kNames[i]])) {
            out.directional_lights[i] = *light;
        } else {
            log::warn("{}: invalid {} light defaults", path.string(), kNames[i]);
        }
    }
}

}  // namespace

void read_lighting(const fs::path& dir, LevelData& out) {
    const auto lighting_path = override_of(dir / "directional-lighting.json", out, nullptr);
    std::error_code lighting_error;

    // Without the file the lights keep their defaults.
    if (!fs::is_regular_file(lighting_path, lighting_error)) {
        return;
    }

    json::Value lighting;
    std::string parse_error;

    // A file that does not parse, is not version 1 or has no boolean fill_light is logged and
    // ignored.
    if (!json::parse_file(lighting_path.string(), lighting, parse_error)) {
        log::warn("{}: {}", lighting_path.string(), parse_error);
    } else if (lighting["version"].number() != 1
               || lighting["fill_light"].type() != json::Value::Type::Bool) {
        // The version or fill_light is wrong.
        log::warn("{}: expected version 1 and a boolean fill_light", lighting_path.string());
    } else {
        // A good file: the fill light switch, then the main and fill lights.
        read_lighting_defaults(lighting, lighting_path, out);
    }
}

void read_gravity_centre(const fs::path& dir, LevelData& out) {
    if (out.game != "rac2") {
        return;
    }

    std::ifstream file(
        override_of(dir / "bake-inputs/gameplay.bin", out, nullptr), std::ios::binary
    );
    std::uint32_t header = 0;

    if (!file.read(reinterpret_cast<char*>(&header), sizeof(header)) || header < 0xA0) {
        return;
    }

    constexpr std::streamoff kGravityOffset = 0x2C;

    file.seekg(static_cast<std::streamoff>(header) + kGravityOffset);
    std::array<std::uint32_t, 4> gravity{};

    if (!file.read(reinterpret_cast<char*>(gravity.data()), sizeof(gravity)) || gravity[0] == 0) {
        return;
    }

    const Vec3 centre{
        std::bit_cast<float>(gravity[1]),
        std::bit_cast<float>(gravity[2]),
        std::bit_cast<float>(gravity[3])
    };

    if (std::ranges::all_of(centre, [](float axis) { return std::isfinite(axis); })) {
        out.gravity_centre = centre;
    }
}

void read_environment_transitions(const fs::path& dir, LevelData& out, std::string_view version) {
    const auto* disc = assets::find_version(out.game + "/" + std::string(version));

    if (!disc || disc->game == assets::Game::Rac4) {
        return;
    }

    const auto path = override_of(dir / "bake-inputs/gameplay.bin", out, nullptr);
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();

    if (size <= 0 || size > 64 * 1024 * 1024 || !file.seekg(0)) {
        return;
    }

    std::vector<assets::u8> bytes(static_cast<std::size_t>(size));

    if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))) {
        return;
    }

    try {
        out.environment_transitions = assets::read_env_transitions({disc->game, bytes}).transitions;
    } catch (const assets::AssetError& error) {
        log::warn("{}: could not read review environment volumes: {}", path.string(), error.what());
    }
}

bool read_destructible_scenery(LevelLoad& load) {
    if (assets::dobbo_building_transport_version(load.out.game, load.out.level) == 0) {
        return true;
    }

    const auto path = load.dir / "bake-inputs/gameplay.bin";

    if (!fs::is_regular_file(path)) {
        load.error = std::format(
            "{}: missing gameplay data for destructible scenery; re-export the level before baking",
            path.string()
        );
        return false;
    }

    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();

    if (size < 0 || !file.seekg(0)) {
        load.error = std::format("{}: could not open gameplay data", path.string());
        return false;
    }

    std::vector<assets::u8> bytes(static_cast<std::size_t>(size));

    if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))) {
        load.error = std::format("{}: could not read gameplay data", path.string());
        return false;
    }

    try {
        load.dobbo_buildings = assets::read_dobbo_building_scenery(bytes);
        return true;
    } catch (const assets::AssetError& error) {
        load.error = std::format("{}: {}", path.string(), error.what());
        return false;
    }
}

bool format_read(int format, const fs::path& dir, std::string& error) {
    // Newer levels than the game: the game is the old part, and reading the levels again would not
    // help.
    if (format > kManifestFormatNewest) {
        error = std::format(
            "{}: manifest format {}, newer than this game "
            "reads ({}): build the game again",
            dir.string(),
            format,
            kManifestFormatNewest
        );
        return false;
    }

    // Older levels than this viewer reads.
    if (format < kManifestFormat) {
        error = std::format(
            "{}: manifest format {} (this viewer reads {})",
            dir.string(),
            format,
            kManifestFormatNewest
        );
        return false;
    }

    return true;
}

void read_pvs(LevelLoad& load) {
    const json::Value& manifest = load.manifest;
    std::string pvs_error;

    // Anything but a pvs.json that matches the export leaves the level without a grid.
    if (manifest["game"].string() != "rac1"
        || !json::parse_file((load.dir / "pvs.json").string(), load.pvs, pvs_error)
        || load.pvs["format"].number() != 1 || load.pvs["game"].string() != "rac1"
        || load.pvs["version"].string() != manifest["version"].string()
        || load.pvs["level"].number(-1) != load.out.level
        || load.pvs["grid"].string() != "pvs.bin") {
        return;
    }

    std::ifstream file(load.dir / "pvs.bin", std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    auto& grid = load.out.pvs.grid;

    // A grid file that is empty, unreadable or past 64 MiB is left out.
    if (file && size > 0 && size <= std::streamoff{64} * 1024 * 1024) {
        grid.resize(static_cast<std::size_t>(size));
        file.seekg(0);

        // A short read leaves the level without a grid, so everything draws.
        if (!file.read(reinterpret_cast<char*>(grid.data()), size)) {
            grid.clear();
        }
    }
}

void read_light_sets(const json::Value& manifest, LevelData& out) {
    // Each set of the manifest.
    for (const json::Value& set : manifest["lights"].items()) {
        // Each vector of the set.
        for (const json::Value& v : set.items()) {
            // Each number of the vector.
            for (const json::Value& x : v.items()) {
                out.light_sets.push_back(static_cast<float>(x.number(0)));
            }
        }
    }

    // Anything but 16 sets of 16 numbers is not the game's light sets.
    if (out.light_sets.size() != std::size_t{16} * 16) {
        out.light_sets.clear();
    }
}

namespace {

// Reads the editor's sky panorama, the file `file` names; one that cannot be read is logged and
// counted as missing.
void read_sky_panorama(LevelLoad& load, const json::Value& file) {
    LevelData& out = load.out;
    const auto path = override_of(load.dir / file.string(), out, &out.overridden_images);
    int width = 0;
    int height = 0;
    int channels = 0;

    // A panorama that cannot be read is logged and counted as missing.
    if (auto* pixels = stbi_load(path.string().c_str(), &width, &height, &channels, 4)) {
        out.sky_panorama = renderer::Rgba8Image(width, height);
        std::copy_n(pixels, out.sky_panorama.pixels.size(), out.sky_panorama.pixels.begin());
        stbi_image_free(pixels);
    } else {
        ++out.missing_images;
        log::warn("sky panorama {}: {}", path.string(), stbi_failure_reason());
    }
}

}  // namespace

bool read_sky(LevelLoad& load) {
    const json::Value& sky = load.manifest["sky"];

    // A level without a sky has nothing to read.
    if (!sky.is_object()) {
        return true;
    }

    // The editor's sky panorama, when the export has one.
    if (sky["panorama"].is_string()) {
        read_sky_panorama(load, sky["panorama"]);
    }

    // The background colour, from RGB bytes.
    for (std::size_t i = 0; i < 3; ++i) {
        load.out.background[i] = static_cast<float>(sky["background"][i].number()) / 255.0f;
    }

    // The sky shells' mesh, when the level has one.
    if (sky["mesh"].is_string()) {
        auto model = model_at(load, sky["mesh"]);

        // A sky mesh that cannot be read fails the load.
        if (!model) {
            return false;
        }

        load.out.instances[static_cast<std::size_t>(Layer::Sky)].push_back(
            {*model, renderer::identity(), {1, 1, 1, 1}}
        );
    }

    return true;
}

bool read_terrain(LevelLoad& load) {
    // A level without terrain has nothing to read.
    if (!load.manifest["terrain"].is_string()) {
        return true;
    }

    auto model = model_at(load, load.manifest["terrain"]);

    // A terrain that cannot be read fails the load.
    if (!model) {
        return false;
    }

    // Each terrain fragment takes its visibility word from pvs.json; others stay always visible.
    for (auto& primitive : load.out.models[*model].primitives) {
        // Only primitives with a fragment number have a word.
        if (primitive.terrain_fragment >= 0) {
            primitive.occlusion = static_cast<std::uint16_t>(
                load.pvs["terrain"][static_cast<std::size_t>(primitive.terrain_fragment)].number(
                    Pvs::kAlways
                )
            );
        }
    }

    load.out.instances[static_cast<std::size_t>(Layer::Terrain)].push_back(
        {*model, renderer::identity(), {1, 1, 1, 1}}
    );

    return true;
}

namespace {

// Records shrub class `id`'s billboard fade distance and loads its billboard's mesh. False, with
// the error set, when the mesh cannot be read.
bool read_shrub_billboard(LevelLoad& load, int id, const json::Value& cls) {
    load.fades_known = load.fades_known && cls["billboard_fade"].is_number();
    load.billboard_fades[id] = static_cast<int>(cls["billboard_fade"].number(-1));

    // A shrub class with a billboard sprite has its own mesh for it.
    if (cls["billboard"]["mesh"].is_string()) {
        auto model = model_at(load, cls["billboard"]["mesh"]);

        // A billboard mesh that cannot be read fails the load.
        if (!model) {
            return false;
        }

        load.billboard_models[id] = *model;
    }

    return true;
}

// Reads shrub class `id`'s 24 relighting normals from `normals`, its 96 numbers (format 17).
void read_shrub_relight(LevelLoad& load, int id, const std::vector<json::Value>& numbers) {
    std::array<std::array<std::int16_t, 4>, 24> normals{};

    // Unpack the 96 numbers into 24 normals.
    for (std::size_t j = 0; j < 96; ++j) {
        normals[j / 4][j % 4] = static_cast<std::int16_t>(numbers[j].number(0));
    }

    load.shrub_relight_class[id] = static_cast<int>(load.out.shrub_relight_classes.size());
    load.out.shrub_relight_classes.push_back(normals);
}

// Reads tie class `id`'s relighting data `r`, for Going Commando's ties the game moves.
void read_tie_relight(LevelLoad& load, int id, const json::Value& r) {
    TieRelightClass relight;

    // The normal of each light slot.
    for (const json::Value& n : r["slot_normals"].items()) {
        relight.normals.push_back(static_cast<std::uint16_t>(n.number(0)));
    }

    // The light slot of each vertex.
    for (const json::Value& n : r["vertex_slots"].items()) {
        relight.vertices.push_back(static_cast<std::uint16_t>(n.number(0)));
    }

    // The class's flat colour, when it has one.
    if (r["flat_colour"].is_number()) {
        relight.flat = static_cast<std::uint32_t>(r["flat_colour"].number(0));
    }

    // The position of each light slot.
    for (const json::Value& n : r["slot_positions"].items()) {
        relight.positions.push_back(static_cast<std::int16_t>(n.number(0)));
    }

    relight.scale = static_cast<float>(r["scale"].number(1.0));
    load.tie_relight_class[id] = static_cast<int>(load.out.tie_relight_classes.size());
    load.out.tie_relight_classes.push_back(std::move(relight));
}

// Reads class `key` of the manifest into `table`, one of the class tables of `load`: its
// billboard and relighting data, and its model, or the stand-in box when it has no mesh. False,
// with the error set, when a mesh cannot be read.
bool read_class(
    LevelLoad& load,
    std::map<int, ClassModel>* table,
    const std::string& key,
    const json::Value& cls
) {
    const int id = std::atoi(key.c_str());
    const auto scale = static_cast<float>(cls["scale"].number(1.0));

    // A shrub class records its billboard's fade distance and loads the billboard's mesh.
    if (table == &load.shrubs && !read_shrub_billboard(load, id, cls)) {
        return false;
    }

    // A shrub class's 24 relighting normals, four numbers each (format 17).
    if (table == &load.shrubs && cls["relight"]["normals"].items().size() == 96) {
        read_shrub_relight(load, id, cls["relight"]["normals"].items());
    }

    // A tie class's relighting data, for Going Commando's ties the game moves.
    if (table == &load.ties && cls["relight"].is_object()) {
        read_tie_relight(load, id, cls["relight"]);
    }

    // A class with a mesh loads it; one without is drawn as the stand-in box.
    if (cls["mesh"].is_string()) {
        auto model = model_at(load, cls["mesh"]);

        // A class mesh that cannot be read fails the load.
        if (!model) {
            return false;
        }

        (*table)[id] = {*model, scale, false};
    } else {
        // Every class without a mesh shares one box model, added the first time.
        // The first class without a mesh adds the box.
        if (!load.box) {
            load.box = add_box_model(load.out);
        }

        (*table)[id] = {*load.box, 1.0f, true};
    }

    return true;
}

}  // namespace

bool read_classes(LevelLoad& load) {
    const json::Value& classes = load.manifest["classes"];

    // Each family of classes.
    for (const auto& [family, table] : class_families(load)) {
        // Each class of the family, by its class number.
        for (const auto& [key, cls] : classes[family].members()) {
            // A class that cannot be read fails the load.
            if (!read_class(load, table, key, cls)) {
                return false;
            }
        }
    }

    return true;
}

namespace {

// Reads the classes of a mod's classes.json `added`, read from `file`, into the class tables. False,
// with the error set, when a class has no mesh or its mesh cannot be read.
bool read_mod_class_file(LevelLoad& load, const fs::path& file, const json::Value& added) {
    // The mod's ties, shrubs and mobys, as in the manifest.
    for (const auto& [family, table] : class_families(load)) {
        // Each class of the family, by its class number.
        for (const auto& [key, cls] : added[family].members()) {
            // A mod's class has to have a mesh.
            if (!cls["mesh"].is_string()) {
                load.error = std::format("{}: {} class {} has no mesh", file.string(), family, key);
                return false;
            }

            auto model = model_at(load, cls["mesh"]);

            // A mod's class mesh that cannot be read fails the load.
            if (!model) {
                return false;
            }

            (*table)[std::atoi(key.c_str())] =
                {*model, static_cast<float>(cls["scale"].number(1.0)), false};

            // A shrub class records its billboard's fade distance.
            if (table == &load.shrubs) {
                load.billboard_fades[std::atoi(key.c_str())] =
                    static_cast<int>(cls["billboard_fade"].number(-1));
                load.fades_known = load.fades_known && cls["billboard_fade"].is_number();
            }
        }
    }

    return true;
}

}  // namespace

bool read_mod_classes(LevelLoad& load) {
    // Each mod, the last first.
    for (auto root = load.out.mod_roots.rbegin(); root != load.out.mod_roots.rend(); ++root) {
        std::error_code ignored;
        const fs::path file = *root / "classes.json";

        // A mod without classes.json adds no classes.
        if (!fs::is_regular_file(file, ignored)) {
            continue;
        }

        json::Value added;

        // A mod's classes.json that does not parse fails the load.
        if (!json::parse_file(file.string(), added, load.error)) {
            load.error = std::format("{}: {}", file.string(), load.error);
            return false;
        }

        // A class that cannot be read fails the load.
        if (!read_mod_class_file(load, file, added)) {
            return false;
        }
    }

    return true;
}

namespace {

// Imports moby class `id` from level `from`, as that level's manifest has it; a class that cannot
// be read is logged and left out.
void import_class(LevelLoad& load, int id, int from) {
    const fs::path other = load.dir.parent_path() / std::format("level_{:02}", from);

    // A class from this same level is not imported.
    if (other.filename() == load.dir.filename()) {
        return;  // its own level's: the runtime leaves it out too (foreign_class.c)
    }

    json::Value other_manifest;
    std::string other_error;

    // A level whose manifest cannot be read is logged and skipped.
    if (!json::parse_file((other / "manifest.json").string(), other_manifest, other_error)) {
        log::warn("imported moby class {}: {}", id, other_error);
        return;
    }

    const json::Value& cls = other_manifest["classes"]["moby"][std::to_string(id)];

    // A class the other level has no mesh for adds no model.
    if (!cls["mesh"].is_string()) {
        // A class with no data (a controller or trigger) has no model, and says so by its empty
        // blob; any other is worth a warning.
        std::error_code e;
        const auto blob = load.out.overrides / "classes" / std::format("{}.bin", id);

        // A class whose blob is not empty should have had a model.
        if (fs::file_size(blob, e) != 0 || e) {
            log::warn("imported moby class {}: level {} has no model of it", id, from);
        }

        return;
    }

    std::string model_error;
    auto model = load_model(other / cls["mesh"].string(), load.out, model_error);

    // A mesh that cannot be read is logged and skipped.
    if (!model) {
        log::warn("imported moby class {}: {}", id, model_error);
        return;
    }

    load.mobys[id] = {*model, static_cast<float>(cls["scale"].number(1.0)), false};
}

}  // namespace

void import_classes(LevelLoad& load) {
    // Only a mod's folder has the file.
    if (load.out.overrides.empty()) {
        return;
    }

    std::ifstream imported(load.out.overrides / "classes.tsv");
    std::string line;

    // One line per imported class.
    while (std::getline(imported, line)) {
        int id = -1;
        int from = -1;

        // Skip comments, malformed lines and classes the level already has.
        if (line.empty() || line[0] == '#' || std::sscanf(line.c_str(), "%d\t%d", &id, &from) != 2
            || id < 0 || from < 0 || load.mobys.contains(id)) {
            continue;
        }

        import_class(load, id, from);
    }
}

}  // namespace openrac::scene
