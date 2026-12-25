// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Inspects an emissive review task (emission_review.h): what the review camera sees of each
// emissive source.

#include "polaris/enhanced/tools/baker/sources/emission_review.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <ostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/pipeline/coordinator_protocol.h"
#include "polaris/features/scene/material_overrides.h"
#include "polaris/features/scene/object_picker.h"

namespace openrac::lighting {
namespace {
scene::Vec3 camera_vector(const json::Value& value) {
    scene::Vec3 result{};

    // A camera vector has three numbers.
    if (value.items().size() != result.size()) {
        throw std::runtime_error("Expected a three-component review camera vector");
    }

    // Each must be a finite number.
    for (unsigned i = 0; i < result.size(); ++i) {
        result[i] = static_cast<float>(value[i].number());

        // A bad component is an error.
        if (!value[i].is_number() || !std::isfinite(result[i])) {
            throw std::runtime_error("Invalid review camera component");
        }
    }

    return result;
}

void source_json(std::ostream& out, const scene::MaterialSource& source, int instances) {
    const auto& id = source.identity;

    out << "{\"model\":" << coordinator_string(id.model)
        << ",\"material\":" << coordinator_string(id.material_name)
        << ",\"layer\":" << coordinator_string(id.layer) << ",\"class_id\":" << id.class_id
        << ",\"material_slot\":";

    // The material slot, or null.
    if (id.material_slot) {
        out << *id.material_slot;
    } else {
        out << "null";
    }

    out << ",\"texture_path\":" << coordinator_string(id.texture_path)
        << ",\"texture_hash\":" << coordinator_string(id.texture_hash)
        << ",\"texture_file_hash\":" << coordinator_string(id.texture_file_hash)
        << ",\"exported_instances\":" << instances
        << ",\"static_transport\":" << (source.transport ? "true" : "false") << '}';
}

struct Candidate {
    scene::PickHit hit;
    std::vector<std::array<float, 2>> samples;
};

float aim_distance(const std::array<float, 2>& point) {
    return point[0] * point[0] + point[1] * point[1];
}

std::vector<Candidate> sample_view(const scene::LevelData& level, const renderer::Camera& camera) {
    scene::ObjectPicker picker;
    std::vector<std::array<float, 2>> rays;

    // A 9 by 9 grid of rays across the view.
    for (int y = -4; y <= 4; ++y) {
        // Each column.
        for (int x = -4; x <= 4; ++x) {
            rays.push_back({x * .22f, y * .22f});
        }
    }

    std::stable_sort(rays.begin(), rays.end(), [](auto a, auto b) {
        return aim_distance(a) < aim_distance(b);
    });

    std::vector<Candidate> candidates;
    const auto& mobys = level.instances[unsigned(scene::Layer::Mobys)];

    // Cast each ray at the mobys.
    for (auto ndc : rays) {
        auto hit = picker.cast(level, mobys, {}, camera, 0x3e, ndc);

        // A ray that hits nothing is skipped.
        if (!hit) {
            continue;
        }

        const auto previous =
            std::find_if(candidates.begin(), candidates.end(), [&](const auto& c) {
                return c.hit.model == hit->model && c.hit.material == hit->material
                       && c.hit.layer == hit->layer && c.hit.instance == hit->instance;
            });

        // A new hit is a new candidate; a repeat adds a sample.
        if (previous == candidates.end()) {
            candidates.push_back({std::move(*hit), {ndc}});
        } else {
            previous->samples.push_back(ndc);
        }
    }

    return candidates;
}

// Returns the level of review `task`, a whole number from 0 to 99.
int task_level(const json::Value& task) {
    const double number = task["level"].number(-1);

    // The task's level is a whole number from 0 to 99.
    if (number < 0 || number > 99 || std::floor(number) != number) {
        throw std::runtime_error("Invalid review task level");
    }

    return static_cast<int>(number);
}

// Returns the review task's `camera`, with the NTSC review camera's nominal frustum.
renderer::Camera review_camera(const json::Value& camera) {
    renderer::Camera result;

    result.position = camera_vector(camera["position"]);
    const auto forward = renderer::normalize(camera_vector(camera["forward"]));

    // The camera must face a real direction.
    if (!std::isfinite(renderer::dot(forward, forward)) || renderer::dot(forward, forward) < .5f) {
        throw std::runtime_error("Invalid review camera direction");
    }

    const scene::Vec3 up =
        std::abs(forward[2]) > .999f ? scene::Vec3{0, 1, 0} : scene::Vec3{0, 0, 1};

    result.view = renderer::look_along(result.position, forward, up);
    // Match the NTSC review camera's nominal frustum. NDC is relative to the game picture.
    result.projection =
        renderer::perspective_reversed(2 * std::atan(.488f), .630f / .488f, .05f, 2000);

    return result;
}

// Loads the export in `dir` into `level` and returns its game and version ("rac1-ntsc"); the export
// must be level `level_number` of the review `document`'s game.
std::string load_review_level(
    const std::filesystem::path& dir,
    int level_number,
    const json::Value& document,
    scene::LevelData& level
) {
    std::string error;

    // The level must load.
    if (!scene::load_level(dir, level, error)) {
        throw std::runtime_error(error);
    }

    const auto manifest = bake_json::document(dir / "manifest.json");
    std::string game = level.game + "-" + manifest["version"].string();

    // The export must be the task's level and game.
    if (level.level != level_number
        || (!document["game"].is_null() && document["game"].string() != game)) {
        throw std::runtime_error("Level export does not match the review task");
    }

    return game;
}

// Returns the number of visible instances of each model of `level`.
std::vector<int> visible_instances(const scene::LevelData& level) {
    std::vector<int> instances(level.models.size());

    // Count the visible instances of each model.
    for (const auto& layer : level.instances) {
        // Each instance of the layer.
        for (const auto& instance : layer) {
            // Lighting-only instances are not counted.
            if (!instance.lighting_only && instance.model < instances.size()) {
                ++instances[instance.model];
            }
        }
    }

    return instances;
}

// The review level and what each candidate's record names from it.
struct ReviewContext {
    int level_number = 0;                               // The task's level.
    std::string game;                                   // Game and version, as "rac1-ntsc".
    const scene::MaterialBindings* bindings = nullptr;  // The level's resolved materials.
    std::vector<int> instances;                         // Visible instances of each model.
};

// Writes the other sources of `context` that share `material`'s texture, separated by commas.
void write_texture_uses(
    std::ostream& out, const scene::MaterialSource& material, const ReviewContext& context
) {
    bool separator = false;

    // List the other materials that share its texture.
    for (const auto& other : context.bindings->assets->sources) {
        // Skip itself and other textures.
        if (&other == &material || material.identity.texture_hash.empty()
            || other.identity.texture_hash != material.identity.texture_hash) {
            continue;
        }

        out << (separator ? "," : "");
        source_json(out, other, context.instances[other.model]);
        separator = true;
    }
}

// Writes the record of `candidate`, labelled `index` + 1, with its pick, samples and source.
void write_candidate(
    std::ostream& out, const Candidate& candidate, std::size_t index, const ReviewContext& context
) {
    const auto& hit = candidate.hit;

    out << "{\"label\":" << index + 1 << ",\"pick\":"
        << scene::picker_report_json({true, context.level_number, 0, hit}, true, context.game)
        << ",\"samples\":[";

    // Write the candidate's sample points.
    for (std::size_t j = 0; j < candidate.samples.size(); ++j) {
        const auto& point = candidate.samples[j];

        out << (j ? "," : "") << std::format("[{},{}]", point[0], point[1]);
    }

    out << "],\"source\":";
    const auto& bindings = *context.bindings;
    const auto source = bindings.lookup.find({hit.model, hit.material});

    // A hit without a known material has no texture uses.
    if (source == bindings.lookup.end()) {
        out << "null,\"same_level_texture_uses\":[]}";
        return;
    }

    const auto& material = bindings.assets->sources[source->second];

    source_json(out, material, context.instances[material.model]);
    out << ",\"same_level_texture_uses\":[";
    write_texture_uses(out, material, context);
    out << "]}";
}
}  // namespace

void inspect_emissive_task(
    const std::filesystem::path& levels,
    const std::filesystem::path& review,
    std::string_view task_id,
    std::ostream& out
) {
    const auto document = bake_json::document(review);
    const auto& tasks = document["tasks"].items();

    const auto task = std::find_if(tasks.begin(), tasks.end(), [&](const auto& entry) {
        return entry["id"].string() == task_id;
    });

    // The task must exist.
    if (task == tasks.end()) {
        throw std::runtime_error("Review task not found: " + std::string(task_id));
    }

    ReviewContext context;

    context.level_number = task_level(*task);
    const auto camera = review_camera((*task)["camera"]);
    scene::LevelData level;
    const auto dir = levels / std::format("level_{:02}", context.level_number);

    context.game = load_review_level(dir, context.level_number, document, level);

    // Material identities must resolve.
    if (!level.material_bindings) {
        throw std::runtime_error(
            "Cannot resolve exported material identities: " + level.material_error
        );
    }

    context.bindings = &*level.material_bindings;
    context.instances = visible_instances(level);
    const auto candidates = sample_view(level, camera);

    out << "{\"version\":1,\"task_id\":" << coordinator_string(task_id)
        << ",\"camera\":" << bake_json::json_text((*task)["camera"])
        << ",\"level\":" << context.level_number << ",\"rays\":81,\"candidates\":[";

    // Write each candidate.
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        // Separate the records.
        if (i) {
            out << ',';
        }

        write_candidate(out, candidates[i], i, context);
    }

    out << "]}\n";
}
}  // namespace openrac::lighting
