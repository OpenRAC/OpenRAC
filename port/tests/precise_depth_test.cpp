// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Precise world depth (polaris/core/precise_depth.h): two walls facing the camera, the nearer one
// 1 cm in front, drawn nearer first with the reversed test (GEQUAL, cleared to 0). Wherever the
// depth cannot part them the farther one wins the tie and shows. GL's form keeps 2^-24 of the
// range after (z + w) / 2, so from about 150 units on (near 0.05) it cannot; precise depth (a
// float buffer, set_precise_depth(), zero_to_one()) parts them at every distance drawn.
// The comparison needs a device with a float depth and stencil format.

#include <array>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include "check.h"
#include "polaris/core/framebuffer.h"
#include "polaris/core/math.h"
#include "polaris/core/precise_depth.h"
#include "polaris/core/shader.h"
#include "polaris/gpu/buffer.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/target.h"
#include "polaris/gpu/vertex_inputs.h"
#include "tests/graph_fixture.h"
#include "tests/renderer_gl_context.h"

using namespace openrac;
namespace gpu = openrac::renderer::gpu;

namespace {

// The side of the square picture drawn, in pixels.
constexpr int kSize = 64;
constexpr float kGap = 0.01f;  // game units between the walls

// World positions, drawn as the level renderer draws them: a view and projection made on the CPU.
const char* const kVertex = R"(#version 410 core
layout(location = 0) in vec3 position;
uniform mat4 view_projection;
void main() {
    gl_Position = view_projection * vec4(position, 1.0);
}
)";

// The camera: somewhere in a level, as Maktar's landing pad is, looking off the axes; the large
// coordinates are what GL's (z + w) / 2 cancels against.
const renderer::Vec3 kEye{512.3f, 317.9f, 121.4f};
const renderer::Vec3 kForward = renderer::normalize({0.31f, 0.94f, -0.12f});
const renderer::Vec3 kUp{0.0f, 0.0f, 1.0f};

// A wall facing the camera `distance` along its view, across the whole view (90 degrees).
void upload_wall(gpu::Buffer& buffer, float distance) {
    const renderer::Vec3 right = renderer::normalize(renderer::cross(kForward, kUp));
    const renderer::Vec3 up = renderer::cross(right, kForward);
    float corners[12];

    // The four corners in the wall's own right and up axes, two view widths across.
    const float s[4][2] = {{-2, -2}, {2, -2}, {-2, 2}, {2, 2}};

    // Each of the four corners, as a triangle strip takes them.
    for (int i = 0; i < 4; ++i) {
        // Each of x, y and z.
        for (int k = 0; k < 3; ++k) {
            corners[i * 3 + k] = kEye[k] + kForward[k] * distance
                                 + (right[k] * s[i][0] + up[k] * s[i][1]) * distance;
        }
    }

    buffer.write(gpu::bytes_of(corners), gpu::Usage::Stream);
}

// Draws each wall in the flat colour it is given.
const char* const kFragment = R"(#version 410 core
uniform vec4 colour;
out vec4 frag;
void main() {
    frag = colour;
}
)";

// What the walls are drawn with: the vertex buffer, the shader and the scene's projection.
struct Walls {
    gpu::Buffer* buffer = nullptr;              // The corners, which upload_wall fills.
    const gpu::VertexInputs* inputs = nullptr;  // How the shader reads them.
    const renderer::Shader* shader = nullptr;   // The flat-colour shader; owned by the caller.
    renderer::Mat4 projection{};                // The scene's reversed projection.
};

// Draws the nearer wall in green and the farther in red into `frame`, `distance` along the view,
// with precise depth or GL's own form.
void draw_walls(
    const Walls& walls, const renderer::FrameBuffer& frame, bool precise, float distance
) {
    gpu::set_target(frame.id(), {.width = kSize, .height = kSize});
    gpu::clear({.colour = {{0, 0, 0, 1}}, .depth = 0.0f});
    gpu::set_draw_state(gpu::kOpaque);
    gpu::set_precise_depth(precise);
    walls.shader->use();
    const renderer::Mat4 drawn = renderer::multiply(
        precise ? renderer::zero_to_one(walls.projection) : walls.projection,
        renderer::look_along(kEye, kForward, kUp)
    );
    walls.shader->set("view_projection", drawn);
    gpu::use_inputs(walls.inputs->id());
    // The nearer wall first (green), then the farther (red): a tie goes to the farther.
    upload_wall(*walls.buffer, distance - kGap);
    walls.shader->set("colour", 0.0f, 1.0f, 0.0f, 1.0f);
    test::fixture_draw([] { gpu::draw_vertices(gpu::Topology::TriangleStrip, 0, 4); });
    upload_wall(*walls.buffer, distance);
    walls.shader->set("colour", 1.0f, 0.0f, 0.0f, 1.0f);
    test::fixture_draw([] { gpu::draw_vertices(gpu::Topology::TriangleStrip, 0, 4); });
    gpu::set_precise_depth(false);
}

// Returns the share of `frame` the red (farther) wall covers, and checks that every pixel is one
// wall or the other.
double far_wall_share(const renderer::FrameBuffer& frame) {
    const std::vector<std::uint8_t> pixels = frame.read_rgba();
    int red = 0;
    int drawn_pixels = 0;

    // Counts the red pixels (the farther wall) and the pixels either wall covers.
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
        red += pixels[i] > 128 ? 1 : 0;
        drawn_pixels += pixels[i] > 128 || pixels[i + 1] > 128 ? 1 : 0;
    }

    // Every pixel is one wall or the other.
    CHECK(drawn_pixels == kSize * kSize);

    return static_cast<double>(red) / (kSize * kSize);
}

// The share of the picture where the farther wall shows over the nearer one, at `distance`.
double lost(const Walls& walls, const renderer::FrameBuffer& frame, bool precise, float distance) {
    draw_walls(walls, frame, precise, distance);
    return far_wall_share(frame);
}

// Makes `frame` with a depth buffer. False when it cannot be made.
bool create_depth_target(renderer::FrameBuffer& frame) {
    std::string error;

    // A frame that cannot be made is reported and fails the caller.
    if (!frame.create(kSize, kSize, error, 1, true)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return false;
    }

    return true;
}

// Makes the plain target with precise depth hidden, so it gets a fixed-point depth, and checks
// that precise depth is off without it. False when the target cannot be made.
bool create_plain_target(renderer::FrameBuffer& plain) {
    gpu::Limits limits = gpu::limits();

    limits.precise_depth = false;
    gpu::set_test_limits(limits);
    CHECK(!renderer::precise_depth());
    const bool normal_created = create_depth_target(plain);

    gpu::set_test_limits(std::nullopt);

    return normal_created;
}

// Draws the walls `distance` along the view in both forms and prints what each lost. Checks that
// precise depth parts them, and GL's form too when near. Returns what GL's form lost when far, or
// 0 when near.
double far_loss_at(
    const Walls& walls,
    const renderer::FrameBuffer& plain,
    const renderer::FrameBuffer& precise,
    float distance
) {
    const double gl_form = lost(walls, plain, false, distance);
    const double precise_form = lost(walls, precise, true, distance);

    std::printf(
        "walls 1 cm apart at %5.0f units: the far wall shows over %5.1f%% (GL's form), %5.1f%% "
        "(precise)\n",
        distance,
        gl_form * 100.0,
        precise_form * 100.0
    );
    // Precise depth parts them at every distance; GL's form only near. At 50 units the
    // walls are 2e-7 apart in depth, and GL's z + w (the shader's, under Vulkan) rounds by
    // up to 8e-8: whether they part there is the driver's rounding (llvmpipe in Mesa 26.0
    // loses 87.7%, in 26.2 none).
    CHECK(precise_form == 0.0);

    // Near the camera both forms part the walls.
    if (distance <= 10.0f) {
        CHECK(gl_form == 0.0);
        return 0.0;
    }

    return gl_form;
}

// Draws the two walls at each distance into `plain` with GL's form and into `precise` with precise
// depth, and checks that precise depth always parts them and GL's form loses somewhere far.
void compare_walls(
    const renderer::FrameBuffer& plain,
    const renderer::FrameBuffer& precise,
    const renderer::Shader& shader
) {
    static constexpr std::array kFields{gpu::VertexField{0, gpu::VertexFormat::Float3, 0}};
    gpu::Buffer corners;
    gpu::VertexInputs inputs;

    upload_wall(corners, 1.0f);
    inputs.make(std::array{gpu::VertexStream{corners.id(), {kFields, sizeof(renderer::Vec3)}}});

    // The scene's projection (scene_frame.cpp): near 0.05, far 2000; 90 degrees, so a wall of
    // 2 x distance either way fills the view.
    const Walls walls{
        &corners, &inputs, &shader, renderer::perspective_reversed(1.5707964f, 1.0f, 0.05f, 2000.0f)
    };
    double gl_lost_far = 0.0;

    // Distances from near to well past where GL's form fails.
    for (const float distance : {10.0f, 50.0f, 150.0f, 300.0f, 600.0f, 1500.0f}) {
        gl_lost_far += far_loss_at(walls, plain, precise, distance);
    }

    // GL's form loses somewhere far: what the test is for (when it stops, it shows nothing).
    CHECK(gl_lost_far > 0.0);

    inputs.release();
    corners.release();
}

}  // namespace

// Draws the two walls at each distance with and without precise
// depth.
int main() {
    test::GlContext context;
    std::string why;

    // A machine without Vulkan skips the test.
    if (!context.open(why, kSize, kSize)) {
        std::printf("SKIP: no Vulkan device: %s\n", why.c_str());
        return test::kSkip;
    }

    renderer::FrameBuffer plain;

    // Without the plain target there is nothing to compare.
    if (!create_plain_target(plain)) {
        return 1;
    }

    // Some devices have no float depth, and there is no precise depth to compare.
    if (!renderer::precise_depth()) {
        std::printf("Skipping wall comparison: not on this device\n");
        return test::result();
    }

    renderer::FrameBuffer precise;

    // Without the precise target there is nothing to compare.
    if (!create_depth_target(precise)) {
        return 1;
    }

    renderer::Shader shader;
    std::string error;

    // A shader that does not build fails the test with its error.
    if (!shader.build("precise depth test", kVertex, kFragment, error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }

    compare_walls(plain, precise, shader);

    return test::result();
}
