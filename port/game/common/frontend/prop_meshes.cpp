// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Models the game loads while a level runs, added to the scene.

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "common/log.h"
#include "frontend.h"
#include "game/common/frontend/state.h"
#include "game/common/mods.h"
#include "polaris/core/renderer.h"
#include "polaris/enhanced/renderer/atmosphere.h"
#include "polaris/features/scene/level.h"
#include "polaris/features/scene/level_renderer.h"

namespace openrac::frontend {

namespace {

// Returns the meshes props asked for (mods::prop_meshes) that were never read and never failed.
std::vector<std::filesystem::path> untried_prop_meshes() {
    // Whether `mesh` was read already, or failed already.
    const auto held = [](const std::filesystem::path& mesh) {
        return std::any_of(
                   g->prop_models.begin(),
                   g->prop_models.end(),
                   [&](const auto& model) { return model.first == mesh; }
               )
               || std::find(g->prop_failed.begin(), g->prop_failed.end(), mesh)
                      != g->prop_failed.end();
    };
    std::vector<std::filesystem::path> wanted;

    // The meshes asked for that were never tried.
    for (std::filesystem::path& mesh : mods::prop_meshes()) {
        // A mesh read or failed already is not read again.
        if (!held(mesh)) {
            wanted.push_back(std::move(mesh));
        }
    }

    return wanted;
}

// Reads each mesh of `wanted` into the level; a mesh that fails takes back what it appended and is
// noted as failed.
void read_prop_meshes(const std::vector<std::filesystem::path>& wanted) {
    // Each new mesh is read into the level; a failure takes back what it appended.
    for (const std::filesystem::path& mesh : wanted) {
        // A mesh that cannot be read leaves its props undrawn; what it appended before it failed
        // (the vertices, indices) is taken back.
        const std::size_t vertices = g->render.level.vertices.size();
        const std::size_t indices = g->render.level.indices.size();
        std::string why;

        // A reader that throws counts as a mesh that cannot be read.
        try {
            // A mesh that reads is kept and the next one is read.
            if (const auto model = scene::load_model(mesh, g->render.level, why)) {
                g->prop_models.emplace_back(mesh, *model);
                continue;
            }
        } catch (const std::exception& failure) {
            why = failure.what();
        }

        g->render.level.vertices.resize(vertices);
        g->render.level.indices.resize(indices);
        g->prop_failed.push_back(mesh);
        log::warn("mods: prop mesh {}: {}", mesh.string(), why);
    }
}

}  // namespace

// Adds the meshes props have asked for since the last call (mods::prop_meshes) to the level and
// the scene that are up, instead of reading the level again as a change of the list once did
// (0.9 to 2 s a new mesh on a PAL level 1). Called by use_world after use_level, so with the
// frame's render job finished (frame() starts with finish_render): nothing reads the scene or
// the level while models are added to them, and no model changes its index, because models are
// only ever added at the end (LevelScene::add_loaded_models). The instances and poses a frame
// in flight kept name models by index, which stay what they were.
void load_prop_meshes() {
    // No program, or no scene up to add to.
    if (!g || !g->prop_scene_ready) {
        return;
    }

    const unsigned generation = mods::prop_meshes_generation();

    // No mesh asked for since the last call.
    if (generation == g->prop_generation) {
        return;
    }

    g->prop_generation = generation;
    const std::vector<std::filesystem::path> wanted = untried_prop_meshes();

    // Every mesh asked for was tried already.
    if (wanted.empty()) {
        return;
    }

    const auto started = std::chrono::steady_clock::now();
    const std::size_t before = g->prop_models.size();

    g->render.scene.align_models(g->render.level);

    read_prop_meshes(wanted);

    std::string error;
    bool added = false;

    // The new models go to the GPU on the graphics thread.
    run_graphics([&] {
        added = g->render.scene
                    .add_loaded_models(g->render.level, g->render.renderer->textures(), error);
    });

    // The scene refused the new models.
    if (!added) {
        // The scene cannot take them: their props stay undrawn, and no more are tried this level.
        log::error("mods: prop meshes could not be added to the level: {}", error);
        g->prop_models.resize(before);
        g->prop_scene_ready = false;
        return;
    }

    log::verbose(
        "mods: {} prop mesh(es) added to level {} in {:.1f} ms ({} models)",
        g->prop_models.size() - before,
        g->loaded,
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started)
            .count(),
        g->render.level.models.size()
    );
}

}  // namespace openrac::frontend
