// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's look (photo_look.h): the frame copied into a framebuffer, then drawn back through
// one shader, built once. Two looks are mixed number by number.

#include "renderer/ui/photo_look.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <memory>
#include <string>
#include <type_traits>

#include "common/log.h"
#include "renderer/frame/colour_transfer.h"
#include "renderer/frame/raster_pass.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/gl.h"
#include "renderer/gl/shader.h"
#include "renderer/renderer.h"
#include "renderer/ui/photo_look_sources.h"
#include "renderer/ui/photo_projection.h"

namespace openrac::renderer::ui::photo_look {
namespace {

using namespace openrac::gl;

using shader_sources::renderer_ui_photo_look::kFragment;
using shader_sources::renderer_ui_photo_look::kVertex;

struct State {
    Shader shader;
    GLuint vao = 0;
    FrameBuffer copy;  // the picture the shader reads
    bool failed = false;
};

// The look's GL objects, made by the first apply (ready()) and freed by release(); null before.
// Only the render thread uses it.
std::unique_ptr<State>& state() {
    static std::unique_ptr<State> s;

    return s;
}

// Makes the copy `width` x `height`; false, with `error`, when its framebuffer cannot be made.
bool fit(FrameBuffer& copy, int width, int height, std::string& error) {
    // Already that size.
    if (copy.id() != 0 && copy.width() == width && copy.height() == height) {
        return true;
    }

    return copy.create_colour(width, height, error);
}

// Builds the shader once; false when it failed, now or before.
bool ready() {
    // Built before, or failed before.
    if (state() != nullptr) {
        return !state()->failed;
    }

    state() = std::make_unique<State>();
    std::string error;

    // Without the shader there is no look: the picture stays as the game drew it.
    if (!state()->shader.build("Photo look", kVertex, kFragment, error)) {
        log::error("photo mode: the look is off: {}", error);
        state()->failed = true;
        return false;
    }

    glGenVertexArrays(1, &state()->vao);

    return true;
}

// A Grade or a Look as its numbers, to mix them all at once: both hold only floats.
template <typename T>
using Numbers = std::array<float, sizeof(T) / sizeof(float)>;
static_assert(std::is_trivially_copyable_v<Look> && sizeof(Look) % sizeof(float) == 0);
static_assert(std::is_trivially_copyable_v<Grade> && sizeof(Grade) % sizeof(float) == 0);

// Each number of `a` moved a share `t` of the way to `b`'s.
template <typename T>
T lerp_all(const T& a, const T& b, float t) {
    const auto x = std::bit_cast<Numbers<T>>(a);
    const auto y = std::bit_cast<Numbers<T>>(b);
    Numbers<T> out{};

    // Every number alike.
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = x[i] + (y[i] - x[i]) * t;
    }

    return std::bit_cast<T>(out);
}

// Sets the shader's uniforms from `look` for a picture `width` x `height`.
void set_uniforms(const Look& look, int width, int height) {
    const auto at = [](const char* name) {
        return state()->shader.uniform(name);
    };
    const Grade& g = look.grade;

    glUniform2f(at("texel"), 1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height));
    glUniform1f(at("aspect"), static_cast<float>(width) / static_cast<float>(height));
    glUniform1f(at("scale"), static_cast<float>(height) / 720.0f);
    glUniform4f(at("tone"), std::exp2(look.exposure), look.contrast, look.highlights, look.shadows);
    glUniform4f(at("colour"), look.saturation, look.temperature, look.tint, 0.0f);
    glUniform3f(at("grade_r"), g.matrix[0], g.matrix[1], g.matrix[2]);
    glUniform3f(at("grade_g"), g.matrix[3], g.matrix[4], g.matrix[5]);
    glUniform3f(at("grade_b"), g.matrix[6], g.matrix[7], g.matrix[8]);
    glUniform4f(at("grade_curve"), g.contrast, g.shoulder, g.saturation, g.vibrance);
    glUniform3f(at("grade_lift"), g.lift[0], g.lift[1], g.lift[2]);
    glUniform3f(at("grade_gain"), g.gain[0], g.gain[1], g.gain[2]);
    glUniform3f(at("shadow_tint"), g.shadow_tint[0], g.shadow_tint[1], g.shadow_tint[2]);
    glUniform3f(at("high_tint"), g.high_tint[0], g.high_tint[1], g.high_tint[2]);
    glUniform4f(
        at("hue_bands"), g.greens_blues[0], g.greens_blues[1], g.greens_blues[2], g.greens_blues[3]
    );
    glUniform4f(at("hue_warm"), g.oranges[0], g.oranges[1], 0.0f, 0.0f);
    glUniform4f(at("mono"), g.mono, g.mono_weights[0], g.mono_weights[1], g.mono_weights[2]);
    glUniform4f(at("mono_tone"), g.mono_tone[0], g.mono_tone[1], g.mono_tone[2], g.posterize);
    glUniform4f(at("film"), g.halation, g.diffusion, g.halftone, g.ink);
    glUniform4f(
        at("halation_colour"),
        g.halation_colour[0],
        g.halation_colour[1],
        g.halation_colour[2],
        g.grain_size
    );
    glUniform2f(at("isolate"), look.isolate_hue, look.isolate);
    glUniform4f(
        at("finish"),
        std::clamp(look.vignette + g.vignette, 0.0f, 1.0f),
        std::clamp(look.grain + g.grain, 0.0f, 1.0f),
        look.sharpen,
        look.aberration
    );
    glUniform4f(at("blur"), look.blur, look.blur_round, look.focus_size, 0.0f);
    glUniform2f(at("focus"), look.focus[0], look.focus[1]);
    glUniform4f(at("light"), look.shade, look.light, look.wash, look.glow);
    glUniform3f(
        at("light_colour"), look.light_colour[0], look.light_colour[1], look.light_colour[2]
    );
    glUniform2f(at("light_dir"), std::cos(look.light_angle), std::sin(look.light_angle));
    glUniform4f(at("bars"), look.bars[0], look.bars[1], look.bars[2], look.bars[3]);
    glUniform1f(at("seed"), look.seed);
    glUniform3f(
        at("panorama"),
        look.panorama,
        photo_projection::half_field(look.lens_tangent),
        look.lens_tangent
    );
}

}  // namespace

Grade with_strength(const Grade& filter, float strength) {
    return lerp_all(Grade{}, filter, std::clamp(strength, 0.0f, 1.0f));
}

Look mix(const Look& a, const Look& b, float t) {
    Look out = lerp_all(a, b, t);
    // The hue the short way round; a colour pop that is off takes its new hue at once.
    float gap = b.isolate_hue - a.isolate_hue;

    gap -= std::round(gap);
    out.isolate_hue = a.isolate < 0.01f ? b.isolate_hue : a.isolate_hue + gap * t;
    out.isolate_hue -= std::floor(out.isolate_hue);

    return out;
}

float distance(const Look& a, const Look& b) {
    const auto x = std::bit_cast<Numbers<Look>>(a);
    const auto y = std::bit_cast<Numbers<Look>>(b);
    float most = 0.0f;

    // The largest gap of any number.
    for (std::size_t i = 0; i < x.size(); ++i) {
        most = std::max(most, std::abs(x[i] - y[i]));
    }

    return most;
}

bool neutral(const Look& look) {
    // Only the amounts matter: a focus point, a hue or a light's angle alone change nothing.
    Look amounts = look;
    const Look none;

    amounts.isolate_hue = none.isolate_hue;
    amounts.focus_size = none.focus_size;
    amounts.focus = none.focus;
    amounts.blur_round = none.blur_round;
    amounts.light_angle = none.light_angle;
    amounts.seed = none.seed;
    amounts.lens_tangent = none.lens_tangent;

    return distance(amounts, none) < 1e-3f;
}

// NOLINTNEXTLINE(readability-function-size): public API with seven inputs, kept for its callers
void apply(
    int window_width, int window_height, int x, int y, int width, int height, const Look& look
) {
    apply_to(0, window_width, window_height, x, y, width, height, look);
}

// NOLINTNEXTLINE(readability-function-size): public API with eight inputs, kept for its callers
void apply_to(
    unsigned framebuffer,
    int target_width,
    int target_height,
    int x,
    int y,
    int width,
    int height,
    const Look& look
) {
    // Nothing to change, nothing to draw on, or no shader.
    if (neutral(look) || width <= 0 || height <= 0 || !ready()) {
        return;
    }

    // Without a copy to read, the picture stays as the game drew it.
    if (std::string error; !fit(state()->copy, width, height, error)) {
        state()->failed = true;
        log::error("photo mode: the look is off: {}", error);
        return;
    }

    blit_colour(
        "photo look copy",
        framebuffer,
        state()->copy.id(),
        {{x, y}, {x + width, y + height}, {0, 0}, {width, height}, false},
        true
    );
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindVertexArray(state()->vao);
    state()->shader.use();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, state()->copy.colour_texture());
    set_uniforms(look, width, height);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glViewport(x, y, width, height);
    const RasterTexture input{state()->copy.colour_texture()};

    raster_pass(
        "photo look",
        {framebuffer, target_width, target_height},
        {{}, {&input, 1}, ColourAttachments::Colour},
        [&] {
            glViewport(x, y, width, height);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
    );
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindVertexArray(0);
    glViewport(0, 0, target_width, target_height);
}

void release() {
    // Never made: nothing to free.
    if (state() == nullptr) {
        return;
    }

    state()->shader.release();
    glDeleteVertexArrays(1, &state()->vao);
    state()->copy.release();
    state().reset();
}

}  // namespace openrac::renderer::ui::photo_look
