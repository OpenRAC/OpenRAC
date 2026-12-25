// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The backdrop blur's code (backdrop_blur.h): the picture halved up to five times, so the Gaussian
// runs where its sigma is about three texels, then blurred in two passes, one direction each. A small
// blur starts from one small copy instead.

#include "polaris/features/ui/backdrop_blur.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>

#include "common/log.h"
#include "polaris/core/frame/colour_transfer.h"
#include "polaris/core/framebuffer.h"
#include "polaris/core/renderer.h"
#include "polaris/features/ui/backdrop_blur_sources.h"
#include "polaris/gpu/draw.h"
#include "polaris/gpu/program.h"

namespace openrac::renderer::ui::backdrop_blur {
namespace {

using shader_sources::renderer_ui_backdrop_blur::kVertex;

// One direction of the Gaussian: `texel_step` is one texel along it, in texture units.
using shader_sources::renderer_ui_backdrop_blur::kFragment;

// Halvings at most: the blur runs where its sigma is about three texels.
constexpr int kLevels = 5;

// The shader's constants. A pass that is not the last one blurs; the last one enlarges.
struct Constants {
    std::array<float, 2> texel_step{};  // One texel along the blur, in texture units.
    float sigma = 0.0f;                 // The Gaussian's, in texels.
    float calm = 0.0f;                  // 1 for calmer bright texels.
    float upscale = 0.0f;               // 1 to enlarge, with the shade and its noise.
    std::array<float, 3> shade_colour{};
    std::array<float, 4> shade{};  // Top, bottom, side and the side's width.
};

constexpr std::array kConstants{
    OPENRAC_GPU_CONSTANT(Constants, texel_step),
    OPENRAC_GPU_CONSTANT(Constants, sigma),
    OPENRAC_GPU_CONSTANT(Constants, calm),
    OPENRAC_GPU_CONSTANT(Constants, upscale),
    OPENRAC_GPU_CONSTANT(Constants, shade_colour),
    OPENRAC_GPU_CONSTANT(Constants, shade),
};

// The new blur over the one shown, by the draw's constant share.
constexpr gpu::Blend kEase{
    gpu::Factor::ConstantAlpha,
    gpu::Factor::OneMinusConstantAlpha,
    gpu::Factor::One,
    gpu::Factor::Zero
};

}  // namespace

struct Blur::State {
    gpu::Program program;
    std::array<FrameBuffer, kLevels + 1> levels{};  // [0] the first half, then halves again
    FrameBuffer across;                             // the horizontal pass's result
    FrameBuffer shown;                              // what is shown: eased toward each new blur
    std::chrono::steady_clock::time_point last{};
    bool failed = false;

    // Makes the shader.
    State();

    // Turns the blur off for the session, saying why once.
    void fail(const std::string& error);

    // Sizes `target` to `width` x `height`; false, with the blur turned off, when it cannot be
    // made.
    bool fit(FrameBuffer& target, int width, int height);

    // Copies the window's top `rows` of `width` x `height` into level 0, then each level from the
    // one before, down to `level`. False, with the blur turned off, when a target cannot be made.
    bool downsample(int width, int height, int rows, int level);

    // Blurs level `level` in place with a Gaussian of `sigma` of its texels. False, with the blur
    // turned off, when a target cannot be made.
    bool gaussian(int level, float sigma);

    // Enlarges the blur `out` into the shown target, up to `width` x `rows`, with `shade`: eased
    // toward the new blur over about `ease` seconds, so a flash under the menu fades in and out
    // instead of jumping; a new size or a menu just opened takes it at once. False, with the blur
    // turned off, when the shown target cannot be made.
    bool show(const FrameBuffer& out, int width, int rows, const Shade& shade, float ease);

    // One pass from `from` over all of `to`: `share` of it when some of what `to` holds stays.
    void pass(
        const FrameBuffer& from,
        const FrameBuffer& to,
        const Constants& constants,
        float share = 1.0f
    ) const;

    // What is shown, as a picture of the window's top `rows`.
    [[nodiscard]] Picture picture(int rows) const {
        return {shown.colour_texture(), rows, shown.id(), shown.width(), shown.height()};
    }
};

namespace {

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

}  // namespace

Blur::State::State() {
    std::string error;

    // A shader that fails to build turns the blur off for the session.
    if (!program.build({"Backdrop blur", kVertex, kFragment, kConstants}, error)) {
        fail(error);
    }
}

void Blur::State::fail(const std::string& error) {
    failed = true;
    log::error("the blur is off: {}", error);
}

bool Blur::State::fit(FrameBuffer& target, int width, int height) {
    // A target already this size is kept as it is.
    if (target.id() != 0 && target.width() == width && target.height() == height) {
        return true;
    }

    std::string error;

    // A target that cannot be made turns the blur off.
    if (!target.create_colour(width, height, error)) {
        fail(error);
        return false;
    }

    return true;
}

bool Blur::State::downsample(int width, int height, int rows, int level) {
    int w = width;
    int h = rows;

    // Each level is a half-size copy of the one before it.
    for (int i = 0; i <= level; ++i) {
        w = std::max(1, (w + 1) / 2);
        h = std::max(1, (h + 1) / 2);

        // A target that cannot be made has turned the blur off.
        if (!fit(levels[i], w, h)) {
            return false;
        }

        // The window's top rows first, then each level from the one before.
        const unsigned source = i == 0 ? 0 : levels[i - 1].id();
        const int sx0 = 0;
        const int sy0 = i == 0 ? height - rows : 0;
        const int sx1 = i == 0 ? width : levels[i - 1].width();
        const int sy1 = i == 0 ? height : levels[i - 1].height();

        blit_colour(source, levels[i].id(), {{sx0, sy0}, {sx1, sy1}, {0, 0}, {w, h}, true});
    }

    return true;
}

bool Blur::State::gaussian(int level, float sigma) {
    const FrameBuffer& out = levels[level];

    // The horizontal pass needs a target the size of the level.
    if (!fit(across, out.width(), out.height())) {
        return false;
    }

    Constants constants;

    constants.sigma = sigma;
    constants.texel_step = {1.0f / static_cast<float>(out.width()), 0.0f};
    pass(out, across, constants);
    constants.texel_step = {0.0f, 1.0f / static_cast<float>(out.height())};
    constants.calm = 1.0f;
    pass(across, out, constants);

    return true;
}

bool Blur::State::show(
    const FrameBuffer& out, int width, int rows, const Shade& shade, float ease
) {
    const auto now = std::chrono::steady_clock::now();
    const float since = std::chrono::duration<float>(now - last).count();

    last = now;
    // Shown four times larger, enlarged smoothly: a bilinear enlargement of the small blur to
    // the window showed its texels as squares.
    const int sw = std::min(width, out.width() * 4);
    const int sh = std::min(rows, out.height() * 4);
    const bool fresh = shown.width() != sw || shown.height() != sh || since > 0.25f;

    // A target that cannot be made has turned the blur off.
    if (!fit(shown, sw, sh)) {
        return false;
    }

    Constants constants;

    constants.upscale = 1.0f;
    constants.shade_colour = {shade.r, shade.g, shade.b};
    constants.shade = {shade.top, shade.bottom, shade.side, shade.side_width};
    pass(out, shown, constants, fresh ? 1.0f : 1.0f - std::exp(-since / ease));

    return true;
}

void Blur::State::pass(
    const FrameBuffer& from, const FrameBuffer& to, const Constants& constants, float share
) const {
    const unsigned input = from.colour_texture();
    const bool replace = share >= 1.0f;

    const gpu::Draw draw{
        .program = &program,
        .constants = gpu::constants_of(constants),
        .textures = {&input, 1},
        .blend = replace ? gpu::kReplace : kEase,
        .blend_constant = share,
    };

    gpu::draw_pass(
        {.name = "backdrop blur",
         .target = {to.id(), to.width(), to.height()},
         .contents = replace ? gpu::Contents::Replace : gpu::Contents::Keep},
        {&draw, 1}
    );
}

Blur::Blur() = default;
Blur::~Blur() = default;

bool Blur::ready() {
    // The shader is made on the first blur.
    if (m_state == nullptr) {
        m_state = std::make_unique<State>();
    }

    return !m_state->failed;
}

Picture Blur::blur(int width, int height, int rows, float sigma, const Shade& shade) {
    rows = std::min(rows, height);

    // An empty window strip or no blur has nothing to draw, and after a failure the menu draws
    // without its blur.
    if (width <= 0 || rows <= 0 || !(sigma > 0.0f) || !ready()) {
        return {};
    }

    float left = 0.0f;
    const int level = last_level(sigma, left);

    // A step that cannot make its target has turned the blur off.
    if (!m_state->downsample(width, height, rows, level) || !m_state->gaussian(level, left)
        || !m_state->show(m_state->levels[level], width, rows, shade, 0.1f)) {
        return {};
    }

    return m_state->picture(rows);
}

Picture Blur::small_blur(const Source& source, const SmallBlur& how) {
    // An empty source or copy has nothing to draw, and after a failure there is no blur.
    if (source.width <= 0 || source.height <= 0 || how.width <= 0 || !ready()) {
        return {};
    }

    const int width = std::min(how.width, source.width);
    const int height = std::max(1, width * source.height / source.width);
    FrameBuffer& copy = m_state->levels[0];
    const auto now = std::chrono::steady_clock::now();

    // The last blur of the same shape stays good for a while.
    if (copy.width() == width && copy.height() == height && m_state->shown.id() != 0
        && std::chrono::duration<float>(now - m_state->last).count() < how.every) {
        return m_state->picture(source.height);
    }

    // A target that cannot be made has turned the blur off.
    if (!m_state->fit(copy, width, height)) {
        return {};
    }

    // Straight to the small size: the few pixels this reads are averaged by the Gaussian and the
    // easing, and the frame's size costs nothing.
    blit_colour(
        source.framebuffer,
        copy.id(),
        {{0, 0}, {source.width, source.height}, {0, 0}, {width, height}, true}
    );

    // A step that cannot make its target has turned the blur off.
    if (!m_state->gaussian(0, how.sigma)
        || !m_state->show(copy, source.width, source.height, how.shade, how.ease)) {
        return {};
    }

    return m_state->picture(source.height);
}

void Blur::release() {
    // Nothing was made, so there is nothing to free.
    if (m_state == nullptr) {
        return;
    }

    m_state->program.release();

    // Each level's target goes.
    for (FrameBuffer& level : m_state->levels) {
        level.release();
    }

    m_state->across.release();
    m_state->shown.release();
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
