// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-engine/src/tfrag_render.rs,
// tfrag_lod.rs and tfrag_light.rs: ISC License, Copyright (c) 2026 ReRAC contributors.
//
// The terrain (tfrag) renderer, replacing the placeholder of
// renderer/frame/subsystems.h: DrawTfrag and TfragProc (PAL func_002346C0,
// func_002352C8), VU1 programs 55907 and 903379 (RENDERER.md section 2).
//
// Every triangle of all three strip lists is uploaded once per level
// (TfragDrawData). Each frame the CPU replays TfragProc for every tfrag
// (tfrag_lod.h: occlusion, culling, the draw mode) into a record buffer the
// vertex shader reads, with each tfrag's point-light list; the shader drops
// the lists the mode does not draw and replays the VU1 morph and collapse
// passes. The colours are the slots' baked LightTfrags results (computed when
// the level loads, by the asset side); the point lights are added in the
// shader. Each batch is drawn once (As = 0x80 everywhere) or twice (the
// alpha-test split, gs_pass.h).

#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "renderer/world/gpu.h"
#include "renderer/world/tfrag_lod.h"
#include "renderer/world/world_renderer.h"

namespace openrac::renderer::world {

// The terrain (tfrag) renderer: draws a level's tfrags with TfragProc's LOD replayed per frame.
class TfragRenderer final : public WorldRenderer {
public:
    // Makes the renderer for the terrain bucket on the shared world context.
    explicit TfragRenderer(std::shared_ptr<WorldContext> context)
        : WorldRenderer("tfrag", Bucket::Terrain, std::move(context)) {}

    bool init(RenderState& state, std::string& error) override;
    void render(const FrameInput& input, RenderState& state) override;
    void release() override;

    // Uploads a level's terrain (the GL context must be current).
    bool load(const TfragDrawData& data, std::string& error);
    // Frees the level's meshes and tables; the shader stays.
    void unload();

    // This frame's draw mode per tfrag (tfrag_lod.h).
    std::span<const std::uint32_t> modes() const { return m_modes; }

private:
    // One texture batch's mesh, texture, sampler and GS draws.
    struct Batch {
        Mesh mesh;                            // the batch's triangles
        std::uint32_t texture = 0;            // index into m_textures
        SamplerState sampler;                 // CLAMP_1 and TEX1
        std::vector<GsDraw> draws;            // one or two, from the alpha-test split
        std::vector<std::uint16_t> tfrags;    // sorted unique tfrag indices in this batch
    };

    Shader m_shader;                           // the tfrag program
    float m_lod_base = 0.0f;                   // base distance L of the loaded level
    WorldConstants m_constants;                // the loaded level's constants
    std::vector<TfragCull> m_tfrags;           // per-tfrag cull data
    std::vector<WorldTexture> m_textures;      // the level's textures
    std::vector<Batch> m_batches;              // one per texture batch
    RecordBuffer m_slots;                      // VU slots, read by the vertex shader
    RecordBuffer m_infos;                      // vertex infos, read by the vertex shader
    RecordBuffer m_frame;                      // this frame's mode and lights per tfrag
    std::vector<std::uint32_t> m_modes;        // this frame's draw mode per tfrag
    std::vector<std::uint32_t> m_frame_words;  // the words m_frame was last filled from
};

}  // namespace openrac::renderer::world
