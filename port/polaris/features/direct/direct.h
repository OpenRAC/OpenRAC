// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The direct renderer: draws the 2D layer (HUD, text, fades, menus, letterbox) the frame recorder's
// commands hold. UiPainter (ui_painter.h) turns them into draws on the CPU; the bucket renderer here
// issues one GPU draw for each, with its state (blend, tests, scissor, texture).
//
// Colours are in the game's units (0x80 is 1.0 when modulating), the alpha test compares the game's
// alpha, depth is reversed (bigger is nearer; cleared to 0), and a failed alpha test that still
// writes colour or depth is drawn twice.

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "polaris/core/framebuffer.h"
#include "polaris/core/renderer.h"
#include "polaris/features/direct/direct_draw.h"
#include "polaris/features/direct/gs.h"
#include "polaris/features/direct/ui_painter.h"
#include "polaris/gpu/allocation_retry.h"
#include "polaris/gpu/draw.h"
#include "polaris/gpu/texture.h"

namespace openrac::renderer {

// The chip blends Cv = (A - B) * C + D, A, B, D each one of Cs, Cd, 0 and C
// one of As, Ad, FIX (0x80 = 1.0). Expanded, the colour is a multiple of Cs
// plus a multiple of Cd, each multiple k * C + m with k in {-1, 0, 1} and m
// in {0, 1}; the GPU's factors and operation express every such pair whose sign
// works out, which covers every mode the games use.
//
// The GPU clamps the source alpha and the constant to 1, while the chip's As and FIX reach 0xFF
// (about 2.0): Oltanis's ice adds its layers with As up to 0xFF. Where C weighs Cs alone (D the
// colour added to or taken from, Cd not weighed: Cs C + Cd, Cd - Cs C, Cs C), the shader multiplies
// Cs by C itself (source_scale) and the GPU takes it as it is; the chip's sum clamps at 255 either
// way, so the source clamped first gives the same colour.
//
// Cd (C + 1) (A Cd, B 0, D Cd: Maktar's arena curtain brightens the frame under it with 0x49) is
// beyond the GPU's factors too: the shader writes the weight C as the colour and the GPU adds Cd *
// that colour (TargetColour) to Cd (One). The GPU clamps the written weight at 1, so C above 0x80
// brightens at most 2x.

// What the shader multiplies the source colour by before the GPU blends it.
enum class SourceScale : int {
    None = 0,         // nothing
    Alpha = 1,        // the source's alpha, As
    Fix = 2,          // FIX / 128 (GpuBlend::fix)
    WeightAlpha = 3,  // the colour written is As itself, for TargetColour
    WeightFix = 4,    // the colour written is FIX itself, for TargetColour
    Over = 5,         // (Cs - Cd) As + Cd: Cs As a hair low, so rounding cuts as the chip
};

// A blend as the GPU draws it, and what the shader does to the source first.
struct GpuBlend {
    // The source alpha is written as it is, never blended.
    gpu::Blend mix{};
    float constant = 0.0f;                         // The GPU's constant alpha, at most 1.
    SourceScale source_scale = SourceScale::None;  // What the shader scales the source by.
    float fix = 0.0f;                              // FIX / 128, unclamped, for SourceScale::Fix.
    bool exact = true;                             // False when the GPU only comes close.

    bool operator==(const GpuBlend&) const = default;
};

// Returns the GPU blend that draws `blend`; `exact` says whether the GPU matches it or comes close.
GpuBlend translate_blend(const Blend& blend);
// The game's blend word (A, B, C, D and FIX) as native coefficients, for the world's effects that
// keep the game's words.
Blend blend_from_gs(const gs::Alpha& alpha);

// The off-screen targets the 2D path has drawn (DirectRenderer), by the place they are sampled at, with the GPU texture
// each is drawn in: a world quad that samples one (the cockpit screen's picture, Going Commando's
// level 0 closing scene) is drawn from that texture (polaris/features/effects/effects.cpp).
// The texture covers kOffscreenPixels of the game's pixels across and down, first row on
// top. Set at the end of each 2D pass, so a quad drawn before it in a frame sees the last frame's
// picture.
struct OffscreenTexture {
    std::uint32_t block = 0;  // Its place in the game's texture memory, in blocks.
    unsigned texture = 0;     // The GPU texture it is drawn in.
};

// The targets of the last 2D pass.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): shared with the frontend
inline std::vector<OffscreenTexture> g_offscreen_textures;
// Whether world quads sample them (GameProfile::own_mobys_into_narrow_buffers: Going Commando);
// off, a world quad reads the block from the texture pool as before.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): shared with the frontend
inline bool g_quads_sample_targets = false;

// The bucket renderer of the 2D layer: runs a UiPainter over the frame's commands and draws its
// draws. Owns the painter and what it draws with.
class DirectRenderer : public BucketRenderer {
public:
    // Makes a renderer of `bucket` for a game's screen of `config`; init() makes its GPU side.
    DirectRenderer(std::string name, Bucket bucket, DirectConfig config = {});
    ~DirectRenderer() override;

    bool init(RenderState& state, std::string& error) override;
    void render(const FrameInput& input, RenderState& state) override;
    void prepare(const FrameInput& input, RenderState& state) override;
    bool reads_frame_depth() const override;
    bool draws_nothing() const override;
    void release() override;

    // Keeps the images of a frame that is not drawn (UiPainter::keep_images).
    void keep_images(const FrameRecording& recording, std::span<const FrameSplice> splices);

    // Draws what the painter holds.
    // `background`: the part of the frame before the world (DirectBackground), drawn without
    // depth writes, since the world it is under is drawn after it.
    void flush(RenderState& state, bool background = false);

    // Runs the part of `input`'s commands before the world, and draws it under the world
    // (DirectBackground).
    void render_background(const FrameInput& input, RenderState& state);

private:
    // Tells the painter of the frame being drawn. `over_world`: what comes goes over its world.
    void set_frame(const FrameInput& input, bool over_world);
    // Every vertex of the draw nearer than any world surface, so a test against the world's depth
    // passes everywhere (kNearestWorldDepth in direct.cpp).
    bool nearer_than_world(const DirectDraw& d) const;
    const FrameInput* m_frame = nullptr;  // the frame being drawn; not owned
    bool m_world_split = false;  // The part before the world was drawn: what comes goes over it.
    bool m_prepared = false;     // prepare() ran this frame's commands; render() only draws
    bool m_nothing = false;      // prepare() found nothing to draw
    // Draws one draw, or runs its vertexless step.
    void draw(const DirectDraw& draw, RenderState& render_state);
    bool m_background = false;  // flush(): the part before the world
    // flush(): no draw has changed the frame's depth yet, so it holds only the world's.
    bool m_world_depth = true;
    // flush(), on a target wider than the picture: the triangles being drawn are the whole
    // target's (what covered the whole screen), not the picture's in its middle.
    bool m_whole_target = true;

    DirectConfig m_config;                 // the screen
    std::unique_ptr<UiPainter> m_painter;  // made by init()
    // The 2D shader as it drops a pixel failing the alpha test: discarded, or on a multisampled
    // frame its samples masked out (OPENRAC_SAMPLE_MASK), except on Apple's systems.
    gpu::Program m_program;
    // The program that masks samples out.
    gpu::Program m_program_masked;

    // The shader's constants, by its names (direct.vert, direct.frag).
    struct DrawConstants {
        float tex_alpha_scale = 1.0f;
        std::array<float, 2> pixel_offset{};
        float alpha_ref = 0.0f;
        float source_fix = 0.0f;
        int textured = 0;
        int tcc = 0;
        int tfx = 0;
        int alpha_test = 0;
        int alpha_keep_failing = 0;
        int distance_field = 0;
        int sharp_scale = 0;
        int area_filter = 0;
        int area_by_alpha = 0;
        int sharpen_alpha = 0;
        int source_scale = 0;
    };

    static constexpr std::array kDrawConstants{
        OPENRAC_GPU_CONSTANT(DrawConstants, tex_alpha_scale),
        OPENRAC_GPU_CONSTANT(DrawConstants, pixel_offset),
        OPENRAC_GPU_CONSTANT(DrawConstants, alpha_ref),
        OPENRAC_GPU_CONSTANT(DrawConstants, source_fix),
        OPENRAC_GPU_CONSTANT(DrawConstants, textured),
        OPENRAC_GPU_CONSTANT(DrawConstants, tcc),
        OPENRAC_GPU_CONSTANT(DrawConstants, tfx),
        OPENRAC_GPU_CONSTANT(DrawConstants, alpha_test),
        OPENRAC_GPU_CONSTANT(DrawConstants, alpha_keep_failing),
        OPENRAC_GPU_CONSTANT(DrawConstants, distance_field),
        OPENRAC_GPU_CONSTANT(DrawConstants, sharp_scale),
        OPENRAC_GPU_CONSTANT(DrawConstants, area_filter),
        OPENRAC_GPU_CONSTANT(DrawConstants, area_by_alpha),
        OPENRAC_GPU_CONSTANT(DrawConstants, sharpen_alpha),
        OPENRAC_GPU_CONSTANT(DrawConstants, source_scale),
    };

    // A draw with what it points at, waiting for its pass.
    struct Queued {
        gpu::Draw draw;  // Its constants, textures and samplers are set by draw_queued().
        DrawConstants constants;
        std::array<unsigned, 2> textures{};  // The texture, and a glyph's distance field.
        std::array<gpu::Sampler, 2> samplers{};
    };

    std::vector<Queued> m_queue;    // Draws of one pass, in order.
    RenderTarget m_queue_target{};  // Where they go.
    // Adds a draw to the pass being gathered, drawing that one first when this needs another.
    void queue(const RenderTarget& target, const Queued& queued);
    // Draws the pass gathered so far, before anything that reads or draws around it.
    void draw_queued();
    // Returns a draw of state `s` without its triangles and alpha test.
    Queued prepare_draw(const DirectState& s, RenderState& state);
    // Sets what a textured draw reads and how.
    void read_textures(const DirectState& s, RenderState& state, Queued& queued);
    // Returns the texture a textured draw samples.
    unsigned sampled_texture(const DirectState& s, RenderState& render_state);
    // Returns the texture of kept picture `id`: the recorder's, the snapshot's, or the placeholder.
    unsigned picture_texture(std::uint32_t id, const RenderState& render_state) const;
    // Sets a draw's blend.
    static void set_blend(const Blend& blend, Queued& queued);
    // Returns the scissor of a draw into `target`, from the game's pixels to the target's.
    gpu::Rect scissor_of(const DirectState& s, const RenderTarget& target) const;
    // Returns where a draw into `target` goes: its off-screen square, or the frame.
    RenderTarget draw_target(std::uint32_t target, const RenderState& render_state);
    // Draws a screen effect over the target as drawn so far.
    void draw_screen_effect(const DirectDraw& d, RenderState& render_state);
    // Hands a draw's mobys to the frontend.
    void draw_mobys(const DirectDraw& d, const RenderState& render_state);
    // Draws a draw's triangles, in one or two passes as its alpha test needs.
    void draw_triangles(const DirectDraw& d, RenderState& render_state);

    // A run of triangles of a draw (flush): its part of the game's picture, in the target's
    // middle, or of the whole target.
    struct DrawRun {
        const DirectDraw* draw;  // The draw the run is part of.
        std::uint32_t first;     // The run's first vertex.
        std::uint32_t count;     // The run's vertices.
        bool whole;              // Of the whole target, not the picture.
    };

    // Moves the plain fills of `draws` out to the edges of `target` in `placed`, and on a target
    // wider than the picture, narrows the picture's triangles into its middle. Returns the runs
    // to draw on a wide target (none on another).
    static std::vector<DrawRun> place_vertices(
        std::span<const DirectDraw> draws,
        const std::vector<std::uint32_t>& hold_targets,
        std::vector<DirectVertex>& placed,
        const RenderTarget& target
    );
    // Sorts the triangles of `d` on a wide `target` into `runs`, placing them in `placed`.
    static void place_wide_draw(
        const DirectDraw& d,
        std::vector<DirectVertex>& placed,
        const RenderTarget& target,
        std::vector<DrawRun>& runs
    );
    // Draws each run as its part of its draw, with its own scissor.
    void draw_runs(const std::vector<DrawRun>& runs, RenderState& state);
    // Clears the painter, carrying the draws held back to the part after the world.
    void carry_held(const std::vector<std::uint32_t>& hold_targets);
    // Uploads the vertices, placed on the target (place_vertices). Returns the runs to draw on a
    // wide target.
    std::vector<DrawRun> upload_vertices(
        const std::vector<std::uint32_t>& hold_targets, const RenderTarget& target
    );
    // The frame's vertices.
    gpu::Buffer m_vertices;
    // Each off-screen panel's target, by its id: a square of kOffscreenPixels of the game's pixels.
    std::vector<std::pair<std::uint32_t, std::unique_ptr<FrameBuffer>>> m_offscreen_targets;
    // The targets' side in texels (kOffscreenPixels times the scale fit_offscreen chose).
    int m_offscreen_side = kOffscreenPixels * kOffscreenScale;
    // Returns the target of panel `id`, made on first use.
    const FrameBuffer& offscreen(std::uint32_t id);
    // Sizes the targets for a frame `frame_height` pixels high; a new size drops the old targets.
    void fit_offscreen(int frame_height);
    // Frees every target.
    void release_offscreen();
    // Puts the targets drawn to in g_offscreen_textures.
    void publish_offscreen();

    // The frame recorder's snapshots (openrac_frame_snapshot), by id: the target as it was, first
    // row at the bottom.
    std::unordered_map<std::uint32_t, gpu::Texture> m_pictures;
    // Copies the target as drawn so far into snapshot `id`.
    void keep_snapshot(std::uint32_t id, const RenderTarget& target);
    // When a snapshot is asked for again after the device had no memory for one.
    gpu::AllocationRetry m_snapshot_retry;
    // The recorder's screen effects (openrac_frame_screen_effect), drawn where they come.
    ScreenEffects m_screen_effects;
};

// The part of a DirectRenderer's frame that comes before the world, drawn by that renderer when this
// one's turn comes: added ahead of the world renderers, the DirectRenderer itself after them.
class DirectBackground : public BucketRenderer {
public:
    // Makes the part before the world of `direct`, which outlives it.
    explicit DirectBackground(DirectRenderer& direct)
        : BucketRenderer(direct.name() + " (before the world)", direct.bucket()),
          m_direct(direct) {}

    void render(const FrameInput& input, RenderState& state) override {
        // Only a frame with commands before the world draws anything here.
        if (input.recording != nullptr && input.splices_before_world != 0) {
            m_direct.render_background(input, state);
        }
    }

private:
    DirectRenderer& m_direct;  // the renderer whose part this is; not owned
};

}  // namespace openrac::renderer
