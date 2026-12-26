// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The renderer's shape, after OpenGOAL's bucket renderers (jak-project): a
// frame is a list of per-subsystem renderers run in the order the game draws
// (RENDERER.md, section 1: sky, terrain, ties, shrubs, mobys, particles, then
// the 2D), each one drawing its own kind of thing on the GPU from what the
// game prepared for it. Nothing models the console's graphics hardware: the
// 2D is drawn from the frame recorder's commands (direct/ui_painter.h), the
// world from converted assets with the camera, visibility and lights the game
// computed (polaris/features/scene/level_renderer.h).
//
// The frontend hands a frame over as one FrameInput.

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "common/result.h"
#include "polaris/assets/textures/texture_filter.h"
#include "polaris/assets/textures/texture_pool.h"
#include "polaris/core/frame/frame_passes.h"
#include "polaris/core/frame/frame_record.h"
#include "polaris/core/frame/ui_records.h"
#include "polaris/core/framebuffer.h"
#include "polaris/core/math.h"
#include "polaris/core/settings/cloud_shadow_settings.h"
#include "polaris/core/settings/early_lighting_settings.h"
#include "polaris/core/settings/gtao_settings.h"
#include "polaris/core/settings/shadow_settings.h"
#include "polaris/core/settings/volumetric_settings.h"
#include "polaris/features/effects/ambient_occlusion.h"
#include "polaris/features/effects/effect_state.h"
#include "polaris/features/effects/shadow_volume.h"
#include "polaris/features/effects/water_impulse.h"

namespace openrac::renderer {

// What the game draws, in DrawWorld's order.
enum class Bucket : std::uint8_t {
    Sky,
    Terrain,
    Ties,
    Shrubs,
    Mobys,
    Particles,
    Hud,    // the 2D path: HUD, text, fades, letterbox (UiPainter)
    Count,  // the number of buckets, not a bucket
};

// A world-space effect light. Radiance is linear RGB and range is in game units.
struct PointEmitter {
    Vec3 position;  // In world space.
    Vec3 radiance;  // Linear RGB.
    float range;    // Reach, in game units.
    bool operator==(const PointEmitter&) const = default;
};

// The view a frame is drawn from.
struct Camera {
    Mat4 view = identity();        // world (game axes) to view
    Mat4 projection = identity();  // view to clip, reversed depth (math.h)
    // The eye's place in world space.
    Vec3 position{};
    std::optional<Vec3> target;  // Captured tracking focus; independent of eye rotation/orbit.
    // Identifies the tracked target (the profile's camera_target_id); 0 for none.
    std::uint64_t target_id = 0;
    // Base projection and the maximum temporal sample displacement in clip-space XY.
    std::optional<Mat4> unjittered_projection;
    std::array<float, 2> temporal_jitter_margin{};
};

// A quad the game drew in the world from a draw callback or a particle: four corners in world
// space, drawn as the strip 0 1 2, 1 2 3. Colours are the game's RGBA bytes (0x80 = 1.0); texture
// coordinates are parts of the image. What it samples, first of these: nothing (untextured), the
// frame drawn so far (frame_copy), a texture the window keeps (key), an image of the tick's
// (image), or what the game's texture word names (texture).
struct EffectQuad {
    // The four corners in world space.
    float corner[4][4];
    // The corners' colours, the game's RGBA bytes.
    std::uint32_t rgba[4];
    // The corners' texture coordinates.
    float st[4][2];
    EffectState state{};      // Its blend, tests, writes and how its image is sampled.
    std::uint32_t image = 0;  // Index into FrameInput::effect_images plus one; 0 for none.
    std::uint32_t key = 0;    // The pool's key of a texture the window keeps; 0 for none.
    // The game's texture word: a panel the 2D path drew at its place (the cockpit screen), else a
    // picture the game loaded there. Also groups the textures that take turns there, for a texture
    // pack's dump.
    std::uint64_t texture = 0;
    // What the quad draws, the same from one tick to the next (a particle's slot), or 0.
    std::uint32_t id = 0;
    // Its shape is the tick's own (a sprite or a flat quad, turned by its record's rotation, which
    // a game may pick at random each tick): a frame between ticks moves it whole, by its centre,
    // rather than each corner part way (which shrinks a quad turned between the two ticks).
    // With an attachment, it follows the anchor's position without rotating its world offset.
    bool rigid = false;
    // No texture is sampled: the vertex colours as drawn (a particle line).
    bool untextured = false;
    // The moby it belongs to (its game address), or 0: a frame between ticks may move it with the
    // moby's body as that frame draws it, rather than leaving it at the tick's place, ahead.
    std::uint32_t parent = 0;
    // Physical attachment for current-tick geometry; callback ownership alone does not imply this.
    std::uint32_t attachment = 0;
    // The mobys that made it (a particle can have two), or 0: photo mode hides it with them.
    std::array<std::uint32_t, 2> owners{};
    // The quad samples a snapshot of the target taken before the pass's first such quad or strip,
    // its coordinates the place in the game's picture (Up Your Arsenal's refraction rings;
    // EffectRenderer, frame_copy_st), as EffectStrip::frame_copy does.
    bool frame_copy = false;
    // A sky sprite (a star or glow of the sky): drawn among the sky's shells, by the sky's own
    // effect part (EffectPart::Sky), not with the world's effects.
    bool sky = false;
};

// A strip the game sent to its VU1 strip program (rac1: func_L00_001FDE48's packets: the seas,
// liquids and other callback meshes): count vertices from first in FrameInput::strip_vertices, in
// world space, drawn as a triangle strip with the GS registers in effect when the game sent it.
struct EffectVertex {
    float x, y, z;       // Position in world space.
    float s, t;          // Texture coordinates.
    std::uint32_t rgba;  // the chip's bytes, R low (0x80 = 1.0)
};

// Optional authored UV motion, captured with the draw packet so pauses and delayed frames agree.
struct EffectUvMotion {
    std::array<float, 2> offset{};  // Offset added to the texture coordinates.
    float amplitude = 0;            // Size of the motion.
    std::uint32_t phase = 0;        // Where the motion starts.
    bool enabled = false;           // Whether the motion is applied.
    bool operator==(const EffectUvMotion&) const = default;
};

// One strip of FrameInput::strip_vertices (openrac_frame_strip) and what it is drawn with.
struct EffectStrip {
    // Physical parent at the previous tick, for geometry from a delayed display list; 0 is unbound.
    std::uint32_t previous_parent = 0;
    // The strip follows its parent's move alone, its world offsets kept (what is drawn on the
    // hero, his weapon and his shield), rather than turning with the parent's axes.
    bool previous_parent_position_only = false;
    // The strip's vertices: `count` of them from `first` in FrameInput::strip_vertices.
    std::uint32_t first = 0, count = 0;
    EffectState state{};         // Its blend, tests, writes and how its image is sampled.
    std::uint32_t image = 0;     // Index into FrameInput::effect_images plus one; 0 for none.
    std::uint32_t surface = 0;   // Native semantic marker; 0 leaves the original material alone.
    EffectUvMotion uv_motion{};  // Authored texture motion, if any.
    // The game's fog: F per vertex as the world programs compute it (polaris/features/world/fog.h:
    // slope per integer unit of depth, offset, lower and upper clamp), towards the fog colour.
    bool fogged = false;
    std::array<float, 4> fog{};    // Slope, offset, lower and upper clamp.
    std::uint32_t fog_colour = 0;  // Display bytes, red low.
    // F is the offset plus the slope over the depth in world units, cut to 0 to 255 at each pixel.
    bool fog_inverse = false;
    // Drawn with the liquids, before the shrubs and the mobys: a liquid, or a strip the game sent
    // before those. Writes the depth where `state` says.
    bool before_mobys = false;
    // state.depth_write is on only once the strip is placed before the mobys.
    bool chain_depth = false;
    bool second_layer = false;  // The second of two layers over the same vertices.
    bool untextured = false;    // No texture is sampled.
    // The one view of a split screen it is drawn in, plus one; 0 for every view.
    std::uint32_t view = 0;
    // A textured strip's pixels take the alpha test of `state`; without it they are all drawn.
    bool tested = false;
    // The strip samples a snapshot of the target taken before the pass's first such strip, its ST
    // the place in the game's picture (Up Your Arsenal's heat haze).
    bool frame_copy = false;
    // The game cuts the strip at the edges of its view: the effect renderer makes the same cut
    // with `cut_matrix`, by columns (strip_clip.h).
    bool cut = false;
    std::array<float, 16> cut_matrix{};
};

// Everything one frame is drawn from: what was captured from the tick, and the player's settings.
struct FrameInput {
    TextureFilter texture_filter = TextureFilter::Normal;  // The player's texture filter.
    ShadowQuality shadow_quality = ShadowQuality::High;    // The player's shadow quality.
    ShadowFilter shadow_filter = ShadowFilter::Soft;       // The player's shadow filter.
    float sun_shadow_distance = kSunShadowDistance;        // How far sun shadows reach.
    float fill_shadow_distance = kFillShadowDistance;      // How far fill-light shadows reach.
    DirectionalShadowCascades shadow_cascades;  // The split of the shared directional slots.
    // The game frontend supplies its setting. Standalone renderer callers use 2x2 cells.
    EarlyLightingQuality early_lighting_quality = EarlyLightingQuality::High;
    // The cloud shadows' settings.
    CloudShadowSettings cloud_shadows;
    // The clock the cloud shadows move by: game ticks counted in seconds.
    double cloud_seconds = 0.0;
    // The player's volumetric light quality.
    VolumetricQuality volumetric_quality = VolumetricQuality::Off;
    // Whether the sun's per-pixel shadows are drawn.
    bool sun_pixel_shadow = false;
    // Whether the hero's per-pixel shadow is drawn.
    bool hero_pixel_shadow = false;
    // Whether the hero is off the ground.
    bool hero_airborne = false;
    // Whether the shadow atlas uses its space cascades.
    bool space_shadows = false;
    // Whether transparent meshes draw their back faces first.
    bool transparent_back_faces_first = false;
    // Whether the enhanced water is asked for.
    bool enhanced_water = false;
    std::span<const WaterImpulse>
        water_impulses;                    // Owned tick snapshot; consumed once per game tick.
    float lily_momentum = .25f;            // Tilt response time; height responds 1.5 times faster.
    std::optional<Vec3> water_interactor;  // Captured hero position, never live game memory.
    std::array<std::optional<Vec3>, 2> water_hands{};  // Animated hand positions at this tick.
    // Whether ambient occlusion (GTAO) is asked for.
    bool gtao = false;
    // The ambient occlusion's settings.
    GtaoSettings gtao_settings;
    // The shapes that cast shadow volumes.
    std::span<const ShadowCapsule> shadow_capsules;
    // The direction the shadow volumes are extruded along.
    Vec3 shadow_extrusion{};
    // The heights that bound the shadow volumes, when known (shadow_volume.h).
    std::optional<std::array<float, 2>> shadow_heights;
    std::span<const ShadowSet> shadow_sets;  // further casters, each its own extrusion and slab
    // Whether the frame drew the level (sky, terrain, ties or shrubs) under its 2D path. Only then
    // is a full-screen fill after the world a fade over it (UiPainter::set_over_world); a
    // tick of mobys alone (Going Commando's weapon upgrade) clears its buffer with such fills.
    bool level_drawn = false;
    // The camera the frame is drawn from.
    Camera camera;
    // Opt-in developer inspection: render from camera, but retain visibility from this camera.
    std::optional<Camera> culling_camera;
    // Detached views can leave the baked PVS grid without inheriting gameplay's last cell.
    bool keep_pvs_history = true;
    // The view is from a camera the baked visibility was not made for: no zone culling in the view
    // (frustum and depth still decide what is drawn). Set when the camera is overridden.
    bool pvs_bypass = false;
    // Opt-in culling preview: 0 for the main camera, 1-4 for near-to-far shadow cascades.
    std::optional<unsigned> culling_inspection;
    bool opaque_effects = false;  // The earlier world bucket for opaque effect draws is visible.
    // The frame's world effect quads, in the order the game drew them.
    std::span<const EffectQuad> effects{};
    // The images the effect quads and strips sample (EffectQuad::image, EffectStrip::image),
    // decoded on the game's thread and owned by the tick's capture: never game memory.
    std::span<const UiImage> effect_images{};
    // The sky shells' matrices as the game drew them (bit k of sky_shell_mask: shell k has one),
    // in the sky's own units; a shell without one is drawn as it is stored.
    std::array<Mat4, 8> sky_shells{};
    // Bit k set: sky shell k has a matrix in sky_shells.
    unsigned sky_shell_mask = 0;
    // Bit k set: the game drew sky shell k before the sky's sprites, so the sprites go over it.
    // The other shells go over the sprites.
    unsigned sky_shells_under_sprites = 0;
    // The vertices of every strip (EffectStrip::first).
    std::span<const EffectVertex> strip_vertices{};
    // The frame's world effect strips, in the order the game sent them.
    std::span<const EffectStrip> strips{};
    // The frame recorder's commands (docs/port/FRAME_RECORDER.md) and where they go in the 2D
    // path: `recording` drawn in the order of `splices`; the first `splices_before_world` of them before the world. Null: none.
    const FrameRecording* recording = nullptr;
    std::span<const FrameSplice> splices{};  // The commands, in order.
    std::size_t splices_before_world = 0;    // How many splices come before the world.
    // Split screen: each local player's view picture (a GPU texture, 0 for none,
    // frontend/split_views.cpp), drawn where `recording` reaches that view's World command: over
    // what the game drew in the view before its world (its viewport's clear) and under what it
    // draws after (its HUD), as the console's lists drew one view after another.
    std::array<unsigned, kFrameViews> view_pictures{};
    // Mobys the game draws into a texture (the vendor's item and salesman screens, the page menus'
    // widgets): at their place in the 2D path (FrameOp::Mobys), called with the
    // command's value and the off-screen target bound (its framebuffer, its side in GPU pixels, and
    // the centre of the game's projection in it, in the chip's pixels of its 512 square; whether
    // its depth is cleared first: the first mobys of a panel, not those drawn right after others).
    std::function<void(
        std::uint64_t mobys,
        unsigned framebuffer,
        int size,
        float centre_x,
        float centre_y,
        bool clear_depth
    )>
        target_mobys;
    // Mobys a menu drew on the screen over a world drawn under it, with a camera of their own (the
    // pause menu's frame objects while a party plays, frontend menu_layers.h): at their place in
    // the 2D path, called with the command's value and the frame's target bound; whether its depth
    // is cleared first (the first of the frame: the world's depth is not theirs). Empty: they
    // are passed over, as the mobys are drawn in the world.
    std::function<void(std::uint64_t mobys, const RenderTarget& target, bool clear_depth)>
        screen_mobys;
    // The colour the target is cleared to (RGBA).
    std::array<float, 4> clear_colour{0.0f, 0.0f, 0.0f, 1.0f};
    // The target already holds the picture to start from (a tick that draws no world of its own):
    // only depth is cleared.
    bool keep_colour = false;
    // The tick's 2D goes over the last picture shown (frontend/tick_picture.h, Overdraw): nothing
    // clears the frame, so a full-screen fill that replaces it is the game's clear and is drawn.
    bool over_last_picture = false;
    // Something reads the target's depth after render() (a split screen view's effect weighed by
    // distance): it is not let go at the frame's end.
    bool keep_depth = false;
    // Clamp world depth through the temporal resolve. Normal depth can then push the near
    // plane out for finer precision while closer geometry still draws at the nearest depth.
    bool depth_clamp = false;
    // The passes this frame adds to the renderers' own (frame/frame_passes.h).
    FramePasses passes{};
    // The game's tick this frame shows (the same for the frames drawn between two ticks).
    std::uint64_t frame = 0;
    // The game's ticks a second: 60, or 50 for Going Commando's PAL. Effects timed by `frame`
    // count seconds as frame / tick_rate.
    double tick_rate = 60.0;
    // Time in seconds, as the caller counts it (the viewer: since it started).
    double seconds = 0.0;
};

// Where a frame is drawn: a framebuffer (0 is the window) and its size.
struct RenderTarget {
    unsigned framebuffer = 0;  // GPU framebuffer; 0 is the window.
    int width = 0;             // Width in pixels.
    int height = 0;            // Height in pixels.
    // A target wider than the game's 4:3 picture (widescreen): the picture's width as a part of
    // the target's, under 1. The world fills the target; the 2D path's picture is drawn in its
    // middle, at the game's shape (DirectRenderer), and only what covers the whole picture (a
    // fade, a clear, the frame drawn back) is drawn across the whole target.
    float picture_scale_x = 1.0f;
    // A multisampled target (anti-aliasing) cannot be read or sampled: this is a framebuffer of
    // the same size with one sample a pixel to resolve it into first (readable()); 0 for a plain
    // target, which is read as it is.
    unsigned resolve_framebuffer = 0;
    // On a target wider than the picture: what the game cut at the television's sides (a scissor
    // of the screen's whole width) is cut at the target's sides instead, so that the HUD's parts
    // the game moved out past its picture's sides (the player's "HUD: Edges") are seen.
    bool wide_2d = false;
    // Optional single-sample depth texture attached to this framebuffer.
    // Borrowed for read-only compute/offscreen passes; zero keeps copy/resolve paths.
    unsigned depth_texture = 0;
    // Borrowed resolved view-space smooth normals from the depth/normal prepass, or zero.
    unsigned normal_texture = 0;
    // The world camera's depth terms, its projection's entries 10 and 14 (perspective_reversed):
    // where a distance lies in this target's depth buffer. Zeros without a world.
    std::array<float, 2> depth_lens{};
};

// The framebuffer to read `target` from (glReadPixels, glCopyTexSubImage2D, a scaled blit): the
// target itself, or its samples resolved now into its resolve_framebuffer. Leaves the read and
// draw framebuffer bindings changed.
unsigned readable(const RenderTarget& target);

// Draw counts for one frame.
struct FrameStats {
    int draw_calls = 0;           // GPU draw calls.
    std::uint64_t triangles = 0;  // Triangles drawn.
};

// Outputs of the prepass and AO stage for lighting the current world target.
struct SurfaceLightingInputs {
    unsigned depth = 0;                   // Prepass depth texture.
    unsigned normals = 0;                 // Prepass view-space normals texture.
    unsigned ambient_visibility = 0;      // Full-resolution visibility for per-fragment lighting.
    unsigned raw_ambient_visibility = 0;  // Buffer sampled by the early lighting compute pass.
    int ao_scale = 2;                     // 1 at full resolution, 2 at half.
    float ao_strength = 1;                // GTAO strength.
};

// Coarse cache buffers and their shader views, plus optional resolved lighting.
struct EarlyLightingCache {
    std::array<unsigned, 3>
        buffers{};                    // Coarse lighting, guides, optional full-resolution lighting.
    std::array<unsigned, 2> views{};  // Their shader views.

    // True once the cache buffers exist.
    explicit operator bool() const { return buffers[0] != 0; }
};

// What every renderer shares during a frame.
struct RenderState {
    TexturePool& textures;                     // The window's texture pool.
    RenderTarget target;                       // Where the frame is drawn.
    FrameStats stats;                          // Draw counts so far.
    bool depth_prepass = false;                // True while the depth prepass draws.
    bool prepass_normals = false;              // The prepass writes normals, not depth alone.
    bool reuse_prepass_depth = false;          // World colour reuses the prepass depth.
    SurfaceLightingInputs surface_lighting{};  // The prepass and AO outputs.
    EarlyLightingCache early_lighting{};       // The early lighting cache.
    bool world_shadows_prepared = false;       // A pass has prepared world shadows.
    bool atmosphere_prepared = false;          // A pass has prepared the atmosphere.
    int opaque_colour_phase = -1;              // The opaque colour round drawn, or -1.
    bool opaque_colour_batched = false;        // Opaque colour was already batched.
    unsigned pre_particle_colour_texture = 0;  // Borrowed only before the first particle draw.
};

// Legacy has inseparable prelit colour; Indirect consumes a visibility texture;
// Unoccluded is a diagnostic view that must bypass both AO paths.
enum class AoLighting {
    Legacy,     // prelit colour it cannot separate
    Indirect,   // reads a visibility texture
    Unoccluded  // diagnostic view, no AO
};

class SurfaceRenderer;

// One subsystem's renderer (OpenGOAL's BucketRenderer).
class BucketRenderer {
public:
    // Names the renderer and gives the bucket it draws.
    BucketRenderer(std::string name, Bucket bucket) : m_name(std::move(name)), m_bucket(bucket) {}

    virtual ~BucketRenderer() = default;
    BucketRenderer(const BucketRenderer&) = delete;
    BucketRenderer& operator=(const BucketRenderer&) = delete;

    // Create GPU objects (shaders, buffers); the context is current.
    virtual bool init(RenderState& state, std::string& error) {
        (void)state;
        (void)error;
        return true;
    }

    // Draw this subsystem's part of the frame.
    virtual void render(const FrameInput& input, RenderState& state) = 0;

    // This renderer as one that draws the world's surfaces, or null.
    [[nodiscard]] virtual SurfaceRenderer* surface() { return nullptr; }

    // Opaque/cutout depth only; never replay blended effects, UI or sky.
    virtual void render_depth(const FrameInput&, RenderState&) {}

    // True when this world bucket can defer colour with stable frame-owned inputs and callbacks.
    [[nodiscard]] virtual bool prepares_colour_chain() const { return false; }

    // Declares colour work with frame-owned inputs; overrides may prepare effect geometry first.
    // The enclosing synchronous chain owns `input` and `state` until recording finishes.
    [[nodiscard]] virtual Result<void> record_colour(const FrameInput& input, RenderState& state);

    // Whether render() times itself on the GPU, so the frame does not time the pass.
    [[nodiscard]] virtual bool owns_gpu_timing() const { return false; }

    // Reads this frame's commands ahead of render() (the HUD, before the AfterWorld passes), so
    // that reads_frame_depth() can answer. render() then only draws.
    virtual void prepare(const FrameInput&, RenderState&) {}

    // Whether what render() draws tests against the frame's depth. Unknown: true.
    [[nodiscard]] virtual bool reads_frame_depth() const { return true; }

    // After prepare(): nothing is drawn on the frame.
    [[nodiscard]] virtual bool draws_nothing() const { return false; }

    // Free GPU objects; the context is still current.
    virtual void release() {}

    // The renderer's name, for logs and stats.
    [[nodiscard]] const std::string& name() const { return m_name; }

    // The bucket the renderer draws.
    [[nodiscard]] Bucket bucket() const { return m_bucket; }

    // A disabled renderer is skipped in render().
    bool enabled = true;

private:
    std::string m_name;  // The renderer's name.
    Bucket m_bucket;     // The bucket it draws.
};

// A renderer of the world's surfaces (the scene's LayerRenderer): the frame draws the opaque part of
// these in rounds, solid geometry of every layer before any cut-out one, after a depth pass they
// share, with ambient occlusion and light worked out from that depth.
class SurfaceRenderer : public BucketRenderer {
public:
    using BucketRenderer::BucketRenderer;

    [[nodiscard]] SurfaceRenderer* surface() final { return this; }

    // How the renderer lights with AO; Legacy unless it says otherwise.
    [[nodiscard]] virtual AoLighting ao_lighting() const { return AoLighting::Legacy; }

    // Optional opaque colour rounds after the shared world depth prepass.
    // Round 0 is static solid geometry; round 1 is alpha-capable geometry.
    [[nodiscard]] virtual bool batches_opaque_colour() const { return false; }

    // Whether an opaque batch ends after this renderer, keeping its blended work in order.
    [[nodiscard]] virtual bool opaque_colour_barrier() const { return true; }

    // This provider declares each opaque round after visibility is available.
    [[nodiscard]] virtual bool prepares_own_opaque_colour() const { return false; }

    // Draws opaque colour round `phase` (0 solid, 1 alpha-capable).
    virtual void render_opaque_colour(unsigned, const FrameInput&, RenderState&) {}

    // Borrows matching early cache buffers through execution; empty keeps colour outside the chain.
    [[nodiscard]] virtual std::span<const unsigned> opaque_colour_buffers(
        const FrameInput&, const RenderState&
    ) const {
        return {};
    }

    // Whether this renderer has the enhanced lighting.
    [[nodiscard]] virtual bool enhanced_lighting_available() const { return false; }

    // Whether this frame needs the early lighting pass for this renderer.
    [[nodiscard]] virtual bool needs_early_lighting(const FrameInput&) const { return false; }

    // True when shadow and lighting inputs can be prepared as scoped graph declarations.
    [[nodiscard]] virtual bool prepares_surface_chain(const FrameInput&, const RenderState&) const {
        return false;
    }

    // Draws the early lighting from the prepass outputs.
    virtual void render_early_lighting(
        const SurfaceLightingInputs&, const FrameInput&, RenderState&
    ) {}
};

// Whether `bucket` is drawn this frame and takes part in the opaque rounds.
[[nodiscard]] bool batches_opaque(BucketRenderer& bucket);

// The frame's renderers, run in order over one target, and the texture pool they share.
class Renderer {
public:
    Renderer() = default;
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // Initialises every renderer added so far; the device must be open. Renderers added later are
    // initialised as they are added.
    bool init(std::string& error);

    // Appended in drawing order. Returns the renderer, or null if its init failed.
    BucketRenderer* add(std::unique_ptr<BucketRenderer> renderer, std::string& error);

    // Draw one frame into `target`: clear it (depth to 0, for reversed
    // depth), then run each enabled renderer in order.
    void render(const FrameInput& input, const RenderTarget& target);

    // Free every GPU object (the context must still be current).
    void release();

    // Drop every subsystem renderer (released first) but keep the texture pool: the console's GS
    // memory outlives a change of level, and what the game uploaded stays there.
    void clear_renderers();

    // The texture pool every renderer draws with.
    TexturePool& textures() { return m_textures; }

    // The renderers in drawing order.
    std::span<const std::unique_ptr<BucketRenderer>> renderers() const { return m_renderers; }

    // Registers the frame's ambient occlusion (polaris/features/effects/ambient_occlusion.h), run when a
    // frame asks for it (FrameInput::gtao) and an enabled renderer has the enhanced lighting.
    // Without one, a frame that asks draws none. The game programs register the enhanced
    // renderer's GTAO.
    void set_ambient_occlusion(std::unique_ptr<AmbientOcclusion> ambient_occlusion);

    // The draw counts of the last frame drawn.
    const FrameStats& last_stats() const { return m_stats; }

    // Whether this frame's HUD tests against the world's depth; known from right before
    // the AfterWorld passes until the next frame.
    bool hud_reads_depth() const { return m_hud_reads_depth; }

    // In an AfterWorld pass: something still draws on the frame after it (the HUD, ambient occlusion).
    bool hud_draws() const { return m_hud_draws; }

private:
    // What render() works out about the frame before its passes.
    struct FramePlan {
        bool gtao = false;               // Ambient occlusion is drawn this frame.
        bool scoped_ao = false;          // A world renderer lights with its own AO.
        bool needs_indirect_ao = false;  // A world renderer lights with indirect AO.
        bool early_lighting = false;     // A renderer asks for early lighting.
        bool prepass_needed = false;     // The world depth prepass runs.
        bool discard_prepass = false;    // The profiling probe throws the prepass depth away.
        bool depth_clamp = false;        // The world's passes clamp depth.
        std::size_t hud = 0;             // The HUD's renderer; the count when there is none.
        std::size_t ao_before = 0;       // One past the last world renderer; 0 for none.
    };

    // The frame's walk over its renderers: its inputs, its plan and what is done so far.
    struct FrameWalk {
        const FrameInput& input;  // The frame.
        RenderState& state;       // The renderers' shared state.
        FramePlan plan;           // What plan_frame() worked out.
        RenderTarget target;      // The frame's target; the resolved one at the HUD.
        std::span<std::uint8_t> opaque_prepared{};  // Per renderer: its opaque colour is batched.
        std::optional<RenderTarget>
            resolved_world{};            // The world resolved by its colour recording.
        bool ao_applied = false;         // Ambient occlusion has been drawn.
        bool prepass_done = false;       // The depth prepass has run.
        bool particles_started = false;  // The particle background was captured.
    };

    // Sets and clears the frame's target, depth to 0 for reversed depth.
    void clear_frame(const FrameInput& input, const RenderTarget& target);
    // Works out the frame's AO, prepass, early lighting and HUD position.
    [[nodiscard]] FramePlan plan_frame(const FrameInput& input) const;
    // Runs renderer `i`'s pass; returns the last renderer it covered.
    std::size_t render_pass(FrameWalk& walk, std::size_t i);
    // Runs the prepass at the first world pass and records colour chains; returns the first
    // renderer after what was recorded, `i` when nothing was.
    std::size_t run_world_colour(FrameWalk& walk, std::size_t i);
    // Runs the prepass, the opaque batch and the colour chain as one surface chain; returns as
    // run_world_colour does.
    std::size_t run_shared_prepass(FrameWalk& walk, std::size_t i, bool colour_chain);
    // Records the opaque batch from renderer `i` with its lighting inputs; false, and nothing
    // recorded, when a layer has none.
    bool prepare_opaque_batch(FrameWalk& walk, std::size_t i);
    // Records world colour from renderer `i`, through to the HUD when it can; returns the first
    // renderer after what was recorded.
    std::size_t record_colour_from(FrameWalk& walk, std::size_t i);
    // Batches the opaque colour from renderer `i` that no prepass batched.
    void batch_opaque_colour(FrameWalk& walk, std::size_t i);
    // Draws AO over the finished world; without the prepass it reads a copy of the depth.
    void draw_ao_over_world(FrameWalk& walk);
    // Draws the frame's AO right after the last world pass.
    void apply_world_ao(FrameWalk& walk, std::size_t i);
    // Captures the particle background at the first particle bucket.
    void start_particles(FrameWalk& walk, std::size_t i);
    // The HUD's boundary: the world resolved, the HUD prepared, depth clamp off, the
    // AfterWorld passes run.
    void enter_hud(FrameWalk& walk, std::size_t i);
    // Resolves the world's temporal reconstruction into the HUD's target.
    void resolve_world(FrameWalk& walk);
    // Draws renderer `i` when it is enabled.
    void draw_renderer(FrameWalk& walk, std::size_t i);
    // Draws AO the loop did not reach, drops depth and stencil, and ends the frame's textures.
    void finish_frame(FrameWalk& walk);

    std::unique_ptr<AmbientOcclusion> m_ambient_occlusion;  // Null until one is registered.
    // Starts normal-writing depth with matching samples; allocation failure logs and returns false.
    [[nodiscard]] bool begin_surface_prepass(RenderState& state);
    // Records world depth/normal writes and their optional Vulkan graph boundary.
    void render_surface_prepass(const FrameInput& input, RenderState& state, bool normals);
    // Clears and draws the prepass using the existing scene renderers.
    void draw_surface_prepass(const FrameInput& input, RenderState& state, bool normals);
    // Resolves normals and copies depth back, preserving the existing background colour.
    void finish_surface_prepass(const RenderTarget& target);
    // Builds this frame's prepass outputs and early-lighting cache before world colour.
    void prepare_world_lighting(
        const FrameInput& input,
        const RenderTarget& target,
        RenderState& state,
        const FramePlan& plan
    );
    // Draws the world's depth (and normals when `normals`) and starts the frame's surface lighting
    // inputs from it.
    void run_world_prepass(
        const FrameInput& input, const RenderTarget& target, RenderState& state, bool normals
    );
    // Draws indirect AO on the prepass; its depth then serves the passes after it.
    void run_indirect_ao(const FrameInput& input, RenderState& state, bool early_lighting);
    // Gives probe selection and the light selection pass the world's depth, copied when no pass
    // made one.
    void select_probe_depth(
        const FrameInput& input, const RenderTarget& target, RenderState& state
    );
    // Draws the early lighting of each enabled renderer that asks for it.
    void draw_early_lighting(const FrameInput& input, RenderState& state);
    // Checks the initial supported chain shape without changing quality or sample settings.
    [[nodiscard]] bool can_prepare_surface_chain(const FrameInput&, const RenderState&) const;
    // Stops a contiguous opaque batch before the next layer's blended work.
    std::size_t opaque_colour_end(std::size_t first) const;
    // Borrows reusable storage until the next batch gathers its early cache reads.
    // Returns empty when any layer needs standalone colour.
    std::span<const unsigned> opaque_colour_buffers(
        std::size_t first, std::size_t end, const FrameInput& input, const RenderState& state
    );
    // Records the existing solid/cutout rounds without changing their order or culling.
    void draw_opaque_colour(
        std::size_t first,
        std::size_t end,
        const FrameInput& input,
        RenderState& state,
        std::optional<unsigned> only_phase
    );

    // What an opaque batch records with: the frame, its state and the early cache reads.
    struct OpaqueRecording {
        const FrameInput& input;            // The frame.
        RenderState& state;                 // The renderers' shared state.
        std::span<const unsigned> buffers;  // The early cache reads.
    };

    // Records renderers `begin` to `stop` of an opaque batch as one colour pass of round `phase`
    // (every round when empty).
    [[nodiscard]] Result<void> record_opaque_range(
        const OpaqueRecording& recording,
        std::size_t begin,
        std::size_t stop,
        std::optional<unsigned> phase
    );
    // Records one round of an opaque batch, split around each layer that prepares its own colour.
    [[nodiscard]] Result<void> record_opaque_phase(
        const OpaqueRecording& recording, std::size_t first, std::size_t end, unsigned phase
    );
    // Declares optional cache reads before recording or deferring the unchanged opaque batch.
    [[nodiscard]] Result<void> record_opaque_colour(
        std::size_t first,
        std::size_t end,
        const FrameInput& input,
        RenderState& state,
        std::span<const unsigned> buffers = {}
    );
    // Bounds a consecutive known world-colour sequence without crossing effects, UI or unknown
    // renderers.
    std::size_t world_colour_end(std::size_t first) const;
    // Requires known colour providers and a joining temporal resolve through the last pre-HUD bucket.
    bool can_prepare_world_tail(std::size_t first, std::size_t hud, const FrameInput& input) const;
    // Joins the remaining world/effects, opaque snapshot and temporal resolve before HUD work,
    // from renderer `first` to the HUD.
    [[nodiscard]] Result<RenderTarget> record_world_tail(std::size_t first, FrameWalk& walk);
    // Runs the first particle boundary even when the bucket itself is disabled.
    bool capture_particle_background(const FrameInput& input, RenderState& state, bool enabled);
    // Queues ordered opaque and blended work while retaining the existing batch barriers.
    [[nodiscard]] Result<void> record_world_colour(
        std::size_t first,
        std::size_t end,
        const FrameInput& input,
        RenderState& state,
        std::span<std::uint8_t> opaque_prepared
    );
    // Records a bucket with its own captured opaque-batch flag and render-thread timing.
    [[nodiscard]] Result<void> record_bucket_colour(
        std::size_t index, const FrameInput& input, RenderState& state, bool opaque_batched
    );
    // Depth for GPU probe selection, single-sampled.
    FrameBuffer m_selection_depth;
    // Owns smooth normals and owns depth when it cannot borrow the world attachment.
    FrameBuffer m_surface_prepass;
    // True when the prepass borrows the frame's depth instead of owning one.
    bool m_surface_prepass_shared_depth = false;
    // The GS memory's textures as uploaded; kept across levels.
    TexturePool m_textures;
    // The renderers in drawing order.
    std::vector<std::unique_ptr<BucketRenderer>> m_renderers;
    // Reused storage for opaque_colour_buffers().
    std::vector<unsigned> m_opaque_colour_buffers;
    // The draw counts of the last frame.
    FrameStats m_stats;
    bool m_hud_reads_depth = true;  // hud_reads_depth
    bool m_hud_draws = true;        // hud_draws
    // True once init() has run.
    bool m_initialised = false;
};

}  // namespace openrac::renderer
