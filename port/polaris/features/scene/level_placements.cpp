// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Where a level puts its models: the placed and the animated instances, with the light of each.

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <map>

#include "assets/world/gameplay.h"
#include "common/json.h"
#include "common/log.h"
#include "materials/catalog.h"
#include "polaris/features/scene/level.h"
#include "polaris/features/scene/level_load.h"

namespace openrac::scene {

namespace fs = std::filesystem;

bool read_placements(LevelLoad& load) {
    const json::Value& name = load.manifest["placements"];

    load.placements_file = name.is_string() ? name.string() : "placements.json";

    // A level without readable placements fails to load.
    if (!json::parse_file(
            (load.dir / load.placements_file).string(), load.placements, load.error
        )) {
        return false;
    }

    // A mod's placements file that does not parse fails the load.
    return load.edited.empty() || !fs::exists(load.edited)
           || json::parse_file(load.edited.string(), load.edits, load.error);
}

namespace {

// Whether `path` steps out of its folder: one of its parts is "..".
bool steps_out(const fs::path& path) {
    return std::any_of(path.begin(), path.end(), [](const fs::path& part) { return part == ".."; });
}

// The file animated object `object` names as its model, inside the mod folder `mod_root`. Empty,
// with the error set, when the path is not relative, the file is missing, or it lies outside the
// mod folder once links are followed.
std::optional<fs::path> animated_model_path(
    LevelLoad& load, const json::Value& object, const fs::path& mod_root
) {
    const std::string& model_uri = object["model"].string();
    const fs::path relative(model_uri);

    // A model path has to be relative and stay inside the mod folder.
    if (model_uri.empty() || relative.is_absolute() || relative.has_root_name()
        || steps_out(relative)) {
        load.error = "animated object model must be a relative path inside the mod folder";
        return std::nullopt;
    }

    std::error_code file_error;
    fs::path model_path = fs::canonical(mod_root / relative, file_error);

    // The model has to be a file that exists.
    if (file_error || !fs::is_regular_file(model_path, file_error)) {
        load.error = std::format("animated object model {} is missing", model_uri);
        return std::nullopt;
    }

    const fs::path contained = model_path.lexically_relative(mod_root);

    // After links are followed, the model still has to lie inside the mod folder.
    if (contained.empty() || contained.is_absolute() || steps_out(contained)) {
        load.error = "animated object model resolves outside the mod folder";
        return std::nullopt;
    }

    return model_path;
}

// The model of animated object `object`, inside the mod folder `mod_root`; objects that name the
// same file share one model, through `cache`. Empty, with the error set, when it cannot be read.
std::optional<std::uint32_t> animated_model(
    LevelLoad& load,
    const json::Value& object,
    const fs::path& mod_root,
    std::map<std::string, std::uint32_t>& cache
) {
    const auto model_path = animated_model_path(load, object, mod_root);

    // A model path that is not allowed fails the load.
    if (!model_path) {
        return std::nullopt;
    }

    const std::string cache_key = model_path->string();

    // Objects that name the same file share one model.
    if (const auto found = cache.find(cache_key); found != cache.end()) {
        return found->second;
    }

    // A model not loaded yet is loaded and cached.
    const auto loaded = load_model(*model_path, load.out, load.error);

    // A model that cannot be read fails the load.
    if (loaded) {
        cache.emplace(cache_key, *loaded);
    }

    return loaded;
}

// Reads animated object `object`'s placement, 16 numbers each finite and within a million, into
// `matrix`. False, with the error set, when it is not.
bool read_animated_matrix(LevelLoad& load, const json::Value& object, Mat4& matrix) {
    const json::Value& numbers = object["matrix"];

    // The placement is 16 numbers.
    if (!numbers.is_array() || numbers.items().size() != 16) {
        load.error = "animated object matrix must contain 16 numbers";
        return false;
    }

    // Each matrix number has to be finite and within a million.
    for (std::size_t i = 0; i < matrix.size(); ++i) {
        const json::Value& value = numbers[i];
        const double number = value.number(std::numeric_limits<double>::quiet_NaN());

        // A value that is not a sane number fails the load.
        if (!value.is_number() || !std::isfinite(number) || std::abs(number) > 1.0e6) {
            load.error = "animated object matrix contains an invalid value";
            return false;
        }

        matrix[i] = static_cast<float>(number);
    }

    return true;
}

// Reads animated object `object`'s spin axis, three finite numbers of real length, made a unit
// vector, into `axis`. False, with the error set, when it is not, or the object has no spin speed.
bool read_spin_axis(LevelLoad& load, const json::Value& object, Vec3& axis) {
    const json::Value& numbers = object["spin_axis"];

    // The spin needs an axis of three numbers and a speed.
    if (!numbers.is_array() || numbers.items().size() != 3 || !object["spin_speed"].is_number()) {
        load.error = "animated object needs a three-number spin_axis and spin_speed";
        return false;
    }

    // Each axis component has to be a finite number.
    for (std::size_t i = 0; i < axis.size(); ++i) {
        axis[i] = static_cast<float>(numbers[i].number(std::numeric_limits<double>::quiet_NaN()));

        // A component that is not a finite number fails the load.
        if (!std::isfinite(axis[i])) {
            load.error = "animated object spin_axis contains an invalid value";
            return false;
        }
    }

    const float axis_length = renderer::dot(axis, axis);

    // An axis of about zero length has no direction.
    if (!std::isfinite(axis_length) || axis_length < 1.0e-8f) {
        load.error = "animated object spin_axis must have non-zero length";
        return false;
    }

    axis = renderer::normalize(axis);

    return true;
}

// Reads animated object `object`'s move axis, which is optional (zero without one), into `axis`.
// False, with the error set, when it is not three finite numbers.
bool read_move_axis(LevelLoad& load, const json::Value& object, Vec3& axis) {
    const json::Value& move_axis_json = object["move_axis"];

    // move_axis is optional; when given it is three numbers.
    if (!move_axis_json.is_null()
        && (!move_axis_json.is_array() || move_axis_json.items().size() != 3)) {
        load.error = "animated object move_axis must contain three numbers";
        return false;
    }

    // Each move axis component has to be a finite number; no move axis is zero.
    for (std::size_t i = 0; i < axis.size(); ++i) {
        axis[i] = move_axis_json.is_array()
                      ? static_cast<float>(
                            move_axis_json[i].number(std::numeric_limits<double>::quiet_NaN())
                        )
                      : 0.0f;

        // A component that is not a finite number fails the load.
        if (!std::isfinite(axis[i])) {
            load.error = "animated object move_axis contains an invalid value";
            return false;
        }
    }

    return true;
}

// Reads animated object `object`'s move (its axis, distance, speed and phase) into `spin`. False,
// with the error set, when a value is not valid or out of range, or a distance has no axis.
bool read_spin_move(LevelLoad& load, const json::Value& object, SpinAnimation& spin) {
    Vec3 move_axis{};

    // A move axis that is not valid fails the load.
    if (!read_move_axis(load, object, move_axis)) {
        return false;
    }

    const float move_axis_length = renderer::dot(move_axis, move_axis);

    // The move axis's length has to be finite.
    if (!std::isfinite(move_axis_length)) {
        load.error = "animated object move_axis contains an invalid value";
        return false;
    }

    const double move_distance = object["move_distance"].number(0.0);
    const double move_speed = object["move_speed"].number(1.0);
    const double move_phase = object["move_phase"].number(0.0);

    // The move's distance, speed and phase have to be in range, and a distance needs an axis.
    if (!std::isfinite(move_distance) || std::abs(move_distance) > 1000000.0
        || !std::isfinite(move_speed) || std::abs(move_speed) > 100.0 || !std::isfinite(move_phase)
        || std::abs(move_phase) > 1000000.0
        || (move_axis_length < 1.0e-8f && move_distance != 0.0)) {
        load.error = "animated object movement values are outside their supported range";
        return false;
    }

    // A move axis of real length is made a unit vector.
    if (move_axis_length >= 1.0e-8f) {
        move_axis = renderer::normalize(move_axis);
    }

    spin.move_axis = move_axis;
    spin.move_distance = static_cast<float>(move_distance);
    spin.move_radians_per_second = static_cast<float>(move_speed);
    spin.move_phase = static_cast<float>(move_phase);

    return true;
}

// Reads animated object `object`'s spin speed and phase into `spin`. False, with the error set,
// when either is out of range.
bool read_spin_speed(LevelLoad& load, const json::Value& object, SpinAnimation& spin) {
    const double speed = object["spin_speed"].number();
    const double phase = object["phase"].number(0.0);

    // The spin's speed and phase have to be in range.
    if (!std::isfinite(speed) || std::abs(speed) > 100.0 || !std::isfinite(phase)
        || std::abs(phase) > 1000000.0) {
        load.error = "animated object spin_speed or phase is outside its supported range";
        return false;
    }

    spin.radians_per_second = static_cast<float>(speed);
    spin.phase = static_cast<float>(phase);

    return true;
}

// Adds animated object `object` as one instance of the animated layer and its spin; its model
// lies inside the mod folder `mod_root`, shared through `cache`. False, with the error set, when
// any of it is not valid.
bool read_animated_object(
    LevelLoad& load,
    const json::Value& object,
    const fs::path& mod_root,
    std::map<std::string, std::uint32_t>& cache
) {
    // An entry that is not an object fails the load.
    if (!object.is_object()) {
        load.error = "animated.json objects must be objects";
        return false;
    }

    const auto model = animated_model(load, object, mod_root, cache);

    // A model that cannot be read fails the load.
    if (!model) {
        return false;
    }

    Instance instance;
    SpinAnimation spin;

    instance.model = *model;

    // The placement, the spin's axis, its move, then its speed: the first that is not valid fails
    // the load.
    if (!read_animated_matrix(load, object, instance.matrix)
        || !read_spin_axis(load, object, spin.axis) || !read_spin_move(load, object, spin)
        || !read_spin_speed(load, object, spin)) {
        return false;
    }

    auto& instances = load.out.instances[static_cast<std::size_t>(Layer::Animated)];

    spin.instance = instances.size();
    load.out.spins.push_back(spin);
    instances.push_back(instance);

    return true;
}

}  // namespace

bool read_animated(LevelLoad& load) {
    const fs::path animation_file = load.out.overrides / "animated.json";
    std::error_code file_error;

    // Without a mod folder, or without animated.json in it, there is nothing to read.
    if (load.out.overrides.empty() || !fs::is_regular_file(animation_file, file_error)) {
        return true;
    }

    json::Value animation;

    // An animated.json that does not parse fails the load.
    if (!json::parse_file(animation_file.string(), animation, load.error)) {
        return false;
    }

    // Only format 1 with an objects array is read.
    if (animation["format"].number(-1) != 1 || !animation["objects"].is_array()) {
        load.error = "animated.json must use format 1 and contain an objects array";
        return false;
    }

    // The animated layer's instance count has to fit the renderer's int.
    if (animation["objects"].items().size()
        > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        load.error = "animated.json exceeds the renderer's signed instance-count limit";
        return false;
    }

    std::map<std::string, std::uint32_t> model_cache;
    const fs::path mod_root = fs::canonical(load.out.overrides, file_error);

    // The mod folder has to resolve, so the models can be checked to lie inside it.
    if (file_error) {
        load.error = "cannot resolve the mod folder for animated.json";
        return false;
    }

    // Each object is one animated instance and its spin.
    for (const json::Value& object : animation["objects"].items()) {
        // An object that is not valid fails the load.
        if (!read_animated_object(load, object, mod_root, model_cache)) {
            return false;
        }
    }

    return true;
}

namespace {

// One family of placements: its key in the placements files, its layer, its classes, and whether
// its list is the mod's.
struct PlacedFamily {
    const char* key;
    Layer layer;
    const std::map<int, ClassModel>& table;
    bool from_mod;
};

// The visibility word from pvs.json of placement `p` of class `cls`: a tie of the level's own
// placements by its occlusion index and, where pvs.json lists one, by its placement index; a moby
// of the level's own placements whose occlusion field is 0 by its spawn id; Pvs::kAlways for any
// other.
std::uint16_t placement_occlusion(
    const LevelLoad& load, const PlacedFamily& family, const json::Value& p, const ClassModel& cls
) {
    const json::Value& pvs = load.pvs;

    // A tie of the level's own placements takes its word by its occlusion index.
    if (family.layer == Layer::Ties && !family.from_mod && p["occlusion_index"].is_number()) {
        const auto occlusion_key =
            std::to_string(static_cast<int>(p["occlusion_index"].number(-1)));
        const auto placement_index = p["index"].number(-1);

        // A per-placement word, when pvs.json has one, comes before the occlusion index's.
        if (placement_index >= 0
            && placement_index < static_cast<double>(pvs["tie_words"].items().size())) {
            return static_cast<std::uint16_t>(
                pvs["tie_words"][static_cast<std::size_t>(placement_index)].number(Pvs::kAlways)
            );
        }

        return static_cast<std::uint16_t>(pvs["ties"][occlusion_key].number(Pvs::kAlways));
    }

    // A moby of the level's own placements whose occlusion field is 0 takes its word by its spawn
    // id.
    if (family.layer == Layer::Mobys && !family.from_mod && p["fields"]["occlusion"].number(1) == 0
        && p["fields"]["spawn_id"].is_number() && !cls.box) {
        const auto occlusion_key =
            std::to_string(static_cast<int>(p["fields"]["spawn_id"].number(-1)));

        return static_cast<std::uint16_t>(pvs["mobys"][occlusion_key].number(Pvs::kAlways));
    }

    return Pvs::kAlways;
}

// Whether moby placement `p` of class `id` is static scenery for the bake: the placement's own
// choice, else its class's, else whether it is reviewed scenery or probe-emission.json names it.
bool moby_bake_static(const LevelLoad& load, int id, const json::Value& p) {
    const bool rac1 = load.manifest["game"].string() == "rac1";
    // Reviewed initial-state scenery. Both classes can break; no characters, crates, traffic,
    // rotating signs or platforms. Classes and level numbers are the same on the PAL and NTSC-U
    // discs.
    const bool metropolis_scenery = rac1 && load.out.level == 3 && (id == 817 || id == 1827);
    const bool orxon_lamp = rac1 && load.out.level == 10 && id == 1855;
    const auto& selection = load.manifest["classes"]["moby"][std::to_string(id)]["bake_static"];

    const bool emission_static =
        std::find(load.emission_statics.begin(), load.emission_statics.end(), id)
        != load.emission_statics.end();

    return p["bake_static"].boolean(
        selection.boolean(metropolis_scenery || orxon_lamp || emission_static)
    );
}

// Keeps lit placement `p`'s colours in light_colours, with `instance` pointing at them: a tie's
// (Going Commando's one per vertex of its class, the manifest's tie_vertex_colours; Ratchet &
// Clank's one per light slot, 64) or a shrub's 24.
void add_light_colours(LevelLoad& load, Layer layer, const json::Value& p, Instance& instance) {
    const bool vertex_tie_colours = load.manifest["tie_vertex_colours"].boolean(false);
    const std::size_t lit = p["colours"].items().size();
    const bool tie_lit = vertex_tie_colours ? lit > 0 : lit == 64;

    // Only a lit tie or a lit shrub (24 colours) keeps its colours.
    if ((layer != Layer::Ties || !tie_lit) && (layer != Layer::Shrubs || lit != 24)) {
        return;
    }

    instance.lights = static_cast<int>(load.out.light_colours.size());

    // Each colour of the placement, as RGBA bytes.
    for (const json::Value& c : p["colours"].items()) {
        load.out.light_colours.push_back(static_cast<std::uint32_t>(c.number(0)));
    }
}

// The instance placement `p` of class `cls` (number `id`) makes. False, with the error set, when
// the placement has no 4 x 4 matrix.
bool make_instance(
    LevelLoad& load, const PlacedFamily& family, const json::Value& p, int id, Instance& instance
) {
    const ClassModel& cls = family.table.at(id);

    instance.model = cls.model;
    instance.occlusion = placement_occlusion(load, family, p, cls);
    instance.stand_in = cls.box;

    // Mobys pick whether the bake treats them as static scenery.
    if (family.layer == Layer::Mobys) {
        instance.bake_static = moby_bake_static(load, id, p);
    } else if (!family.from_mod) {
        const auto& buildings =
            family.layer == Layer::Ties ? load.dobbo_buildings.ties : load.dobbo_buildings.shrubs;
        const auto index = p["index"].number(-1);

        instance.exclude_from_bake = index >= 0 && index < static_cast<double>(buildings.size())
                                     && buildings[static_cast<std::size_t>(index)];
    }

    // A placement without a 4 x 4 matrix fails the load.
    if (!read_matrix(p["matrix"], instance.matrix)) {
        load.error = std::format(
            "{}: {} placement {} has no 4 x 4 matrix",
            load.placements_file,
            family.key,
            p["index"].number(-1)
        );
        return false;
    }

    // A class with a scale is drawn scaled.
    if (cls.scale != 1.0f) {
        instance.matrix = renderer::multiply(instance.matrix, renderer::scale(cls.scale));
    }

    // A stand-in box takes its class's colour.
    if (cls.box) {
        instance.tint = class_colour(id);
    }

    add_light_colours(load, family.layer, p, instance);

    return true;
}

// Adds what tie placement `p` of class `id` is lit again from when the game moves it; only a
// level's own tie of a relit class with slots has relighting data, others keep an empty entry.
void add_tie_relight(LevelLoad& load, const PlacedFamily& family, int id, const json::Value& p) {
    TieRelight relight;
    const auto relit = load.tie_relight_class.find(id);
    const auto& slots = p["slots"].items();

    // A level's own tie of a relit class with slots keeps its slots before lighting.
    if (relit != load.tie_relight_class.end() && !slots.empty() && !family.from_mod) {
        relight.cls = relit->second;
        relight.first = static_cast<std::uint32_t>(load.out.tie_slots.size());
        relight.count = static_cast<std::uint16_t>(slots.size());
        relight.light_set =
            static_cast<std::uint8_t>(static_cast<int>(p["directional_lights"].number(0)) & 0xF);

        // The tie's slots before lighting.
        for (const json::Value& c : slots) {
            load.out.tie_slots.push_back(static_cast<std::uint32_t>(c.number(0)));
        }
    }

    load.out.tie_relight.push_back(relight);
}

// Adds what shrub placement `p` of class `id` is lit again from; only a level's own shrub of a
// relit class with a base colour has relighting data, others keep an empty entry.
void add_shrub_relight(LevelLoad& load, const PlacedFamily& family, int id, const json::Value& p) {
    LevelData::ShrubRelight relight;
    const auto relit = load.shrub_relight_class.find(id);

    // A level's own shrub of a relit class with a base colour keeps it and its light selection.
    if (relit != load.shrub_relight_class.end() && !family.from_mod
        && p["colour"].items().size() == 3) {
        relight.cls = relit->second;

        // The base colour's three channels.
        for (std::size_t c = 0; c < 3; ++c) {
            relight.colour[c] = static_cast<std::int32_t>(p["colour"].items()[c].number(0));
        }

        relight.select = static_cast<std::int32_t>(p["directional_lights"].number(0));
    }

    load.out.shrub_relight.push_back(relight);
}

// Adds what placement `p` of class `id` keeps beside its instance, after the instance: a shrub's
// billboard, in the game's order only when they are the level's own shrubs, and its draw distance.
void add_draw_data(LevelLoad& load, const PlacedFamily& family, int id, const json::Value& p) {
    const Layer layer = family.layer;

    // In the game's order only when they are the level's own shrubs.
    if (layer == Layer::Shrubs && !family.from_mod) {
        const auto billboard = load.billboard_models.find(id);

        load.out.shrub_billboards.push_back(
            billboard != load.billboard_models.end() ? static_cast<int>(billboard->second) : -1
        );
    }

    const bool known_caps = load.manifest["game"].string() == "rac1";

    // Draw distances are kept when the game's caps are known (Ratchet & Clank's) and every shrub
    // class has its fade.
    if (known_caps && (layer == Layer::Ties || (layer == Layer::Shrubs && load.fades_known))) {
        load.out.draw_distances[static_cast<std::size_t>(layer)].push_back(
            game_draw_distance(layer, p["draw_distance"], load.billboard_fades[id])
        );
    }
}

// Places placement `p` of `family` as one instance of its class's model, with its lighting and
// draw data. A placement of a class the level does not have is logged and left out. False, with
// the error set, when it has no 4 x 4 matrix.
bool place(LevelLoad& load, const PlacedFamily& family, const json::Value& p) {
    const int id = static_cast<int>(p["class"].number(-1));

    // A placement's class has to be one the level has.
    if (!family.table.contains(id)) {
        // A placement of a class the level does not have; the editor refuses those, so a
        // hand-edited file.
        log::warn("{} placement {} has unknown class {}", family.key, p["index"].number(-1), id);
        return true;
    }

    Instance instance;

    // A placement without a matrix fails the load.
    if (!make_instance(load, family, p, id, instance)) {
        return false;
    }

    // What the tie is lit again from when the game moves it (its own placements only).
    if (family.layer == Layer::Ties && !load.tie_relight_class.empty()) {
        add_tie_relight(load, family, id, p);
    }

    // What the shrub is lit again from (its own placements only).
    if (family.layer == Layer::Shrubs && !load.shrub_relight_class.empty()) {
        add_shrub_relight(load, family, id, p);
    }

    // The draw distance exceptions go by a tie's class (GameProfile::game_distance_ties).
    if (family.layer == Layer::Ties) {
        load.out.tie_classes.push_back(id);
    }

    load.out.instances[static_cast<std::size_t>(family.layer)].push_back(instance);
    add_draw_data(load, family, id, p);

    return true;
}

}  // namespace

bool place_instances(LevelLoad& load) {
    const std::array<PlacedFamily, 3> families{{
        {"ties", Layer::Ties, load.ties, load.edits["ties"].is_array()},
        {"shrubs", Layer::Shrubs, load.shrubs, load.edits["shrubs"].is_array()},
        {"mobys", Layer::Mobys, load.mobys, load.edits["mobys"].is_array()},
    }};

    // Each family, from the mod's list when it has one.
    for (const PlacedFamily& family : families) {
        const json::Value& list =
            family.from_mod ? load.edits[family.key] : load.placements[family.key];

        // A list from the mod's placements is logged.
        if (family.from_mod) {
            log::info("{} {} from {}", list.items().size(), family.key, load.edited.string());
        }

        // Each placement becomes one instance of its class's model.
        for (const json::Value& p : list.items()) {
            // A placement without a matrix fails the load.
            if (!place(load, family, p)) {
                return false;
            }
        }
    }

    return true;
}

}  // namespace openrac::scene
