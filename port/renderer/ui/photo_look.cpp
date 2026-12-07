// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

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
#include "renderer/gl/gl.h"
#include "renderer/gl/shader.h"
#include "renderer/renderer.h"
#include "renderer/ui/photo_look_sources.h"

namespace openrac::renderer::ui::photo_look {
namespace {

using namespace openrac::gl;

using shader_sources::renderer_ui_photo_look::kFragment;
using shader_sources::renderer_ui_photo_look::kVertex;

// The copy of the picture the shader reads.
struct Copy {
    GLuint texture = 0;
    GLuint framebuffer = 0;
    int width = 0;
    int height = 0;
};

struct State {
    Shader shader;
    GLuint vao = 0;
    Copy copy;
    bool failed = false;
};

std::unique_ptr<State> s;

// Makes the copy `width` x `height`; false when its framebuffer cannot be made.
bool fit(Copy& c, int width, int height) {
    // Already that size.
    if (c.texture != 0 && c.width == width && c.height == height) {
        return true;
    }
    // The first use: its objects.
    if (c.texture == 0) {
        glGenTextures(1, &c.texture);
        glGenFramebuffers(1, &c.framebuffer);
    }
    glBindTexture(GL_TEXTURE_2D, c.texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, c.framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, c.texture, 0);
    c.width = width;
    c.height = height;
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

// Builds the shader once; false when it failed, now or before.
bool ready() {
    // Built before, or failed before.
    if (s != nullptr) {
        return !s->failed;
    }
    s = std::make_unique<State>();
    std::string error;
    // Without the shader there is no look: the picture stays as the game drew it.
    if (!s->shader.build("Photo look", kVertex, kFragment, error)) {
        log::error("photo mode: the look is off: {}", error);
        s->failed = true;
        return false;
    }
    glGenVertexArrays(1, &s->vao);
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
        return s->shader.uniform(name);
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
    return distance(amounts, none) < 1e-3f;
}

void apply(
    int window_width, int window_height, int x, int y, int width, int height, const Look& look
) {
    apply_to(0, window_width, window_height, x, y, width, height, look);
}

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
    if (!fit(s->copy, width, height)) {
        s->failed = true;
        log::error("photo mode: the look is off, its framebuffer is incomplete");
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return;
    }
    blit_colour(
        "photo look copy",
        framebuffer,
        s->copy.framebuffer,
        {{x, y}, {x + width, y + height}, {0, 0}, {width, height}, false},
        true
    );
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindVertexArray(s->vao);
    s->shader.use();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, s->copy.texture);
    set_uniforms(look, width, height);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glViewport(x, y, width, height);
    const RasterTexture input{s->copy.texture};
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
    if (s == nullptr) {
        return;
    }
    s->shader.release();
    glDeleteVertexArrays(1, &s->vao);
    glDeleteFramebuffers(1, &s->copy.framebuffer);
    glDeleteTextures(1, &s->copy.texture);
    s.reset();
}

}  // namespace openrac::renderer::ui::photo_look
