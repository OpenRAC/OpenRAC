// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// HDR output's encode pass (renderer/vulkan/presentation/hdr_output.cpp, shaders/hdr_encode.comp)
// against its CPU arithmetic (common/hdr.h). A swapchain cannot be read back and the test machine
// has no HDR screen, so vkgl::test_hdr_encode runs the pass on the default framebuffer into a
// stand-in of the screen's image, HDR10 and scRGB, and the test compares every pixel, turned the
// right way up, with hdr::encode of the bytes the window reads back.
//
// Skipped (77) where Vulkan cannot open.

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "common/hdr.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/gl.h"
#include "renderer/gl/shader.h"
#include "renderer/vulkan/vkgl.h"
#include "tests/check.h"
#include "tests/graph_fixture.h"
#include "tests/renderer_gl_context.h"

namespace {

using namespace openrac::gl;
namespace hdr = openrac::hdr;

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): main sets the size once, from
// the drawable the window got, and every check reads it.
int g_width = 64;   // the drawable's, once the window is open
int g_height = 48;  // likewise

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Paints the window: four quarters of different colours and a colour ramp along the bottom rows,
// so that both the orientation and the curve show.
void paint_window() {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, g_width, g_height);
    glEnable(GL_SCISSOR_TEST);
    constexpr std::array<std::array<float, 3>, 4> kQuarters = {{
        {1.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f},
        {0.0f, 0.0f, 1.0f},
        {1.0f, 1.0f, 1.0f},
    }};

    // One quarter each: bottom left, bottom right, top left, top right.
    for (int n = 0; n < 4; ++n) {
        glScissor((n % 2) * g_width / 2, (n / 2) * g_height / 2, g_width / 2, g_height / 2);
        glClearColor(kQuarters[n][0], kQuarters[n][1], kQuarters[n][2], 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }

    // A ramp along the bottom four rows, one column at a time.
    for (int x = 0; x < g_width; ++x) {
        const float v = static_cast<float>(x) / static_cast<float>(g_width - 1);

        glScissor(x, 0, 1, 4);
        glClearColor(v, v * 0.5f, 1.0f - v, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }

    glDisable(GL_SCISSOR_TEST);
}

// Returns the IEEE half float `h` as a float.
float half_to_float(std::uint16_t h) {
    const int exponent = (h >> 10) & 0x1F;
    const int mantissa = h & 0x3FF;
    const float sign = (h & 0x8000) != 0 ? -1.0f : 1.0f;

    // An exponent of 0 is a subnormal: no implied leading 1.
    if (exponent == 0) {
        return sign * std::ldexp(static_cast<float>(mantissa), -24);
    }

    // The largest exponent is infinity; the pictures here hold no NaN.
    if (exponent == 31) {
        return sign * INFINITY;
    }

    return sign * std::ldexp(1.0f + static_cast<float>(mantissa) / 1024.0f, exponent - 15);
}

// Whether two read-backs differ by at most one 10-bit step (HDR10) or not at all (scRGB).
bool within_a_step(
    const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b, hdr::Output output
) {
    // scRGB has no rounding to allow for, so it has to match exactly.
    if (output != hdr::Output::Hdr10) {
        return a == b;
    }

    // Each HDR10 pixel is one 32-bit word of three 10-bit channels.
    for (std::size_t i = 0; i + 4 <= a.size(); i += 4) {
        std::uint32_t pa = 0;
        std::uint32_t pb = 0;

        std::memcpy(&pa, &a[i], 4);
        std::memcpy(&pb, &b[i], 4);

        // The red, green and blue channels, 10 bits each from the bottom.
        for (int shift = 0; shift < 30; shift += 10) {
            const int ca = static_cast<int>((pa >> shift) & 0x3FF);
            const int cb = static_cast<int>((pb >> shift) & 0x3FF);

            // More than one step apart is a real difference, not rounding.
            if (std::abs(ca - cb) > 1) {
                return false;
            }
        }
    }

    return true;
}

// A channel as the screen holds it, and how far it may be from the CPU's value.
struct Channel {
    float value = 0.0f;      // The channel, 0 to 1 for HDR10 and in scRGB's units for scRGB.
    float tolerance = 0.0f;  // The largest difference from the CPU's value that still passes.
};

// Returns channel `c` of the screen pixel at `got`, stored in `output`'s format, with its tolerance
// against the CPU's value `want`.
Channel screen_channel(const std::uint8_t* got, int c, hdr::Output output, float want) {
    // HDR10 packs 10-bit channels into a word; scRGB stores a half float a channel.
    if (output == hdr::Output::Hdr10) {
        std::uint32_t word = 0;

        std::memcpy(&word, got, 4);
        return {static_cast<float>((word >> (10 * c)) & 0x3FF) / 1023.0f, 1.5f / 1023.0f};
    }

    std::uint16_t h = 0;

    std::memcpy(&h, got + (2 * static_cast<std::size_t>(c)), 2);

    return {half_to_float(h), std::max(2e-3f * want, 1e-4f)};
}

// Returns how many channels of `screen` differ from the CPU's encoding of `picture` for `output`
// at `levels`, printing the first eight. `screen` holds every pixel of the window.
int bad_channels(
    const std::vector<float>& picture,
    const std::vector<std::uint8_t>& screen,
    hdr::Output output,
    const hdr::Levels& levels
) {
    const std::size_t texel = output == hdr::Output::Hdr10 ? 4 : 8;
    int bad = 0;

    // Every pixel of the screen against the CPU's encoding of the same input, row by row.
    for (int i = 0; i < g_width * g_height; ++i) {
        const int x = i % g_width;
        const int y = i / g_width;
        // The screen's row 0 is its top, the window's its bottom.
        const float* in = &picture[(static_cast<std::size_t>(g_height - 1 - y) * g_width + x) * 4];
        const hdr::Rgb want = hdr::encode({in[0], in[1], in[2]}, output, levels);
        const std::uint8_t* got = &screen[(static_cast<std::size_t>(y) * g_width + x) * texel];

        // Red, green and blue; alpha is not encoded.
        for (int c = 0; c < 3; ++c) {
            const Channel channel = screen_channel(got, c, output, want[c]);

            // Only the first eight bad channels are printed, to keep the log short.
            if (std::fabs(channel.value - want[c]) > channel.tolerance && bad++ < 8) {
                std::fprintf(
                    stderr,
                    "%s pixel %d,%d channel %d: %f, want %f\n",
                    hdr::name(output),
                    x,
                    y,
                    c,
                    channel.value,
                    want[c]
                );
            }
        }
    }

    return bad;
}

// The pass's pixels against the CPU's, for `output` at `levels`: a 10-bit step for HDR10 (the
// GPU's pow and the rounding), a half float's precision for scRGB. `picture` is the pass's input
// as RGBA floats, row 0 at the bottom: the window's, or framebuffer `source`'s.
void test_encode(
    const std::vector<float>& picture,
    hdr::Output output,
    const hdr::Levels& levels,
    unsigned source = 0
) {
    std::vector<std::uint8_t> screen;

    CHECK(openrac::vkgl::test_hdr_encode(output, levels, g_width, g_height, screen, false, source));
    std::vector<std::uint8_t> staged;

    CHECK(openrac::vkgl::test_hdr_encode(output, levels, g_width, g_height, staged, true, source));
    CHECK(screen == staged);
    // Through a half-float image and a blit (a screen format the pass cannot store): the same
    // picture, to one 10-bit step.
    std::vector<std::uint8_t> blitted;

    CHECK(
        openrac::vkgl::test_hdr_encode(
            output, levels, g_width, g_height, blitted, false, source, true
        )
    );
    CHECK(blitted.size() == screen.size());

    // Only a read-back of the right size can be compared.
    if (blitted.size() == screen.size()) {
        CHECK(within_a_step(screen, blitted, output));
    }

    const std::size_t texel = output == hdr::Output::Hdr10 ? 4 : 8;

    CHECK(screen.size() == static_cast<std::size_t>(g_width * g_height) * texel);

    // The pixel checks below would read past a screen of the wrong size.
    if (screen.size() != static_cast<std::size_t>(g_width * g_height) * texel) {
        return;
    }

    CHECK(bad_channels(picture, screen, output, levels) == 0);
}

// A screen of another size than the window: the pass scales as the blit does; every pixel is
// inside PQ's range and the top right quarter (the window's top right, white) is paper white.
void test_scaled() {
    std::vector<std::uint8_t> screen;
    const hdr::Levels levels{203.0f, 1000.0f, {}};

    CHECK(openrac::vkgl::test_hdr_encode(hdr::Output::Hdr10, levels, 96, 80, screen));

    // The pixel read below would be out of range in a screen of the wrong size.
    if (screen.size() != std::size_t{96} * 80 * 4) {
        CHECK(false);
        return;
    }

    std::uint32_t word = 0;

    std::memcpy(&word, &screen[static_cast<std::size_t>(10 * 96 + 70) * 4], 4);
    const float red = static_cast<float>(word & 0x3FF) / 1023.0f;

    CHECK(std::fabs(hdr::pq_decode(red) - 203.0f) < 2.0f);
}

// One full-screen triangle of `colour` into `target`, blended ONE, ONE when `add`.
void fill(
    const openrac::renderer::FrameBuffer& target,
    const openrac::renderer::Shader& shader,
    const std::array<float, 4>& colour,
    bool add
) {
    glBindFramebuffer(GL_FRAMEBUFFER, target.id());
    glViewport(0, 0, target.width(), target.height());
    shader.use();
    glUniform4f(shader.uniform("colour"), colour[0], colour[1], colour[2], colour[3]);

    // An additive draw sums into what the frame holds; otherwise it replaces it.
    if (add) {
        glEnable(GL_BLEND);
        glBlendFuncSeparate(GL_ONE, GL_ONE, GL_ONE, GL_ONE);
    } else {
        glDisable(GL_BLEND);
    }

    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    glDisable(GL_BLEND);
}

// The first pixel of `target`, as floats.
std::array<float, 4> first_pixel(const openrac::renderer::FrameBuffer& target) {
    std::vector<float> pixels(static_cast<std::size_t>(target.width() * target.height() * 4));

    glBindFramebuffer(GL_READ_FRAMEBUFFER, target.id());
    glReadPixels(0, 0, target.width(), target.height(), GL_RGBA, GL_FLOAT, pixels.data());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);

    return {pixels[0], pixels[1], pixels[2], pixels[3]};
}

// Returns whether `got` and `want` agree to 2e-3 in every channel, printing both when not.
bool near4(const std::array<float, 4>& got, const std::array<float, 4>& want) {
    // Each of red, green, blue and alpha.
    for (int c = 0; c < 4; ++c) {
        // One channel off is a failure; print both pixels so the log shows it.
        if (std::fabs(got[c] - want[c]) > 2e-3f) {
            std::fprintf(
                stderr,
                "got %f %f %f %f, want %f %f %f %f\n",
                got[0],
                got[1],
                got[2],
                got[3],
                want[0],
                want[1],
                want[2],
                want[3]
            );
            return false;
        }
    }

    return true;
}

// The vertex shader of every fixture here: one triangle that covers the target.
constexpr const char* kTriangleVertex =
    "#version 410 core\n"
    "void main() {\n"
    "    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
    "    gl_Position = vec4(p * 2.0 - 1.0, 0, 1);\n"
    "}\n";

// Builds `shader`, named `name`, from the covering triangle and `fragment`.
void build_fixture(openrac::renderer::Shader& shader, const char* name, const char* fragment) {
    std::string error;

    CHECK(shader.build(name, kTriangleVertex, fragment, error));
}

// Checks that the float frame with clamp_colour_writes clamps a draw's own colour, from `shader`,
// `lone` (no output location) and `above` (light above white), and lets adds go past white.
void test_the_float_frame_clamps(
    const openrac::renderer::Shader& shader,
    const openrac::renderer::Shader& lone,
    const openrac::renderer::Shader& above
) {
    std::string error;
    openrac::renderer::FrameBuffer frame;

    CHECK(frame.create(4, 4, error, 1, false, true) && frame.float_colour());
    openrac::vkgl::clamp_colour_writes(frame.id());
    // A colour past both ends, written as it is: clamped.
    fill(frame, shader, {2.0f, 0.5f, -1.0f, 3.0f}, false);
    CHECK(near4(first_pixel(frame), {1.0f, 0.5f, 0.0f, 1.0f}));
    fill(frame, lone, {3.0f, 0.25f, -2.0f, 2.0f}, false);
    CHECK(near4(first_pixel(frame), {1.0f, 0.25f, 0.0f, 1.0f}));
    fill(frame, above, {2.0f, 0.5f, -1.0f, 3.0f}, false);
    CHECK(near4(first_pixel(frame), {2.0f, 0.5f, 0.0f, 1.0f}));
    // Two adds of 0.75: 1.5, above white.
    fill(frame, shader, {0.0f, 0.0f, 0.0f, 0.0f}, false);
    fill(frame, shader, {0.75f, 0.75f, 0.25f, 0.5f}, true);
    fill(frame, shader, {0.75f, 2.0f, 0.25f, 0.5f}, true);
    CHECK(near4(first_pixel(frame), {1.5f, 1.75f, 0.5f, 1.0f}));
    // Its bytes stop at white, as an 8-bit frame's do.
    const std::vector<std::uint8_t> bytes = frame.read_rgba();

    CHECK(bytes.size() == 64 && bytes[0] == 255 && bytes[1] == 255 && bytes[2] == 128);
}

// Checks that a float target without the clamp keeps what `shader` draws, and an 8-bit target
// draws `above` as it always did and stops the adds at 1.
void test_other_targets_take_what_they_are_given(
    const openrac::renderer::Shader& shader, const openrac::renderer::Shader& above
) {
    std::string error;

    // A float target without the clamp: what it is given.
    openrac::renderer::FrameBuffer plain;

    CHECK(plain.create(4, 4, error, 1, false, true));
    fill(plain, shader, {2.0f, 0.5f, 0.25f, 1.0f}, false);
    CHECK(near4(first_pixel(plain), {2.0f, 0.5f, 0.25f, 1.0f}));

    // An 8-bit target: the adds stop at 1.
    openrac::renderer::FrameBuffer sdr;

    CHECK(sdr.create(4, 4, error));
    // There the same shader draws as it always did (no OPENRAC_FLOAT_FRAME).
    fill(sdr, above, {2.0f, 0.5f, 0.25f, 1.0f}, false);
    const std::vector<std::uint8_t> kept_bytes = sdr.read_rgba();

    CHECK(kept_bytes.size() == 64 && kept_bytes[0] == 255 && kept_bytes[1] == 32);
    fill(sdr, shader, {0.0f, 0.0f, 0.0f, 0.0f}, false);
    fill(sdr, shader, {0.75f, 0.75f, 0.25f, 0.5f}, true);
    fill(sdr, shader, {0.75f, 0.75f, 0.25f, 0.5f}, true);
    const std::vector<std::uint8_t> sdr_bytes = sdr.read_rgba();

    CHECK(sdr_bytes.size() == 64 && sdr_bytes[0] == 255 && sdr_bytes[2] == 128);
}

// The HDR frame (vkgl.h, hdr_frame): in half floats with clamp_colour_writes, a draw's own colour
// is clamped to 0..1 as an 8-bit frame clamps it, and only blending's sums go above 1. Without the
// clamp a float target keeps what it is given; an 8-bit one stops at 1.
void test_float_frame() {
    openrac::renderer::Shader shader;

    build_fixture(
        shader,
        "hdr frame fixture",
        "#version 410 core\n"
        "uniform vec4 colour;\n"
        "layout(location = 0) out vec4 result;\n"
        "void main() {\n"
        "    if (colour.a < 0.0) {\n"
        "        discard;\n"
        "    }\n"
        "    result = colour;\n"
        "}\n"
    );
    // A shader whose one output has no location: clamped too.
    openrac::renderer::Shader lone;

    build_fixture(
        lone,
        "hdr frame fixture without a location",
        "#version 410 core\n"
        "uniform vec4 colour;\n"
        "out vec4 result;\n"
        "void main() { result = colour; }\n"
    );
    // A shader that keeps light above white (mesh.frag): only its alpha and the RGB below 0 are
    // clamped, and it sees OPENRAC_FLOAT_FRAME only in the float frame.
    openrac::renderer::Shader above;

    build_fixture(
        above,
        "hdr frame fixture keeping light above white",
        "#version 410 core\n"
        "#define OPENRAC_LIGHT_ABOVE_WHITE 1\n"
        "uniform vec4 colour;\n"
        "layout(location = 0) out vec4 result;\n"
        "void main() {\n"
        "    result = colour;\n"
        "#ifndef OPENRAC_FLOAT_FRAME\n"
        "    result.g = 0.125;\n"
        "#endif\n"
        "}\n"
    );
    unsigned vao = 0;

    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);

    test_the_float_frame_clamps(shader, lone, above);
    test_other_targets_take_what_they_are_given(shader, above);
    glDeleteVertexArrays(1, &vao);
}

// Draws eight columns of colours added up past white into `frame` with `shader`, and returns the
// frame as RGBA floats, row 0 at the bottom.
std::vector<float> draw_columns(
    const openrac::renderer::FrameBuffer& frame, const openrac::renderer::Shader& shader
) {
    constexpr std::array<std::array<float, 4>, 8> kColumns = {{
        {3.0f, 1.35f, 0.3f, 1.0f},
        {2.0f, 0.9f, 0.2f, 1.0f},
        {1.5f, 0.2f, 0.05f, 1.0f},
        {0.2f, 1.8f, 2.4f, 1.0f},
        {2.0f, 2.0f, 2.0f, 1.0f},
        {4.0f, 0.0f, 3.0f, 1.0f},
        {0.5f, 0.25f, 0.75f, 1.0f},
        {1.0f, 1.0f, 1.0f, 1.0f},
    }};
    glEnable(GL_SCISSOR_TEST);

    // Eight columns side by side, one colour of kColumns each.
    for (int n = 0; n < 8; ++n) {
        glScissor(n * g_width / 8, 0, g_width / 8, g_height);
        fill(frame, shader, kColumns[n], false);
    }

    glDisable(GL_SCISSOR_TEST);
    std::vector<float> picture(static_cast<std::size_t>(g_width * g_height * 4));

    glBindFramebuffer(GL_READ_FRAMEBUFFER, frame.id());
    glReadPixels(0, 0, g_width, g_height, GL_RGBA, GL_FLOAT, picture.data());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);

    return picture;
}

// Light above white with the look's sliders: a float picture of colours added up past white
// (fire-like reds, a cyan, grey, a dim pixel) through the pass, against the CPU's to_light.
void test_look() {
    std::string error;
    openrac::renderer::Shader shader;

    build_fixture(
        shader,
        "hdr look fixture",
        "#version 410 core\n"
        "uniform vec4 colour;\n"
        "layout(location = 0) out vec4 result;\n"
        "void main() { result = colour; }\n"
    );
    unsigned vao = 0;

    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    openrac::renderer::FrameBuffer frame;

    CHECK(frame.create(g_width, g_height, error, 1, false, true) && frame.float_colour());
    const std::vector<float> picture = draw_columns(frame, shader);

    CHECK(picture[0] > 2.9f);  // above white, as drawn

    const hdr::Look looks[] = {
        {},
        {1.0f, 1.0f, 0.0f, 0.0f},
        {1.0f, 0.5f, 1.0f, 0.0f},
        {0.5f, 0.0f, 0.0f, 1.0f},
        {0.0f, 1.0f, 1.0f, 1.0f},
    };

    // Every look through both outputs.
    for (const hdr::Look& look : looks) {
        test_encode(picture, hdr::Output::Hdr10, {203.0f, 1000.0f, look}, frame.id());
        test_encode(picture, hdr::Output::ScRgb, {203.0f, 2000.0f, look}, frame.id());
    }

    glDeleteVertexArrays(1, &vao);
}

}  // namespace

int main() {
    openrac::test::GlContext context;
    std::string error;

    // No Vulkan here (or it fell back to OpenGL): nothing of the backend to test.
    if (!context.open(error, g_width, g_height) || !openrac::vkgl::active()) {
        std::printf("SKIP: Vulkan unavailable: %s\n", error.c_str());
        return openrac::test::kSkip;
    }

    // A high-density display gives the window more pixels than asked for, and the pass reads all.
    context.window().drawable_size(g_width, g_height);

    paint_window();
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(g_width * g_height * 4));

    glReadPixels(0, 0, g_width, g_height, GL_RGBA, GL_UNSIGNED_BYTE, bytes.data());
    std::vector<float> window(bytes.size());

    // The window's bytes as the floats the pass reads.
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        window[i] = bytes[i] / 255.0f;
    }

    test_encode(window, hdr::Output::Hdr10, {203.0f, 1000.0f, {}});
    test_encode(window, hdr::Output::Hdr10, {480.0f, 1500.0f, {}});
    test_encode(window, hdr::Output::ScRgb, {203.0f, 1000.0f, {}});
    test_encode(window, hdr::Output::ScRgb, {80.0f, 400.0f, {}});
    // A look changes nothing at or below white.
    test_encode(window, hdr::Output::Hdr10, {203.0f, 1000.0f, {0.5f, 1.0f, 1.0f, 1.0f}});
    test_scaled();
    test_float_frame();
    test_look();
    // Without an HDR request the screen is sent SDR, and a hidden window has no HDR to offer.
    CHECK(openrac::vkgl::hdr_output() == hdr::Output::Sdr);
    CHECK(openrac::vkgl::submission_counters().validation_errors == 0);

    return openrac::test::result();
}
