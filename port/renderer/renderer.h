// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The renderer's shape, after OpenGOAL's (OPENGOAL_NOTES.md, section 3): a
// frame is a list of per-subsystem renderers run in the order the game draws
// (RENDERER.md, section 1: sky, terrain, ties, shrubs, mobys, particles, then
// the 2D), each one drawing its own kind of thing on the GPU from what the
// game prepared for it. Nothing models the console's graphics hardware: a
// renderer either reads the packets the game built for its subsystem (the
// direct renderer, for the 2D path) or draws converted assets with the
// camera, visibility and lights the game computed (the world renderers, see
// subsystems.h).
//
// How the game hands a frame over is still open (DESIGN.md, section 4, item
// 3). FrameInput carries, per bucket, the bytes the game built for it at its
// sync point (VU1_sendChain) and the camera; it grows as the hand-off is
// decided.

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
#include "renderer/effects/ambient_occlusion.h"
#include "renderer/effects/effect_state.h"
#include "renderer/effects/shadow_volume.h"
#include "renderer/effects/water_impulse.h"
#include "renderer/frame/frame_record.h"
#include "renderer/frame/ui_records.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/math.h"
#include "renderer/settings/cloud_shadow_settings.h"
#include "renderer/settings/early_lighting_settings.h"
#include "renderer/settings/gtao_settings.h"
#include "renderer/settings/shadow_settings.h"
#include "renderer/settings/volumetric_settings.h"
#include "renderer/textures/texture_filter.h"
#include "renderer/textures/texture_pool.h"

namespace openrac::renderer {

// What the game draws, in DrawWorld's order.
enum class Bucket : std::uint8_t {
    Sky,
    Terrain,
    Ties,
    Shrubs,
    Mobys,
    Particles,
    Hud,  // the 2D path: HUD, text, fades, letterbox (GIF packets)
    Count,
};

inline constexpr std::size_t kBucketCount = static_cast<std::size_t>(Bucket::Count);

const char* bucket_name(Bucket bucket);

// A world-space effect light. Radiance is linear RGB and range is in game units.
struct PointEmitter {
    Vec3 position;
    Vec3 radiance;
    float range;
    bool operator==(const PointEmitter&) const = default;
};

struct Camera {
    Mat4 view = identity();        // world (game axes) to view
    Mat4 projection = identity();  // view to clip, reversed depth (math.h)
    Vec3 position{};
    std::optional<Vec3> target;  // Captured tracking focus; independent of eye rotation/orbit.
    std::uint64_t target_id = 0;
};

// A textured quad the game drew in the world from a draw callback (rac1's func_001F7EF8, ReRAC's
// FastDrawQuadReal): four corners in world space, drawn as the strip 0 1 2, 1 2 3, with the GS
// registers the game gave it. Colours are the chip's RGBA bytes (0x80 = 1.0); ST are normalised.
struct EffectQuad {
    float corner[4][4];
    std::uint32_t rgba[4];
    float st[4][2];
    std::uint64_t clamp, tex0, tex1, alpha;
    // FrameInput::effect_uploads[uploads], [uploads + 1]: the CLUT and the pixels put at TEX0's
    // blocks just before this quad (the game pages its effect textures through the same blocks
    // during a frame); -1 when the texture is already in the pool.
    int uploads = -1;
    // When nonzero, the texture's and CLUT's blocks in the pool instead of TEX0's (a texture the
    // window keeps at a key of its own, past the GS's 14-bit blocks).
    std::uint32_t tbp = 0, cbp = 0;
    // The GS TEST and ZBUF the game's display list left in effect where the quad was drawn, when
    // the game marks its quads there (openrac_game_effect_quad_marker): its alpha test, what a
    // pixel that fails it writes, and whether Z is written (ZMSK). 0 and 0 when unknown: then
    // every pixel is drawn and no Z is written.
    std::uint64_t test = 0, zbuf = 0;
    bool registers = false;  // test and zbuf were read from the list
    // What the quad draws, the same from one tick to the next (a particle's slot), or 0.
    std::uint32_t id = 0;
    // Its shape is the tick's own (a sprite or a flat quad, turned by its record's rotation, which
    // a game may pick at random each tick): a frame between ticks moves it whole, by its centre,
    // rather than each corner part way (which shrinks a quad turned between the two ticks).
    // With an attachment, it follows the anchor's position without rotating its world offset.
    bool rigid = false;
    // Untextured: the chip's TME off, the vertex colours as drawn (a particle line, kind 2). No
    // texture is sampled and tbp, cbp are not used.
    bool untextured = false;
    // The moby it belongs to (its game address), or 0: a frame between ticks may move it with the
    // moby's body as that frame draws it, rather than leaving it at the tick's place, ahead.
    std::uint32_t parent = 0;
    // Physical attachment for current-tick geometry; callback ownership alone does not imply this.
    std::uint32_t attachment = 0;
    // The quad samples the game's copy of the frame drawn so far (GameProfile::frame_copy_texture:
    // Up Your Arsenal's refraction rings, the Nitro Launcher's implosion among them), its ST the
    // place in the game's picture. Drawn from a native snapshot of the target taken before the
    // pass's first such quad or strip, never from the chip's frame copy (EffectRenderer,
    // frame_copy_st), as EffectStrip::frame_copy is.
    bool frame_copy = false;
    // Drawn with `state` (openrac_game_material_quad's native material) and FrameInput::
    // effect_images[image - 1] (0: none; untextured says whether it samples one): clamp, tex0,
    // tex1, alpha, uploads, tbp, cbp, test, zbuf and registers are then not read.
    bool native = false;
    EffectState state{};
    std::uint32_t image = 0;
};

// A strip the game sent to its VU1 strip program (rac1: func_L00_001FDE48's packets: the seas,
// liquids and other callback meshes): count vertices from first in FrameInput::strip_vertices, in
// world space, drawn as a triangle strip with the GS registers in effect when the game sent it.
struct EffectVertex {
    float x, y, z;
    float s, t;
    std::uint32_t rgba;  // the chip's bytes, R low (0x80 = 1.0)
};

// Optional authored UV motion, captured with the draw packet so pauses and delayed frames agree.
struct EffectUvMotion {
    std::array<float, 2> offset{};
    float amplitude = 0;
    std::uint32_t phase = 0;
    bool enabled = false;
    bool operator==(const EffectUvMotion&) const = default;
};

struct EffectStrip {
    // Physical parent at the previous tick, for geometry from a delayed display list; 0 is unbound.
    std::uint32_t previous_parent = 0;
    // The strip follows its parent's move alone, its world offsets kept (what is drawn on the
    // hero, his weapon and his shield), rather than turning with the parent's axes.
    bool previous_parent_position_only = false;
    std::uint32_t first = 0, count = 0;
    std::uint64_t clamp = 0, tex0 = 0, tex1 = 0, alpha = 0x44;
    std::uint64_t test = 0;  // TEST as the DIRECT data before the strip leaves it (0: none seen)
    // FrameInput::effect_uploads[uploads..uploads + upload_count): the images the game sent to
    // TEX0's blocks just before the strip; put in the pool before it is drawn.
    int uploads = -1, upload_count = 0;
    std::uint32_t surface = 0;  // Native semantic marker; 0 leaves the original material alone.
    EffectUvMotion uv_motion{};
    // The GS fog, when the strip's program applies it (PRIM FGE, with the fog line its packet
    // gives: the liquid grid's): F per vertex as the world programs compute it (renderer/world/
    // fog.h: slope per integer unit of depth, offset, lower and upper clamp), towards FOGCOL
    // (display bytes, R low).
    bool fogged = false;
    std::array<float, 4> fog{};
    std::uint32_t fog_colour = 0;
    // Sent before the world's shrubs or mobys, as marked in the game's display list. Drawn with
    // the liquids before the shrubs, writing depth where the list says (before_mobys_writes_z).
    bool before_mobys = false;
    // The list set ZBUF before the strip: with ZMSK (z_masked), or without (z_written).
    bool z_masked = false;
    bool z_written = false;
    bool blend_disabled = false;  // The strip's GIF tag explicitly clears PRIM.ABE.
    bool second_context = false;  // PRIM.CTXT: drawn with the GS's second register set.
    // Drawn by the strip program's entry that cuts its triangles (GameProfile::
    // strip_cut_program): `vu_clip` is the clip matrix it cuts with (columns), and the effect
    // renderer makes the same cut (strip_clip.h).
    bool vu_cut = false;
    std::array<float, 16> vu_clip{};
    // The strip samples the game's copy of the frame drawn so far (GameProfile::
    // frame_copy_texture: Up Your Arsenal's heat haze), its ST the place in the game's picture.
    // Drawn from a native snapshot of the target taken before the pass's first such strip, never
    // from the chip's frame copy (EffectRenderer, frame_copy_st).
    bool frame_copy = false;
    // Drawn with `state` (openrac_frame_strip's native material) and FrameInput::effect_images[
    // image - 1] (0: none; untextured says whether it samples one): tex0, tex1, clamp, alpha, test,
    // uploads and the z flags are then not read.
    bool native = false;
    bool untextured = false;
    bool chain_depth =
        false;  // state.depth_write is on only once the strip is placed before the mobys
    EffectState state{};
    std::uint32_t image = 0;
};

struct RenderTarget;

// Resolves completed world attachments into the target the HUD will draw into.
struct WorldResolve {
    std::function<RenderTarget(const RenderTarget&)> record;
    bool joins_colour = false;  // This implementation can record inside the world colour chain.
};

// Single-sample world depth supplied to coverage and lighting consumers.
struct WorldDepth {
    unsigned texture = 0;
    int width = 0;
    int height = 0;
};

struct FrameInput {
    TextureFilter texture_filter = TextureFilter::Normal;
    ShadowQuality shadow_quality = ShadowQuality::High;
    ShadowFilter shadow_filter = ShadowFilter::Soft;
    float sun_shadow_distance = kSunShadowDistance;
    float fill_shadow_distance = kFillShadowDistance;
    // The game frontend supplies its setting. Standalone renderer callers use 2x2 cells.
    EarlyLightingQuality early_lighting_quality = EarlyLightingQuality::High;
    CloudShadowSettings cloud_shadows;
    double cloud_seconds = 0.0;
    VolumetricQuality volumetric_quality = VolumetricQuality::Off;
    bool sun_pixel_shadow = false;
    bool hero_pixel_shadow = false;
    bool hero_airborne = false;
    bool space_shadows = false;
    bool transparent_back_faces_first = false;
    bool enhanced_water = false;
    std::span<const WaterImpulse>
        water_impulses;                    // Owned tick snapshot; consumed once per game tick.
    float lily_momentum = .25f;            // Tilt response time; height responds 1.5 times faster.
    std::optional<Vec3> water_interactor;  // Captured hero position, never live game memory.
    std::array<std::optional<Vec3>, 2> water_hands{};  // Animated hand positions at this tick.
    bool gtao = false;
    GtaoSettings gtao_settings;
    std::span<const ShadowCapsule> shadow_capsules;
    Vec3 shadow_extrusion{};
    std::optional<std::array<float, 2>> shadow_heights;
    std::span<const ShadowSet> shadow_sets;  // further casters, each its own extrusion and slab
    // The packets the game built for each bucket this frame (empty when a
    // bucket has nothing, or its renderer draws from elsewhere).
    std::array<std::span<const std::uint8_t>, kBucketCount> packets{};
    // The 2D path's data sent before the world's marker (GifInterpreter::kWorldMarker, put by the
    // terrain pass) or the frame's first VU1 program, whichever comes first; the world comes after:
    // the frame's clear, and what the page menus put under their frame objects (the snapshot of
    // the frame they opened over, darkened). Drawn before the world (DirectBackground).
    std::span<const std::uint8_t> direct_before_world{};
    // Whether the frame drew the level (sky, terrain, ties or shrubs) under its 2D path. Only then
    // is a full-screen fill after the world a fade over it (GifInterpreter::set_over_world); a
    // tick of mobys alone (Going Commando's weapon upgrade) clears its buffer with such fills.
    bool level_drawn = false;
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
    std::span<const ImageUpload> effect_uploads{};
    // The images the native effect quads sample (EffectQuad::image), decoded on the game's thread
    // and owned by the tick's capture: never game memory.
    std::span<const UiImage> effect_images{};
    // The sky shells' matrices as the game drew them (bit k of sky_shell_mask: shell k has one),
    // in the sky's own units; a shell without one is drawn as it is stored.
    std::array<Mat4, 8> sky_shells{};
    unsigned sky_shell_mask = 0;
    std::span<const EffectVertex> strip_vertices{};
    std::span<const EffectStrip> strips{};
    // The 2D layer's quads drawn natively (UiQuad), indexed by their markers in the 2D path.
    std::span<const UiQuad> ui_quads{};
    // The frame recorder's commands (docs/port/FRAME_RECORDER.md) and where they go in the 2D
    // path: `recording` drawn at `splices` (offsets into direct_before_world followed by the HUD
    // bucket's packets); the first `splices_before_world` of them before the world. Null: none.
    const FrameRecording* recording = nullptr;
    std::span<const FrameSplice> splices{};
    std::size_t splices_before_world = 0;
    // Where the HUD bucket's packets start in the 2D path (the bytes before the world come first):
    // the base of the splices after the world.
    std::size_t hud_packets_offset = 0;
    // Split screen: each local player's view picture (a GL texture, 0 for none,
    // frontend/split_views.cpp), drawn where `recording` reaches that view's World command: over
    // what the game drew in the view before its world (its viewport's clear) and under what it
    // draws after (its HUD), as the console's lists drew one view after another.
    std::array<unsigned, kFrameViews> view_pictures{};
    // Mobys the game draws into a texture (the vendor's item and salesman screens, the page menus'
    // widgets): at their marker in the 2D path (GifInterpreter::kMobyMarker), called with the
    // marker's value and the off-screen target bound (its framebuffer, its side in GL pixels, and
    // the centre of the game's projection in it, in the chip's pixels of its 512 square; whether
    // its depth is cleared first: the first mobys of a panel, not those drawn right after others).
    std::function<void(
        std::uint64_t marker,
        unsigned framebuffer,
        int size,
        float centre_x,
        float centre_y,
        bool clear_depth
    )>
        target_mobys;
    // Mobys a menu drew on the screen over a world drawn under it, with a camera of their own (the
    // pause menu's frame objects while a party plays, frontend menu_layers.h): at their marker in
    // the 2D path, called with the marker's value and the frame's target bound; whether its depth
    // is cleared first (the first of the frame: the world's depth is not theirs). Empty: those
    // markers are passed over, as the mobys are drawn in the world.
    std::function<void(std::uint64_t marker, const RenderTarget& target, bool clear_depth)>
        screen_mobys;
    std::array<float, 4> clear_colour{0.0f, 0.0f, 0.0f, 1.0f};
    // The target already holds the picture to start from (a tick that draws no world of its own):
    // only depth is cleared.
    bool keep_colour = false;
    // The tick's 2D goes over the last picture shown (frontend/tick_picture.h, Overdraw): nothing
    // clears the frame, so a full-screen fill that replaces it is the game's clear and is drawn.
    bool over_last_picture = false;
    // Clamp world depth through the temporal resolve. Normal depth can then push the near
    // plane out for finer precision while closer geometry still draws at the nearest depth.
    bool depth_clamp = false;
    // Called with the target as drawn before the HUD's renderer (the world, without the 2D over
    // it): what a copy of the frame the game reads back should hold.
    std::function<void(const RenderTarget&)> before_hud;
    // Captures opaque world colour before particles change it, for temporal reactive masks.
    std::function<void(const RenderTarget&)> on_before_particles;
    // Optional matching RGBA8 texture fully written by the hook for the first particle bucket.
    unsigned pre_particle_colour_texture = 0;
    WorldResolve world_resolve{};
    // Resolved world depth, before world colour: GPU probe selection.
    std::function<void(WorldDepth)> after_world_depth;
    // The game's tick this frame shows (the same for the frames drawn between two ticks).
    std::uint64_t frame = 0;
    // The game's ticks a second: 60, or 50 for Going Commando's PAL. Effects timed by `frame`
    // count seconds as frame / tick_rate.
    double tick_rate = 60.0;
    double seconds = 0.0;
    // Opts a known depth hook into resource/dispatch preparation without draws or readbacks.
    bool prepares_world_depth = false;
};

// Where a frame is drawn: a framebuffer (0 is the window) and its size.
struct RenderTarget {
    unsigned framebuffer = 0;
    int width = 0;
    int height = 0;
    // A target wider than the game's 4:3 picture (widescreen): the picture's width as a part of
    // the target's, under 1. The world fills the target; the 2D path's picture is drawn in its
    // middle, at the game's shape (DirectRenderer), and only what covers the whole picture (a
    // fade, a clear, the frame drawn back) is drawn across the whole target.
    float picture_scale_x = 1.0f;
    // A multisampled target (anti-aliasing) cannot be read or sampled: this is a framebuffer of
    // the same size with one sample a pixel to resolve it into first (readable()); 0 for a plain
    // target, which is read as it is.
    unsigned resolve_framebuffer = 0;
    // The GPU resolves the samples into resolve_framebuffer's colour itself (FrameBuffer::
    // resolves_itself): it is read as it is, with nothing copied first.
    bool resolves_itself = false;
    // On a target wider than the picture: what the game cut at the television's sides (a scissor
    // of the screen's whole width) is cut at the target's sides instead, so that the HUD's parts
    // the game moved out past its picture's sides (the player's "HUD: Edges") are seen.
    bool wide_2d = false;
    // Optional single-sample depth texture attached to this framebuffer.
    // Borrowed for read-only compute/offscreen passes; zero keeps copy/resolve paths.
    unsigned depth_texture = 0;
    // Borrowed resolved view-space smooth normals from the depth/normal prepass, or zero.
    unsigned normal_texture = 0;
};

// The framebuffer to read `target` from (glReadPixels, glCopyTexSubImage2D, a scaled blit): the
// target itself, or its samples resolved now into its resolve_framebuffer. Leaves the read and
// draw framebuffer bindings changed.
unsigned readable(const RenderTarget& target);

struct FrameStats {
    int draw_calls = 0;
    std::uint64_t triangles = 0;
};

// Outputs of the prepass and AO stage for lighting the current world target.
struct SurfaceLightingInputs {
    unsigned depth = 0;
    unsigned normals = 0;
    unsigned ambient_visibility = 0;      // Full-resolution visibility for per-fragment lighting.
    unsigned raw_ambient_visibility = 0;  // Buffer sampled by the early lighting compute pass.
    int ao_scale = 2;
    float ao_strength = 1;
};

// The two resident cache buffers and their shader views, published by the early pass.
struct EarlyLightingCache {
    std::array<unsigned, 2> buffers{};
    std::array<unsigned, 2> views{};

    explicit operator bool() const { return buffers[0] != 0; }
};

// What every renderer shares during a frame.
struct RenderState {
    TexturePool& textures;
    RenderTarget target;
    FrameStats stats;
    bool depth_prepass = false;
    bool reuse_prepass_depth = false;
    SurfaceLightingInputs surface_lighting{};
    EarlyLightingCache early_lighting{};
    bool world_shadows_prepared = false;
    bool atmosphere_prepared = false;
    int opaque_colour_phase = -1;
    bool opaque_colour_batched = false;
    unsigned pre_particle_colour_texture = 0;  // Borrowed only before the first particle draw.
};

// Legacy has inseparable prelit colour; Indirect consumes a visibility texture;
// Unoccluded is a diagnostic view that must bypass both AO paths.
enum class AoLighting {
    Legacy,
    Indirect,
    Unoccluded
};

// One subsystem's renderer (OpenGOAL's BucketRenderer).
class BucketRenderer {
public:
    BucketRenderer(std::string name, Bucket bucket) : m_name(std::move(name)), m_bucket(bucket) {}

    virtual ~BucketRenderer() = default;
    BucketRenderer(const BucketRenderer&) = delete;
    BucketRenderer& operator=(const BucketRenderer&) = delete;

    // Create GL objects (shaders, buffers); the context is current.
    virtual bool init(RenderState& state, std::string& error) {
        (void)state;
        (void)error;
        return true;
    }

    // Draw this subsystem's part of the frame.
    virtual void render(const FrameInput& input, RenderState& state) = 0;

    virtual AoLighting ao_lighting() const { return AoLighting::Legacy; }

    // Opaque/cutout depth only; never replay blended effects, UI or sky.
    virtual void render_depth(const FrameInput&, RenderState&) {}

    // Optional opaque colour rounds after the shared world depth prepass.
    // Round 0 is static solid geometry; round 1 is alpha-capable geometry.
    virtual bool batches_opaque_colour() const { return false; }

    virtual bool opaque_colour_barrier() const { return true; }

    // This provider declares each opaque round after visibility is available.
    virtual bool prepares_own_opaque_colour() const { return false; }

    virtual void render_opaque_colour(unsigned, const FrameInput&, RenderState&) {}

    // Borrows matching early cache buffers through execution; empty keeps colour outside the chain.
    virtual std::span<const unsigned> opaque_colour_buffers(
        const FrameInput&, const RenderState&
    ) const {
        return {};
    }

    // True when this world bucket can defer colour with stable frame-owned inputs and callbacks.
    virtual bool prepares_colour_chain() const { return false; }

    // Declares colour work with frame-owned inputs; overrides may prepare effect geometry first.
    // The enclosing synchronous chain owns `input` and `state` until recording finishes.
    [[nodiscard]] virtual Result<void> record_colour(const FrameInput& input, RenderState& state);

    virtual bool enhanced_lighting_available() const { return false; }

    virtual bool needs_early_lighting(const FrameInput&) const { return false; }

    // True when shadow and lighting inputs can be prepared as scoped graph declarations.
    virtual bool prepares_surface_chain(const FrameInput&, const RenderState&) const {
        return false;
    }

    virtual void render_early_lighting(
        const SurfaceLightingInputs&, const FrameInput&, RenderState&
    ) {}

    virtual bool owns_gpu_timing() const { return false; }

    // Reads this frame's packets ahead of render() (the HUD, before FrameInput::before_hud), so
    // that reads_frame_depth() can answer. render() then only draws.
    virtual void prepare(const FrameInput&, RenderState&) {}

    // Whether what render() draws tests against the frame's depth. Unknown: true.
    virtual bool reads_frame_depth() const { return true; }

    // After prepare(): nothing is drawn on the frame.
    virtual bool draws_nothing() const { return false; }

    // Free GL objects; the context is still current.
    virtual void release() {}

    const std::string& name() const { return m_name; }

    Bucket bucket() const { return m_bucket; }

    bool enabled = true;

private:
    std::string m_name;
    Bucket m_bucket;
};

class Renderer {
public:
    Renderer() = default;
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // After gl::load(): initialise every renderer added so far. Renderers
    // added later are initialised as they are added.
    bool init(std::string& error);

    // Appended in drawing order. Returns the renderer, or null if its init failed.
    BucketRenderer* add(std::unique_ptr<BucketRenderer> renderer, std::string& error);

    // The game's subsystems in DrawWorld's order: the placeholders of
    // subsystems.h for the world, and a DirectRenderer for the 2D.
    bool add_game_renderers(std::string& error);

    // Draw one frame into `target`: clear it (depth to 0, for reversed
    // depth), then run each enabled renderer in order.
    void render(const FrameInput& input, const RenderTarget& target);

    // Free every GL object (the context must still be current).
    void release();

    // Drop every subsystem renderer (released first) but keep the texture pool: the console's GS
    // memory outlives a change of level, and what the game uploaded stays there.
    void clear_renderers();

    TexturePool& textures() { return m_textures; }

    std::span<const std::unique_ptr<BucketRenderer>> renderers() const { return m_renderers; }

    // Registers the frame's ambient occlusion (renderer/effects/ambient_occlusion.h), run when a frame asks
    // for it (FrameInput::gtao) and an enabled renderer has the enhanced lighting. Without one, a
    // frame that asks draws none. The game programs register the enhanced renderer's GTAO.
    void set_ambient_occlusion(std::unique_ptr<AmbientOcclusion> ambient_occlusion);

    const FrameStats& last_stats() const { return m_stats; }

    // Whether this frame's HUD tests against the world's depth; known from just before
    // FrameInput::before_hud is called until the next frame.
    bool hud_reads_depth() const { return m_hud_reads_depth; }

    // In before_hud: something still draws on the frame after it (the HUD, ambient occlusion).
    bool hud_draws() const { return m_hud_draws; }

private:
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
        bool early_lighting,
        bool gtao,
        bool indirect_ao,
        bool discard_prepass
    );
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
    // Declares optional cache reads before recording or deferring the unchanged opaque batch.
    [[nodiscard]] Result<void> record_opaque_colour(
        std::size_t first,
        std::size_t end,
        const FrameInput& input,
        RenderState& state,
        std::span<const unsigned> buffers = {}
    );
    // Bounds a consecutive known world-colour sequence without crossing effects, UI or unknown hooks.
    std::size_t world_colour_end(std::size_t first) const;
    // Requires known colour providers and temporal hooks through the last pre-HUD bucket.
    bool can_prepare_world_tail(std::size_t first, std::size_t hud, const FrameInput& input) const;
    // Joins the remaining world/effects, opaque snapshot and temporal resolve before HUD work.
    [[nodiscard]] Result<RenderTarget> record_world_tail(
        std::size_t first,
        std::size_t hud,
        const FrameInput& input,
        const RenderTarget& world_target,
        RenderState& state,
        std::span<std::uint8_t> opaque_prepared
    );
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
    FrameBuffer m_selection_depth;
    // Owns smooth normals and owns depth when it cannot borrow the world attachment.
    FrameBuffer m_surface_prepass;
    bool m_surface_prepass_shared_depth = false;
    TexturePool m_textures;
    std::vector<std::unique_ptr<BucketRenderer>> m_renderers;
    std::vector<unsigned> m_opaque_colour_buffers;
    FrameStats m_stats;
    bool m_hud_reads_depth = true;  // hud_reads_depth
    bool m_hud_draws = true;        // hud_draws
    bool m_initialised = false;
};

}  // namespace openrac::renderer
