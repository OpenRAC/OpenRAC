// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The backdrop blur's code (backdrop_blur.h): the picture halved up to five times, so the Gaussian
// runs where its sigma is about three texels, then blurred in two passes, one direction each. A small
// blur starts from one small copy instead.

#include "renderer/ui/backdrop_blur.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>

#include "common/log.h"
#include "renderer/frame/colour_transfer.h"
#include "renderer/frame/raster_pass.h"
#include "renderer/gl/gl.h"
#include "renderer/gl/shader.h"
#include "renderer/renderer.h"
#include "renderer/ui/backdrop_blur_sources.h"

namespace openrac::renderer::ui::backdrop_blur {
namespace {

using namespace openrac::gl;

using shader_sources::renderer_ui_backdrop_blur::kVertex;

// One direction of the Gaussian: `texel_step` is one texel along it, in texture units.
using shader_sources::renderer_ui_backdrop_blur::kFragment;

// Halvings at most: the blur runs where its sigma is about three texels.
constexpr int kLevels = 5;

struct Target {
    GLuint texture = 0;
    GLuint framebuffer = 0;
    int width = 0;
    int height = 0;
};

}  // namespace

struct Blur::State {
    Shader shader;
    GLuint vao = 0;
    std::array<Target, kLevels + 1> levels{};  // [0] the first half, then halves again
    Target across;                             // the horizontal pass's result
    Target shown;                              // what is shown: eased toward each new blur
    std::chrono::steady_clock::time_point last{};
    bool failed = false;

    // Makes the shader and its vertex array.
    State();

    // Copies the window's top `rows` of `width` x `height` into level 0, then each level from the
    // one before, down to `level`; `size` is the last level's. False, with the blur turned off,
    // when a framebuffer is incomplete.
    bool downsample(int width, int height, int rows, int level, std::array<int, 2>& size);

    // Blurs level `level` in place with a Gaussian of `sigma` of its texels. False, with the blur
    // turned off, when a framebuffer is incomplete.
    bool gaussian(int level, float sigma);

    // Enlarges the blur `out` into the shown target, up to `width` x `rows`, with `shade`: eased
    // toward the new blur over about `ease` seconds, so a flash under the menu fades in and out
    // instead of jumping; a new size or a menu just opened takes it at once. False, with the blur
    // turned off, when the shown target cannot be made.
    bool show(const Target& out, int width, int rows, const Shade& shade, float ease);

    // Turns the blur off for the session, saying why once.
    void fail();

    // What is shown, as a picture of the window's top `rows`.
    [[nodiscard]] Picture picture(int rows) const {
        return {shown.texture, rows, shown.framebuffer, shown.width, shown.height};
    }
};

namespace {

// Sizes `t` to `width` x `height`, making its texture and framebuffer on first use; false when
// the framebuffer is incomplete.
bool fit(Target& t, int width, int height) {
    // A target already this size is kept as it is.
    if (t.texture != 0 && t.width == width && t.height == height) {
        return true;
    }

    // A target's first use makes its texture and framebuffer.
    if (t.texture == 0) {
        glGenTextures(1, &t.texture);
        glGenFramebuffers(1, &t.framebuffer);
    }

    glBindTexture(GL_TEXTURE_2D, t.texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, t.framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.texture, 0);
    t.width = width;
    t.height = height;

    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

// Frees `t`'s framebuffer and texture and empties it.
void free_target(Target& t) {
    glDeleteFramebuffers(1, &t.framebuffer);
    glDeleteTextures(1, &t.texture);
    t = Target{};
}

// How a pass draws beyond its step and sigma.
struct PassOptions {
    float calm = 0.0f;     // The shader's calming of bright texels.
    bool upscale = false;  // Enlarges with the shade and its noise (the last pass).
    bool blend = false;    // Blends over what the target holds instead of overwriting it.
};

// One pass of the Gaussian with `shader` from `from` into `to`, along `step` (dx, dy) texels.
void pass(
    const Shader& shader,
    const Target& from,
    const Target& to,
    std::array<float, 2> step,
    float sigma,
    PassOptions options = {}
) {
    glBindFramebuffer(GL_FRAMEBUFFER, to.framebuffer);
    glViewport(0, 0, to.width, to.height);
    glBindTexture(GL_TEXTURE_2D, from.texture);
    glUniform2f(
        shader.uniform("texel_step"),
        step[0] / static_cast<float>(from.width),
        step[1] / static_cast<float>(from.height)
    );
    glUniform1f(shader.uniform("sigma"), sigma);
    glUniform1f(shader.uniform("calm"), options.calm);
    glUniform1f(shader.uniform("upscale"), options.upscale ? 1.0f : 0.0f);
    const RasterTexture input{from.texture};

    const auto attachments =
        options.blend ? ColourAttachments::Colour : ColourAttachments::ColourOverwrite;

    raster_pass(
        "backdrop blur", {to.framebuffer, to.width, to.height}, {{}, {&input, 1}, attachments}, [] {
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
    );
}

// Returns the last level to halve to: halved until the blur is a few texels wide there, each
// halving averaging four pixels. `left` is the sigma left to blur at that level.
int last_level(float sigma, float& left) {
    int level = 0;

    left = sigma / 2.0f;

    // Each halving halves the sigma that is left to blur.
    while (level + 1 < kLevels && left > 3.0f) {
        ++level;
        left /= 2.0f;
    }

    return level;
}

// Sets the GL state the blur's copies and passes need.
void begin_passes() {
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

// Unbinds what the passes bound, with the window (`width` x `height`) as the target again.
void end_passes(int width, int height) {
    glDisable(GL_BLEND);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindVertexArray(0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, width, height);
}

}  // namespace

Blur::State::State() {
    std::string error;

    // A shader that fails to build turns the blur off for the session.
    if (!shader.build("Backdrop blur", kVertex, kFragment, error)) {
        log::error("The menu's blur is off: {}", error);
        failed = true;
    } else {
        glGenVertexArrays(1, &vao);
    }
}

void Blur::State::fail() {
    failed = true;
    log::error("The menu's blur is off: its framebuffer is incomplete");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

bool Blur::State::downsample(int width, int height, int rows, int level, std::array<int, 2>& size) {
    int w = width;
    int h = rows;

    // Each level is a half-size copy of the one before it.
    for (int i = 0; i <= level; ++i) {
        w = std::max(1, (w + 1) / 2);
        h = std::max(1, (h + 1) / 2);

        // An incomplete framebuffer turns the blur off.
        if (!fit(levels[i], w, h)) {
            fail();
            return false;
        }

        // The window's top rows first, then each level from the one before.
        const unsigned source = i == 0 ? 0 : levels[i - 1].framebuffer;
        const int sx0 = 0;
        const int sy0 = i == 0 ? height - rows : 0;
        const int sx1 = i == 0 ? width : levels[i - 1].width;
        const int sy1 = i == 0 ? height : levels[i - 1].height;

        blit_colour(
            "backdrop downsample",
            source,
            levels[i].framebuffer,
            {{sx0, sy0}, {sx1, sy1}, {0, 0}, {w, h}, true},
            true
        );
    }

    size = {w, h};

    return true;
}

bool Blur::State::gaussian(int level, float sigma) {
    const Target& out = levels[level];

    // The horizontal pass needs a target the size of the level.
    if (!fit(across, out.width, out.height)) {
        fail();
        return false;
    }

    glBindVertexArray(vao);
    shader.use();
    glActiveTexture(GL_TEXTURE0);
    pass(shader, out, across, {1.0f, 0.0f}, sigma);
    pass(shader, across, out, {0.0f, 1.0f}, sigma, {1.0f});

    return true;
}

bool Blur::State::show(const Target& out, int width, int rows, const Shade& shade, float ease) {
    const auto now = std::chrono::steady_clock::now();
    const float since = std::chrono::duration<float>(now - last).count();

    last = now;
    // Shown four times larger, enlarged smoothly: a bilinear enlargement of the small blur to
    // the window showed its texels as squares.
    const int sw = std::min(width, out.width * 4);
    const int sh = std::min(rows, out.height * 4);
    const bool fresh = shown.width != sw || shown.height != sh || since > 0.25f;

    // The shown target is fitted to its new size; a failure turns the blur off.
    if (!fit(shown, sw, sh)) {
        fail();
        return false;
    }

    // An update of the same size blends the new blur over the old one by the time passed.
    if (!fresh) {
        glEnable(GL_BLEND);
        glBlendFuncSeparate(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA, GL_ONE, GL_ZERO);
        glBlendEquation(GL_FUNC_ADD);
        glBlendColor(0.0f, 0.0f, 0.0f, 1.0f - std::exp(-since / ease));
    }

    glUniform3f(shader.uniform("shade_colour"), shade.r, shade.g, shade.b);
    glUniform4f(shader.uniform("shade"), shade.top, shade.bottom, shade.side, shade.side_width);
    pass(shader, out, shown, {0.0f, 0.0f}, 0.0f, {0.0f, true, !fresh});

    return true;
}

Blur::Blur() = default;
Blur::~Blur() = default;

Picture Blur::blur(int width, int height, int rows, float sigma, const Shade& shade) {
    rows = std::min(rows, height);

    // An empty window strip or no blur has nothing to draw.
    if (width <= 0 || rows <= 0 || !(sigma > 0.0f)) {
        return {};
    }

    // The GL objects are made on the first blur.
    if (m_state == nullptr) {
        m_state = std::make_unique<State>();
    }

    // After a failure the menu draws without its blur.
    if (m_state->failed) {
        return {};
    }

    float left = 0.0f;
    const int level = last_level(sigma, left);
    std::array<int, 2> size{};

    begin_passes();

    // A step that cannot make its target has turned the blur off.
    if (!m_state->downsample(width, height, rows, level, size) || !m_state->gaussian(level, left)
        || !m_state->show(m_state->levels[level], width, rows, shade, 0.1f)) {
        return {};
    }

    end_passes(width, height);

    return m_state->picture(rows);
}

Picture Blur::small_blur(const Source& source, const SmallBlur& how) {
    // An empty source or copy has nothing to draw.
    if (source.width <= 0 || source.height <= 0 || how.width <= 0) {
        return {};
    }

    // The GL objects are made on the first blur.
    if (m_state == nullptr) {
        m_state = std::make_unique<State>();
    }

    // After a failure there is no blur.
    if (m_state->failed) {
        return {};
    }

    const int width = std::min(how.width, source.width);
    const int height = std::max(1, width * source.height / source.width);
    Target& copy = m_state->levels[0];
    const auto now = std::chrono::steady_clock::now();

    // The last blur of the same shape stays good for a while.
    if (copy.width == width && copy.height == height && m_state->shown.texture != 0
        && std::chrono::duration<float>(now - m_state->last).count() < how.every) {
        return m_state->picture(source.height);
    }

    begin_passes();

    // An incomplete framebuffer turns the blur off.
    if (!fit(copy, width, height)) {
        m_state->fail();
        return {};
    }

    // Straight to the small size: the few pixels this reads are averaged by the Gaussian and the
    // easing, and the frame's size costs nothing.
    blit_colour(
        "small blur copy",
        source.framebuffer,
        copy.framebuffer,
        {{0, 0}, {source.width, source.height}, {0, 0}, {width, height}, true},
        true
    );

    // A step that cannot make its target has turned the blur off.
    if (!m_state->gaussian(0, how.sigma)
        || !m_state->show(copy, source.width, source.height, how.shade, how.ease)) {
        return {};
    }

    end_passes(source.width, source.height);

    return m_state->picture(source.height);
}

void Blur::release() {
    // Nothing was made, so there is nothing to free.
    if (m_state == nullptr) {
        return;
    }

    m_state->shader.release();
    glDeleteVertexArrays(1, &m_state->vao);

    // Each level's texture and framebuffer go.
    for (Target& t : m_state->levels) {
        free_target(t);
    }

    free_target(m_state->across);
    free_target(m_state->shown);
    m_state.reset();
}

namespace {

// The menu's blur. Only the render thread uses it.
Blur& menu_blur() {
    static Blur blur;

    return blur;
}

}  // namespace

Picture blur(int width, int height, int rows, float sigma, const Shade& shade) {
    return menu_blur().blur(width, height, rows, sigma, shade);
}

void release() {
    menu_blur().release();
}

}  // namespace openrac::renderer::ui::backdrop_blur
