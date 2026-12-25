// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The atmosphere (atmosphere.h): its settings, the blurred fog panorama taken from the sky, and the
// compute pass that lights the fog.

#include "polaris/enhanced/renderer/atmosphere.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

#include "common/breadcrumbs.h"
#include "common/log.h"
#include "common/stats.h"
#include "enhanced_viewer_shaders.h"
#include "polaris/assets/textures/texture.h"
#include "polaris/core/frame/colour_graph.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/enhanced/renderer/compute_graph.h"
#include "polaris/enhanced/renderer/shader_recipe_sources.h"
#include "polaris/enhanced/viewer/shader_sources.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/target.h"
#include "renderer_shaders.h"

namespace openrac::enhanced {
namespace {
// The session's settings and the edits of the last edited profile, behind atmosphere.h's free
// functions, which the viewer and the scene call; set by set_atmosphere_settings().
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): state of atmosphere.h's free functions
std::mutex g_settings_mutex;
AtmosphereSettings g_settings;
std::weak_ptr<const AtmosphereSettings> g_edited_profile;
AtmosphereSettings g_profile_edits;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)
constexpr unsigned kAtmosphereUnit = 24;
constexpr unsigned kSkyPanoramaUnit = 25;  // Atmosphere compute only.

float finite(float value, float low, float high, float fallback) {
    return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
}

std::vector<float> gaussian_weights(float sigma) {
    const int radius = int(std::ceil(3 * sigma));
    std::vector<float> weights(2 * radius + 1);
    float sum = 0;

    // A Gaussian kernel of the given width.
    for (int i = -radius; i <= radius; ++i) {
        const float offset = float(i) / sigma;

        weights[i + radius] = std::exp(-.5f * offset * offset);
        sum += weights[i + radius];
    }

    // Normalise the kernel so it sums to one.
    for (float& weight : weights) {
        weight /= sum;
    }

    return weights;
}

// Adds the RGB of each texel of `sky` in `block` (x0, y0, x1, y1; exclusive ends) to `sum`, row
// by row.
void add_sky_block(
    renderer::Vec3& sum, const renderer::Rgba8Image& sky, const std::array<int, 4>& block
) {
    // Sum the block's texels.
    for (int sy = block[1]; sy < block[3]; ++sy) {
        // One column at a time.
        for (int sx = block[0]; sx < block[2]; ++sx) {
            const auto source = (std::size_t(sy) * sky.width + sx) * 4;

            // RGB only.
            for (int channel = 0; channel < 3; ++channel) {
                sum[channel] += sky.pixels[source + channel];
            }
        }
    }
}

// Returns the index of texel (x, y) of a panorama `width` texels wide.
std::size_t panorama_index(int width, int x, int y) {
    return std::size_t(y) * width + x;
}

// Returns `sky` box-filtered down to `width` by `height` texels, RGB only.
std::vector<renderer::Vec3> reduce_sky(const renderer::Rgba8Image& sky, int width, int height) {
    std::vector<renderer::Vec3> reduced(std::size_t(width) * height);

    // Box-filter the source first so isolated bright texels survive downsampling without aliasing.
    for (int y = 0; y < height; ++y) {
        const int y0 = y * sky.height / height;
        const int y1 = (y + 1) * sky.height / height;

        // Average the sky down: each reduced texel covers a block of the sky.
        for (int x = 0; x < width; ++x) {
            const int x0 = x * sky.width / width;
            const int x1 = (x + 1) * sky.width / width;
            auto& average = reduced[panorama_index(width, x, y)];

            add_sky_block(average, sky, {x0, y0, x1, y1});

            // Divide by the block's texel count.
            for (float& channel : average) {
                channel /= float(x1 - x0) * float(y1 - y0);
            }
        }
    }

    return reduced;
}

// Returns the kernel `weights` applied around a texel; `sample(i)` gives the texel `i` away.
template <typename Sample>
renderer::Vec3 apply_kernel(const std::vector<float>& weights, const Sample& sample) {
    renderer::Vec3 result{};
    const int radius = int(weights.size() / 2);

    // Apply the kernel around the texel.
    for (int i = -radius; i <= radius; ++i) {
        const auto& texel = sample(i);

        // RGB only.
        for (int channel = 0; channel < 3; ++channel) {
            result[channel] += texel[channel] * weights[i + radius];
        }
    }

    return result;
}

// Returns `sky` reduced to at most 256 by 128 texels and blurred: the fog's colour source.
renderer::Rgba8Image blur_fog_panorama(const renderer::Rgba8Image& sky) {
    const int width = std::min(sky.width, 256);
    const int height = std::min(sky.height, 128);
    const auto reduced = reduce_sky(sky, width, height);

    // About 5.6 degrees of Gaussian sigma in each panorama axis. Wrap longitude at the seam
    // and clamp latitude at the poles, matching the runtime sampler.
    const auto horizontal = gaussian_weights(float(width) / 64);
    const auto vertical = gaussian_weights(float(height) / 32);
    std::vector<renderer::Vec3> rows(reduced.size());

    // Blur along each row, wrapping round the panorama.
    for (int y = 0; y < height; ++y) {
        // One texel at a time.
        for (int x = 0; x < width; ++x) {
            rows[panorama_index(width, x, y)] =
                apply_kernel(horizontal, [&](int i) -> const renderer::Vec3& {
                    return reduced[panorama_index(width, (x + i + width) % width, y)];
                });
        }
    }

    renderer::Rgba8Image blurred(width, height);

    // Then down each column, clamped at the top and bottom.
    for (int y = 0; y < height; ++y) {
        // One texel at a time.
        for (int x = 0; x < width; ++x) {
            const auto result = apply_kernel(vertical, [&](int i) -> const renderer::Vec3& {
                return rows[panorama_index(width, x, std::clamp(y + i, 0, height - 1))];
            });
            const auto at = panorama_index(width, x, y) * 4;

            // Round each channel back to a byte.
            for (int c = 0; c < 3; ++c) {
                blurred.pixels[at + c] = std::uint8_t(std::clamp(std::lround(result[c]), 0L, 255L));
            }

            blurred.pixels[at + 3] = 255;
        }
    }

    return blurred;
}

// Returns the fog volumes of `controls` that have density, packed for the shader.
FogVolumes collect_fog_volumes(const AtmosphereSettings& controls) {
    FogVolumes volumes;

    // Collect the fog volumes that have density.
    for (const auto& volume : controls.volumes) {
        // A volume with no density adds nothing.
        if (volume.colour_density[3] == 0) {
            continue;
        }

        const int i = volumes.count++;

        std::copy(
            volume.centre_radius.begin(),
            volume.centre_radius.end(),
            volumes.centres.begin() + static_cast<std::ptrdiff_t>(i * 4)
        );
        std::copy(
            volume.colour_density.begin(),
            volume.colour_density.end(),
            volumes.media.begin() + static_cast<std::ptrdiff_t>(i * 4)
        );
    }

    return volumes;
}
}  // namespace

AtmosphereSettings atmosphere_settings(const std::shared_ptr<const AtmosphereSettings>& profile) {
    const std::lock_guard lock(g_settings_mutex);

    // Without a profile the session's settings are used.
    if (!profile) {
        return g_settings;
    }

    return g_edited_profile.lock() == profile ? g_profile_edits : *profile;
}

void reset_atmosphere_settings() {
    const std::lock_guard lock(g_settings_mutex);

    g_settings = {};
    g_edited_profile.reset();
}

void set_atmosphere_settings(
    AtmosphereSettings value, const std::shared_ptr<const AtmosphereSettings>& profile
) {
    const AtmosphereSettings defaults;

    value.haze = finite(value.haze, 0, 4, defaults.haze);
    value.height_density = finite(value.height_density, 0, 1, 0);
    value.base_height = finite(value.base_height, -100000, 100000, 0);
    value.height_falloff = finite(value.height_falloff, 0, 4, .1f);
    value.depth_falloff = finite(value.depth_falloff, 0, 8, defaults.depth_falloff);
    value.distance = finite(value.distance, 10, 2000, 750);
    value.sun_strength = finite(value.sun_strength, 0, 1, .15f);
    value.jitter_size = finite(value.jitter_size, 0, 1, 1);
    value.anisotropy = finite(value.anisotropy, -.8f, .8f, .3f);

    // Clamp each fog volume's values to their ranges.
    for (auto& volume : value.volumes) {
        // Per channel.
        for (int k = 0; k < 3; ++k) {
            volume.centre_radius[k] = finite(volume.centre_radius[k], -100000, 100000, 0);
            volume.colour_density[k] = finite(volume.colour_density[k], 0, 1, .7f);
        }

        volume.centre_radius[3] = finite(volume.centre_radius[3], .01f, 2000, 8);
        volume.colour_density[3] = finite(volume.colour_density[3], 0, 1, 0);
    }

    const std::lock_guard lock(g_settings_mutex);

    // Edits made with a profile are kept for that profile.
    if (profile) {
        g_edited_profile = profile;
        g_profile_edits = value;
    } else {
        g_settings = value;
    }
}

Atmosphere::~Atmosphere() {
    release();
}

std::string Atmosphere::sampling_source() {
    return lighting::shader_sources::sampling_source();
}

std::string Atmosphere::fragment_source(std::string source) {
    return lighting::shader_sources::atmosphere_fragment(
        std::move(source), lighting::shader_sources::runtime_options()
    );
}

void Atmosphere::load(
    const renderer::Rgba8Image& sky_panorama, std::shared_ptr<const AtmosphereSettings> profile
) {
    release();
    m_profile = std::move(profile);

    // The atmosphere needs enhanced rendering.
    if (!renderer::enhanced_rendering_available()) {
        return;
    }

    create_objects();
    upload_sky_panorama(sky_panorama);
}

void Atmosphere::create_objects() {
    using namespace renderer::gpu;
    const std::array<float, 4> clear_depth{};

    write_empty_volume();
    m_dummy_depth.make(
        {.width = 1, .height = 1, .format = Format::Rgba32Float, .sampler = kNearest},
        bytes_of(clear_depth)
    );
}

void Atmosphere::upload_sky_panorama(const renderer::Rgba8Image& sky_panorama) {
    // A valid sky panorama is blurred into the fog's colour source.
    if (sky_panorama.width > 0 && sky_panorama.height > 0
        && sky_panorama.pixels.size()
               == std::size_t(sky_panorama.width) * sky_panorama.height * 4) {
        const auto blurred = blur_fog_panorama(sky_panorama);

        m_sky_panorama.make(
            {.width = blurred.width,
             .height = blurred.height,
             .sampler = {.across = renderer::gpu::Wrap::Repeat}},
            renderer::gpu::bytes_of(blurred.pixels)
        );
    }
}

void Atmosphere::release() {
    m_profile.reset();

    // Release every compute variant.
    for (auto& program : m_compute) {
        program.release();
    }

    m_sky.release();

    m_volume.release();
    m_dummy_depth.release();
    m_sky_panorama.release();

    m_width = m_height = m_slices = 0;
    m_active = m_failed = m_sky_active = false;
}

bool Atmosphere::wanted(renderer::VolumetricQuality fallback_quality) const {
    const auto controls = atmosphere_settings(m_profile);

    return controls.enabled
           && controls.quality.value_or(fallback_quality) != renderer::VolumetricQuality::Off;
}

// NOLINTNEXTLINE(readability-function-size): six parameters, the public API its callers use
void Atmosphere::prepare(
    const scene::LevelScene& scene,
    const renderer::FrameInput& input,
    const renderer::RenderTarget& target,
    const std::array<float, 4>& colour,
    const std::array<float, 4>& fog,
    bool enabled
) {
    m_active = m_sky_active = false;
    const auto controls = atmosphere_settings(m_profile);

    const auto grid = renderer::volumetric_grid(
        controls.quality.value_or(input.volumetric_quality), target.width, target.height
    );

    // Without slices, the grid buffer is cleared so the shader sees no fog.
    if (grid.slices == 0) {
        clear_grid();
        return;
    }

    // The fog is computed only when it is on and the target is drawn.
    if (m_volume.buffer() == 0 || m_failed || !enabled || !controls.enabled || input.keep_colour
        || target.width <= 0 || target.height <= 0) {
        return;
    }

    const auto volumes = collect_fog_volumes(controls);
    auto* compute = transport_shader(volumes.count);

    // A failed build keeps the original fog.
    if (compute == nullptr) {
        return;
    }

    const stats::Scope timing("atmosphere transport", stats::kGpu);

    crash::breadcrumb("atmosphere transport");
    const int width = grid.width;
    const int height = grid.height;

    // A new grid size needs a new buffer.
    if ((width != m_width || height != m_height || grid.slices != m_slices)
        && !resize_grid(width, height, grid.slices)) {
        return;
    }

    m_screen = {0, 0, float(target.width), float(target.height)};
    m_view = input.camera.view;
    m_far = controls.distance;

    // Keep every statically referenced shadow descriptor valid when shadows are unavailable.
    for (unsigned unit = 7; unit <= 10; ++unit) {
        renderer::gpu::use_texture(unit, m_dummy_depth);
    }

    compute->use();
    set_view_uniforms(*compute, scene, input);
    set_medium_uniforms(*compute, controls, colour, fog, volumes);

    // The pass needs its graph to run.
    if (!dispatch_transport(width, height, grid.slices)) {
        return;
    }

    stats::gauge("atmosphere cells", width * height * grid.slices);
    m_active = true;
}

void Atmosphere::clear_grid() {
    // Only a buffer that held fog needs clearing.
    if (m_volume.buffer() != 0 && m_slices != 0) {
        write_empty_volume();
        m_width = m_height = m_slices = 0;
    }
}

void Atmosphere::write_empty_volume() {
    const std::array<float, 16> empty{};

    m_volume.write(
        renderer::gpu::bytes_of(empty),
        renderer::gpu::Format::Rgba32Float,
        renderer::gpu::Usage::Stream
    );
}

renderer::Shader* Atmosphere::transport_shader(int volume_count) {
    auto& compute = m_compute[volume_count == 0 ? 0 : 1];
    std::string error;

    // Each variant is built on first use.
    if (!compute.id()) {
        const auto source = recipe_sources::atmosphere(&compute == &m_compute[0]);

        // A failed build keeps the original fog for the session.
        if (!compute.build_compute("atmosphere transport", source, error)) {
            log::warn("Original fog retained: {}", error);
            m_failed = true;
            return nullptr;
        }
    }

    return &compute;
}

bool Atmosphere::resize_grid(int width, int height, int slices) {
    // A clipped texel-buffer view would silently lose the far slices. Keep original fog
    // until the requested tier fits; a later lower tier can still recover without reload.
    const std::size_t texels = std::size_t(width) * height * slices * 4;

    // The grid must fit the device's texel buffer.
    if (texels > renderer::gpu::limits().buffer_texels) {
        static log::Capped told(1);

        // Warn once.
        if (told()) {
            log::warn(
                "Atmosphere grid exceeds the device's texel-buffer limit; original fog retained"
            );
        }

        return false;
    }

    m_volume.reserve(
        texels * 4 * sizeof(float), renderer::gpu::Format::Rgba32Float, renderer::gpu::Usage::Stream
    );
    m_width = width;
    m_height = height;
    m_slices = slices;

    return true;
}

void Atmosphere::set_view_uniforms(
    const renderer::Shader& compute,
    const scene::LevelScene& scene,
    const renderer::FrameInput& input
) const {
    compute.set("atmosphere_slices", m_slices);
    scene.bind_surface_lighting(compute, input.camera);
    compute.set("atmosphere_grid_size", float(m_width), float(m_height));
    compute.set(
        "atmosphere_eye",
        input.camera.position[0],
        input.camera.position[1],
        input.camera.position[2]
    );
    const auto& v = input.camera.view;

    compute.set("atmosphere_right", v[0], v[4], v[8]);
    compute.set("atmosphere_up", v[1], v[5], v[9]);
    compute.set("atmosphere_forward", -v[2], -v[6], -v[10]);
    compute.set(
        "atmosphere_tangents",
        1 / input.camera.projection[0],
        1 / input.camera.projection[5],
        input.camera.projection[8],
        input.camera.projection[9]
    );
}

void Atmosphere::set_medium_uniforms(
    const renderer::Shader& compute,
    const AtmosphereSettings& controls,
    const std::array<float, 4>& colour,
    const std::array<float, 4>& fog,
    const FogVolumes& volumes
) {
    compute.set("atmosphere_fog", fog);
    compute.set("atmosphere_colour", colour);
    const bool use_sky_colour = controls.skybox_colour && m_sky_panorama.id() != 0;

    compute.set("atmosphere_use_sky_colour", use_sky_colour ? 1 : 0);
    compute.set("atmosphere_sky_panorama", kSkyPanoramaUnit);
    renderer::gpu::use_texture(kSkyPanoramaUnit, use_sky_colour ? m_sky_panorama : m_dummy_depth);
    compute.set(
        "atmosphere_height",
        controls.height_density,
        controls.base_height,
        controls.height_falloff,
        m_far
    );
    compute.set(
        "atmosphere_scatter",
        controls.haze,
        controls.sun_strength,
        controls.anisotropy,
        controls.jitter_size
    );
    compute.set("atmosphere_depth_falloff", controls.depth_falloff);
    compute.set("atmosphere_volume_count", volumes.count);
    m_sky_active = controls.height_density > 0 || volumes.count > 0;
    compute.set("atmosphere_centres[0]", volumes.centres);
    compute.set("atmosphere_media[0]", volumes.media);
}

bool Atmosphere::dispatch_transport(int width, int height, int slices) {
    std::string error;

    renderer::gpu::use_storage(4, m_volume);
    // Each cell stores four vec4 transport records; the callback retains the original workgroup
    // order.
    const std::array outputs{ComputeOutput{
        m_volume.buffer(),
        std::uint64_t(width) * std::uint64_t(height) * std::uint64_t(slices) * 4 * 4 * sizeof(float)
    }};
    const auto dispatch = [&] {
        renderer::gpu::dispatch((unsigned(width) + 7) / 8, (unsigned(height) + 7) / 8);
    };

    // Without it the frame has no atmosphere.
    if (!run_compute_graph("atmosphere transport", outputs, dispatch, error)) {
        log::warn("atmosphere transport unavailable: {}", error);
        return false;
    }

    return true;
}

void Atmosphere::bind(const renderer::Shader& shader) const {
    // Programs without the fog volume need no binding.
    if (shader.uniform("atmosphere_volume") < 0) {
        return;
    }

    shader.set("atmosphere_enabled", m_active ? 1 : 0);
    shader.set("atmosphere_volume", kAtmosphereUnit);
    shader.set("atmosphere_grid_size", float(std::max(1, m_width)), float(std::max(1, m_height)));
    shader.set("atmosphere_screen", m_screen);
    shader.set("atmosphere_view", m_view);
    shader.set("atmosphere_far", m_far);
    shader.set("atmosphere_slices", std::max(1, m_slices));
    renderer::gpu::use_texels(kAtmosphereUnit, m_volume);
}

void Atmosphere::draw_sky(const renderer::RenderTarget& target) {
    // The sky fog needs the atmosphere and a sky to cover.
    if (!m_active || !m_sky_active) {
        return;
    }

    // The sky shader is built on first use; a failure turns the sky fog off.
    if (!build_sky()) {
        return;
    }

    const stats::Scope timing("atmosphere sky", stats::kGpu);

    set_sky_state(target);
    m_sky.use();
    bind(m_sky);
    const auto reads = renderer::graphics_shader_reads("atmosphere sky inputs");

    // The pass cannot run without its inputs.
    if (!reads) {
        throw std::runtime_error(reads.error().message);
    }

    // Preserve the same attachment blending after the declared transport-buffer read.
    const auto drawn = renderer::colour_pass(
        "atmosphere sky",
        target,
        [] { renderer::gpu::draw_screen(); },
        renderer::ColourAttachments::Colour
    );

    // A rejected sky pass must not publish an incomplete atmosphere overlay.
    if (!drawn) {
        throw std::runtime_error(drawn.error().message);
    }
}

bool Atmosphere::build_sky() {
    std::string error;

    // The sky shader is built on first use; a failure turns the sky fog off.
    if (!m_sky.id()
        && !m_sky.build(
            "local fog over authored sky",
            renderer::shaders::gtao_vert,
            fragment_source(std::string(lighting::shaders::atmosphere_sky_frag)),
            error
        )) {
        log::warn("Sky fog unavailable: {}", error);
        m_active = false;
        m_failed = true;
        return false;
    }

    return true;
}

void Atmosphere::set_sky_state(const renderer::RenderTarget& target) const {
    renderer::gpu::set_target(target);
    renderer::gpu::set_draw_state(
        {.blend = {
             .source = renderer::gpu::Factor::One,
             .target = renderer::gpu::Factor::OneMinusSourceAlpha,
             .source_alpha = renderer::gpu::Factor::Zero,
             .target_alpha = renderer::gpu::Factor::One,
         }}
    );
}

namespace {
class AtmosphericMaterial final : public renderer::EffectMaterial {
public:
    AtmosphericMaterial(
        scene::LevelScene& scene, std::unique_ptr<renderer::EffectMaterial> material
    )
        : m_scene(scene),
          m_material(std::move(material)) {}

    [[nodiscard]] std::string fragment_source() const override {
        return (m_material ? m_material->fragment_source()
                           : "vec3 effect_material(vec3 rgb){return rgb;}\n")
               + m_scene.atmosphere_source();
    }

    [[nodiscard]] std::string vertex_source() const override {
        return m_material ? m_material->vertex_source() : std::string{};
    }

    [[nodiscard]] std::optional<std::string> quad_fragment_source() const override {
        auto source =
            m_material
                ? m_material->quad_fragment_source()
                : std::optional<std::string>{"vec3 effect_material(vec3 rgb){return rgb;}\n"};

        // Add the atmosphere's GLSL when the material has a source.
        if (source) {
            *source += m_scene.atmosphere_source();
        }

        return source;
    }

    void bind_quads(
        const renderer::Shader& shader,
        const renderer::FrameInput& input,
        const renderer::EffectSceneSnapshot& scene
    ) override {
        // The wrapped material binds its quads.
        if (m_material) {
            m_material->bind_quads(shader, input, scene);
        }

        bind_atmosphere(shader);
    }

    [[nodiscard]] bool plain_strips_supported() const override {
        return !m_material || m_material->plain_strips_supported();
    }

    bool init(std::string& error) override {
        // A wrapped material that fails to start is dropped.
        if (m_material && !m_material->init(error)) {
            m_material->release();
            m_material.reset();
            error.clear();
        }

        return true;
    }

    void prepare(const renderer::FrameInput& input) override {
        m_bound_programs.clear();
        m_setups = 0;

        // The wrapped material prepares its frame.
        if (m_material) {
            m_material->prepare(input);
        }
    }

    std::optional<renderer::EffectMesh> mesh(
        const renderer::EffectStrip& s, std::span<const renderer::EffectVertex> v
    ) override {
        return m_material ? m_material->mesh(s, v) : std::nullopt;
    }

    void upload_meshes() override {
        // The wrapped material uploads its meshes.
        if (m_material) {
            m_material->upload_meshes();
        }
    }

    // Preserve the child material's pre-effects scene snapshot.
    renderer::EffectSceneSnapshot prepare_scene(
        const renderer::FrameInput& input,
        const renderer::RenderTarget& target,
        unsigned pre_particle_colour
    ) override {
        return m_material ? m_material->prepare_scene(input, target, pre_particle_colour)
                          : renderer::EffectSceneSnapshot{};
    }

    [[nodiscard]] bool prepares_colour_chain() const override {
        return !m_material || m_material->prepares_colour_chain();
    }

    void finish_pass() override {
        // The wrapped material ends its pass.
        if (m_material) {
            m_material->finish_pass();
        }

        stats::gauge("effect atmosphere setups", m_setups);
    }

    void draw_mesh(
        const renderer::Shader& shader,
        const renderer::EffectMesh& mesh,
        const renderer::gpu::DrawState& how
    ) override {
        // The wrapped material draws the mesh.
        if (m_material) {
            m_material->draw_mesh(shader, mesh, how);
        }
    }

    void bind(
        const renderer::Shader& shader,
        std::uint32_t surface,
        const renderer::FrameInput& input,
        const renderer::EffectUvMotion& motion,
        const renderer::EffectSceneSnapshot& scene
    ) override {
        // The wrapped material binds its uniforms.
        if (m_material) {
            m_material->bind(shader, surface, input, motion, scene);
        }

        bind_atmosphere(shader);
    }

    void release() override {
        // Release the wrapped material.
        if (m_material) {
            m_material->release();
        }
    }

private:
    void bind_atmosphere(const renderer::Shader& shader) {
        const bool known = std::find(m_bound_programs.begin(), m_bound_programs.end(), shader.id())
                           != m_bound_programs.end();

        // The atmosphere is bound once per program, unless setup reuse is off.
        if (!known || !renderer::render_opt::enabled(renderer::render_opt::Opt::EffectSetupReuse)) {
            m_scene.bind_atmosphere(shader);
            ++m_setups;

            // Remember the program as bound.
            if (!known) {
                m_bound_programs.push_back(shader.id());
            }
        }
    }

    std::vector<unsigned> m_bound_programs;
    unsigned m_setups = 0;
    scene::LevelScene& m_scene;
    std::unique_ptr<renderer::EffectMaterial> m_material;
};
}  // namespace

std::unique_ptr<renderer::EffectMaterial> atmosphere_material(
    scene::LevelScene& scene, std::unique_ptr<renderer::EffectMaterial> material
) {
    // Without the atmosphere the material is returned as it is.
    if (!renderer::enhanced_rendering_available() || scene.atmosphere_source().empty()) {
        return material;
    }

    return std::make_unique<AtmosphericMaterial>(scene, std::move(material));
}
}  // namespace openrac::enhanced
