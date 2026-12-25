// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Private water material state shared by asset loading, GPU resources and simulation.

#pragma once
#include <array>
#include <atomic>
#include <complex>
#include <limits>
#include <mutex>
#include <optional>
#include <vector>

#include "polaris/core/framebuffer.h"
#include "polaris/core/shader.h"
#include "polaris/enhanced/renderer/water.h"
#include "polaris/enhanced/renderer/water_mesh.h"
#include "polaris/features/effects/water_impulse.h"
#include "polaris/gpu/buffer.h"
#include "polaris/gpu/texel_buffer.h"
#include "polaris/gpu/texture.h"

namespace openrac::json {
class Value;
}  // namespace openrac::json

namespace openrac::enhanced::water_detail {
// One RGBA float cell of a water buffer or texture.
using Texel = std::array<float, 4>;
// The local simulation window: 128 cells a side, each a quarter unit wide.
constexpr unsigned kWindowSize = 128, kWindowCells = kWindowSize * kWindowSize;
constexpr float kWindowSpacing = .25f;
// The ocean FFT patch: 64 cells a side.
constexpr int kOceanSide = 64;
constexpr int kOceanCells = kOceanSide * kOceanSide;

// A periodic 32-unit field of heights and slopes, sampled by both water shaders.
struct OceanSpectrum {
    // Seeds the spectrum for water `depth`; `fine` picks the small-wave band, and the overrides
    // replace the profile's tile size, RMS height and wind heading in degrees.
    explicit OceanSpectrum(
        double depth,
        bool fine = false,
        double tile_override = 0.,
        double rms_override = -1.,
        double heading = 163.739795
    );
    // Fills `field` and `pixels` for `time` in seconds.
    void evaluate(double time);
    // Random phases, and the evolved field.
    std::array<std::complex<double>, kOceanCells> seed{}, field{};
    // Angular frequency of each mode.
    std::array<double, kOceanCells> frequency{};
    // Height and slopes per cell, for upload.
    std::array<Texel, kOceanCells> pixels{};
    double gain = 0;            // Scale from the field to the RMS height.
    double slope_variance = 0;  // Total slope variance, for the shaders' roughness.
    double tile = 32;           // Patch side in world units.
    double time = -1;           // Last evaluated time; -1 before the first.
};

// The slots of the water's storage buffers.
enum BufferIndex : unsigned {
    kStateA,
    kStateB,
    kCoast,
    kBodies,
    kLighting,
    kRenderPixels,
    kHydraulics,
    kWindowCoast,
    kWindowHydraulics,
    kBufferCount
};

class Water;
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): water state that water.h's free functions and the water's files share
// True once the water's GPU resources are ready. Written by the render thread.
extern std::atomic<bool> g_water_ready;
// True once the ocean spectrum is ready. Written by the render thread.
extern std::atomic<bool> g_ocean_ready;
// Publish the profile when the level's GPU resources become available.
void begin_ocean_material(const OceanMaterial& material);
// Guards `g_water_debug`.
extern std::mutex g_water_debug_mutex;
// The debug settings the viewer last set. Guarded by `g_water_debug_mutex`.
extern WaterDebugSettings g_water_debug;
// Bumped to ask every water to restart its simulation.
extern std::atomic<std::uint64_t> g_water_reset_epoch;
// The water that binds contact maps for other materials; owned by the scene, null when none.
extern Water* g_contact_source;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)
// Returns true when the water is turned off by its probe.
bool water_disabled();

// The enhanced water effect material: liquid meshes, the local wave simulation and the ocean.
class Water final : public renderer::EffectMaterial {
public:
    // Loads the water assets for `scene` from the level folder `path`.
    Water(scene::LevelScene& scene, const std::filesystem::path& path);
    std::string fragment_source() const override;
    std::string vertex_source() const override;

    std::optional<std::string> quad_fragment_source() const override {
        return "vec3 effect_material(vec3 rgb){return rgb;}\n";
    }

    void bind_quads(
        const renderer::Shader&, const renderer::FrameInput&, const renderer::EffectSceneSnapshot&
    ) override {}

    bool plain_strips_supported() const override { return true; }

    std::optional<renderer::EffectMesh> mesh(
        const renderer::EffectStrip& strip, std::span<const renderer::EffectVertex> vertices
    ) override;
    void upload_meshes() override;
    // Captures opaque colour and reversed depth before enhanced water composites them.
    renderer::EffectSceneSnapshot prepare_scene(
        const renderer::FrameInput& input,
        const renderer::RenderTarget& target,
        unsigned pre_particle_colour
    ) override;

    bool prepares_colour_chain() const override { return true; }

    void finish_pass() override;
    void draw_mesh(
        const renderer::Shader& shader,
        const renderer::EffectMesh& mesh,
        const renderer::gpu::DrawState& how
    ) override;
    bool init(std::string& error) override;
    // Updates sampled water irradiance after binding the current scene probes and shadows.
    void update_lighting(const renderer::FrameInput& input);
    void prepare(const renderer::FrameInput& input) override;
    void bind(
        const renderer::Shader& shader,
        std::uint32_t surface,
        const renderer::FrameInput& input,
        const renderer::EffectUvMotion& motion,
        const renderer::EffectSceneSnapshot& scene
    ) override;
    // Binds the contact maps for other materials and lists the buffers they read.
    void bind_contact(const renderer::Shader& shader, std::vector<WaterBufferUse>& reads) const;
    // Prepares displacement once, without restarting the liquid mesh collector.
    void prepare_deformation(const renderer::FrameInput& input);
    // Binds the same maps and timing used by the liquid vertex shader.
    void bind_deformation(const renderer::Shader& shader) const;
    void release() override;

private:
    // Borrowed frame/impulse inputs remain valid until simulate() finishes all synchronous callbacks.
    struct SimulationUpdate {
        const renderer::FrameInput& input;      // Owned by the current renderer frame.
        renderer::Vec3 hero;                    // Selected current water interactor.
        std::array<int, 2> window;              // Current local torus origin.
        std::array<float, 2> hand_impulses;     // Existing tuned hand wake strengths.
        std::span<const Texel> impulse_starts;  // Borrowed prepare_frame() stack arrays.
        std::span<const Texel> impulse_ends;    // Matching swept projectile/explosion endpoints.
        float impulse = 0;                      // Existing tuned main interactor strength.
        unsigned steps = 0;                     // Caught-up game ticks, each with four substeps.
        bool reset = false;                     // Existing discontinuity/reset decision.
    };

    // What the start of a frame found: the reset epoch it read and whether the debug view asks for
    // a reset.
    struct FrameStart {
        std::uint64_t epoch = 0;   // The value of `g_water_reset_epoch`.
        bool debug_reset = false;  // True after a reset request or a new current scale.
    };

    // The impulses of one tick, tuned, in the order the frame listed them.
    struct ImpulseBatch {
        std::array<Texel, renderer::kWaterImpulseLimit> starts{};  // From, and radius.
        std::array<Texel, renderer::kWaterImpulseLimit> ends{};    // To, and strength.
        unsigned count = 0;                                        // Impulses used.
    };

    // The water the simulation follows this tick, and how it was found.
    struct Selection {
        renderer::Vec3 hero;            // The interactor, or the point an impulse touched.
        int body = -1;                  // Selected body, 0 also for the ocean; -1 for none.
        float height = 0;               // Rest height of the selected surface.
        float ocean_height = 0;         // Height of the ocean surface.
        unsigned visible_surfaces = 0;  // One bit per water surface in view.
        bool contact = false;           // True when the hero or an impulse touches water.
        bool effect_contact = false;    // True when an impulse, not the hero, touches it.
        bool retiring = false;          // True while the last wake settles after contact.
    };

    // A body being scanned for the cell that scores best.
    struct BodyScan {
        const Texel* body;  // Its five bake texels.
        unsigned index;     // Its index.
        int width;          // Its width in cells.
        bool visible;       // True when its surface is in view.
    };

    // Sets which part of which body the simulation covers.
    void set_window(const renderer::Shader& shader) const;
    // Sets the bodies, their atlas, the simulated part and the water's clock.
    void set_surface(const renderer::Shader& shader) const;
    // Starts the frame: the mesh pass, the camera, the debug settings and whether water is on.
    FrameStart begin_frame(const renderer::FrameInput& input);
    // Forgets the simulation while water is off.
    void stop_frame(const renderer::FrameInput& input, std::uint64_t epoch);
    // Advances the water clock once per frame by the ticks since the last one, at most four.
    void advance_clock(const renderer::FrameInput& input);
    // Returns this frame's valid impulses, tuned by the debug settings, once per frame.
    ImpulseBatch take_impulses(const renderer::FrameInput& input);
    // Finds the water surfaces in view and the ocean's height from the frame's strips.
    void find_visible_surfaces(const renderer::FrameInput& input, Selection& selection) const;
    // Picks the body whose wet cells near the hero score best.
    void select_body(Selection& selection) const;
    // Makes cell (cx, cy) of `scan`'s body the selection when it is wet, seen or touched, and
    // scores below `best`.
    void score_cell(Selection& selection, float& best, const BodyScan& scan, int cx, int cy) const;
    // Takes `selection`'s body and height for the simulation. Returns true when the window must
    // start again: another body at another height.
    bool adopt(const Selection& selection);
    // True when `point` is on the ocean, outside the patch and every dry region.
    [[nodiscard]] bool on_open_ocean(const renderer::Vec3& point) const;
    // Selects the ocean when the hero touches it and no body.
    void touch_ocean(Selection& selection) const;
    // Without contact, selects the first water an impulse touches.
    void touch_by_impulses(const ImpulseBatch& impulses, Selection& selection) const;
    // Fades the last wake out after contact ends, keeping its body and window.
    void retire(Selection& selection);
    // Returns the push of each hand that moved in the water; none when `still`.
    [[nodiscard]] std::array<float, 2> hand_impulses(
        const renderer::FrameInput& input, bool still
    ) const;
    // Returns the window's origin: kept while the last wake retires, else centred on the hero.
    std::array<int, 2> tick_window(const Selection& selection) const;
    // Returns the steps this frame: one after a `reset`, else one per frame passed, at most four;
    // none while paused.
    unsigned tick_steps(const renderer::FrameInput& input, bool reset) const;
    // Steps the selected body's simulation for the ticks since the last one.
    void run_tick(
        const renderer::FrameInput& input,
        const Selection& selection,
        const ImpulseBatch& impulses,
        const FrameStart& start,
        bool changed
    );
    // Records metadata/history preparation using unchanged shader bindings and parameters.
    void prepare_window(const SimulationUpdate& update);
    // Binds physics and interaction constants shared by every substep of this update.
    void configure_wave_steps(const SimulationUpdate& update);
    // Binds previous contact positions and swept impulse arrays without changing their sampling order.
    void configure_wave_interactions(const SimulationUpdate& update);
    // Records one unchanged solver dispatch and advances ping-pong ownership exactly once.
    void record_wave_step(const SimulationUpdate& update, unsigned step);
    // Executes the graph or reference chain, reporting transfer/recording failures to the caller.
    bool simulate(const SimulationUpdate& update);
    // Geometry consumers need waves before depth; liquid lighting waits for current shadows.
    void prepare_frame(const renderer::FrameInput& input, bool lighting);
    // Loads the opt-in ocean response and constructs the local water atlas.
    void load_ocean(const std::filesystem::path& path);
    // Reads a version 3 profile: draw ranges, material, dry rectangles and the two cascades.
    void read_ocean_profile(const json::Value& profile, float depth);
    // Reads the profile's ocean material, keeping the fields it leaves out.
    void read_ocean_material(const json::Value& material);
    // Reads `mode_count` wave modes of `wave` and points `corrections` at their coastal grids.
    // Returns the number of grids.
    unsigned read_ocean_modes(
        const json::Value& wave,
        std::size_t mode_count,
        std::array<const json::Value*, 2>& corrections
    );
    // Binds the immutable FFT basis and coastal response for ocean effect shaders.
    void bind_ocean(const renderer::Shader& shader) const;
    // Binds the detail cascades of the ocean and their uniforms.
    void bind_ocean_detail(const renderer::Shader& shader) const;
    // Binds the mesh and the debug state to a program.
    void bind_program(const renderer::Shader& shader);
    // Binds the pass's scene snapshot and camera.
    void bind_scene(
        const renderer::Shader& shader,
        const renderer::FrameInput& input,
        const renderer::EffectSceneSnapshot& scene
    ) const;
    // Binds the reflection material, with the ocean's own when there is an ocean.
    void bind_material(const renderer::Shader& shader) const;
    // Binds the bodies, the atlas, the lighting and the maps.
    void bind_lighting(const renderer::Shader& shader, const renderer::FrameInput& input) const;
    // Advances the ocean FFT to the current time.
    void update_ocean();
    // Runs the inverse FFT of cascade `i` and copies its outputs into the detail textures.
    void transform_ocean(std::size_t i);
    // Builds the window, wave and lighting programs; false with `error` when one fails.
    [[nodiscard]] bool build_programs(std::string& error);
    // Gives each body its lighting slots and atlas rows; false with `error` when it is too big.
    [[nodiscard]] bool lay_out_atlas(std::string& error);
    // Uploads the solver state, coast, bodies, hydraulics and lighting buffers and their views.
    void upload_state();
    // Returns the body atlas image: wetness, flow, optical depth and rest height per cell.
    [[nodiscard]] std::vector<Texel> atlas_image() const;
    // Uploads the render pixels and the window and atlas maps.
    void upload_maps();
    // Uploads the coastal response and FFT basis texture, when the level has one.
    void upload_ocean_texture();
    // Builds the ocean FFT and its seeds, scratch and detail textures; false with `error` when the
    // program fails.
    [[nodiscard]] bool init_ocean_fft(std::string& error);
    // Creates the FFT buffers: each cascade's seeded spectrum, then the scratch and outputs.
    void create_ocean_fft_buffers();
    // Frees every program, buffer and texture.
    void release_objects();
    // Forgets the atlas and the simulation's state.
    void reset_state();
    // True while water lighting waits for this frame's shadows.
    bool m_lighting_pending = false;
    // Records the tick's frame, hero and reset epoch.
    void remember_tick(
        const renderer::FrameInput& input, const renderer::Vec3& hero, std::uint64_t epoch
    );
    std::unique_ptr<WaterMesh> m_mesh;   // The liquid meshes; null before loading.
    renderer::FrameBuffer m_background;  // The opaque colour copy the water samples.
    scene::LevelScene& m_scene;          // The scene that owns this material.
    // Per-body, per-cell coast and per-cell flow inputs.
    std::vector<Texel> m_bodies, m_coast, m_hydraulics;
    std::vector<Texel> m_ocean_pixels;  // Coastal response followed by the inverse FFT basis row.
    // Coarse and fine spectra; null without an ocean.
    std::array<std::unique_ptr<OceanSpectrum>, 2> m_ocean_spectra;
    Texel m_ocean_grid{};                  // Patch origin, cell size, and side length.
    std::array<Texel, 8> m_ocean_modes{};  // Direction, wavenumber, and angular frequency.
    // Mode amplitudes, four per texel.
    std::array<Texel, 2> m_ocean_amplitudes{};
    int m_ocean_mode_count = 0;              // Number of used modes.
    renderer::gpu::Texture m_ocean_texture;  // Owned ocean texture, only allocated on Pokitaru.
    // Chop, fine slopes, horizontal displacement.
    std::array<renderer::gpu::Texture, 3> m_ocean_detail_textures;
    // Two seeds, scratch, and two outputs.
    std::array<renderer::gpu::Buffer, 5> m_ocean_fft_buffers;
    renderer::Shader m_ocean_fft;        // The FFT compute shader.
    double m_ocean_fft_time = -1;        // Time of the last FFT; -1 before the first.
    renderer::Vec3 m_ocean_eye{};        // Camera position the ocean is centred on.
    renderer::Mat4 m_view_projection{};  // This pass's camera, for culling strips outside it.
    float m_ocean_horizon = 4096;        // Ocean draw distance.
    float m_ocean_near = 32;             // Radius of the detailed ocean.
    float m_ocean_depth = 12;            // Ocean depth for the wave dispersion.
    float m_ocean_choppiness = .85f;     // Horizontal displacement scale.
    OceanMaterial m_ocean_material;      // Defaults parsed from this level's profile.
    // Rectangles where the ocean is not drawn.
    std::array<Texel, 8> m_ocean_dry_regions{};
    int m_ocean_dry_count = 0;   // Number of used dry rectangles.
    bool m_ocean_drawn = false;  // True once the ocean is drawn this frame.
    // Solver, lighting and window shaders.
    renderer::Shader m_step, m_light, m_window_prepare;
    // Storage buffers by `BufferIndex`.
    std::array<renderer::gpu::TexelBuffer, kBufferCount> m_buffers;
    // Fallback maps; the second stands in for scene colour and depth.
    std::array<renderer::gpu::Texture, 2> m_maps;
    // Body atlas rectangles.
    std::array<Texel, 64> m_atlas{};
    // Atlas size in cells.
    unsigned m_atlas_width = 0, m_atlas_height = 0;
    unsigned m_light_count = 0;  // Number of lit water cells.
    unsigned m_current = 0;      // Index of the current state buffer.
    int m_sim_body = -1;         // Body the window simulates; -1 for none.
    // Simulated and last prepared surface height.
    float m_sim_height = 0, m_cached_height = 0;
    int m_cached_body = -1;  // Body of the last prepared window.
    // Origin of the last prepared window.
    std::array<int, 2> m_cached_origin{};
    // Current window origin in cells.
    std::array<int, 2> m_window_origin{};
    // Frame last prepared.
    std::uint64_t m_prepared_frame = std::numeric_limits<std::uint64_t>::max();
    // Frame the clock last advanced.
    std::uint64_t m_clock_frame = std::numeric_limits<std::uint64_t>::max();
    WaterDebugSettings m_debug;       // Current debug settings.
    std::uint64_t m_reset_epoch = 0;  // Last seen `g_water_reset_epoch`.
    // Frame of the last simulated tick.
    std::uint64_t m_last_frame = std::numeric_limits<std::uint64_t>::max();
    renderer::Vec3 m_hero{};  // Hero position at the last tick.
    // Frame of the last impulse.
    std::uint64_t m_impulse_frame = std::numeric_limits<std::uint64_t>::max();
    // Hand positions at the last tick.
    std::array<std::optional<renderer::Vec3>, 2> m_hands{};
    // Water clock, and when the hero left; -1 when in.
    double m_time = 0, m_exit_time = -1;
    float m_sim_weight = 1;        // Blend from still to simulated water.
    bool m_enabled = false;        // True when the simulation runs.
    bool m_bound = false;          // True once this frame's uniforms are bound.
    unsigned m_effect_setups = 0;  // Uniform setups this frame, for the gauge.
};
}  // namespace openrac::enhanced::water_detail
