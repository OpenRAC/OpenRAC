// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The probe lighting of the viewer and the game: the baked probes on the GPU and the GLSL that
// samples them.

#pragma once
#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "enhanced/lighting/probe_regions.h"
#include "enhanced/lighting/probes.h"
#include "enhanced/tools/baker/sources/activation.h"
#include "enhanced/viewer/area_light_overlay.h"
#include "enhanced/viewer/environment_lighting.h"
#include "enhanced/viewer/medial_axis_overlay.h"
#include "enhanced/viewer/probe_selection.h"
#include "enhanced/viewer/probe_sphere_culling.h"
#include "renderer/gl/shader.h"
#include "renderer/renderer.h"
#include "scene/level.h"

namespace openrac::lighting {
// The scene's mesh fragment shader `source` (viewer/shaders/mesh.frag) with the probe lighting's
// GLSL put in, and its early-lit variant; unchanged where enhanced rendering is unavailable.
std::string probe_mesh_fragment(std::string source);
std::string probe_early_fragment(std::string source);
// Returns any shader `source` with the probe lighting's GLSL put in.
std::string probe_shader_source(std::string source);

// Where the player's own bakes are (the launcher's `--probes`, bake_all.py's output): one
// level_NN folder each, holding sparse.orpg. OPENRAC_PROBE_GI, when set, names one bake instead.
// A level without a bake, or with one that does not match it, keeps the original lighting.
void set_probe_root(std::filesystem::path root);
const std::filesystem::path& probe_root();

// Whether ProbeLighting::load reads a level's bake on another thread, the level drawn with its
// original lighting until the bake is uploaded (update_regions), instead of before load returns.
// The game turns it on; tools and tests that look at the result of a load leave it off.
void set_probe_background_load(bool background);

// A level's bake as read and verified away from the rendering thread, before its upload.
struct ProbeBakeRead {
    std::string path;  // The sparse grid's file; its folder holds the companion files.
    lighting::ProbeActivation expected;         // Activation the bake was made for.
    std::vector<ProbeLookRegion> look_regions;  // Authored look regions of the level.
    // Sun and fill gains the bake asks for.
    std::optional<std::array<float, 2>> directional_light_gains;
    lighting::ProbeVolume volume;                      // The sparse volume.
    std::vector<lighting::ProbeVolume> regions;        // The dense regions.
    std::optional<std::uint64_t> environment_gi_hash;  // GI hash the reflections must match.
    double seconds = 0;                                // How long the read took.
    std::string error;  // Why the bake was refused; nothing else is set then.
};

// The baked probe lighting of the loaded level: its GPU atlas, region streaming and debug views.
// Only the render thread uses it.
class ProbeLighting {
public:
    // Uploads `volume`, with `dense` as its one region when given. False with `error` set when it
    // fails.
    bool upload(
        const lighting::ProbeVolume& volume,
        std::string& error,
        const lighting::ProbeVolume* dense = nullptr
    );
    // Uploads `volume` and its dense `regions`. False with `error` set when it fails.
    bool upload_regions(
        const lighting::ProbeVolume& volume,
        std::vector<lighting::ProbeVolume> regions,
        std::string& error
    );
    // Streams the regions near `camera`; `seconds` is the frame time, or -1 to measure it.
    void update_regions(
        lighting::Float3 camera, float seconds = -1, const renderer::Mat4* world_to_clip = nullptr
    );

    // Returns the region in each dense slot.
    const auto& region_slots() const { return m_selector.slots; }

    // Returns true when the GPU picks the visible regions.
    bool compute_selection() const { return active() && m_selection.available(); }

    // True when the most recent sphere draw consumed device-generated instances and arguments.
    bool gpu_spheres_active() const { return m_sphere_indirect; }

    // Runs the GPU region selection on the `depth` texture of the frame.
    void select_visible_regions(
        unsigned depth, const renderer::Camera& camera, int width, int height
    ) {
        // The GPU selection runs only when compute selection is on.
        if (compute_selection()) {
            m_selection.dispatch(depth, camera, width, height);
        }
    }

    // Activation through OPENRAC_PROBE_GI, else the level's bake under probe_root(). Missing or
    // invalid assets report why and leave the original lighting active. With
    // set_probe_background_load, the bake is read on another thread and uploaded by the first
    // update_regions after it is ready.
    void load(const scene::LevelData& level);

    // Whether a bake is still being read in the background.
    bool loading() const { return m_pending_read.valid(); }

    // Binds the probe textures and uniforms for `layer` to `shader`.
    void bind(
        const renderer::Shader& shader,
        scene::Layer layer,
        bool all_static_receivers = false,
        const renderer::Camera* camera = nullptr,
        bool depth_matched = true
    ) const;
    // Frees the GPU resources and forgets the bake.
    void release();
    // Draws placement overlays and the nominal volumes containing the optional snapshot player.
    void draw_spheres(
        const renderer::FrameInput& input,
        renderer::RenderState& state,
        std::optional<lighting::Float3> player = std::nullopt
    );

    // Returns why the last load failed; empty when it did not.
    const std::string& load_error() const { return m_load_error; }

    // Returns true when a bake is uploaded.
    bool has_data() const { return m_textures[0] != 0; }

    // Returns true when probe lighting draws.
    bool active() const { return enabled && has_data() && view_mode() != 0; }

    // Disabling launch-time coverage returns to the normal combined view.
    int view_mode() const {
        // A review view overrides the mode.
        if (review_view) {
            return *review_view;
        }

        // Mode 4 is coverage, unless the override says otherwise.
        if (coverage_override.value_or(mode == 4)) {
            return 4;
        }

        return mode == 4 ? 1 : mode;
    }

    // Returns the view mode `layer` draws with; 0 when it keeps the original lighting.
    int mode_for_layer(scene::Layer layer, bool all_static_receivers) const;

    // Returns the bake's sun and fill gains while active.
    std::optional<std::array<float, 2>> directional_light_gains() const {
        return active() ? m_directional_light_gains : std::nullopt;
    }

    // Resolves the runtime override, verified level override, then authored travel direction.
    lighting::Float3 sunlight_direction(lighting::Float3 authored) const {
        // The submitted frame clears the runtime override outside enhanced graphics.
        return runtime_sunlight_direction.value_or(default_sunlight_direction(authored));
    }

    // Returns the bake's sun direction while active, else `authored`.
    lighting::Float3 default_sunlight_direction(lighting::Float3 authored) const {
        return active() ? m_sunlight_direction.value_or(authored) : authored;
    }

    // Sun direction set at run time, over the bake's.
    std::optional<lighting::Float3> runtime_sunlight_direction;
    std::optional<lighting::Float3> runtime_sunlight_colour;  // Sun colour set at run time.
    bool enabled = true;                                      // False to turn probe lighting off.
    float gi_multiplier = 1.0f;                               // Scale on the probe light.
    float normal_bias = 0.5f;               // Offsets along the normal and towards the eye.
    float view_bias = 0.5f;                 // See `normal_bias`.
    int mode = 1;                           // View mode: 1 normal; 2, 3 and 4 are debug views.
    std::optional<int> review_view;         // Review view that overrides `mode`.
    std::optional<bool> coverage_override;  // Forces coverage view on or off.
    bool backlight = false;                 // True to show the backlight.
    bool show_spheres = false;              // True to draw the probe spheres.
    bool show_invalid_slots = false;        // True to draw empty slots.
    bool gpu_spheres = true;  // GPU compaction; false retains the CPU reference for verification.
    bool show_medial_axis = false;  // True to draw the medial axis.
    bool show_area_lights = false;  // Exact generated source rectangles and emitting directions.
    bool show_environment_probes = false;  // Reflection capture positions and their actual bounds.
    bool environment_spheres = false;      // True to draw reflection capture spheres.
    bool sphere_xray = false;              // True to draw spheres through walls.
    bool all_volume_bounds = false;        // OPENRAC_PROBE_SPHERES=all: every resident region.

private:
    // The atlas being uploaded by upload_regions, and its scratch buffers.
    struct AtlasUpload;
    // Returns 1 for static receivers, 2 for mobys and 0 for layers that keep the original lighting.
    int receiver_for_layer(scene::Layer layer, bool all_static_receivers) const;
    EnvironmentLighting m_environment;  // Reflection captures matching the active diffuse bake.
    // Two baked rows share each runtime row before further widening for device height limits.
    static constexpr unsigned kMinimumAtlasTilesX = 128;
    // Draws nominal boxes around the supplied snapshot player, never around the camera.
    void draw_volume_bounds(
        const renderer::FrameInput& input,
        renderer::RenderState& state,
        std::optional<lighting::Float3> player
    );
    DebugLines m_volume_bounds;  // Player-containing boxes, owned by the rendering thread.
    std::vector<int> m_containing_regions;  // Cached dense indices, or -1 for sparse fallback.
    std::string m_load_error;               // Why the last load failed.
    // The bake being read in the background (load), its level and the flag that stops the read.
    std::future<ProbeBakeRead> m_pending_read;
    std::shared_ptr<std::atomic<bool>> m_cancel_read;  // Set to stop the read.
    int m_pending_level = -1;                          // Level being read; -1 for none.
    // Reads and uploads the bake at `path` for `level` now; a bad bake fails the load.
    void read_now(const scene::LevelData& level, const std::string& path);
    // Starts reading the bake at `path` for `level` on another thread; an empty `path` is looked
    // for under `root` there.
    void read_in_background(
        const scene::LevelData& level, const std::string& path, const std::filesystem::path& root
    );
    // Uploads a background read once it is ready; nothing while it is still running.
    void poll_load();
    // Stops a background read and waits for it to end.
    void cancel_load();
    // Uploads a verified bake and turns probe lighting on; throws when the upload fails.
    void finish_load(ProbeBakeRead read);
    // Uploads the volume and regions of `read`, or the volume alone when the regions do not fit,
    // and loads the reflections lit with them. Throws when the volume does not upload.
    void upload_read(ProbeBakeRead& read);
    // Loads the optional medial axis and area light reports beside the bake at `path`.
    void load_overlays(const std::string& path);
    // Packs the look `regions` into the uniform array.
    void read_look_regions(const std::vector<ProbeLookRegion>& regions);
    // Applies the starting view and sphere settings of OPENRAC_PROBE_VIEW, OPENRAC_PROBE_BACKLIGHT
    // and OPENRAC_PROBE_SPHERES. Throws on an unknown view.
    void apply_view_settings();
    // Sets the probe controls of `shader` for receivers of `layer`; see bind.
    void bind_controls(
        const renderer::Shader& shader, scene::Layer layer, bool all_static_receivers
    ) const;
    // Sets the sparse and dense grids of `shader` and binds the atlas.
    void bind_grids(const renderer::Shader& shader) const;
    // Draws the environment, medial axis and area light overlays that are on.
    void draw_overlays(const renderer::FrameInput& input, renderer::RenderState& state);
    // Builds the sphere shader and geometry. False, with the spheres turned off, when it fails.
    bool build_sphere_shader();
    // Draws the prepared spheres, through the scene first when they are x-rayed.
    void draw_sphere_passes(renderer::RenderState& state);
    // Draws the prepared spheres once.
    void draw_sphere_instances(renderer::RenderState& state) const;
    // Frees the sphere geometry and turns the sphere views off; part of release.
    void release_spheres();
    // Frees the atlas and forgets the regions; part of release.
    void release_atlas();
    // Throws unless `volume` and every dense region carry GPU-ready data.
    void require_gpu_data(const lighting::ProbeVolume& volume) const;
    // Makes and fills the atlas texture of every probe map. Throws when an upload fails.
    void upload_maps(const lighting::ProbeVolume& volume, AtlasUpload& atlas);
    // Logs the atlas `atlas` made of `volume`, with `probe_bytes` per probe.
    void report_upload(
        const lighting::ProbeVolume& volume, const AtlasUpload& atlas, std::size_t probe_bytes
    ) const;
    // Binds the atlas texture of probe map `map` and sets its sampling.
    void bind_map(unsigned map) const;
    // Uploads the packed pixels of probe map `map`: blocks of side `block`, or texels at `scale`.
    void store_map(
        unsigned map,
        const AtlasUpload& atlas,
        unsigned block,
        unsigned scale,
        bool compressed_depth
    ) const;
    // Sets the sunlight scale and direction of `shader`, and the normal bias between them.
    void bind_sunlight(const renderer::Shader& shader) const;
    // Sets the grid, weight and atlas offset of each dense slot of `shader`.
    void bind_dense_slots(const renderer::Shader& shader) const;
    // Releases the lighting and reports `why` as the load error.
    void fail_load(std::string why);
    bool m_volume_bounds_failed = false;  // Suppresses repeated shader errors until release.
    MedialAxisOverlay m_medial_axis;      // The medial axis debug view.
    AreaLightOverlay m_area_lights;  // Companion report geometry, owned by the rendering thread.
    // The probe atlas textures.
    std::array<unsigned, 5> m_textures{};
    int m_depth_mode = 0;  // Legacy moments, decoded ASTC, native ASTC, or packed RG8 scalars.
    unsigned m_atlas_tiles_x = kMinimumAtlasTilesX;  // Runtime width in probe tiles.
    lighting::ProbeGrid m_grid;                      // Grid of the sparse volume.
    int m_early_ambient_probe = 0;  // Representative base probe index plus one, or zero.
    // Scale on the authored sun.
    lighting::Float3 m_sunlight_scale{1, 1, 1};
    // Sun and fill gains of the bake.
    std::optional<std::array<float, 2>> m_directional_light_gains;
    // Loaded only after scene and bake settings verification; cleared on release.
    std::optional<lighting::Float3> m_sunlight_direction;
    float m_terrain_vertex_albedo = 0;   // Authored terrain tint strength of the loaded bake.
    std::vector<float> m_look_uniforms;  // Two packed vec4 values per look region.
    std::vector<lighting::ProbeVolume> m_regions;     // The dense regions.
    std::vector<lighting::ProbeGrid> m_region_grids;  // Their grids.
    lighting::ProbeRegionSelector m_selector;         // Picks the regions for the dense slots.
    // Region in each GPU slot; -1 for none.
    std::array<int, lighting::kDenseProbeSlots> m_gpu_regions{-1, -1, -1};
    std::size_t m_region_capacity = 0;                      // Largest region, in atlas tiles.
    ProbeSelection m_selection;                             // GPU region selection.
    bool m_full_residency = false;                          // True when every region is resident.
    std::vector<unsigned> m_region_offsets;                 // Atlas offset of each resident region.
    bool m_camera_started = false;                          // True once the camera has moved once.
    std::chrono::steady_clock::time_point m_region_time{};  // Time of the last region update.
    // Picks how depth is read from the volume's depth format and the device.
    void choose_depth_mode(const lighting::ProbeVolume& volume);
    // Checks `regions` against `volume` and keeps them with their grids and atlas offsets.
    // Returns their atlas tiles; throws when they do not match.
    std::size_t adopt_regions(
        const lighting::ProbeVolume& volume, std::vector<lighting::ProbeVolume> regions
    );
    // Keeps every region resident when they fit the budget and the GPU selection. Returns the
    // bytes of one probe of `side` texels.
    std::size_t choose_residency(
        const lighting::ProbeVolume& volume, unsigned side, std::size_t total_regions
    );
    // Widens the atlas until it fits the device's `limit`. Returns its rows; throws when even
    // streamed slots do not fit.
    std::size_t size_atlas(
        const lighting::ProbeVolume& volume, unsigned side, std::size_t total_regions, int limit
    );
    // Makes and fills the atlas texture of probe map `map`.
    void upload_map(unsigned map, const lighting::ProbeVolume& volume, AtlasUpload& atlas);
    // Finds the valid probe near the middle of `volume` that seeds missing early lighting.
    void seed_early_ambient(const lighting::ProbeVolume& volume);
    // Lists the spheres of `volume` and the dense regions, valid ones first.
    void list_spheres(const lighting::ProbeVolume& volume);
    // Uploads `region` into dense `slot`.
    void upload_region(unsigned slot, int region);
    // Uploads complete canonical rows at `offset` without changing the packed probe bytes.
    void upload_volume(const lighting::ProbeVolume& volume, std::size_t offset);
    std::size_t m_sparse_capacity = 0;  // Atlas size of the sparse volume.
    // Returns the atlas offset of `region` in `slot`.
    std::size_t region_offset(unsigned slot, int region) const;

    // Shared packed CPU/compute instance record.
    using Sphere = ProbeSphere;
    ProbeSphereCulling
        m_sphere_culling;  // Resident source and generated instance/argument buffers.
    bool m_sphere_gpu_attempted = false;  // Failed preparation is not retried each frame.
    bool m_sphere_indirect = false;       // Current draw uses the generated command.
    // Prepares the GPU candidate list; false selects the CPU reference/fallback path.
    bool prepare_gpu_spheres(const renderer::FrameInput& input, float range);
    // Draws the spheres from the GPU list. False when it cannot.
    bool draw_gpu_spheres(renderer::RenderState& state) const;
    // Filters and uploads the reference list when GPU compaction is unavailable.
    void prepare_cpu_spheres(const renderer::FrameInput& input, float range);
    // Binds the packed record layout for either CPU or compute output.
    void bind_sphere_attributes(unsigned buffer);

    // All spheres, and those in view.
    std::vector<Sphere> m_spheres, m_visible_spheres;
    // Returns the spheres to draw from.
    std::span<const Sphere> sphere_sources() const;
    std::size_t m_valid_spheres = 0;   // Number of valid spheres.
    renderer::Shader m_sphere_shader;  // The sphere shader.
    // Vertex array, instance buffer and index buffer of the spheres.
    unsigned m_sphere_vao = 0, m_sphere_buffer = 0, m_sphere_indices = 0;
};
}  // namespace openrac::lighting
