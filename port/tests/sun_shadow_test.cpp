// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The sun's shadow (scene/sun_shadow.h, renderer/effects/shadows.h): the cascades and caster hulls
// on the CPU, the shadow filters on the GPU, and a block over a plane drawn through the renderer,
// whose shadow, culling, batching and static cache are checked against their reference paths. The
// expected values come from the fixture's geometry and lights: full occlusion, the cascade ends and the light levels of the fixture's probes.

#include <cmath>
#include <cstring>
#include <numbers>
#include <string_view>

#include "common/stats.h"
#include "enhanced/tests/gpu_probe_fixture.h"
#include "enhanced/tests/probe_fixture.h"
#include "enhanced/viewer/scene_lighting.h"
#include "enhanced_viewer_shaders.h"
#include "renderer/effects/shadows.h"
#include "renderer/gl/gl.h"
#include "renderer/settings/render_opt.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif
#include "scene/level_renderer.h"
#include "scene/sun_shadow.h"
#include "tests/check.h"
#include "tests/gpu_draw_reference.h"
#include "tests/graph_fixture.h"
#include "tests/render_test_timing.h"
#include "tests/renderer_gl_context.h"
using namespace openrac;
using namespace openrac::gl;

namespace {

// Returns a camera `height` above the origin, looking straight down with a 90-degree reversed-Z
// view.
renderer::Camera camera(float height) {
    renderer::Camera result;

    result.position = {0, 0, height};
    result.view = renderer::look_along(result.position, {0, 0, -1}, {0, 1, 0});
    result.projection = renderer::perspective_reversed(std::numbers::pi_v<float> / 2, 1, .1f, 512);

    return result;
}

// Checks the cascades of a space level's sun and fill: the sun's over its own range, the fill's
// over its own range and count, travelling against its direction.
void check_space_cascades(const renderer::Camera& c) {
    const auto space_sun = scene::sun_cascades(
        c, {1, 0, -1}, {-100, -100, -10}, {100, 100, 200}, 256, renderer::ShadowQuality::High, 0, 2
    );
    const auto space_fill = scene::sun_cascades(
        c,
        {-1, 0, 1},
        {-100, -100, -10},
        {100, 100, 200},
        128,
        renderer::ShadowQuality::High,
        0,
        1,
        2
    );
    CHECK(space_sun.ends[0] > space_sun.near_distance && space_sun.ends[0] < space_sun.ends[1]);
    CHECK(std::abs(space_sun.ends[1] - 256.f) < 1e-3f && space_sun.ends[2] == 0);
    CHECK(std::abs(space_fill.ends[0] - 128.f) < 1e-3f && space_fill.ends[1] == 0);
    CHECK(space_fill.travel_direction[2] > 0);
}

// Checks that a caster at `p`, slid far up and down the sun's path, stays inside `plane`.
void check_slid_caster(const std::array<float, 4>& plane, const renderer::Vec3& p) {
    // A caster slid far up and down the sun's path stays inside every plane.
    for (const float travel : {-10000.f, 0.f, 10000.f}) {
        auto caster = p;

        caster[0] += travel;
        caster[2] -= travel;
        const float value =
            plane[0] * caster[0] + plane[1] * caster[1] + plane[2] * caster[2] + plane[3];
        CHECK(value >= -0.002f);
    }
}

// Checks that cascade `i` of `cascades`, starting at `start`, fits all eight receiver frustum
// corners, and that its caster volume keeps each corner's casters up and down the sun.
void check_cascade_fit(const scene::SunCascades& cascades, unsigned i, float start) {
    CHECK(cascades.ends[i] > start);
    const auto& volume = cascades.casters[i];

    CHECK(volume.plane_count >= 3 && volume.plane_count <= 6);

    // All eight receiver frustum corners fit their cascade.
    for (int corner = 0; corner < 8; ++corner) {
        const float d = (corner & 4) ? cascades.ends[i] : start;
        const renderer::Vec3 p{(corner & 1) ? d : -d, (corner & 2) ? d : -d, 12 - d};
        auto q = renderer::transform_point(cascades.matrices[i], p);

        CHECK(std::abs(q[0]) <= 1.001f && std::abs(q[1]) <= 1.001f && std::abs(q[2]) <= 1.001f);

        // The caster volume is infinite along the sun: retain both
        // off-camera upstream casters and the complete receiver footprint.
        for (unsigned j = 0; j < volume.plane_count; ++j) {
            check_slid_caster(volume.planes[j], p);
        }
    }
}

// Checks the sun's cascades on the CPU: their ranges, their fit, their snapping and their casters.
void test_cpu() {
    const auto c = camera(12);
    const auto cascades = scene::sun_cascades(c, {1, 0, -1}, {-100, -100, -10}, {100, 100, 200});

    check_space_cascades(c);
    CHECK(std::abs(cascades.near_distance - .1f) < 1e-4f);
    CHECK(std::abs(cascades.ends.back() - 256) < 1e-3f);
    CHECK(cascades.ends[0] < 12);  // reserve the first cascade for nearby receivers
    float start = cascades.near_distance;

    // Each of the four cascades starts where the one before it ends.
    for (unsigned i = 0; i < 4; ++i) {
        check_cascade_fit(cascades, i, start);
        start = cascades.ends[i];
    }

    auto moved = c;

    moved.position[1] += .00001f;
    moved.view = renderer::look_along(moved.position, {0, 0, -1}, {0, 1, 0});
    const auto snapped = scene::sun_cascades(moved, {1, 0, -1}, {-100, -100, -10}, {100, 100, 200});

    // A camera moved by less than a texel keeps every cascade's offset, so the shadows do not swim.
    for (unsigned i = 0; i < 4; ++i) {
        CHECK(std::abs(cascades.matrices[i][12] - snapped.matrices[i][12]) < 1e-6f);
        CHECK(std::abs(cascades.matrices[i][13] - snapped.matrices[i][13]) < 1e-6f);
    }

    const auto near = renderer::transform_point(cascades.matrices[0], {0, 0, 0});
    const auto upstream = renderer::transform_point(cascades.matrices[0], {-8, 0, 8});

    CHECK(std::abs(near[0] - upstream[0]) < 1e-5f && std::abs(near[1] - upstream[1]) < 1e-5f);
    CHECK(upstream[2] > near[2]);  // reverse Z, including off-camera casters
    bool rejected = false;

    // A sun with no direction has no cascades and has to be refused.
    try {
        scene::sun_cascades(c, {0, 0, 0}, {}, {}, 256);
    } catch (const std::exception&) {
        rejected = true;
    }

    CHECK(rejected);
}

// Returns the sRGB byte `c` as a linear value from 0 to 1.
float linear(std::uint8_t c) {
    const float v = c / 255.f;

    return v <= .04045f ? v / 12.92f : std::pow((v + .055f) / 1.055f, 2.4f);
}

// Returns corner `corner` (bit 0 right, bit 1 up) of the view frustum of `c` at distance `d`, in
// the world.
renderer::Vec3 frustum_corner(const renderer::Camera& c, unsigned corner, float d) {
    const renderer::Vec3 eye{
        (corner & 1 ? d : -d) / c.projection[0], (corner & 2 ? d : -d) / c.projection[5], -d
    };
    renderer::Vec3 world = c.position;

    // The corner from view space into the world: the view's rotation, transposed.
    for (unsigned k = 0; k < 3; ++k) {
        // One term of the world coordinate per view axis.
        for (unsigned j = 0; j < 3; ++j) {
            world[k] += c.view[k * 4 + j] * eye[j];
        }
    }

    return world;
}

// Checks that `p` is inside every plane of `volume`.
void check_inside_hull(const scene::SunCascades::CasterVolume& volume, const renderer::Vec3& p) {
    // The moved point still has to be inside every plane of the hull.
    for (unsigned j = 0; j < volume.plane_count; ++j) {
        const auto& plane = volume.planes[j];

        CHECK(plane[0] * p[0] + plane[1] * p[1] + plane[2] * p[2] + plane[3] >= -.005f);
    }
}

// Checks that the frustum corner `world`, moved up the sun `direction` and out past each plane of
// `volume` by the filter's reach of a `texel`, stays inside the hull.
void check_corner_stays_inside(
    const scene::SunCascades::CasterVolume& volume,
    const renderer::Vec3& world,
    const renderer::Vec3& direction,
    float texel
) {
    // The corner moved up the sun and out past each plane by the filter's reach.
    for (unsigned shift = 0; shift < volume.plane_count; ++shift) {
        auto p = world;

        // Each world axis of the moved point.
        for (unsigned k = 0; k < 3; ++k) {
            p[k] += direction[k] * 5000 - volume.planes[shift][k] * (3.8f * texel + .05f);
        }

        check_inside_hull(volume, p);
    }
}

// Returns whether `volume` rejects some of the map space of the cascade `matrix` of `radius`.
bool trims_some_square(
    const scene::SunCascades::CasterVolume& volume, const renderer::Mat4& matrix, float radius
) {
    bool trims_square = false;

    // Some map space must be rejected, rather than silently
    // falling back to the original enclosing square everywhere.
    for (const float x : {-.9f, 0.f, .9f}) {
        // The map point (x, y) back in the world, through the matrix.
        for (const float y : {-.9f, 0.f, .9f}) {
            renderer::Vec3 p;

            // Each world axis of the point.
            for (unsigned k = 0; k < 3; ++k) {
                p[k] = radius * radius
                       * ((x - matrix[12]) * matrix[std::size_t{k} * 4]
                          + (y - matrix[13]) * matrix[std::size_t{k} * 4 + 1]);
            }

            // One plane outside of which the point lies is enough to show a trim.
            for (unsigned j = 0; j < volume.plane_count; ++j) {
                const auto& plane = volume.planes[j];

                trims_square |=
                    plane[0] * p[0] + plane[1] * p[1] + plane[2] * p[2] + plane[3] < -.01f;
            }
        }
    }

    return trims_square;
}

// Checks cascade `i` of `cascades`, seen from `c` with the sun along `direction`: its hull keeps
// the casters of each corner of its slice; sets `trims_square` when it rejects some map space.
void check_cascade_hull(
    const renderer::Camera& c,
    const renderer::Vec3& direction,
    const scene::SunCascades& cascades,
    unsigned i,
    bool& trims_square
) {
    const auto& volume = cascades.casters[i];

    CHECK(volume.plane_count >= 3 && volume.plane_count <= 6);
    const auto& matrix = cascades.matrices[i];

    const float radius =
        1 / std::sqrt(matrix[0] * matrix[0] + matrix[4] * matrix[4] + matrix[8] * matrix[8]);
    const float texel = 2 * radius / static_cast<float>(scene::kSunResolutions[i]);
    const float previous = i ? cascades.ends[i - 1] : cascades.near_distance;

    const float start =
        i ? previous - .1f * (previous - (i > 1 ? cascades.ends[i - 2] : cascades.near_distance))
          : previous;

    // The eight corners of the cascade's slice of the view frustum.
    for (unsigned corner = 0; corner < 8; ++corner) {
        const float d = corner & 4 ? cascades.ends[i] : start;

        check_corner_stays_inside(volume, frustum_corner(c, corner, d), direction, texel);
    }

    trims_square |= trims_some_square(volume, matrix, radius);
}

// Checks that each cascade's caster hull keeps every receiver's casters and trims its square.
void test_caster_hulls() {
    bool trims_square = false;

    // Narrow, square and wide screens.
    for (const float aspect : {.6f, 1.f, 2.4f}) {
        // A slanted sun, one straight down, and one near the horizon.
        for (const renderer::Vec3 direction :
             {renderer::Vec3{1, 0, -1}, renderer::Vec3{0, 0, -1}, renderer::Vec3{1, .2f, .1f}}) {
            auto c = camera(12);

            c.position = {100, -200, 30};
            c.view = renderer::look_along(c.position, {.3f, .7f, -.6f}, {0, 0, 1});
            c.projection = renderer::perspective_reversed(1.1f, aspect, .1f, 512);
            const auto cascades =
                scene::sun_cascades(c, direction, {-500, -500, -100}, {500, 500, 300});

            // Each cascade's hull against its own receivers.
            for (unsigned i = 0; i < scene::kSunCascades; ++i) {
                check_cascade_hull(c, direction, cascades, i, trims_square);
            }
        }
    }

    CHECK(trims_square);
}

// The vertex shader of the filter checks: one triangle over the whole target.
constexpr const char* kFullScreenVertex = R"glsl(#version 410 core
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)glsl";

// Uploads `width` x 1 shadow map texels of `depths` (RGBA floats) to a new texture on unit 7,
// sampled nearest; returns the texture.
unsigned upload_depth_row(int width, const float* depths) {
    unsigned map = 0;

    glGenTextures(1, &map);
    glActiveTexture(GL_TEXTURE0 + 7);
    glBindTexture(GL_TEXTURE_2D, map);
    glTexImage2D(GL_TEXTURE_2D, 0, 0x8814, width, 1, 0, GL_RGBA, GL_FLOAT, depths);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    return map;
}

// Sets up drawing `shader` into the `width` x 1 `frame`, with no depth test, blending or culling,
// and the shadow map on unit 7.
void use_filter_target(const renderer::FrameBuffer& frame, renderer::Shader& shader, int width) {
    glBindFramebuffer(GL_FRAMEBUFFER, frame.id());
    glViewport(0, 0, width, 1);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    shader.use();
    glUniform1i(shader.uniform("sun_shadow_map0"), 7);
}

// Draws one triangle over the target from a new vertex array; returns the vertex array.
unsigned draw_full_screen() {
    unsigned vao = 0;

    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);

    return vao;
}

// Deletes the filter check's vertex array `vao` and shadow map `map`, and goes back to unit 0.
void release_filter_draw(unsigned vao, unsigned map) {
    glBindVertexArray(0);
    glDeleteVertexArrays(1, &vao);
    glDeleteTextures(1, &map);
    glActiveTexture(GL_TEXTURE0);
}

// Checks on the GPU that the shadow filter compares below a texel: a smooth ramp, and no
// self-shadow on a slope.
void test_filter_gpu() {
    renderer::FrameBuffer frame;
    renderer::Shader shader;
    std::string error;

    CHECK(frame.create(64, 1, error));
    const char* vertex = kFullScreenVertex;

    const std::string fragment = std::string("#version 410 core\n") + lighting::shaders::probes_glsl
                                 + R"glsl(layout(location = 0) out vec4 out_colour;
uniform int filter_mode;
void main() {
    float u = 0.25 + gl_FragCoord.x / 128.0;
    float v = shadow_bilinear(sun_shadow_map0, vec3(u, 0.5, 0.5), 0.0, vec2(0.0));
    if (filter_mode != 0) {
        vec3 p = vec3(u * 2.0 - 1.0, 0.0, (0.3 + 0.4 * u) * 2.0 - 1.0);
        v = sun_shadow_pcf(
            sun_shadow_map0, mat4(1.0), p, vec3(0.0), normalize(vec3(-0.4, 0.0, 1.0))
        );
    }
    out_colour = vec4(v, v, v, 1.0);
}
)glsl";
    CHECK(shader.build("subtexel shadow comparisons", vertex, fragment, error));
    const float depths[] = {.75f, 0, 0, 1, .25f, 0, 0, 1};
    const unsigned map = upload_depth_row(2, depths);

    use_filter_target(frame, shader, 64);
    const unsigned vao = draw_full_screen();
    const auto rgba = frame.read_rgba();

    // The two texels' depths blend into a ramp across the 64 pixels, rising pixel after pixel.
    for (unsigned i = 0; i < 64; ++i) {
        const float expected = (static_cast<float>(i) + .5f) / 64;

        CHECK(std::abs(rgba[std::size_t{i} * 4] / 255.f - expected) < .006f);
        CHECK(i == 0 || rgba[std::size_t{i} * 4] > rgba[(std::size_t{i} - 1) * 4]);
    }

    // A sloped receiver must compare at its plane depth at each tap, not
    // shadow itself with the neighbouring sample's higher depth.
    const float slope_depths[] = {.4f, 0, 0, 1, .6f, 0, 0, 1};

    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 1, GL_RGBA, GL_FLOAT, slope_depths);
    glUniform1i(shader.uniform("filter_mode"), 1);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    const auto plane = frame.read_rgba();

    // Every pixel of the sloped receiver is fully lit.
    for (unsigned i = 0; i < 64; ++i) {
        CHECK(plane[std::size_t{i} * 4] >= 254);
    }

    CHECK(glGetError() == GL_NO_ERROR);
    release_filter_draw(vao, map);
    shader.release();
    frame.release();
}

// The far cascade check's receiver samples, map texels and the cascade's extent.
constexpr int kSamples = 256;
constexpr int kMap = 1024;
constexpr float kRadius = 150.0f;  // a far cascade's half extent, world units
constexpr float kRange = 400.0f;   // its depth range
constexpr float kRise = 3.0f;      // the receiver's height per unit across the map

// Returns the far cascade's map: the receiver's depth at each texel centre.
std::vector<float> receiver_depths() {
    // The receiver's depth at each texel centre, as drawing it into the cascade stores it.
    std::vector<float> depths(std::size_t(kMap) * 4);

    // One texel at a time across the map.
    for (int i = 0; i < kMap; ++i) {
        const float x = ((static_cast<float>(i) + 0.5f) / kMap * 2.0f - 1.0f) * kRadius;

        depths[std::size_t(i) * 4] = kRise * x / kRange + 0.5f;
        depths[std::size_t(i) * 4 + 3] = 1.0f;
    }

    return depths;
}

// A far cascade's texels are tens of times the nearest's (kSunResolutions over a 256-unit range).
// A receiver steeper to the light than the filter's slope clamp, sampled against a map that holds
// its own depth at each texel centre, must not shadow itself there. A bias and normal offset fixed
// in world units would leave speckles and stair steps on distant hills and foliage, while the near
// cascade stays clean.
void test_far_cascade_self_shadow_gpu() {
    renderer::FrameBuffer frame;
    renderer::Shader shader;
    std::string error;

    CHECK(frame.create(kSamples, 1, error));
    const char* vertex = kFullScreenVertex;

    const std::string fragment = std::string("#version 410 core\n") + lighting::shaders::probes_glsl
                                 + R"glsl(layout(location = 0) out vec4 out_colour;
uniform float radius;
uniform float range;
uniform float rise;
void main() {
    mat4 light = mat4(1.0);
    light[0].x = 1.0 / radius;
    light[1].y = 1.0 / radius;
    light[2].z = 2.0 / range;
    float x = (gl_FragCoord.x / float(textureSize(sun_shadow_map0, 0).x) * 0.25 - 0.1) * radius;
    vec3 n = normalize(vec3(-rise, 0.0, 1.0));
    float v = sun_shadow_pcf(sun_shadow_map0, light, vec3(x, 0.0, rise * x), n, n);
    out_colour = vec4(v, v, v, 1.0);
}
)glsl";
    CHECK(shader.build("far cascade self-shadowing", vertex, fragment, error));
    const std::vector<float> depths = receiver_depths();

    const unsigned map = upload_depth_row(kMap, depths.data());

    use_filter_target(frame, shader, kSamples);
    glUniform1f(shader.uniform("radius"), kRadius);
    glUniform1f(shader.uniform("range"), kRange);
    glUniform1f(shader.uniform("rise"), kRise);
    const unsigned vao = draw_full_screen();
    const auto rgba = frame.read_rgba();
    int shadowed = 0;

    // A sample darker than 250 of 255 is a receiver shadowing itself.
    for (int i = 0; i < kSamples; ++i) {
        shadowed += rgba[std::size_t(i) * 4] < 250 ? 1 : 0;
    }

    std::printf(
        "far cascade: %d of %d receiver samples shadowed by themselves\n", shadowed, kSamples
    );
    CHECK(shadowed == 0);
    CHECK(glGetError() == GL_NO_ERROR);
    release_filter_draw(vao, map);
    shader.release();
    frame.release();
}

// Returns the fragment shader of test_unique_filter_gpu: both filters on the same coordinates, and
// whether they differ.
std::string unique_filter_fragment() {
    auto fragment = std::string("#version 410 core\n") + lighting::shaders::probes_glsl
                    + R"(uniform int test_kind;
uniform int tent_kernel;
uniform vec2 test_slope;
layout(location = 0) out vec4 result;
void main() {
    vec2 extent = vec2(textureSize(sun_shadow_map0, 0));
    float id = gl_FragCoord.x + 256.0 * floor(gl_FragCoord.y);
    vec2 uv = fract(vec2(id * 0.6180339, id * 0.4142135));
    if (test_kind == 0) {
        uv = uv * (1.0 + 2.0 / extent) - 1.0 / extent;
    }
    if (test_kind == 1) {
        uv = (floor(uv * extent) + 0.5) / extent + vec2(mod(id, 3.0) - 1.0) * 0.0000001;
    }
    float bias = 0.00025;
    float depth =
        test_kind == 2 ? 0.2 + dot(test_slope, uv) + (mod(id, 3.0) - 1.0) * 0.0000001 : 0.5;
    vec3 p = vec3(uv, depth);
    float a = shadow_pcf_unique(sun_shadow_map0, p, bias, test_slope, tent_kernel != 0);
    float b = shadow_pcf_reference(sun_shadow_map0, p, bias, test_slope, tent_kernel != 0);
    // Coplanar receivers retain the real bias rather than cancelling it to
    // force rounding ties. Bias must keep the plane lit with either kernel.
    bool failed = abs(a - b) > 0.00002 || (test_kind == 2 && a < 0.99998);
    result = vec4(a, b, failed ? 1.0 : 0.0, 1.0);
}
)";

    // Vulkan's shadow filter reads with gather, so the shader has to take that path.
    if (gl::is_vulkan()) {
        fragment.insert(fragment.find('\n') + 1, "#define OPENRAC_SHADOW_GATHER 1\n");
    }

    return fragment;
}

// Returns an `extent` shadow map of RGBA floats for check kind `kind`: on the plane of `slope`
// for kind 2, scattered depths for the others.
std::vector<float> filter_depths(std::array<int, 2> extent, std::array<float, 2> slope, int kind) {
    std::vector<float> depths(static_cast<std::size_t>(extent[0]) * extent[1] * 4);

    // Fill the map one texel at a time.
    for (int y = 0; y < extent[1]; ++y) {
        // One row of the map, left to right.
        for (int x = 0; x < extent[0]; ++x) {
            const float value =
                kind == 2
                    ? .2f + slope[0] * (static_cast<float>(x) + .5f) / static_cast<float>(extent[0])
                          + slope[1] * (static_cast<float>(y) + .5f) / static_cast<float>(extent[1])
                    : static_cast<float>((x * 317 + y * 149 + 71) % 1024) / 1024;
            depths[(static_cast<std::size_t>(y) * extent[0] + x) * 4] = value;
        }
    }

    return depths;
}

// Draws `shader` into `frame` with the tent kernel when `tent`; returns how many pixels the two
// filters disagree on.
unsigned filter_mismatches(const renderer::FrameBuffer& frame, renderer::Shader& shader, int tent) {
    glUniform1i(shader.uniform("tent_kernel"), tent);
    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    const auto pixels = frame.read_rgba();
    unsigned mismatches = 0;

    // A flagged pixel, or filters more than a step apart, mismatch.
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
        mismatches +=
            pixels[i + 2] != 0
            || std::abs(static_cast<int>(pixels[i]) - static_cast<int>(pixels[i + 1])) > 1;
    }

    return mismatches;
}

// Checks that both filters agree on an `extent` map of check kind `kind` with `slope`, with each
// kernel, drawing `shader` into `frame`.
void check_filter_case(
    const renderer::FrameBuffer& frame,
    renderer::Shader& shader,
    std::array<int, 2> extent,
    std::array<float, 2> slope,
    int kind
) {
    const std::vector<float> depths = filter_depths(extent, slope, kind);

    glTexImage2D(
        GL_TEXTURE_2D, 0, 0x8814, extent[0], extent[1], 0, GL_RGBA, GL_FLOAT, depths.data()
    );
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glUniform1i(shader.uniform("test_kind"), kind);
    glUniform2f(shader.uniform("test_slope"), slope[0], slope[1]);

    // Both kernels: the box and the tent.
    for (int tent = 0; tent < 2; ++tent) {
        const unsigned mismatches = filter_mismatches(frame, shader, tent);

        // Print the case that mismatched, so the log says which one.
        if (mismatches) {
            std::printf(
                "filter mismatch: %dx%d slope %.2f,%.2f kind %d tent %d: %u\n",
                extent[0],
                extent[1],
                slope[0],
                slope[1],
                kind,
                tent,
                mismatches
            );
        }

        CHECK(mismatches == 0);
    }
}

// Compare both filters in one shader so every case sees identical arithmetic,
// texture storage and coordinates. No game data or captures are involved.
void test_unique_filter_gpu() {
    renderer::FrameBuffer frame;
    renderer::Shader shader;
    std::string error;
    constexpr int kWidth = 256;
    constexpr int kHeight = 32;

    CHECK(frame.create(kWidth, kHeight, error));
    const char* vertex = R"(#version 410 core
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0, 1);
}
)";
    const std::string fragment = unique_filter_fragment();

    CHECK(shader.build("unique shadow filter comparison", vertex, fragment, error));
    unsigned map = 0;
    unsigned vao = 0;

    glGenTextures(1, &map);
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glBindFramebuffer(GL_FRAMEBUFFER, frame.id());
    glViewport(0, 0, kWidth, kHeight);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glActiveTexture(GL_TEXTURE0 + 7);
    glBindTexture(GL_TEXTURE_2D, map);
    shader.use();
    glUniform1i(shader.uniform("sun_shadow_map0"), 7);

    // Map sizes from one texel to a full cascade.
    for (const auto extent :
         {std::array{1, 1},
          std::array{2, 1},
          std::array{7, 5},
          std::array{32, 16},
          std::array{1024, 1024}}) {
        // A flat receiver, gentle slopes and a steep one.
        for (const auto slope :
             {std::array{0.f, 0.f},
              std::array{.4f, 0.f},
              std::array{-.3f, .2f},
              std::array{2.f, -2.f}}) {
            // Kind 0 samples anywhere, 1 near texel centres, 2 a receiver on the slope's plane.
            for (int kind = 0; kind < 3; ++kind) {
                check_filter_case(frame, shader, extent, slope, kind);
            }
        }
    }

    CHECK(glGetError() == GL_NO_ERROR);
    glDeleteTextures(1, &map);
    glDeleteVertexArrays(1, &vao);
    glActiveTexture(GL_TEXTURE0);
}

// Keep the tested shadow interior several half-resolution samples wide,
// including the far cascade; this samples the shadow interior.
constexpr int kSize = 512;
constexpr int kMiddle = kSize / 2;

// The plane, the block above it and what draws them, shared by the steps of test_gpu.
struct ShadowScene {
    scene::LevelData level;        // The plane, the block and their instances.
    scene::Model block;            // The block's model, which the batching checks copy.
    scene::Instance caster;        // The block's instance.
    renderer::Renderer renderer;   // Draws the scene into `target`.
    scene::LevelScene scene;       // The level on the GPU.
    std::string error;             // Why the last call that failed failed.
    renderer::FrameBuffer target;  // What the renderer draws into.
    renderer::FrameInput input;    // The frame's settings.
    renderer::RenderTarget rt;     // `target` as the renderer's target.
};

// Adds the plane and the block above it to the level of `s`, lit white with no light slot.
void add_plane_and_block(ShadowScene& s) {
    scene::LevelData& level = s.level;

    level.light_sets.resize(256);
    level.light_sets[0] = .6f;  // red sun
    level.light_sets[9] = .4f;  // green directional fill
    level.light_sets[4] = level.light_sets[12] = 1;
    level.light_sets[6] = level.light_sets[14] = -1;
    const renderer::Vec3 points[] =
        {{-300, -300, 0},
         {300, -300, 0},
         {300, 300, 0},
         {-300, 300, 0},
         {-3, -3, 8},
         {3, -3, 8},
         {3, 3, 8},
         {-3, 3, 8}};

    // Each corner of the plane and the block, lit white with no light slot.
    for (auto p : points) {
        scene::Vertex v{};

        std::copy(p.begin(), p.end(), v.position);
        v.normal[2] = 1;
        v.light_slot = -1;
        v.weights[0] = 1;

        // Every colour channel of the vertex at full.
        for (auto& n : v.colour) {
            n = 1;
        }

        level.vertices.push_back(v);
    }

    level.indices = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};
    level.materials.push_back({});
    scene::Model plane;
    scene::Model& block = s.block;

    plane.name = "terrain.glb";
    block.name = "tie_7.glb";
    plane.primitives.push_back({0, 6, 0});
    plane.min = {-300, -300, 0};
    plane.max = {300, 300, 0};
    block.primitives.push_back({6, 6, 0});
    block.min = {-3, -3, 8};
    block.max = {3, 3, 8};
    level.models = {plane, block};
    level.instances[static_cast<std::size_t>(scene::Layer::Terrain)].push_back({});
}

// Makes the block's instance in `s` a caster hidden in every camera cell of the fixture's PVS,
// and adds it to the ties.
void hide_caster_in_pvs(ShadowScene& s) {
    scene::LevelData& level = s.level;
    scene::Instance& caster = s.caster;

    caster.model = 1;
    caster.occlusion = 1;
    // Mark this caster hidden in every camera cell used by the fixture.
    // All the shadow image checks below must still pass: camera PVS is never
    // a shadow-caster list, even when it hides an upstream object.
    level.pvs.grid.resize(192 + 128);
    auto put_pvs = [&](unsigned at, unsigned value) {
        level.pvs.grid[at] = static_cast<std::uint8_t>(value);
        level.pvs.grid[at + 1] = static_cast<std::uint8_t>(value >> 8);
    };
    put_pvs(0, 192);
    put_pvs(4, 0);
    put_pvs(6, 70);

    // Every z layer of the grid points at the same cell list.
    for (unsigned z = 0; z < 70; ++z) {
        put_pvs(8 + z * 2, 38);
    }

    put_pvs(152, 0);
    put_pvs(154, 1);
    put_pvs(156, 40);
    put_pvs(160, 0);
    put_pvs(162, 1);
    put_pvs(164, 0);
    CHECK(!scene::Pvs::visible(level.pvs.select({0, 0, 12}), caster.occlusion));
    level.instances[static_cast<std::size_t>(scene::Layer::Ties)].push_back(caster);
}

// Gives the scene of `s` a probe grid of the same dim, flat irradiance everywhere.
void set_flat_probes(ShadowScene& s) {
    scene::LevelScene& scene = s.scene;
    std::string& error = s.error;

    lighting::ProbeGrid grid;

    grid.origin = {-512, -512, -512};
    grid.spacing = {1024, 1024, 1024};
    auto probes = lighting::ProbeVolume::allocate(grid);

    // Every probe of the grid is valid.
    for (auto& p : probes.probes) {
        p.valid = true;
    }

    // Every probe gets the same dim, flat irradiance.
    for (auto& e : probes.irradiance) {
        e.fill(.2f * std::numbers::pi_v<float>);
    }

    CHECK(
        lighting::scene_lighting(scene)->set_probe_volume(openrac::test::gpu_probes(probes), error)
    );
}

// Uploads the level of `s`, sets up its lighting and sun shadow, and makes the target; returns
// whether the level is on the GPU.
bool upload_scene(ShadowScene& s) {
    renderer::Renderer& renderer = s.renderer;
    scene::LevelScene& scene = s.scene;
    std::string& error = s.error;
    renderer::FrameBuffer& target = s.target;
    renderer::FrameInput& input = s.input;
    const scene::LevelData& level = s.level;

    lighting::use_scene_lighting(scene);

    // Without the level on the GPU nothing below can draw.
    if (!scene.upload(level, renderer.textures(), error)) {
        std::fprintf(stderr, "scene upload: %s\n", error.c_str());
        CHECK(false);
        return false;
    }

    set_flat_probes(s);
    scene.set_probe_view(3);
    scene.set_directional_light_controls(true, std::nullopt, std::nullopt, {1, 1});
    CHECK(test::shadow_probe_fixture(scene, error));
    CHECK(scene.enable_sun_shadow(true, error));
    CHECK(
        renderer.add(std::make_unique<scene::LayerRenderer>(scene, scene::Layer::Terrain), error)
    );
    CHECK(renderer.init(error));
    CHECK(target.create(kSize, kSize, error));
    // The cascade checks below sample a narrow shadow at fixed screen coordinates.
    input.early_lighting_quality = renderer::EarlyLightingQuality::High;
    s.rt = renderer::RenderTarget{target.id(), kSize, kSize};

    return true;
}

// Checks that the modern shadows skip the stencil shadows of the retail proxy capsules.
void test_stencil_is_skipped(ShadowScene& s) {
    renderer::Renderer& renderer = s.renderer;
    const renderer::RenderTarget& rt = s.rt;

    // Modern shadows must skip stencil generation/compositing, even if the
    // game still submits valid retail proxy capsules.
    renderer::ShadowCapsule capsule{{0, 0, 2}, {0, 0, 3}, .5f, .5f, 4, 4};

    CHECK(!renderer::shadow_volumes(std::span(&capsule, 1), {1, 0, -4}).empty());
    renderer::FrameInput stencil_input;

    stencil_input.shadow_capsules = std::span(&capsule, 1);
    stencil_input.shadow_extrusion = {1, 0, -4};
    renderer::RenderState state{renderer.textures(), rt, {}};
    renderer::ShadowRenderer stencil;

    stencil_input.sun_pixel_shadow = true;
    stencil.render(stencil_input, state);
    stencil_input.sun_pixel_shadow = false;
    stencil_input.hero_pixel_shadow = true;
    stencil.render(stencil_input, state);
    CHECK(state.stats.draw_calls == 0);
}

// Turns the opaque shadow shader's reference on when `off`.
void set_solid_reference(bool off) {
    stats::probe("OPENRAC_SHADOW_SOLID_OFF", "Opaque shadow shader reference");

    // Find the probe by its variable and set it.
    for (auto* probe : stats::probes()) {
        // Only the solid shadow's probe is switched.
        if (std::strcmp(probe->variable, "OPENRAC_SHADOW_SOLID_OFF") == 0) {
            probe->on = off;
            return;
        }
    }

    CHECK(false);
}

// Turns the receiver culling's reference on when `off`.
void set_receiver_reference(bool off) {
    // Find the probe by its variable and set it.
    for (auto* probe : stats::probes()) {
        // Only the receiver culling's probe is switched.
        if (std::strcmp(probe->variable, "OPENRAC_SUN_RECEIVER_CULL_OFF") == 0) {
            probe->on = off;
            return;
        }
    }

    CHECK(false);
}

// Turns the instance culling's reference on when `off`.
void set_culling_reference(bool off) {
    // Find the probe by its variable and set it.
    for (auto* probe : stats::probes()) {
        // Only the instance culling's probe is switched.
        if (std::strcmp(probe->variable, "OPENRAC_SUN_INSTANCE_CULL_OFF") == 0) {
            probe->on = off;
            return;
        }
    }

    CHECK(false);
}

// Checks that the main light is fully blocked with the camera `height` above the plane,
// the same with each culling and shader reference, and that the fill has no cascades.
void check_cascade_occlusion(ShadowScene& s, float height) {
    renderer::Renderer& renderer = s.renderer;
    const scene::LevelScene& scene = s.scene;
    const renderer::FrameBuffer& target = s.target;
    renderer::FrameInput& input = s.input;
    const renderer::RenderTarget& rt = s.rt;

    input.camera = camera(height);
    input.sun_pixel_shadow = false;
    renderer.render(input, rt);
    const auto lit = target.read_rgba();

    input.sun_pixel_shadow = true;
    renderer.render(input, rt);
    const auto shadow = target.read_rgba();

    // Receiver-footprint culling must preserve the square-map result.
    set_receiver_reference(true);
    renderer.render(input, rt);
    CHECK(target.read_rgba() == shadow);
    set_receiver_reference(false);
    renderer.render(input, rt);
    std::uint64_t solid_draws = 0;

    // Add up the solid draws of every cascade.
    for (const auto& counts : scene.sun_culling()) {
        solid_draws += counts.solid_draws;
    }

    CHECK(solid_draws > 0);
    set_solid_reference(true);
    renderer.render(input, rt);
    CHECK(target.read_rgba() == shadow);

    // With the solid shader's reference on, no cascade draws a solid caster.
    for (const auto& counts : scene.sun_culling()) {
        CHECK(counts.solid_draws == 0);
    }

    set_solid_reference(false);
    const int x = static_cast<int>(kMiddle + 8 / height * kMiddle);
    const auto at = (static_cast<std::size_t>(kMiddle) * kSize + x) * 4;
    const float main = linear(shadow[at]) / linear(lit[at]);

    CHECK(main < .01f);
    CHECK(shadow[at + 1] == lit[at + 1]);
}

// Checks full occlusion in each cascade.
void test_cascade_occlusion(ShadowScene& s) {
    set_solid_reference(false);
    // The main light is fully blocked in each cascade. The fill has no cascades.
    const auto cascade_ends =
        scene::sun_cascades(camera(12), {1, 0, -1}, {-300, -300, 0}, {300, 300, 8}).ends;

    // The first near interval is too small for the 8-unit-high fixture caster,
    // so test it near its far end, and sample the remaining interval midpoints.
    for (const float height :
         {cascade_ends[0] - .5f,
          (cascade_ends[0] + cascade_ends[1]) * .5f,
          (cascade_ends[1] + cascade_ends[2]) * .5f,
          (cascade_ends[2] + cascade_ends[3]) * .5f}) {
        check_cascade_occlusion(s, height);
    }
}

// Checks that sharing the four cascade slots between the lights and going back keeps the
// pictures.
void test_shared_slots(ShadowScene& s) {
    renderer::Renderer& renderer = s.renderer;
    const renderer::FrameBuffer& target = s.target;
    renderer::FrameInput& input = s.input;
    const renderer::RenderTarget& rt = s.rt;

    // Share all four slots, then restore the all-main allocation on the same scene.
    input.camera = camera(12);
    const auto shared_at = (kMiddle * kSize + kSize * 106 / 128) * 4;

    renderer.render(input, rt);
    const auto main_only = target.read_rgba();

    input.shadow_cascades = {1, 3};
    renderer.render(input, rt);
    const auto shared = target.read_rgba();

    CHECK(std::abs(linear(shared[shared_at]) - linear(main_only[shared_at])) < .01f);
    const float fill = linear(shared[shared_at + 1]) / linear(main_only[shared_at + 1]);

    CHECK(fill < .01f);
    input.shadow_cascades = {};
    renderer.render(input, rt);
    CHECK(target.read_rgba() == main_only);
}

// Checks that the shadow with the camera `height` above the plane is fully shadowed.
void check_split_side(ShadowScene& s, float height) {
    renderer::Renderer& renderer = s.renderer;
    const renderer::FrameBuffer& target = s.target;
    renderer::FrameInput& input = s.input;
    const renderer::RenderTarget& rt = s.rt;

    input.camera = camera(height);
    renderer.render(input, rt);
    const auto rgba = target.read_rgba();
    const int x = static_cast<int>(kMiddle + 8 / height * kMiddle);
    const auto at = (static_cast<std::size_t>(kMiddle) * kSize + x) * 4;

    CHECK(linear(rgba[at]) < .01f);
}

// Checks that the cascades blend without a seam at each split, and that the last one fades out.
void test_split_blends(ShadowScene& s) {
    renderer::Renderer& renderer = s.renderer;
    const renderer::FrameBuffer& target = s.target;
    renderer::FrameInput& input = s.input;
    const renderer::RenderTarget& rt = s.rt;

    // Blending at each split cannot introduce a dark/light seam on a fully
    // shadowed receiver. The final cascade fades smoothly toward unshadowed.
    const auto splits =
        scene::sun_cascades(camera(12), {1, 0, -1}, {-300, -300, 0}, {300, 300, 8}).ends;

    // Each of the first three splits, from either side of it.
    for (unsigned cascade = 0; cascade < 3; ++cascade) {
        // A hundredth before the split, then a hundredth after it.
        for (const float delta : {-.01f, .01f}) {
            check_split_side(s, splits[cascade] + delta);
        }
    }

    float previous = 0;

    // Heights past the last cascade's end: the shadow fades, never darkening on the way.
    for (const float height : {240.f, 248.f, 255.f, 260.f}) {
        input.camera = camera(height);
        renderer.render(input, rt);
        const int x = static_cast<int>(kMiddle + 8 / height * kMiddle);

        const float value =
            linear(target.read_rgba()[(static_cast<std::size_t>(kMiddle) * kSize + x) * 4]);

        CHECK(value >= previous - .01f);
        previous = value;
    }

    CHECK(previous > .4f);  // fully lit beyond the shadow distance
}

// Checks the probe views with the shadow maps on, and that an off-camera caster shadows the
// origin.
void test_probe_views_and_offscreen(ShadowScene& s) {
    renderer::Renderer& renderer = s.renderer;
    scene::LevelScene& scene = s.scene;
    const renderer::FrameBuffer& target = s.target;
    renderer::FrameInput& input = s.input;
    const renderer::RenderTarget& rt = s.rt;
    scene::Instance& caster = s.caster;

    // Combined mode preserves the independent baked indirect contribution.
    scene.set_probe_view(1);
    scene.set_probe_lighting(true, 1.0f);
    input.camera = camera(12);
    renderer.render(input, rt);
    CHECK(
        std::abs(
            linear(target.read_rgba()
                       [(static_cast<std::size_t>(kMiddle) * kSize + kSize * 106 / 128) * 4])
            - .2f
        )
        < .015f
    );
    // Indirect-only diagnostics remain unchanged when maps are enabled.
    input.camera = camera(12);
    scene.set_probe_view(2);
    input.sun_pixel_shadow = false;
    renderer.render(input, rt);
    const auto gi = target.read_rgba();

    input.sun_pixel_shadow = true;
    renderer.render(input, rt);
    CHECK(gi == target.read_rgba());
    scene.set_probe_view(3);
    // An off-camera caster above/behind the camera still shadows the origin.
    caster.matrix = renderer::translation({-30, 0, 22});
    scene.set_instances(scene::Layer::Ties, {caster});
    renderer.render(input, rt);
    const auto offscreen = target.read_rgba();

    CHECK(linear(offscreen[(static_cast<std::size_t>(kMiddle) * kSize + kMiddle) * 4]) < .06f);
}

// Checks that culling the casters by the receivers' footprints removes work but no pixel.
void test_receiver_culling(ShadowScene& s) {
    renderer::Renderer& renderer = s.renderer;
    scene::LevelScene& scene = s.scene;
    const renderer::FrameBuffer& target = s.target;
    const renderer::FrameInput& input = s.input;
    const renderer::RenderTarget& rt = s.rt;
    const scene::Instance& caster = s.caster;

    // These copies include space inside the square maps but outside the
    // receiver footprints. Prove actual work is removed without changing
    // either CPU-reference or GPU-driven shadow pixels.
    std::vector<scene::Instance> field{caster};

    // A grid of copies of the caster across the square maps.
    for (int x = -120; x <= 120; x += 30) {
        // One column of the grid.
        for (int y = -120; y <= 120; y += 30) {
            auto copy = caster;

            copy.matrix = renderer::translation({float(x), float(y), 22});
            field.push_back(copy);
        }
    }

    scene.set_instances(scene::Layer::Ties, field);
    set_receiver_reference(true);
    renderer.render(input, rt);
    const auto square = target.read_rgba();
    const auto square_triangles = renderer.last_stats().triangles;

    set_receiver_reference(false);
    renderer.render(input, rt);
    CHECK(target.read_rgba() == square);
    CHECK(renderer.last_stats().triangles < square_triangles);
    test::gpu_draw_reference(false);
    renderer.render(input, rt);
    CHECK(target.read_rgba() == square);
    test::gpu_draw_reference(true);
}

// Returns `caster` and twenty copies of it far from the camera.
std::vector<scene::Instance> spread_copies(const scene::Instance& caster) {
    std::vector<scene::Instance> spread{caster};

    // Twenty copies far from the camera, mirrored or shrunk in turn.
    for (int i = 0; i < 20; ++i) {
        auto distant = caster;

        distant.matrix = renderer::multiply(
            renderer::translation({float(2000 + i * 20), float(i * 50), 0}),
            renderer::scale(i % 2 ? -2.f : .5f)
        );
        spread.push_back(distant);
    }

    return spread;
}

// Checks that culling the instances per cascade keeps the shadow and colour pictures, and that
// moved copies are culled by their new place.
void test_instance_culling(ShadowScene& s) {
    renderer::Renderer& renderer = s.renderer;
    scene::LevelScene& scene = s.scene;
    std::string& error = s.error;
    const renderer::FrameBuffer& target = s.target;
    const renderer::FrameInput& input = s.input;
    const renderer::RenderTarget& rt = s.rt;
    const scene::Instance& caster = s.caster;

    // One class spread across the level: retain the upstream off-camera
    // caster, reject distant copies, compact survivors per cascade, and keep
    // the resulting shadow image identical to the aggregate-group reference.
    std::vector<scene::Instance> spread = spread_copies(caster);

    scene.set_instances(scene::Layer::Ties, spread);
    set_culling_reference(true);
    renderer.render(input, rt);
    const auto group_reference = target.read_rgba();
    const auto reference_triangles = renderer.last_stats().triangles;

    set_culling_reference(false);
    renderer.render(input, rt);
    CHECK(target.read_rgba() == group_reference);
    CHECK(renderer.last_stats().triangles < reference_triangles);

    // Each cascade rejects the distant copies and submits the rest in compacted groups.
    for (const auto& counts : scene.sun_culling()) {
        CHECK(counts.rejected >= 20);
        CHECK(counts.compacted_groups >= 1);
        CHECK(counts.submitted >= 1);
        CHECK(counts.candidates == counts.rejected + counts.submitted);
    }

    // The colour instance buffer is independent of shadow compaction. Draw
    // the same class normally and compare both culling paths again.
    auto* ties_colour =
        renderer.add(std::make_unique<scene::LayerRenderer>(scene, scene::Layer::Ties), error);
    CHECK(ties_colour);
    set_culling_reference(true);
    renderer.render(input, rt);
    const auto colour_reference = target.read_rgba();

    set_culling_reference(false);
    renderer.render(input, rt);
    CHECK(target.read_rgba() == colour_reference);
    ties_colour->enabled = false;

    // Rigid live transforms are refreshed rather than reusing stale bounds.
    for (auto& instance : spread) {
        instance.matrix = renderer::translation({10000, 10000, 0});
    }

    scene.set_instances(scene::Layer::Ties, spread);
    renderer.render(input, rt);

    // With every copy moved far away, no cascade has a group left to draw.
    for (const auto& counts : scene.sun_culling()) {
        CHECK(counts.compacted_groups == 0);
    }
}

// Checks that the world sphere of the posed caster `animated` bounds it: its shadow is kept,
// distant copies are culled, and a moved sphere is followed on the next upload.
void test_world_sphere_culling(ShadowScene& s, scene::Instance animated) {
    renderer::Renderer& renderer = s.renderer;
    scene::LevelScene& scene = s.scene;
    const renderer::FrameBuffer& target = s.target;
    const renderer::FrameInput& input = s.input;
    const renderer::RenderTarget& rt = s.rt;
    const scene::Instance& caster = s.caster;

    // A world sphere contains the animated pose even though the model origin
    // is far away. Independent light-frustum culling retains its off-camera
    // shadow, rejects distant animated copies and refreshes on the next upload.
    animated.world_sphere = {-30, 0, 22, 8};
    auto remote = animated;

    remote.matrix = renderer::translation({20000, 20000, 0});
    remote.world_sphere = {9970, 10000, 22, 8};
    scene.set_instances(scene::Layer::Mobys, {animated, remote});
    set_culling_reference(true);
    renderer.render(input, rt);
    const auto sphere_reference = target.read_rgba();
    const auto sphere_triangles = renderer.last_stats().triangles;

    set_culling_reference(false);
    renderer.render(input, rt);
    CHECK(target.read_rgba() == sphere_reference);
    CHECK(renderer.last_stats().triangles < sphere_triangles);
    CHECK(
        linear(sphere_reference[(static_cast<std::size_t>(kMiddle) * kSize + kMiddle) * 4]) < .06f
    );

    // The world sphere bounds the posed caster, so each cascade culls by it.
    for (const auto& counts : scene.sun_culling()) {
        CHECK(counts.rejected >= 1);
        CHECK(counts.unbounded == 0);
    }

    scene.set_instances(scene::Layer::Mobys, {remote});
    renderer.render(input, rt);
    CHECK(
        linear(target.read_rgba()[(static_cast<std::size_t>(kMiddle) * kSize + kMiddle) * 4]) > .3f
    );
    scene.set_instances(scene::Layer::Mobys, {});
    scene.set_instances(scene::Layer::Ties, {caster});
}

// Checks that a skinned caster shadows by its pose, and is culled by its world sphere.
void test_posed_casters(ShadowScene& s) {
    renderer::Renderer& renderer = s.renderer;
    scene::LevelScene& scene = s.scene;
    const renderer::FrameBuffer& target = s.target;
    const renderer::FrameInput& input = s.input;
    const renderer::RenderTarget& rt = s.rt;
    const scene::Instance& caster = s.caster;

    // A skinned caster can be outside by its instance transform while its
    // current joint pose puts it over the receiver. Never use a bind-pose box.
    auto animated = caster;

    animated.matrix = renderer::translation({10000, 10000, 0});
    animated.palette = 0;
    scene.set_palette({renderer::translation({-10030, -10000, 22})});
    scene.set_instances(scene::Layer::Mobys, {animated});
    set_culling_reference(true);
    renderer.render(input, rt);
    const auto posed_reference = target.read_rgba();

    set_culling_reference(false);
    renderer.render(input, rt);
    CHECK(target.read_rgba() == posed_reference);
    CHECK(
        linear(posed_reference[(static_cast<std::size_t>(kMiddle) * kSize + kMiddle) * 4]) < .06f
    );

    // The posed caster has no bounds to cull by, so every cascade counts it unbounded.
    for (const auto& counts : scene.sun_culling()) {
        CHECK(counts.unbounded >= 1);
    }

    test_world_sphere_culling(s, animated);
}

// Checks that the modern route can be turned off, that alpha-tested casters cast by their
// texels, and the route without a probe asset.
void test_alpha_tested_depth(ShadowScene& s) {
    renderer::Renderer& renderer = s.renderer;
    scene::LevelScene& scene = s.scene;
    std::string& error = s.error;
    const renderer::FrameBuffer& target = s.target;
    renderer::FrameInput& input = s.input;
    const renderer::RenderTarget& rt = s.rt;
    scene::LevelData& level = s.level;

    // Disabling the modern route restores the unshadowed result.
    input.sun_pixel_shadow = false;
    renderer.render(input, rt);
    CHECK(
        linear(target.read_rgba()[(static_cast<std::size_t>(kMiddle) * kSize + kMiddle) * 4]) > .3f
    );
    // Alpha-tested depth casting and the route without a probe asset.
    scene.release();
    scene::Material transparent;

    transparent.colour[3] = 0;
    transparent.cutout = true;
    level.materials.push_back(transparent);
    level.models[1].primitives[0].material = 1;
    CHECK(scene.upload(level, renderer.textures(), error));
    CHECK(test::shadow_probe_fixture(scene, error));
    CHECK(scene.enable_sun_shadow(true, error));
    input.sun_pixel_shadow = true;
    renderer.render(input, rt);
    const auto clear = target.read_rgba();

    CHECK(clear[(static_cast<std::size_t>(kMiddle) * kSize + kSize * 106 / 128) * 4] > 240);
    scene.release();
    level.models[1].primitives[0].material = 0;
    CHECK(scene.upload(level, renderer.textures(), error));
    CHECK(test::shadow_probe_fixture(scene, error));
    CHECK(scene.enable_sun_shadow(true, error));
    renderer.render(input, rt);
    // Full shadow takes 55% of the red sun's part of the white floor (probes.glsl
    // sun_shadow_keep), not all the light: 0.67, linear 0.406.
    CHECK(
        std::abs(
            linear(target.read_rgba()
                       [(static_cast<std::size_t>(kMiddle) * kSize + kSize * 106 / 128) * 4])
            - .406f
        )
        < .01f
    );
}

// Returns the vertex alpha of the block in alpha hole mode `mode`.
float vertex_alpha(unsigned mode) {
    // Mode 0 is a quarter, mode 3 a half; the others are opaque.
    if (mode == 0) {
        return 0.25f;
    }

    // Mode 3: half.
    if (mode == 3) {
        return 0.5f;
    }

    return 1.0f;
}

// Returns the instance tint alpha of the block in alpha hole mode `mode`.
float tint_alpha(unsigned mode) {
    // Mode 1 is a quarter, mode 5 a half; the others are opaque.
    if (mode == 1) {
        return 0.25f;
    }

    // Mode 5: half.
    if (mode == 5) {
        return 0.5f;
    }

    return 1.0f;
}

// Gives the block of `s` the vertex alpha, tint and texture of alpha hole mode `mode`.
void set_alpha_mode(ShadowScene& s, unsigned mode) {
    scene::LevelScene& scene = s.scene;
    scene::LevelData& level = s.level;

    scene.release();
    level.materials[0].cutout = false;
    level.materials[0].image = -1;
    level.models[1].primitives[0].material = 0;

    // The block's four vertices take this mode's vertex alpha.
    for (unsigned i = 4; i < 8; ++i) {
        level.vertices[i].colour[3] = vertex_alpha(mode);
    }

    // Mode 4: only one vertex of the block is see-through.
    if (mode == 4) {
        level.vertices[4].colour[3] = 0.25f;
    }

    // Mode 6: one see-through vertex, and the block split into two primitives.
    if (mode == 6) {
        level.vertices[5].colour[3] = 0.25f;
        level.models[1].primitives = {{6, 3, 0}, {9, 3, 0}};
    }

    auto& placement = level.instances[static_cast<std::size_t>(scene::Layer::Ties)][0];

    placement.tint[3] = tint_alpha(mode);

    // Mode 2: the block takes a texture that is half clear and half opaque.
    if (mode == 2) {
        level.materials[1] = scene::Material{};
        level.materials[1].cutout = true;
        level.materials[1].image = 0;
        level.models[1].primitives[0].material = 1;
        renderer::Rgba8Image image(2, 1);

        image.set_texel(0, 0, 0x00ffffffu);
        image.set_texel(1, 0, 0xffffffffu);
        level.images = {image};
        level.image_paths = {"/textures/shadow-cutout.png"};
        level.vertices[4].uv[0] = level.vertices[7].uv[0] = 0;
        level.vertices[5].uv[0] = level.vertices[6].uv[0] = 1;
    }
}

// Checks that alpha hole mode `mode` takes the alpha-tested path, and that the split block of
// mode 6 still draws its opaque primitive as a solid caster.
void check_alpha_draws(const ShadowScene& s, unsigned mode) {
    const scene::LevelScene& scene = s.scene;

    std::uint64_t alpha_draws = 0;

    // Add up the alpha-tested draws of every cascade.
    for (const auto& counts : scene.sun_culling()) {
        alpha_draws += counts.alpha_draws;
    }

    // Mode 3's half alpha need not take the alpha path; every other mode does.
    if (mode != 3) {
        CHECK(alpha_draws > 0);
    }

    // The split block's opaque primitive still draws as a solid caster.
    if (mode == 6) {
        std::uint64_t solid_draws = 0;

        // Add up the solid draws of every cascade.
        for (const auto& counts : scene.sun_culling()) {
            solid_draws += counts.solid_draws;
        }

        CHECK(solid_draws > 0);
    }
}

// Checks alpha hole mode `mode`: the same coverage with the reference shader, and the draws on
// the alpha-tested path.
void check_alpha_mode(ShadowScene& s, unsigned mode) {
    renderer::Renderer& renderer = s.renderer;
    scene::LevelScene& scene = s.scene;
    std::string& error = s.error;
    const renderer::FrameBuffer& target = s.target;
    const renderer::FrameInput& input = s.input;
    const renderer::RenderTarget& rt = s.rt;
    const scene::LevelData& level = s.level;

    CHECK(scene.upload(level, renderer.textures(), error));
    CHECK(test::shadow_probe_fixture(scene, error));
    CHECK(scene.enable_sun_shadow(true, error));
    set_solid_reference(true);
    renderer.render(input, rt);
    const auto alpha_reference = target.read_rgba();

    set_solid_reference(false);
    renderer.render(input, rt);
    CHECK(target.read_rgba() == alpha_reference);

    // The cutout mode has to shadow part of the floor and leave part lit.
    if (mode == 2) {
        // Keep the receiver opaque: the cutout must produce both
        // shadowed and unshadowed floor, rather than an empty comparison.
        unsigned minimum = 255;
        unsigned maximum = 0;

        // The darkest and brightest red over the whole picture.
        for (std::size_t i = 0; i < alpha_reference.size(); i += 4) {
            minimum = std::min(minimum, static_cast<unsigned>(alpha_reference[i]));
            maximum = std::max(maximum, static_cast<unsigned>(alpha_reference[i]));
        }

        // The shadow takes 55% of the red sun's part (0.6) of the floor: 0.67, 171 of 255.
        CHECK(minimum < 180 && maximum > 240);
    }

    check_alpha_draws(s, mode);

    // On Vulkan, the GPU-driven draws have to match the CPU reference too.
    if (gl::is_vulkan()) {
        test::gpu_draw_reference(false);
        CHECK(test::gpu_draw_active());
        renderer.render(input, rt);
        CHECK(target.read_rgba() == alpha_reference);
        test::gpu_draw_reference(true);
    }
}

// Checks that vertex and instance alpha holes keep the reference shader's coverage.
void test_alpha_holes(ShadowScene& s) {
    // A nominally opaque material can have vertex or instance alpha holes.
    // Both must stay on the reference shader and retain the same coverage.
    for (unsigned mode = 0; mode < 7; ++mode) {
        set_alpha_mode(s, mode);
        check_alpha_mode(s, mode);
    }
}

#if defined(OPENRAC_VULKAN)
// Turns the shadow model-order reference on when `off`.
void set_batch_reference(bool off) {
    stats::probe("OPENRAC_SHADOW_BATCH_OFF", "Shadow model-order reference");

    // Set every copy of the batching probe.
    for (auto* probe : stats::probes()) {
        // Only the batching reference's probe is switched.
        if (std::strcmp(probe->variable, "OPENRAC_SHADOW_BATCH_OFF") == 0) {
            probe->on = off;
        }
    }
}

// Turns the probe `name` on or off.
void set_named_probe(const char* name, bool on) {
    stats::probe(name, "Shadow submission test reference");

    // Set every copy of the probe `name`.
    for (auto* probe : stats::probes()) {
        // Only the probe asked for is switched.
        if (std::strcmp(probe->variable, name) == 0) {
            probe->on = on;
        }
    }
}

// Rebuilds the level of `s` as 24 blocks, each with an opaque and a cutout range, for the
// batching checks.
void build_batching_level(ShadowScene& s) {
    renderer::Renderer& renderer = s.renderer;
    scene::LevelScene& scene = s.scene;
    std::string& error = s.error;
    scene::LevelData& level = s.level;
    const scene::Model& block = s.block;
    const scene::Instance& caster = s.caster;

    scene.release();
    level.models.resize(2);
    level.materials[0] = scene::Material{};
    level.materials[1] = scene::Material{};
    level.materials[1].cutout = true;
    level.materials[1].image = 0;

    // The block is opaque again; the cutout comes from the second material.
    for (unsigned i = 4; i < 8; ++i) {
        level.vertices[i].colour[3] = 1;
    }

    auto& casters = level.instances[static_cast<std::size_t>(scene::Layer::Ties)];

    casters.clear();

    // Alternate opaque/cutout ranges in many distinct model groups. All
    // use the shared geometry and GPU instance page, but model-order
    // submission would switch shader at each range.
    for (unsigned i = 0; i < 24; ++i) {
        const unsigned row = i / 6;
        auto model = block;

        model.primitives = {{6, 3, 0}, {9, 3, 1}};
        auto instance = caster;

        instance.model = static_cast<unsigned>(level.models.size());
        instance.matrix = renderer::translation(
            {static_cast<float>(i % 6) * 4 - 10, static_cast<float>(row) * 4 - 6, 0}
        );
        level.models.push_back(model);
        casters.push_back(instance);
    }

    CHECK(scene.upload(level, renderer.textures(), error));
    CHECK(test::shadow_probe_fixture(scene, error));
    CHECK(scene.enable_sun_shadow(true, error));
}

// Checks that batching the shadow draws and drawing all cascades at once keep the pixels and
// triangles with fewer native calls.
void test_shadow_batching(ShadowScene& s) {
    renderer::Renderer& renderer = s.renderer;
    const scene::LevelScene& scene = s.scene;
    const renderer::FrameBuffer& target = s.target;
    const renderer::FrameInput& input = s.input;
    const renderer::RenderTarget& rt = s.rt;

    test::gpu_draw_reference(false);
    set_batch_reference(true);
    set_named_probe("OPENRAC_SHADOW_ATLAS_OFF", true);
    set_named_probe("OPENRAC_SHADOW_LAYER_REFERENCE", true);
    const auto before_reference = vkgl::gpu_material_counters().native_draws;

    renderer.render(input, rt);
    const auto pixels = target.read_rgba();
    const auto reference_calls = vkgl::gpu_material_counters().native_draws - before_reference;
    const auto triangles = renderer.last_stats().triangles;

    set_batch_reference(false);
    set_named_probe("OPENRAC_SHADOW_LAYER_REFERENCE", false);
    const auto before_batched = vkgl::gpu_material_counters().native_draws;

    renderer.render(input, rt);
    CHECK(target.read_rgba() == pixels);
    const auto batched_calls = vkgl::gpu_material_counters().native_draws - before_batched;

    CHECK(renderer.last_stats().triangles == triangles);
    CHECK(batched_calls < reference_calls / 2);
    set_named_probe("OPENRAC_SHADOW_ATLAS_OFF", false);
    const auto before_atlas = vkgl::gpu_material_counters().native_draws;

    renderer.render(input, rt);
    CHECK(target.read_rgba() == pixels);
    const auto atlas_calls = vkgl::gpu_material_counters().native_draws - before_atlas;

    CHECK(renderer.last_stats().triangles == triangles);

    // The atlas draws all cascades at once only where the device has layered viewports.
    if (vkgl::indexed_viewports_supported(5)) {
        CHECK(scene.shadow_atlas_active());
        CHECK(atlas_calls < batched_calls);
    }

    std::printf(
        "shadow batching: %llu -> %llu native calls, identical pixels and triangles\n",
        static_cast<unsigned long long>(reference_calls),
        static_cast<unsigned long long>(batched_calls)
    );
    std::printf(
        "shadow atlas: %llu native calls, identical pixels and triangles\n",
        static_cast<unsigned long long>(atlas_calls)
    );
}

// Moves the last twelve blocks of `s` to the shrubs and makes the first twelve solid.
void move_casters_to_shrubs(ShadowScene& s) {
    renderer::Renderer& renderer = s.renderer;
    scene::LevelScene& scene = s.scene;
    std::string& error = s.error;
    scene::LevelData& level = s.level;
    auto& casters = level.instances[static_cast<std::size_t>(scene::Layer::Ties)];

    // Share the opaque colour rounds across enabled static layers. Keep
    // both alpha-tested and blended texels, and compare against the old
    // layer order using exactly the same depth prepass and GPU culling.
    renderer.add(std::make_unique<scene::LayerRenderer>(scene, scene::Layer::Shrubs), error);
    auto& shrubs = level.instances[static_cast<std::size_t>(scene::Layer::Shrubs)];

    shrubs.assign(casters.begin() + 12, casters.end());
    casters.resize(12);

    // The first layer is entirely solid, so its opaque work can join
    // the next layer before that layer's translucent boundary.
    for (const auto& instance : casters) {
        level.models[instance.model].primitives[1].material = 0;
    }

    CHECK(scene.upload(level, renderer.textures(), error));
    CHECK(test::shadow_probe_fixture(scene, error));
    CHECK(scene.enable_sun_shadow(true, error));
}

// Checks that sharing the opaque colour rounds across the static layers, and specialising their
// shaders, keep the pixels and triangles.
void test_opaque_colour_batching(ShadowScene& s) {
    renderer::Renderer& renderer = s.renderer;
    const scene::LevelScene& scene = s.scene;
    const renderer::FrameBuffer& target = s.target;
    renderer::FrameInput& input = s.input;
    const renderer::RenderTarget& rt = s.rt;

    input.after_world_depth = [](renderer::WorldDepth world_depth) {
        const auto depth = world_depth.texture;
        CHECK(depth != 0);
    };
    CHECK(scene.batches_opaque_colour());
    stats::set_enabled(stats::Client::Overlay, true);
    stats::begin_frame(stats::FrameKind::Tick, 0);
    set_named_probe("OPENRAC_OPAQUE_COLOUR_BATCH_OFF", true);
    const auto colour_reference_before = vkgl::gpu_material_counters().native_draws;

    renderer.render(input, rt);
    const auto colour_pixels = target.read_rgba();

    const auto colour_reference_calls =
        vkgl::gpu_material_counters().native_draws - colour_reference_before;
    const auto colour_triangles = renderer.last_stats().triangles;

    vkgl::present();
    stats::begin_frame(stats::FrameKind::Tick, 1);
    set_named_probe("OPENRAC_OPAQUE_COLOUR_BATCH_OFF", false);
    const auto colour_batch_before = vkgl::gpu_material_counters().native_draws;

    renderer.render(input, rt);
    CHECK(target.read_rgba() == colour_pixels);
    CHECK(renderer.last_stats().triangles == colour_triangles);
    const auto colour_batch_calls =
        vkgl::gpu_material_counters().native_draws - colour_batch_before;
    vkgl::present();
    stats::begin_frame(stats::FrameKind::Tick, 2);
    stats::set_enabled(stats::Client::Overlay, false);
    CHECK(colour_batch_calls <= colour_reference_calls);
    // Specialisation may add program boundaries; compare against the
    // combined shader independently of the per-layer reference above.
    set_named_probe("OPENRAC_OPAQUE_SPECIALISE_OFF", true);
    const auto combined_before = vkgl::gpu_material_counters().native_draws;

    renderer.render(input, rt);
    CHECK(target.read_rgba() == colour_pixels);
    CHECK(renderer.last_stats().triangles == colour_triangles);
    const auto combined_calls = vkgl::gpu_material_counters().native_draws - combined_before;

    vkgl::present();
    set_named_probe("OPENRAC_OPAQUE_SPECIALISE_OFF", false);
    std::printf(
        "opaque shaders: %llu combined, %llu specialised native calls; identical pixels\n",
        static_cast<unsigned long long>(combined_calls),
        static_cast<unsigned long long>(colour_batch_calls)
    );
    std::printf(
        "opaque colour: %llu -> %llu native calls, identical pixels and triangles\n",
        static_cast<unsigned long long>(colour_reference_calls),
        static_cast<unsigned long long>(colour_batch_calls)
    );
}

// Draws frame `frame` of `s` with the overlay's statistics and presents it; returns its pixels.
std::vector<std::uint8_t> cached_frame(ShadowScene& s, std::uint64_t frame) {
    renderer::Renderer& renderer = s.renderer;
    const renderer::FrameBuffer& target = s.target;
    const renderer::FrameInput& input = s.input;
    const renderer::RenderTarget& rt = s.rt;

    stats::begin_frame(stats::FrameKind::Tick, frame);
    renderer.render(input, rt);
    const auto pixels = target.read_rgba();

    vkgl::present();
    stats::begin_frame(stats::FrameKind::Tick, frame + 1);

    return pixels;
}

// Returns the static shadow cache's rerender count of the last frame, -1 when it has none.
double static_rerenders() {
    const auto* frame = stats::history(0);

    CHECK(frame != nullptr);

    // A frame missing from the history is a failure, reported below.
    if (frame) {
        // Find the rerender count among the frame's gauges.
        for (const auto& [name, value] : frame->gauges) {
            // Only the static cache's rerender count is wanted.
            if (name == "shadow_static_rerenders") {
                return value;
            }
        }
    }

    CHECK(false);

    return -1.0;
}

// Checks that the static shadow cache keeps its depth over empty animated scenery and rerenders
// every cascade when casters are removed.
void test_static_cache(ShadowScene& s) {
    renderer::Renderer& renderer = s.renderer;
    scene::LevelScene& scene = s.scene;
    std::string& error = s.error;

    // Empty animated scenery is submitted by both depth and colour passes.
    // It must not evict static depth; removing casters still must.
    renderer.add(std::make_unique<scene::LayerRenderer>(scene, scene::Layer::Animated), error);
    renderer::render_opt::set(renderer::render_opt::Opt::ShadowStaticCache, true);
    stats::set_enabled(stats::Client::Overlay, true);
    const auto cached_pixels = cached_frame(s, 10);

    CHECK(cached_frame(s, 12) == cached_pixels);
    CHECK(static_rerenders() == 0);
    scene.set_instances(scene::Layer::Ties, {});
    const auto removed_pixels = cached_frame(s, 14);

    CHECK(static_rerenders() == scene::kSunCascades);
    CHECK(cached_frame(s, 16) == removed_pixels);
    CHECK(static_rerenders() == 0);
    renderer::render_opt::set(renderer::render_opt::Opt::ShadowStaticCache, false);
    CHECK(cached_frame(s, 18) == removed_pixels);
    stats::set_enabled(stats::Client::Overlay, false);
    test::gpu_draw_reference(true);
}
#endif

// Checks the sun shadow on the GPU: a block above a lit plane, drawn through the real renderer.
void test_gpu() {
    ShadowScene s;

    add_plane_and_block(s);
    hide_caster_in_pvs(s);

    // Nothing below can draw without the level on the GPU.
    if (!upload_scene(s)) {
        return;
    }

    test_stencil_is_skipped(s);
    test_cascade_occlusion(s);
    test_shared_slots(s);
    test_split_blends(s);
    test_probe_views_and_offscreen(s);

    // Only Vulkan culls casters by the receivers' footprints.
    if (gl::is_vulkan()) {
        test_receiver_culling(s);
    }

    test_instance_culling(s);
    test_posed_casters(s);
    test_alpha_tested_depth(s);
    test_alpha_holes(s);

    // The batching, atlas and static cache checks below need the Vulkan backend.
    if (gl::is_vulkan()) {
#if defined(OPENRAC_VULKAN)
        build_batching_level(s);
        test_shadow_batching(s);
        move_casters_to_shrubs(s);
        test_opaque_colour_batching(s);
        test_static_cache(s);
#endif
    }

    CHECK(glGetError() == GL_NO_ERROR);
    s.renderer.clear_renderers();
    s.scene.release();
    s.target.release();
}

// Returns the static shadow cache's key of cascade `i` of `cascades` at static generation 1.
scene::StaticShadowKey static_key(const scene::SunCascades& cascades, unsigned i) {
    scene::StaticShadowKey key;

    key.valid = true;
    key.matrix = cascades.matrices[i];
    key.planes = cascades.casters[i].planes;
    key.plane_count = cascades.casters[i].plane_count;
    key.generation = 1;

    return key;
}

// Tests the static shadow cache's keys (R-18): the same camera and sun give the same key, and a
// change of the sun, of the static layers, of the hero's casters or of a matrix's last bit misses.
void test_static_shadow_keys() {
    const auto c = camera(12);
    const auto a = scene::sun_cascades(c, {1, 0, -1}, {-100, -100, -10}, {100, 100, 200});
    const auto b = scene::sun_cascades(c, {1, 0, -1}, {-100, -100, -10}, {100, 100, 200});
    const auto sun = scene::sun_cascades(c, {1, 0.01f, -1}, {-100, -100, -10}, {100, 100, 200});

    // Each cascade against itself and against the changes.
    for (unsigned i = 0; i < scene::kSunCascades; ++i) {
        const auto key = static_key(a, i);

        CHECK(scene::same_static_key(key, static_key(b, i)));
        CHECK(!scene::same_static_key(key, static_key(sun, i)));
        CHECK(!scene::same_static_key(key, scene::StaticShadowKey{}));
        auto level = key;

        ++level.generation;
        CHECK(!scene::same_static_key(key, level));
        auto hero = key;

        hero.separate_hero = true;
        CHECK(!scene::same_static_key(key, hero));
        auto nudged = key;

        nudged.matrix[12] = std::nextafter(nudged.matrix[12], 1e30f);
        CHECK(!scene::same_static_key(key, nudged));
    }
}

// Tests that a camera moved far less than a texel keeps some cascades' snapped matrices but no
// cascade's caster volume, which follows the camera: why a moving camera misses the static cache.
void test_static_shadow_keys_follow_the_camera() {
    const auto still = camera(12);
    auto moved = camera(12);
    constexpr float kStep = 1e-4f;  // far under a texel of the nearest cascade

    moved.position[0] += kStep;
    moved.view = renderer::look_along(moved.position, {0, 0, -1}, {0, 1, 0});
    const auto a = scene::sun_cascades(still, {1, 0, -1}, {-100, -100, -10}, {100, 100, 200});
    const auto b = scene::sun_cascades(moved, {1, 0, -1}, {-100, -100, -10}, {100, 100, 200});
    unsigned same_matrix = 0;
    unsigned same_key = 0;

    // Each cascade of the two frames.
    for (unsigned i = 0; i < scene::kSunCascades; ++i) {
        same_matrix += a.matrices[i] == b.matrices[i] ? 1u : 0u;
        same_key += scene::same_static_key(static_key(a, i), static_key(b, i)) ? 1u : 0u;
    }

    std::printf(
        "static shadow keys: %u of 4 matrices and %u of 4 keys kept after a %.4f step\n",
        same_matrix,
        same_key,
        static_cast<double>(kStep)
    );
    CHECK(same_matrix > 0);
    CHECK(same_key == 0);
}

// A tiny displacement keeps an explicitly padded near hull when the projection is identical.
// Reusing a different projection, or a receiver outside the padded footprint, is forbidden.
void test_near_cascade_fit() {
    const auto original = camera(12);
    auto moved = original;
    moved.position[0] += 1e-4f;
    moved.view = renderer::look_along(moved.position, {0, 0, -1}, {0, 1, 0});
    const auto drawn =
        scene::sun_cascades(original, {1, 0, -1}, {-100, -100, -10}, {100, 100, 200});
    const auto next = scene::sun_cascades(moved, {1, 0, -1}, {-100, -100, -10}, {100, 100, 200});
    auto padded = drawn.casters[0];
    CHECK(padded.plane_count > 0);
    for (unsigned i = 0; i < padded.plane_count; ++i) {
        padded.planes[i][3] += padded.margin * .5f;
    }
    const auto matrix = drawn.matrices[0];
    CHECK(scene::near_receivers_inside(next.corners[0], padded, matrix, matrix));
    auto shifted = matrix;
    shifted[12] += .01f;
    CHECK(!scene::near_receivers_inside(next.corners[0], padded, matrix, shifted));
    auto outside = next.corners[0];
    outside[0][0] += 1000.f;
    CHECK(!scene::near_receivers_inside(outside, padded, matrix, matrix));
    CHECK(!scene::near_receivers_inside(next.corners[0], {}, matrix, matrix));
}

// The temporal shadow view is invariant across jitter phases and includes the actual receivers.
void test_temporal_shadow_fit() {
    const auto base = camera(12);
    const auto fit = [](const renderer::Camera& c) {
        return scene::sun_cascades(c, {1, 0, -1}, {-100, -100, -10}, {100, 100, 200});
    };
    for (const auto size : {std::array{1080, 810}, std::array{320, 180}}) {
        auto temporal = base;
        temporal.unjittered_projection = base.projection;
        temporal.temporal_jitter_margin = {1.f / float(size[0]), 1.f / float(size[1])};
        const auto stable = fit(temporal);
        for (const float x : {-1.f, 1.f}) {
            for (const float y : {-1.f, 1.f}) {
                auto phase = renderer::identity();
                phase[12] = x * temporal.temporal_jitter_margin[0];
                phase[13] = y * temporal.temporal_jitter_margin[1];
                temporal.projection = renderer::multiply(phase, base.projection);
                const auto next = fit(temporal);
                auto raster = temporal;
                raster.unjittered_projection.reset();
                const auto jittered = fit(raster);
                CHECK(next.matrices == stable.matrices);
                for (unsigned cascade = 0; cascade < scene::kSunCascades; ++cascade) {
                    CHECK(
                        scene::same_static_key(
                            static_key(next, cascade), static_key(stable, cascade)
                        )
                    );
                    const auto& volume = stable.casters[cascade];
                    for (const auto& corner : jittered.corners[cascade]) {
                        const auto ndc =
                            renderer::transform_point(stable.matrices[cascade], corner);
                        CHECK(std::abs(ndc[0]) <= 1.f && std::abs(ndc[1]) <= 1.f);
                        for (unsigned i = 0; i < volume.plane_count; ++i) {
                            const auto& plane = volume.planes[i];
                            const float distance = plane[0] * corner[0] + plane[1] * corner[1]
                                                   + plane[2] * corner[2] + plane[3];
                            CHECK(distance >= volume.margin - .001f);
                        }
                    }
                }
            }
        }
    }
}

// A far cascade drawn with slack still covers the next frame's receivers after a small step of
// the camera (shadow-far-alternate), but not after a large one.
void test_far_cascades_fit_a_small_step() {
    const auto step = [&](float distance) {
        auto moved = camera(12);
        moved.position[0] += distance;
        moved.view = renderer::look_along(moved.position, {0, 0, -1}, {0, 1, 0});
        return scene::sun_cascades(
            moved,
            {1, 0, -1},
            {-100, -100, -10},
            {100, 100, 200},
            256,
            renderer::ShadowQuality::High,
            scene::kFarCascadeSlack
        );
    };
    const auto drawn = step(0);
    const auto near = step(0.05f);
    const auto far = step(40);

    // Each cascade the alternation may keep.
    for (unsigned i = 1; i < scene::kSunCascades; ++i) {
        CHECK(scene::receivers_inside(near.corners[i], drawn.casters[i], drawn.matrices[i]));
        CHECK(!scene::receivers_inside(far.corners[i], drawn.casters[i], drawn.matrices[i]));
        CHECK(!scene::receivers_inside(near.corners[i], {}, drawn.matrices[i]));
    }
}

// Runs the GPU checks in a new context: the filter kernels unless `reference_only`, the scene
// checks, and on Vulkan the reuse of native programs (none when `fresh_programs`); returns the
// test's result, or kSkip without a context.
int run_gpu_tests(bool fresh_programs, bool reference_only) {
    test::GlContext context;
    std::string why;

    // Without a context the GPU checks are skipped, not failed.
    if (!context.open(why)) {
        std::printf("SKIP: %s\n", why.c_str());
        return test::kSkip;
    }

    // Identical immutable objects may survive fresh scene links; uniforms still start empty.
#if defined(OPENRAC_VULKAN)
    // Only Vulkan keeps native programs to reuse.
    if (gl::is_vulkan()) {
        vkgl::test_reuse_programs(!fresh_programs);
    }
#endif
    // Raw kernels compare both filters directly and do not read the production override.
    test::RenderTestTiming timing("sun shadows");

    // The raw filter kernels have no reference mode, so a reference run leaves them out.
    if (!reference_only) {
        test_filter_gpu();
        test_far_cascade_self_shadow_gpu();
        test_unique_filter_gpu();
    }

    timing.lap("filter comparisons");
    test_gpu();
    timing.lap("scene comparisons");
#if defined(OPENRAC_VULKAN)
    // OpenGL has no native Vulkan object pool to validate.
    if (!gl::is_vulkan()) {
        return test::result();
    }

    const auto reused = vkgl::submission_counters().test_program_reuses;

    CHECK(fresh_programs ? reused == 0 : reused > 0);
    CHECK(vkgl::submission_counters().validation_errors == 0);
    vkgl::test_reuse_programs(false);
#endif

    return test::result();
}

}  // namespace

// Keeps every geometry/filter/scene check; fresh native objects remain selectable for comparisons.
int main(int argc, char** argv) {
    const bool fresh_programs = argc == 3 && std::string_view(argv[2]) == "--fresh-programs";
    const bool reference_only = argc > 1 && std::string_view(argv[1]) == "--gpu-reference";

    // Any argument has to be one of the usage's; a wrong one is a mistake, not a skip.
    if (argc > 1
        && ((!reference_only && std::string_view(argv[1]) != "--gpu")
            || (argc != 2 && !fresh_programs))) {
        std::fprintf(
            stderr, "usage: sun_shadow_test [--gpu | --gpu-reference] [--fresh-programs]\n"
        );
        return 1;
    }

    test::gpu_draw_reference(true);
    test_cpu();
    test_caster_hulls();
    test_static_shadow_keys();
    test_static_shadow_keys_follow_the_camera();
    test_far_cascades_fit_a_small_step();
    test_near_cascade_fit();
    test_temporal_shadow_fit();
    // The GPU checks count each cascade's draws every frame: none is kept from the last.
    renderer::render_opt::set(renderer::render_opt::Opt::ShadowFarAlternate, false);

    // The GPU checks run only when asked for, since they need a context.
    if (argc > 1) {
        return run_gpu_tests(fresh_programs, reference_only);
    }

    return test::result();
}
