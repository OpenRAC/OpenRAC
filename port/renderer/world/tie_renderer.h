// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-engine/src/tie_render.rs,
// tie_lod.rs and tie_light.rs: ISC License, Copyright (c) 2026 ReRAC contributors.
//
// The tie renderer (instanced scenery), replacing the placeholder of
// renderer/frame/subsystems.h: DrawTies and TieProc (PAL func_00236BE0,
// func_00236F00), VU1 programs 13507 and 224979.
//
// Per class, one mesh per (texture, wrap state) holding the triangles of all
// three LODs (TieDrawData). Each frame the CPU replays TieProc for every
// instance (tie_lod.h) into a record buffer: the LOD, the morph factor and
// colour weights, the instance's fog. Instances it draws are drawn with one
// instanced draw per part and GS state; the vertex shader drops the vertices
// of the other LODs, morphs the fat vertices and blends their colours with
// the console's float arithmetic. The slot colours are the baked LightTies
// results; the point lights are added in the shader.

#pragma once

#include <memory>
#include <span>
#include <string>
#include <vector>

#include "renderer/world/gpu.h"
#include "renderer/world/tie_lod.h"
#include "renderer/world/world_renderer.h"

namespace openrac::renderer::world {

// The tie renderer: draws a level's ties, instanced, with TieProc's cull and LOD per frame.
class TieRenderer final : public WorldRenderer {
public:
    // Makes the renderer for the ties bucket on the shared world context.
    explicit TieRenderer(std::shared_ptr<WorldContext> context)
        : WorldRenderer("tie", Bucket::Ties, std::move(context)) {}

    bool init(RenderState& state, std::string& error) override;
    void render(const FrameInput& input, RenderState& state) override;
    void release() override;

    // Uploads a level's ties (the GL context must be current).
    bool load(const TieDrawData& data, std::string& error);
    // Frees the level's meshes and tables; the shader stays.
    void unload();

    // This frame's TieProc record per instance (tie_lod.h tie_record).
    std::span<const std::uint32_t> records() const { return m_records; }

private:
    // One part of a tie class and the instances that draw it this frame.
    struct Part {
        Mesh mesh;                  // the part's triangles
        std::uint32_t texture = 0;  // index into m_textures
        SamplerState sampler;       // CLAMP_1 and TEX1
        std::uint64_t slots = 0;    // bit per colour slot the part reads
        // This frame's instances per draw: Opaque, OpaqueTested, ColorOnlyLowAlpha.
        std::array<std::vector<std::uint32_t>, 3> lists;
    };

    // One tie class: its LOD distances and parts.
    struct Class {
        std::array<float, 3> distances{};  // near, mid and far
        std::vector<Part> parts;           // its parts
    };

    // Uploads each class's parts as meshes.
    void load_classes(std::span<const TieClass> classes);
    // Packs and uploads each instance's record, and notes the draws each of its parts needs.
    void load_instances();
    // Notes the draws each part of instance `index`'s class needs, from its slots' alpha.
    void note_part_draws(std::size_t index);
    // Empties last frame's instance lists.
    void clear_lists();
    // Runs TieProc's cull and LOD for each instance and files the visible ones into part lists;
    // returns the frame record buffer's words.
    std::vector<std::uint32_t> cull_instances(const WorldFrame& frame, const WorldCamera& cam);
    // Files visible instance `index` of class `cls` into each list its parts' draws need.
    void file_instance(Class& cls, std::size_t index);
    // Draws each part once per non-empty list, instanced over that list.
    void draw_lists(WorldContext& ctx, RenderState& state);
    // Draws `part` once per non-empty list, with its texture bound.
    void draw_part(WorldContext& ctx, RenderState& state, Part& part, int max_level_uniform);

    Shader m_shader;                       // the tie program
    WorldConstants m_constants;            // the loaded level's constants
    std::vector<Class> m_classes;          // one per tie class
    std::vector<TieInstance> m_instances;  // the level's instances
    std::vector<WorldTexture> m_textures;  // the level's textures
    // Per instance and part of its class: the draws it needs (bit 0 Opaque,
    // 1 OpaqueTested, 2 ColorOnlyLowAlpha), from its slot alphas.
    std::vector<std::vector<std::uint8_t>> m_part_draws;
    RecordBuffer m_instance_records;       // per-instance records: matrix, sphere, colours, normals
    RecordBuffer m_frame;                  // this frame's record and lights per instance
    std::vector<std::uint32_t> m_records;  // this frame's TieProc record per instance
};

}  // namespace openrac::renderer::world
