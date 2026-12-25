// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// moby_skin.h's skins: reading skins.json and its models, and the clock that picks each moby's
// animation and time in it.

#include "polaris/features/scene/moby_skin.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>

#include "common/json.h"

namespace openrac::scene {

namespace fs = std::filesystem;

namespace {

// `relative` inside `root`, or empty.
fs::path inside(const fs::path& root, const std::string& relative) {
    const fs::path path(relative);

    // A path from the file that is empty, absolute or has a drive names nothing in the pack.
    if (relative.empty() || path.is_absolute() || path.has_root_name()) {
        return {};
    }

    std::error_code error;
    fs::path resolved = fs::weakly_canonical(root / path, error);

    // A path that cannot be resolved names nothing in the pack.
    if (error) {
        return {};
    }

    const fs::path contained = resolved.lexically_relative(root);

    // A path that leads out of the root (through `..` or a link) is refused.
    if (contained.empty() || contained.is_absolute()
        || std::any_of(contained.begin(), contained.end(), [](const fs::path& part) {
               return part == "..";
           })) {
        return {};
    }

    return resolved;
}

// Each model once, by its path: the model's index in the level and its rig.
using SkinModels = std::map<fs::path, std::pair<std::uint32_t, PropRig>>;

// Returns the entry of `models` for the model at `path`, loading it into `level` the first time
// it is met. `models.end()` when the model has no animations or cannot be read; the reason goes
// to `warnings`, named by `name`.
SkinModels::iterator find_or_load_model(
    const fs::path& path,
    const std::string& name,
    LevelData& level,
    SkinModels& models,
    std::vector<std::string>& warnings
) {
    auto found = models.find(path);

    // A model met before is shared.
    if (found != models.end()) {
        return found;
    }

    std::string why;
    auto rig = load_prop_rig(path, why);

    // A model with no skeleton or no animations cannot follow the class's sequences.
    if (!rig || rig->animations.empty()) {
        warnings.push_back(
            std::format("skin {}: {}", name, rig ? "the model has no animations" : why)
        );
        return models.end();
    }

    const auto model = load_model(path, level, why);

    // A model that cannot be read leaves its moby drawn as its class.
    if (!model) {
        warnings.push_back(std::format("skin {}: {}", name, why));
        return models.end();
    }

    return models.emplace(path, std::make_pair(*model, std::move(*rig))).first;
}

// Returns the skin `entry` of skins.json names, wearing `model` (its index and rig) at `scale`.
MobySkin make_skin(
    const json::Value& entry, const std::pair<std::uint32_t, PropRig>& model, double scale
) {
    MobySkin skin;

    skin.model = model.first;
    skin.rig = model.second;
    skin.scale = static_cast<float>(scale);
    skin.class_id = static_cast<int>(entry["class"].number(-1));

    // The animation map is optional; without one each sequence plays the animation of its
    // number.
    if (entry["animations"].is_array()) {
        // One rig animation per class sequence, in sequence order.
        for (const json::Value& number : entry["animations"].items()) {
            skin.animations.push_back(static_cast<int>(number.number(-1)));
        }
    }

    return skin;
}

}  // namespace

bool load_moby_skins(
    const fs::path& file,
    LevelData& level,
    MobySkins& out,
    std::string& error,
    std::vector<std::string>& warnings
) {
    json::Value doc;

    // A file that cannot be read or parsed has its reason in `error` already.
    if (!json::parse_file(file.string(), doc, error)) {
        return false;
    }

    // Only format 1 is known; a file without the skins list is not one of the editor's.
    if (doc["format"].number(-1) != 1 || !doc["skins"].is_array()) {
        error = "skins.json must use format 1 and have a skins array";
        return false;
    }

    std::error_code fs_error;
    const fs::path root = fs::canonical(file.parent_path(), fs_error);

    // Model paths are checked against this folder, so it has to resolve.
    if (fs_error) {
        error = "cannot resolve the folder of skins.json";
        return false;
    }

    // Each model once, however many mobys wear it.
    SkinModels models;

    // Each entry names one moby by its spawn id and the model drawn in its place.
    for (const json::Value& entry : doc["skins"].items()) {
        const double spawn_id = entry["spawn_id"].number(-1);
        const double scale = entry["scale"].number(1.0);

        // The spawn id has to be a whole number below 0xFFFF, the game's 16-bit ids with 0xFFFF
        // left out.
        if (!entry.is_object() || !(spawn_id >= 0 && spawn_id < 0xFFFF)
            || spawn_id != std::floor(spawn_id) || !(scale > 0.0 && scale < 1000.0)) {
            error = "a skin needs a spawn_id (0 to 65534) and a scale above 0";
            return false;
        }

        const std::string& name = entry["model"].string();
        const fs::path path = inside(root, name);

        // A model path outside the pack folder is refused, so a pack cannot read other files.
        if (path.empty()) {
            error = std::format("skin model {} must be a relative path inside the pack", name);
            return false;
        }

        const auto found = find_or_load_model(path, name, level, models, warnings);

        // A model that could not be loaded leaves its moby drawn as its class.
        if (found == models.end()) {
            continue;
        }

        out.by_spawn_id[static_cast<int>(spawn_id)] = make_skin(entry, found->second, scale);
    }

    return true;
}

const MobySkin* moby_skin(const MobySkins& skins, int spawn_id, int class_id) {
    const auto found = skins.by_spawn_id.find(spawn_id);

    // No skin is for a moby without a spawn id.
    if (found == skins.by_spawn_id.end()) {
        return nullptr;
    }

    const MobySkin& skin = found->second;

    return skin.class_id < 0 || skin.class_id == class_id ? &skin : nullptr;
}

int moby_skin_animation(const MobySkin& skin, int sequence) {
    const int count = static_cast<int>(skin.rig.animations.size());

    // The skin's own map wins when it names an animation the rig has.
    if (sequence >= 0 && static_cast<std::size_t>(sequence) < skin.animations.size()) {
        const int chosen = skin.animations[static_cast<std::size_t>(sequence)];

        // A map entry of -1 or past the rig's animations falls back below.
        if (chosen >= 0 && chosen < count) {
            return chosen;
        }
    }

    return sequence >= 0 && sequence < count ? sequence : 0;
}

float moby_skin_seconds(MobySkins& skins, std::uint32_t address, int sequence) {
    MobySkins::Clock& clock = skins.clocks[address];

    // A new sequence starts its animation from the start.
    if (clock.sequence != sequence) {
        clock = {sequence, 0};
    } else {
        // The same sequence: one more tick into it.
        ++clock.ticks;
    }

    return static_cast<float>(clock.ticks) / 60.0f;
}

}  // namespace openrac::scene
