// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// frontend/state.h's world recording: interpolated owned scene data, lighting, temporal resolve
// and native HUD. The level and graphics context are pinned until the worker handoff completes.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "common/breadcrumbs.h"
#include "common/env.h"
#include "common/log.h"
#include "common/profiler.h"
#include "common/stats.h"
#include "debug_overlay.h"
#include "frontend.h"
#include "game/common/frontend/camera_latch.h"
#include "game/common/frontend/geometry.h"
#include "game/common/frontend/pacing.h"
#include "game/common/frontend/photo_capture.h"
#include "game/common/frontend/scene_frame_internal.h"
#include "game/common/mod_play.h"
#include "mod_overlay.h"
#include "mods.h"
#include "openrac/game_host.h"
#include "program/program.h"
#include "renderer/direct/direct.h"
#include "renderer/gl/gl.h"
#include "renderer/gl/precise_depth.h"
#include "renderer/settings/render_opt.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif
#include "scene/moby_pose.h"

namespace openrac::frontend {

bool SceneRenderState::enhanced_graphics_available() const {
    return gl::enhanced_rendering_available();
}

bool SceneRenderState::bounced_light_available() const {
    return enhanced_graphics_available() && scene.probe_data_available();
}

namespace {

// Creates or resets temporal history for the submitted graphics settings.
bool prepare_temporal(SceneFrame& frame) {
    SceneRenderState& owner = frame.owner;
    const Kept& scene = frame.scene;
    const auto& graphics = frame.graphics;

    // 0x1F is the world layers (kWorldLayers): reconstruction needs a world drawn this tick.
    const bool temporal_wanted = owner.enhanced_graphics_available() && graphics.enhanced_graphics
                                 && (graphics.temporal_quality != renderer::TemporalQuality::Off
                                     || (graphics.motion_blur && graphics.motion_blur_strength > 0))
                                 && enhanced::Fsr3::available() && scene.has_camera
                                 && (scene.draws & 0x1Fu) != 0 && !split_screen(scene);

    // SDK and pose history are absent when enhanced reconstruction is not in use.
    if (temporal_wanted && !owner.temporal) {
        owner.temporal = std::make_unique<enhanced::Fsr3>();
        // Register after GL statistics initialise, so SDK owners retire before their exit-time destruction.
        std::atexit([] {
            // A manually closed frontend has already released this owner.
            if (g) {
                // Cleanup still retires temporal history after a reported worker error.
                [[maybe_unused]] const bool finished = finish_render();
                g->render.temporal.reset();
            }
        });
    } else if (!temporal_wanted && owner.temporal) {
        // History left by earlier frames is cleared while reconstruction is off, so it starts fresh
        // when it comes back.
        owner.temporal->reset();
    }

    return temporal_wanted;
}

// ---- Frame configuration ----

// Whether the frame is drawn in half floats: while HDR is shown (docs/port/HDR.md), so that the
// game's blending may add up above white. Each draw's own colour is still clamped to 0..1 as the
// 8-bit frame clamps it (vkgl::clamp_colour_writes), except solid surfaces lit past white
// (mesh.frag); in SDR the frame is 8-bit, as always.
bool hdr_frame() {
#if defined(OPENRAC_VULKAN)
    // OPENRAC_HDR_FRAME: also without an HDR screen, shown clamped, to compare with the 8-bit one.
    return gl::is_vulkan() && (vkgl::hdr_frame() || env::flag(env::Var::HdrFrame));
#else
    return false;
#endif
}

// Clears a new `target` to opaque black and, for a half-float frame (`float_colour`), makes its
// draws clamp their colour.
void clear_new_target(renderer::FrameBuffer& target, bool float_colour) {
    // A transition tick can retain its picture before any world draws into the new target.
    gl::glBindFramebuffer(gl::GL_FRAMEBUFFER, target.id());
    gl::glDisable(gl::GL_SCISSOR_TEST);
    gl::glColorMask(gl::GL_TRUE, gl::GL_TRUE, gl::GL_TRUE, gl::GL_TRUE);
    gl::glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    gl::glClear(gl::GL_COLOR_BUFFER_BIT);

#if defined(OPENRAC_VULKAN)
    // A half-float frame clamps each draw's colour as the 8-bit frame does.
    if (float_colour) {
        vkgl::clamp_colour_writes(target.id());
    }
#endif
}

// Recreates the target when its dimensions, samples, depth-sampling requirement or colour
// format changes.
void resize_target(SceneFrame& frame) {
    auto& target = frame.owner.frame;
    const auto& output = frame.output;
    const bool float_colour = hdr_frame();
    // Enhanced passes need single-sample depth, but only run with probe data. Without it (no bake,
    // or one stopped) the frame keeps the player's anti-aliasing, as the base game does.
    // Photo mode's depth blur reads the depth too.
    const auto& photo = frame.output.camera_debug.photo;

    const bool sampleable_depth =
        (frame.owner.enhanced_graphics_available() && frame.graphics.enhanced_graphics)
        || (photo && photo->depth_blur > 0.0f);

    // Minimized pictures keep their last target until a drawable size returns.
    if (output.box.width <= 0 || output.box.height <= 0) {
        return;
    }

    // Depth that passes read needs one sample a pixel; otherwise the player's anti-aliasing, as far
    // as the GPU allows.
    const int samples =
        sampleable_depth ? 1
                         : std::clamp(frame.graphics.msaa, 1, renderer::FrameBuffer::max_samples());

    // Stable settings reuse the existing attachments.
    if (target.width() == output.width && target.height() == output.height
        && target.samples() == samples && (target.depth_texture() != 0) == sampleable_depth
        && target.float_colour() == float_colour) {
        return;
    }

    std::string error;

    bool created =
        target.create(output.width, output.height, error, samples, sampleable_depth, float_colour);

    // Some drivers advertise sample counts they cannot attach; retry without multisampling.
    if (!created && samples > 1) {
        log::warn("{}; drawing without anti-aliasing", error);
        created = target.create(output.width, output.height, error, 1, false, float_colour);
    }

    // Propagate attachment failure through the worker rather than recording against an incomplete target.
    if (!created) {
        throw std::runtime_error(error);
    }

    clear_new_target(target, float_colour);
    log::info(
        "frame {}x{} for a picture of {}x{} pixels, {} sample(s) a pixel{}",
        target.width(),
        target.height(),
        output.box.width,
        output.box.height,
        target.samples(),
        float_colour ? ", in half floats (HDR)" : ""
    );
}

// Sizes the render target and returns the original picture width within it.
float prepare_target(SceneFrame& frame) {
    const profiling::Zone trace("Prepare render targets");

    auto& output = frame.output;
    const auto& graphics = frame.graphics;
    constexpr int kNativeRenderScale = 100;  // Percent of the output picture.
    int render_scale = graphics.render_scale;

    // Cap the enhanced render target while preserving the player's scale setting.
    if (graphics.enhanced_graphics && frame.owner.enhanced_graphics_available()) {
        render_scale = std::min(render_scale, kNativeRenderScale);
    }

    frame_size(output.box.width, output.box.height, render_scale, output.width, output.height);

    // Photo mode's photo: the world drawn at the size the photo needs for its frames.
    if (const auto& photo = frame.output.camera_debug.photo; photo && photo->shot_width > 0) {
        output.width = photo->shot_width;
        output.height = photo->shot_height;
    }

    resize_target(frame);

    // A wider picture preserves the central television framing; a movie's fills the width.
    if (!frame.scene.movie && output.aspect > kTvAspect && output.box.width > 0
        && output.box.height > 0) {
        return std::min(
            1.0f,
            kTvAspect * static_cast<float>(output.box.height) / static_cast<float>(output.box.width)
        );
    }

    return 1.0f;
}

// Returns a point light at each nanotech orb, with the player's light (only with `enhanced`
// graphics and the light turned on); none otherwise.
std::vector<renderer::PointEmitter> nanotech_emitters(const SceneFrame& frame, bool enhanced) {
    const Kept& scene = frame.scene;
    const auto& graphics = frame.graphics;
    std::vector<renderer::PointEmitter> emitters;
    const auto& orb_light = graphics.nanotech_light;

    // The nanotech orbs glow only with enhanced graphics and a light the player turned on.
    if (enhanced && orb_light.enabled && orb_light.brightness > 0.0f) {
        auto radiance = orb_light.colour;

        // The light's colour, scaled by its brightness.
        for (float& channel : radiance) {
            channel *= orb_light.brightness;
        }

        emitters.reserve(scene.state.nanotech_orbs.size());

        // One point light at each orb.
        for (const auto& position : scene.state.nanotech_orbs) {
            emitters.push_back({position, radiance, orb_light.range});
        }
    }

    return emitters;
}

// Sets the sun of the level's lighting: the level's direction (or the profile's default), the
// player's `main` light with `enhanced` graphics, and the directions shown as defaults.
void set_sun(SceneFrame& frame, bool enhanced, const scene::DirectionalLightDefaults& main) {
    const SceneRenderState& owner = frame.owner;
    const Kept& scene = frame.scene;
    const auto& graphics = frame.graphics;
    const auto& level_lights = owner.level.directional_lights;

    // The sun needs the level's lighting to be set.
    if (auto* lighting = owner.scene.level_lighting()) {
        auto level_sun = level_lights[0].direction;

        // A level that names no sun takes the game profile's default for it.
        if (!level_sun) {
            level_sun = owner.profile->sunlight_direction_default(scene.level);
        }

        const auto authored_sun = owner.scene.authored_light_direction(false);

        frame.output.default_light_directions[0] = level_sun;

        // Without a level sun, the authored light's direction is shown as the default.
        if (!level_sun && authored_sun) {
            frame.output.default_light_directions[0] =
                lighting->default_sunlight_direction(*authored_sun);
        }

        // Without enhanced graphics the level's own sun stands.
        auto sunlight_direction = enhanced ? main.direction : std::nullopt;

        // A player's sun with no direction of its own follows the level's.
        if (enhanced && !sunlight_direction) {
            sunlight_direction = level_sun;
        }

        lighting->set_sunlight_direction(sunlight_direction);
        lighting->set_sunlight_colour(enhanced ? main.colour : std::nullopt);
        lighting->set_coverage_view(enhanced ? graphics.probe_coverage : std::nullopt);
        lighting->set_review_view(frame.output.camera_debug.review_lighting_for(scene.level));
    }
}

// Sets the frame's shadow inputs: quality, distances of the `main` and `fill` lights, cascades,
// clouds, the hero's shadow and the authored shadow state; the pixel shadows need `enhanced`.
void set_shadow_inputs(
    SceneFrame& frame,
    bool enhanced,
    const scene::DirectionalLightDefaults& main,
    const scene::DirectionalLightDefaults& fill
) {
    const SceneRenderState& owner = frame.owner;
    const Kept& scene = frame.scene;
    const auto& graphics = frame.graphics;
    auto& input = frame.input;

    input.shadow_quality = graphics.shadow_quality;
    input.sun_shadow_distance = main.shadow_distance.value_or(renderer::kSunShadowDistance);
    input.fill_shadow_distance = fill.shadow_distance.value_or(renderer::kFillShadowDistance);
    input.shadow_filter = graphics.shadow_filter;
    input.early_lighting_quality = graphics.early_lighting_quality;
    input.volumetric_quality = graphics.volumetric_quality;
    input.sun_pixel_shadow = enhanced && graphics.enhanced_shadows
                             && owner.scene.sun_shadow_enabled() && scene.has_camera
                             && openrac_game_has_level(scene.level);
    input.shadow_cascades = input.sun_pixel_shadow ? graphics.shadow_cascades(&owner.level)
                                                   : renderer::DirectionalShadowCascades{};
    // Authored space levels retain the ship's main-light shadow when the fill is turned off.
    input.space_shadows = input.sun_pixel_shadow && owner.level.ship_shadows;
    input.cloud_shadows =
        graphics.cloud_shadow_override.value_or(owner.profile->cloud_shadow_defaults(scene.level));
    static const bool& clouds_off =
        stats::probe("OPENRAC_CLOUD_SHADOWS_OFF", "Reference: disable cloud shadows");
    input.cloud_shadows.enabled &= input.sun_pixel_shadow && !clouds_off;
    // Match the sky's authored clock when the game exposes it.
    const auto cloud_tick =
        scene.state.sky_tick ? std::uint64_t(*scene.state.sky_tick) : scene.frame;
    input.cloud_seconds = static_cast<double>(cloud_tick) / program::tick_rate();
    input.hero_pixel_shadow = enhanced && graphics.enhanced_shadows
                              && owner.scene.hero_shadow_enabled()
                              && (input.space_shadows || scene.hero_airborne.has_value())
                              && scene.has_camera && openrac_game_has_level(scene.level);
    input.hero_airborne = scene.hero_airborne.value_or(false);
    input.shadow_extrusion = scene.shadow_state.extrusion;

    // Disabled authored shadow state carries no usable height interval.
    if (scene.shadow_state.enabled) {
        input.shadow_heights = scene.shadow_state.heights;
    }
}

// Sets the level scene's options from the player's `graphics`: probe lighting, the sweeps that
// turn passes off, the gameplay rim and the probe bias; some need `enhanced` graphics.
void set_scene_options(SceneRenderState& owner, const settings::Settings& graphics, bool enhanced) {
    owner.scene.set_probe_lighting(
        enhanced && graphics.bounced_light && !graphics.sweep_probe_lighting_off,
        graphics.probe_gi_multiplier
    );
    owner.scene.set_sweep_translucent(
        graphics.sweep_translucent_off,
        graphics.sweep_translucent_unlit,
        graphics.sweep_translucent_full
    );
    owner.scene.set_sweep_moby_blended_off(graphics.sweep_moby_blended_off);
    owner.scene.set_sweep_one_triangle(graphics.sweep_one_triangle);
    // The rim's strength and falloff (0.30, 6.46) and its lift's exponent and gain (0.09, 7.1) are
    // tuned by eye (assumed).
    owner.scene.set_gameplay_rim(enhanced && !graphics.sweep_rim_light_off, 0.30f, 6.46f);
    owner.scene.set_gameplay_rim_lift(enhanced, 0.09f, 7.1f);
    owner.scene.set_probe_bias(graphics.probe_normal_bias, graphics.probe_view_bias);
}

// Applies the submitted settings and authored shadow state.
void set_lighting(SceneFrame& frame) {
    SceneRenderState& owner = frame.owner;
    const auto& graphics = frame.graphics;
    auto& input = frame.input;

    // Boot pictures can arrive before a world renderer exists.
    if (owner.renderer) {
        const int anisotropy = graphics.anisotropy_samples(
            gl::enhanced_rendering_available() && graphics.enhanced_graphics
        );
        owner.renderer->textures().set_anisotropy(static_cast<float>(anisotropy));
    }

    const bool enhanced = owner.enhanced_graphics_available() && graphics.enhanced_graphics;

    owner.scene.set_point_emitters(nanotech_emitters(frame, enhanced));
    input.texture_filter = enhanced ? graphics.texture_filter : renderer::TextureFilter::Normal;
    input.transparent_back_faces_first = enhanced && graphics.transparent_back_faces_first;
    // The lossy render shortcuts follow the setting; High (and the base game) draws in full.
    renderer::render_opt::set_effects_detail(
        enhanced ? graphics.effects_detail : renderer::render_opt::EffectsDetail::High
    );

    // Material overrides follow enhanced graphics.
    if (auto* lighting = owner.scene.level_lighting()) {
        lighting->set_material_overrides(enhanced);
        lighting->set_reflection_probes(graphics.reflection_probes);
    }

    set_scene_options(owner, graphics, enhanced);
    const auto& level_lights = owner.level.directional_lights;
    const auto main = graphics.sun_light.resolve(level_lights[0]);
    const auto fill_defaults = settings::fill_light_defaults(owner.level);
    const auto fill = graphics.fill_light.resolve(fill_defaults);

    set_sun(frame, enhanced, main);
    frame.output.default_light_colours =
        {level_lights[0].colour.value_or(owner.scene.authored_light_colour(false)),
         fill_defaults.colour.value_or(owner.scene.authored_light_colour(true))};

    const bool fill_enabled = enhanced && graphics.fill_light_enabled(owner.level.fill_light);

    auto& default_fill_direction = frame.output.default_light_directions[1];

    default_fill_direction = fill_defaults.direction;

    // A level with no fill default takes the authored fill light's direction.
    if (!default_fill_direction) {
        default_fill_direction = owner.scene.authored_light_direction(true);
    }

    owner.scene.set_directional_light_controls(
        fill_enabled,
        enhanced ? fill.direction : std::nullopt,
        enhanced ? fill.colour : std::nullopt,
        enhanced ? std::array{main.intensity, fill.intensity} : std::array{1.f, 1.f}
    );
    owner.scene.set_probe_spheres(graphics.probe_spheres, graphics.invalid_probe_slots);
    owner.scene.set_area_lights(graphics.ceiling_area_lights);
    owner.scene.set_medial_axis_debug(graphics.medial_axis_debug);
    owner.scene.set_environment_probe_debug(graphics.environment_probe_debug);
    set_shadow_inputs(frame, enhanced, main, fill);
}

// Enables submitted world buckets while retaining native HUD drawing during loading.
void set_buckets(SceneFrame& frame) {
    SceneRenderState& owner = frame.owner;
    const Kept& scene = frame.scene;
    const bool has_camera = frame.has_camera;

    static const bool& opaque_effects_off = stats::probe(
        "OPENRAC_OPAQUE_EFFECTS_OFF", "Reference: draw opaque effects in their original passes"
    );
    frame.input.opaque_effects =
        !opaque_effects_off && owner.game.starts_with("rac1-") && has_camera
        && (scene.draws & (1u << static_cast<unsigned>(renderer::Bucket::Ties))) != 0;

    // Native HUD remains available even when the game submits no world.
    for (auto& bucket : owner.renderer
                            ? owner.renderer->renderers()
                            : std::span<const std::unique_ptr<renderer::BucketRenderer>>{}) {
        // Particle effects are meaningful only with a captured world camera.
        if (bucket->bucket() == renderer::Bucket::Particles) {
            // The effect quads are there only when the game drew them.
            bucket->enabled = has_camera;
        } else if (bucket->bucket() != renderer::Bucket::Hud) {
            // Every other world bucket draws only when the game drew its layer this tick; the HUD
            // stays as it is.
            bucket->enabled =
                has_camera && (scene.draws & (1u << static_cast<unsigned>(bucket->bucket()))) != 0;
        }
    }
}

// Returns the camera to draw the world from: `camera`, or when usable_camera or usable_view
// refuses it (non-finite, degenerate, out past every level: a frame of it is a black screen
// crossed by a few smeared triangles), the last one they accepted, and none before any was. The
// first frame of each run of refused ones is logged (a few runs a session), with the camera's
// numbers, so that a report carries them.
std::optional<renderer::Camera> guard_camera(
    SceneRenderState& owner,
    const host::GameState& state,
    const renderer::Camera& camera,
    std::uint64_t tick
) {
    const CameraPose pose{state.camera_position, state.forward, state.left, state.up};

    // A usable camera is drawn, and kept for frames that have none.
    if (usable_camera(pose) && usable_view(camera.view, camera.projection)) {
        // The first usable camera after a run of refused ones says how long the run was.
        if (owner.refused_camera_frames != 0) {
            log::info("camera usable again after {} refused frame(s)", owner.refused_camera_frames);
            owner.refused_camera_frames = 0;
        }

        owner.good_camera = camera;
        return camera;
    }

    // The first frame of a run is logged; a session logs at most a few runs.
    constexpr int kMostLogged = 4;

    // A refused frame that starts a run is logged, up to kMostLogged runs a session.
    if (owner.refused_camera_frames++ == 0 && owner.refused_camera_logs < kMostLogged) {
        ++owner.refused_camera_logs;
        log::warn(
            "camera: tick {} has an unusable camera (eye {} {} {}, forward {} {} {}, up {} {} {}, "
            "tangents {} {}); {}",
            tick,
            state.camera_position[0],
            state.camera_position[1],
            state.camera_position[2],
            state.forward[0],
            state.forward[1],
            state.forward[2],
            state.up[0],
            state.up[1],
            state.up[2],
            state.tan_half_fov_x,
            state.tan_half_fov_y,
            owner.good_camera ? "drawing the last good one" : "drawing no world"
        );
    }

    return owner.good_camera;
}

// Returns the game's camera for the frame from the (blended, turned) camera `state`: its view, and
// the game's frustum opened to the picture's shape and zoomed by the scene crop. Sets whether
// depth is clamped.
renderer::Camera game_camera(SceneFrame& frame, const host::GameState& state) {
    const Kept& scene = frame.scene;
    auto& input = frame.input;
    const float picture_scale = frame.picture_scale;
    renderer::Camera camera;

    camera.view = state.view();
    camera.target = state.camera_target;
    camera.target_id = state.camera_target_id;
    // Push the near plane out for Normal depth only when clamping preserves closer geometry.
    input.depth_clamp = !renderer::precise_depth() && gl::depth_clamp_available();
    // 0.25 is the near plane pushed out under depth clamping; 0.05 the game's own near plane
    // (assumed).
    const float near_z = input.depth_clamp ? 0.25f : 0.05f;

    // The game's frustum: its horizontal and vertical tangents as the game set them (the frame is
    // the TV's 4:3, which they were made for), not the window's shape. A wider picture keeps the
    // vertical one and opens the horizontal one by as much as the picture is wider: the game's
    // view is its middle.
    // The scene crop (Kept::scene_crop) zooms both tangents in: the 4:3 view across the width.
    const float crop =
        scene.prev_scene_crop + (scene.scene_crop - scene.prev_scene_crop) * frame.output.alpha;
    const float zoom = scene_crop_zoom(crop, picture_scale);

    // A camera without a vertical tangent falls back to a 4:3 picture; 2000 is the far plane.
    camera.projection = renderer::perspective_reversed(
        2.0f * std::atan(state.tan_half_fov_y * zoom),
        (state.tan_half_fov_y > 0.0f ? state.tan_half_fov_x / state.tan_half_fov_y : 4.0f / 3.0f)
            / picture_scale,
        near_z,
        2000.0f
    );
    camera.position = state.camera_position;

    return camera;
}

// Returns the colour the frame clears to: the game's background (with a mod's scene air) under a
// level's world with a camera (`has_camera`), black otherwise or with OPENRAC_BLACK_CLEAR.
std::array<float, 4> clear_colour(const SceneFrame& frame, bool has_camera) {
    const SceneRenderState& owner = frame.owner;
    const Kept& scene = frame.scene;
    auto background = scene.state.background_or(owner.level.background);

    // A mod's scene air (openrac_api.scene_air) over the game's background: in the picture only.
    if (const auto air = mods::scene_air(); air && (air->flags & OPENRAC_AIR_BACKGROUND) != 0) {
        // Each of the background's three colour channels moves toward the air's by its weight.
        for (int i = 0; i < 3; ++i) {
            background[i] += (air->background[i] - background[i]) * air->weight;
        }
    }

    // OPENRAC_BLACK_CLEAR: black under the world, as the PS2 model starts (regress.py oracle).
    static const bool black_clear = env::flag(env::Var::BlackClear);

    return !black_clear && has_camera && (scene.draws & kLevelLayers) != 0
               ? std::array<float, 4>{background[0], background[1], background[2], 1}
               : std::array<float, 4>{0, 0, 0, 1};
}

// Opens the camera's lens for a mod's field of view or the player's gameplay field of view, and
// tells the game's view tests how far (`has_camera`: the frame has a camera).
void open_lens(SceneFrame& frame, bool has_camera) {
    const Kept& scene = frame.scene;
    auto& input = frame.input;

    // Adjust the guarded gameplay lens before the debug camera can replace it. Scaling both
    // projection axes preserves the native aspect ratio and the picture's widescreen expansion.
    // The level's world under the pause menu keeps the lens it was paused with (keep_tick). A tick
    // that drew mobys alone (the pause menu's frame objects over its picture of the frame) is no
    // gameplay view: they are placed for the native lens.
    float opened = 1.0f;
    // A mod's scene may ask for a field of view of its own (openrac_api.camera_fov, vertical
    // degrees): drawn only, in place of the player's lens; the game's view tests open with it.
    const float mod_fov = mods::camera_fov();

    // A mod's field of view replaces the lens on a level view the debug camera does not hold.
    if (has_camera && mod_fov > 0.0f && (scene.draws & kLevelLayers) != 0
        && !frame.output.camera_debug.settings.enabled) {
        const float original = 1.0f / input.camera.projection[5];
        // The vertical half-angle's tangent, from degrees to radians (pi / 180).
        const float wanted = std::tan(mod_fov * 0.5f * 3.14159265f / 180.0f);
        const float scale = original / wanted;

        input.camera.projection[0] *= scale;
        input.camera.projection[5] *= scale;
        opened = std::max(1.0f, 1.0f / scale);
    } else if (has_camera && scene.gameplay_camera && (scene.draws & kLevelLayers) != 0
               && !frame.output.camera_debug.settings.enabled
               && frame.graphics.gameplay_fov != settings::kDefaultGameplayFov) {
        // Otherwise the player's gameplay field of view, a percentage of the game's, scales a
        // gameplay view.
        const float original = 1.0f / input.camera.projection[5];
        const float percent = static_cast<float>(frame.graphics.gameplay_fov) / 100.0f;
        const float scale = original / std::tan(std::atan(original) * percent);

        input.camera.projection[0] *= scale;
        input.camera.projection[5] *= scale;
        opened = 1.0f / scale;
    }

    // The game's view tests of the next ticks open by as much (openrac_game_view_opened).
    set_view_opened(opened);
}

// Updates the probe regions for the frame's camera, sets the level's shadows up once a background
// bake becomes usable, and selects the visible probes after the world's depth when asked.
void select_probes(SceneFrame& frame) {
    SceneRenderState& owner = frame.owner;
    const Kept& scene = frame.scene;
    auto& input = frame.input;

    const bool had_probes = owner.scene.probe_data_available();

    owner.scene.update_lighting();

    // Background bakes can become usable here, after initial level setup skipped modern shadows.
    if (!had_probes && owner.scene.probe_data_available()) {
        configure_level_shadows(owner, scene.level);
    }

    // This hook only prepares declared probe/light selection kernels and stable uploads.
    input.prepares_world_depth = true;
    input.after_world_depth =
        owner.scene.needs_local_light_selection()
            ? std::function<void(renderer::WorldDepth)>([&owner,
                                                         &input](renderer::WorldDepth world_depth) {
                  owner.scene.select_local_lights(world_depth, input.camera);
              })
            : std::function<void(renderer::WorldDepth)>{};
}

// Configures visible buckets, the interpolated camera and probe selection.
void set_camera(SceneFrame& frame) {
    SceneRenderState& owner = frame.owner;
    const Kept& scene = frame.scene;
    auto& input = frame.input;

    // Turned by the late camera latch (frontend/camera_latch.h) when it is on.
    const auto state = turned_camera(
        scene.has_prev_state && frame.output.alpha < 1.0f
            ? blend_camera(scene.prev_state, scene.state, frame.output.alpha, camera_pace(scene))
            : scene.state,
        {frame.output.latch_yaw, frame.output.latch_pivot, frame.output.latch_pitch}
    );
    const renderer::Camera camera = game_camera(frame, state);

    // No camera yet (loading, fades between programs): a black frame, not the level's background.
    // Nor one the guard refuses with no good one to draw instead, nor a tick that draws no world
    // (a loading screen's or a new game's captions, whose view context holds the levels' colours
    // as they come and go). With a world, the colour the game clears to (the level settings'
    // background, which a mod can change), else the extracted level's. Mobys alone are no level:
    // the game cleared to black under them (frontend/tick_picture.h, kLevelLayers).
    const std::optional<renderer::Camera> drawn =
        scene.has_camera ? guard_camera(owner, state, camera, scene.frame) : std::nullopt;
    const bool has_camera = drawn.has_value();

    frame.has_camera = has_camera;
    input.clear_colour = clear_colour(frame, has_camera);
    set_buckets(frame);
    input.camera = drawn.value_or(camera);
    // A menu camera travels outside the grid authored for players on the ground.
    input.pvs_bypass = scene.backdrop || mods::host_camera_overridden()
                       || (scene.gameplay_camera && mods::camera_visibility_bypassed());
    open_lens(frame, has_camera);

    // The debug camera can only take over a frame with a camera.
    if (has_camera) {
        owner.debug_camera
            .apply(input, frame.output.camera_debug, scene.level, owner.level.gravity_centre);
        frame.output.freecam = owner.debug_camera.drawn();
        frame.output.camera_level = scene.level;
    }
}

// The saved eye selects the volume for the whole stop, as the game holds its last transition.
void set_review_environment(SceneFrame& frame) {
    const auto& camera = frame.output.camera_debug;
    if (frame.scene.has_camera && camera.settings.enabled && !camera.photo && camera.placement
        && camera.placement->level == frame.scene.level
        && camera.placement->use_environment_volume) {
        frame.review_environment = assets::closest_env_transition(
            frame.owner.level.environment_transitions, camera.placement->position
        );
    }

    std::optional<renderer::world::WorldFog> fog;
    const auto [volume, blend] = frame.review_environment;
    if (volume && volume->lerps_fog()) {
        const auto& first = volume->side[0];
        const auto& last = volume->side[1];
        fog.emplace();
        fog->near_dist = std::lerp(first.near_distance, last.near_distance, blend) * 1024.f;
        fog->far_dist = std::lerp(first.far_distance, last.far_distance, blend) * 1024.f;
        fog->near_intensity =
            (1.f - std::lerp(first.near_density, last.near_density, blend)) * 255.f;
        fog->far_intensity = (1.f - std::lerp(first.far_density, last.far_density, blend)) * 255.f;
        const auto a = volume->fog_rgb(0);
        const auto b = volume->fog_rgb(1);
        for (std::size_t i = 0; i < fog->colour.size(); ++i) {
            const float channel = std::lerp(float(a[i]), float(b[i]), blend);
            fog->colour[i] = static_cast<std::uint8_t>(std::lround(channel));
        }
    }
    frame.owner.scene.set_review_fog(fog);
}

// ---- World recording ----

// Restores the last frame's let-go samples for a frame drawn over it, or marks them written for
// a fresh one.
void restore_or_clear_samples(SceneRenderState& owner, const renderer::FrameInput& input) {
    // The last frame's samples were let go as they were resolved: one drawn over it starts
    // from its resolved colour, any other clears them.
    if (owner.frame.samples_let_go()) {
        // A frame drawn over the last one starts from its resolved colour.
        if (input.keep_colour) {
            owner.frame.restore_samples();
        } else {
            // A fresh frame clears them instead.
            owner.frame.samples_written();
        }
    }
}

// Returns the frame's render target, with the single-sample depth `enhanced` passes read.
renderer::RenderTarget world_target(const SceneFrame& frame, bool enhanced) {
    const SceneRenderState& owner = frame.owner;
    const auto& graphics = frame.graphics;
    const int width = frame.output.width;
    const int height = frame.output.height;
    const float picture_scale = frame.picture_scale;
    renderer::RenderTarget target{owner.frame.id(), width, height, picture_scale};

    // Enhanced passes read the frame's single-sample depth.
    if (enhanced) {
        target.depth_texture = owner.frame.depth_texture();
    }

    target.resolve_framebuffer = owner.frame.resolve_target();
    target.resolves_itself = owner.frame.resolves_itself();
    target.wide_2d = picture_scale < 1.0f && graphics.hud == settings::Hud::Edges;

    return target;
}

// The colour passes over a world drawn with enhanced graphics: whether any runs, and what runs
// them.
struct ColourFinish {
    bool wanted = false;          // Bloom or the tone mapping preview is on.
    std::function<void()> run{};  // Runs them on the frame; empty when none is wanted.
};

// Returns the colour passes the frame's world gets: bloom and the tone mapping preview, with
// `enhanced` graphics over a world of its own.
ColourFinish colour_finish(const SceneFrame& frame, bool enhanced) {
    SceneRenderState& owner = frame.owner;
    const Kept& scene = frame.scene;
    const auto& graphics = frame.graphics;
    const auto& input = frame.input;

    // 0x1F is the world layers (kWorldLayers): the colour passes run only over a world.
    const bool enhanced_world_colour =
        enhanced && scene.has_camera && !input.keep_colour && (scene.draws & 0x1Fu) != 0;
    const bool bloom_colour =
        enhanced_world_colour && graphics.bloom.enabled && graphics.bloom.strength > 0.0f;
    const bool grade_colour = enhanced_world_colour && graphics.agx_preview;
    const bool finish_world_colour = bloom_colour || grade_colour;

    ColourFinish finish{finish_world_colour, {}};

    // Bloom and optional tone mapping are colour-only and run before late world/HUD work.
    if (finish_world_colour) {
        // The before-HUD chain calls this on the render thread, after the world's draw; `owner`
        // outlives it.
        finish.run = [&owner,
                      bloom_colour,
                      bloom = graphics.bloom,
                      grade_colour,
                      exposure = graphics.adjusted_agx_exposure()] {
            // Bloom first, when on.
            if (bloom_colour) {
                crash::breadcrumb("bloom");
                owner.bloom.apply(owner.frame, bloom);
            }

            // Then the tone mapping preview, when on.
            if (grade_colour) {
                crash::breadcrumb("tone mapping");
                owner.agx.apply(owner.frame, exposure);
            }
        };
    }

    return finish;
}

// Begins the temporal pass on `target` when the frame wants it over a world of its own; it may
// run `finish_colour` itself. Returns whether it does (`finish_world_colour`: one is wanted).
bool begin_temporal(
    SceneFrame& frame,
    renderer::RenderTarget& target,
    const std::function<void()>& finish_colour,
    bool finish_world_colour
) {
    SceneRenderState& owner = frame.owner;
    const Kept& scene = frame.scene;
    const auto& graphics = frame.graphics;
    auto& input = frame.input;
    const bool temporal_wanted = frame.temporal;

    bool colour_finished_by_temporal = false;

    // Loading/menu snapshots bypass history; active world frames resolve before the final HUD bucket.
    if (temporal_wanted && !input.keep_colour) {
        std::string temporal_error;

        const enhanced::TemporalFrame temporal{
            input,
            target,
            owner.frame,
            owner.scene,
            owner.renderer->textures(),
            scene.level,
            graphics.motion_blur,
            graphics.motion_blur_strength,
            scene.cutscene,
            graphics.motion_blur_settings,
            finish_colour
        };
        const bool active = owner.temporal->begin(
            temporal, graphics.temporal_quality, graphics.temporal_sharpness, temporal_error
        );
        colour_finished_by_temporal = active && finish_world_colour;

        // The temporal module reports recoverable setup failures without throwing.
        if (!active && !temporal_error.empty()) {
            log::error("{}", temporal_error);
        }
    }

    return colour_finished_by_temporal;
}

// Wraps the before-HUD work with the mods' drawing under the game's 2D, when they drew any.
void wrap_under_hud(SceneFrame& frame) {
    auto& input = frame.input;

    // The mods' drawing under the game's 2D (interface 1.41): after what came before the HUD
    // (the world kept for the menus is taken without it), and under the heat haze's wrap.
    if (!frame.output.under_hud.vertices().empty()) {
        auto before_hud = std::move(input.before_hud);

        // The renderer calls this on the render thread before the HUD's 2D; `frame` outlives
        // the render.
        input.before_hud = [&frame,
                            before_hud =
                                std::move(before_hud)](const renderer::RenderTarget& hud_target) {
            // The earlier before-HUD work runs first, then the mods' drawing.
            if (before_hud) {
                before_hud(hud_target);
            }

            mod_overlay::draw_under_hud(
                frame.output.under_hud, hud_target.framebuffer, hud_target.width, hud_target.height
            );
        };
    }
}

// Wraps the before-HUD work with the mods' heat haze, over a world of its own (`split`: split
// screen, which has none); OPENRAC_HAZE_LOG logs the first frames with haze.
void wrap_haze(SceneFrame& frame, bool split) {
    SceneRenderState& owner = frame.owner;
    const Kept& scene = frame.scene;
    auto& input = frame.input;

    // The mods' heat haze (interface 1.12), over the world and under the HUD.
    static const bool& haze_log = stats::probe(
        "OPENRAC_HAZE_LOG", "the frame-copy strips and their heat haze patches, in the log"
    );
    static int haze_logged = 0;

    // With OPENRAC_HAZE_LOG, the first 24 frames with haze are logged.
    if (haze_log && !scene.haze.empty() && haze_logged < 24) {
        ++haze_logged;
        log::info(
            "haze drawn frame {}: {} patches, camera {}, keep colour {}, under menu {}, draws "
            "{:#x}",
            scene.frame,
            scene.haze.size(),
            scene.has_camera,
            input.keep_colour,
            scene.world_under_menu,
            scene.draws
        );
    }

    // The haze needs a world of its own: not a kept picture, a world under a menu or split
    // screen (0x1F is kWorldLayers).
    if (!scene.haze.empty() && scene.has_camera && !input.keep_colour && !scene.world_under_menu
        && (scene.draws & 0x1Fu) != 0 && !split) {
        auto before_hud = std::move(input.before_hud);

        // The renderer calls this on the render thread before the HUD's 2D; `owner` and `scene`
        // outlive the render.
        input.before_hud =
            [&owner,
             &scene,
             view_projection = renderer::multiply(input.camera.projection, input.camera.view),
             before_hud = std::move(before_hud)](const renderer::RenderTarget& hud_target) {
                owner.haze.apply(
                    owner.frame,
                    view_projection,
                    scene.haze,
                    static_cast<float>(static_cast<double>(scene.frame) / program::tick_rate())
                );

                // The earlier before-HUD work runs after the haze.
                if (before_hud) {
                    before_hud(hud_target);
                }
            };
    }
}

// Wraps the before-HUD work with the colour passes `finish_colour`, run first, unless the
// temporal pass ran them (`colour_finished_by_temporal`); `finish_world_colour`: one is wanted.
void wrap_colour_finish(
    renderer::FrameInput& input,
    std::function<void()>& finish_colour,
    bool finish_world_colour,
    bool colour_finished_by_temporal
) {
    // Bloom and tone mapping the temporal pass did not run go before the rest of the before-HUD
    // work.
    if (finish_world_colour && !colour_finished_by_temporal) {
        auto before_hud = std::move(input.before_hud);

        // The renderer calls this on the render thread before the HUD's 2D.
        input.before_hud = [finish_colour = std::move(finish_colour),
                            before_hud =
                                std::move(before_hud)](const renderer::RenderTarget& hud_target) {
            finish_colour();

            // The earlier before-HUD work runs after the colour finish.
            if (before_hud) {
                before_hud(hud_target);
            }
        };
    }
}

// Wraps the before-HUD work with photo mode's depth blur, over a world of its own (`split`: split
// screen, which has none).
void wrap_depth_blur(SceneFrame& frame, bool split) {
    SceneRenderState& owner = frame.owner;
    const Kept& scene = frame.scene;
    auto& input = frame.input;
    const auto& photo = frame.output.camera_debug.photo;

    // Photo mode's depth blur: over all of the world above, under the HUD.
    if (photo && photo->depth_blur > 0.0f && scene.has_camera && !input.keep_colour
        && !scene.world_under_menu && !split) {
        auto before_hud = std::move(input.before_hud);

        // The renderer calls this on the render thread before the HUD's 2D; `owner` outlives
        // the render.
        input.before_hud = [&owner,
                            view = *photo,
                            projection = input.camera.projection,
                            seconds = frame.output.camera_debug.seconds,
                            before_hud =
                                std::move(before_hud)](const renderer::RenderTarget& hud_target) {
            // The earlier before-HUD work runs before the blur.
            if (before_hud) {
                before_hud(hud_target);
            }

            owner.photo_dof.apply(
                owner.frame, projection, view.depth_blur, view.depth_range, view.focus, seconds
            );
        };
    }
}

// Draws a split screen frame into `target`: the views' pictures are its world, put on it before
// the HUD's 2D, and the frame's own render draws only the HUD over them.
void render_split(SceneFrame& frame, renderer::RenderTarget& target) {
    SceneRenderState& owner = frame.owner;
    const Kept& scene = frame.scene;
    auto& input = frame.input;

    // Split screen: the views' pictures are the frame's world. Each view whose World the 2D
    // path reaches is drawn there, over what the game drew in it before (its viewport's clear)
    // and under its HUD; the others are put on the frame before anything that reads the world
    // drawn (the read-back copy, bloom) and under the 2D.
    std::uint32_t in_stream = 0;

    input.view_pictures = stream_view_pictures(owner, scene, in_stream);
    auto before_hud = std::move(input.before_hud);

    // The renderer calls this on the render thread before the HUD's 2D; `owner` outlives the
    // render.
    input.before_hud = [&owner, in_stream, before_hud = std::move(before_hud)](
                           const renderer::RenderTarget& hud_target
                       ) {
        put_split_views(
            owner, hud_target.framebuffer, hud_target.width, hud_target.height, in_stream
        );

        // The earlier before-HUD work runs after the views are put on the frame.
        if (before_hud) {
            before_hud(hud_target);
        }
    };
    std::vector<std::pair<renderer::BucketRenderer*, bool>> world_buckets;

    // The world buckets are turned off for the frame's own render, which draws only the HUD
    // over the views.
    for (const auto& bucket : owner.renderer->renderers()) {
        // Every bucket but the HUD is kept, to be turned back on after.
        if (bucket->bucket() != renderer::Bucket::Hud) {
            world_buckets.emplace_back(bucket.get(), bucket->enabled);
            bucket->enabled = false;
        }
    }

    owner.renderer->render(input, target);

    // The world buckets get back the state they had.
    for (const auto& [bucket, enabled] : world_buckets) {
        bucket->enabled = enabled;
    }
}

// Records the submitted world and temporal resolve before native HUD drawing. Returns whether this
// frame drew anew (a repeated frame keeps the picture drawn before).
bool draw_world(SceneFrame& frame) {
    SceneRenderState& owner = frame.owner;
    const Kept& scene = frame.scene;
    const auto& graphics = frame.graphics;
    auto& input = frame.input;

    // Repeated pause-menu frames preserve the already completed world; a tick drawn over the last
    // picture draws its 2D once, on its first frame (drawn again, a fade's darkening would add up).
    if (!owner.renderer || owner.repeat_frame || (owner.overdraw && !frame.output.first)) {
        return false;
    }

    // [debug tools] The passes hidden in the overlay; the render timed (common/stats.h).
    debug_overlay::before_render(owner.renderer.get(), frame.input.frame);
    const stats::Scope render_scope("render");

    restore_or_clear_samples(owner, input);

    // Split screen: each view's world into its own picture first (none: the views forgotten).
    draw_split_views(frame);
    const bool split = split_screen(scene) && frame.has_camera;
    const bool enhanced = graphics.enhanced_graphics && owner.enhanced_graphics_available();
    renderer::RenderTarget target = world_target(frame, enhanced);

    // A screen effect that weighs by distance reads the world's depth through its camera.
    if (frame.scene.has_camera) {
        target.depth_lens = {frame.input.camera.projection[10], frame.input.camera.projection[14]};
    }
    ColourFinish finish = colour_finish(frame, enhanced);

    const bool colour_finished_by_temporal =
        begin_temporal(frame, target, finish.run, finish.wanted);

    wrap_under_hud(frame);
    wrap_haze(frame, split);
    wrap_colour_finish(input, finish.run, finish.wanted, colour_finished_by_temporal);
    wrap_depth_blur(frame, split);

    const auto& photo = frame.output.camera_debug.photo;

    // One picture: the whole world into the frame.
    if (!split) {
        owner.renderer->render(input, target);

        // Photo mode's large photo, from the frame as drawn.
        if (photo && photo->shot) {
            PhotoShot shot = *photo->shot;

            // This frame's own lens: its shape can be another than the window's.
            shot.look.lens_tangent = 1.0f / input.camera.projection[0];
            capture_photo(owner.frame, shot);
        }

        return true;
    }

    render_split(frame, target);

    return true;
}

// Keeps the picture on the screen in `owner.shown_before`, on the first frame of a tick whose
// world the game drew only to read back (Kept::world_read_back). Returns whether that picture is
// kept for this tick. On the render path, before the frame is drawn.
bool keep_shown_picture(SceneFrame& frame) {
    SceneRenderState& owner = frame.owner;
    const Kept& scene = frame.scene;
    const int width = frame.output.width;
    const int height = frame.output.height;

    // Any other tick's frame is shown as it is drawn, and its first frame frees the kept picture.
    if (!scene.world_read_back) {
        // The picture was only for the frames of the tick that kept it.
        if (frame.output.first && owner.shown_before.id() != 0) {
            owner.shown_before.release();
            owner.shown_before_tick = 0;
        }

        return false;
    }

    // With no frame drawn yet there is no picture to keep.
    if (owner.frame.id() == 0 || width <= 0 || height <= 0) {
        return false;
    }

    // The tick's later frames, between ticks, find the picture its first frame kept.
    if (!frame.output.first) {
        return owner.shown_before_tick == scene.frame;
    }

    owner.shown_before_tick = 0;

    // Size changes invalidate the kept picture's attachment.
    if (owner.shown_before.width() != width || owner.shown_before.height() != height) {
        std::string error;

        // A target that cannot be made leaves the frame shown as it is drawn.
        if (!owner.shown_before.create_colour(width, height, error)) {
            log::warn("picture before a read-back world unavailable: {}", error);
            return false;
        }
    }

    // The frame still holds the last picture shown: nothing has drawn into it since.
    owner.frame.blit_to(owner.shown_before.id(), width, height);
    owner.shown_before_tick = scene.frame;

    return true;
}

// Puts the picture keep_shown_picture kept back on the frame, over the world drawn for the game's
// read: the console's screen never showed that world. On the render path, after the frame is drawn.
void show_kept_picture(SceneFrame& frame) {
    SceneRenderState& owner = frame.owner;

    owner.shown_before.blit_to(owner.frame.id(), frame.output.width, frame.output.height);
    owner.frame.samples_written();
}

// Waits for the GPU when the frame's cost is measured, lets the frame's samples go on Vulkan, and
// publishes what the frame drew and its timings (`scene_done`, `recorded`: when each step ended).
void finish_output(
    SceneFrame& frame,
    std::chrono::steady_clock::time_point scene_done,
    std::chrono::steady_clock::time_point recorded
) {
    SceneRenderState& owner = frame.owner;
    const auto& graphics = frame.graphics;
    FramePresentation& output = frame.output;

    // Frame-cost diagnostics deliberately stall the GPU, matching their synchronous reference behaviour.
    if (output.measure_cost) {
        const profiling::Zone trace("Diagnostic GPU wait", profiling::ZoneColour::Idle);

        gl::glFinish();
    }

#if defined(OPENRAC_VULKAN)
    // The frame's samples are let go as they are resolved: a tiled GPU (a phone's) then writes out
    // only the resolved colour, not every sample (at 4x and 3120x1440, 72 MB a frame). Not in a
    // run of ticks drawn over the last picture (a fade): the next one blends over every sample.
    if (gl::is_vulkan() && owner.frame.samples() > 1 && !owner.frame.resolves_itself()
        && !owner.frame.samples_let_go() && !owner.overdraw
        && vkgl::resolve_dropping_samples(owner.frame.id(), owner.frame.resolve_target())) {
        owner.frame.samples_dropped();
    }
#endif
    output.shown = owner.frame.resolved();
    output.camera = frame.input.camera;
    output.has_camera = frame.has_camera;
    output.world_under_menu = frame.scene.world_under_menu;
    output.tick = frame.input.frame;
    output.enhanced_graphics = graphics.enhanced_graphics && owner.enhanced_graphics_available();
    output.finished = std::chrono::steady_clock::now();
    output.scene_seconds = std::chrono::duration<double>(scene_done - output.started).count();
    output.record_seconds = std::chrono::duration<double>(recorded - scene_done).count();
    output.gpu_seconds = std::chrono::duration<double>(output.finished - recorded).count();
}

}  // namespace

renderer::CloudShadowSettings level_cloud_shadows() {
    return g ? g->render.profile->cloud_shadow_defaults(g->kept->level)
             : renderer::CloudShadowSettings{};
}

void render_scene(
    SceneRenderState& owner,
    const Kept& snapshot,
    const settings::Settings& graphics,
    FramePresentation& output,
    bool views_begun
) {
    // An unsupported view effect must fail explicitly, never process the composited frame instead.
    if (!snapshot.recording.view_error.empty()) {
        throw std::runtime_error(snapshot.recording.view_error);
    }

    const crash::BreadcrumbScope breadcrumbs(output.source_frame);

    crash::breadcrumb("scene setup");
    SceneFrame frame{owner, snapshot, graphics, output};

    frame.temporal = prepare_temporal(frame);
    set_review_environment(frame);

    crash::breadcrumb("render target setup");
    frame.picture_scale = prepare_target(frame);
    set_lighting(frame);
    blend_shadows(frame);
    set_camera(frame);
    {
        const profiling::Zone trace("Upload scene");
        crash::breadcrumb("scene upload");
        upload_instances(frame);
    }
    const auto scene_done = std::chrono::steady_clock::now();
    const auto& visibility_camera =
        frame.input.culling_camera ? *frame.input.culling_camera : frame.input.camera;
    owner.scene.choose_scenery(
        graphics.draw_distance_scale(),
        visibility_camera.position,
        visibility_camera.projection,
        visibility_camera.view
    );
    select_probes(frame);
    set_packets(frame);
    set_target_mobys(frame);

    // Transparent faces drawn back first need the level's winding prepared.
    if (frame.input.transparent_back_faces_first) {
        owner.scene.prepare_transparent_winding(owner.level);
    }

    retain_background(frame);
    const bool shown_kept = keep_shown_picture(frame);
    const bool world = draw_world(frame);

    // A world drawn only for the game's read is not shown: the picture before it goes back on.
    if (shown_kept && world) {
        show_kept_picture(frame);
    }

    // A mod's views (a headset's eyes), from the same scene; nothing without a mod's.
    if (views_wanted()) {
        // The first view of a frame starts the views, unless the caller already did.
        if (!views_begun) {
            begin_views();
        }

        draw_views(frame, world);
    }

    const auto recorded = std::chrono::steady_clock::now();

    finish_output(frame, scene_done, recorded);
}

}  // namespace openrac::frontend
