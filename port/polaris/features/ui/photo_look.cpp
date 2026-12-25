// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's look (photo_look.h): the frame copied into a framebuffer, then drawn back through
// one shader, built once. Two looks are mixed number by number.

#include "polaris/features/ui/photo_look.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <memory>
#include <string>
#include <type_traits>

#include "common/log.h"
#include "polaris/core/frame/colour_transfer.h"
#include "polaris/core/framebuffer.h"
#include "polaris/core/renderer.h"
#include "polaris/features/ui/photo_look_sources.h"
#include "polaris/features/ui/photo_projection.h"
#include "polaris/gpu/draw.h"
#include "polaris/gpu/program.h"

namespace openrac::renderer::ui::photo_look {
namespace {

using shader_sources::renderer_ui_photo_look::kFragment;
using shader_sources::renderer_ui_photo_look::kVertex;

// The shader's constants, in its own order and names (photo_look_sources.h).
struct Constants {
    std::array<float, 2> texel{};
    float aspect = 0.0f;
    float scale = 0.0f;
    std::array<float, 4> tone{};
    std::array<float, 4> colour{};
    std::array<float, 3> grade_r{};
    std::array<float, 3> grade_g{};
    std::array<float, 3> grade_b{};
    std::array<float, 4> grade_curve{};
    std::array<float, 3> grade_lift{};
    std::array<float, 3> grade_gain{};
    std::array<float, 3> shadow_tint{};
    std::array<float, 3> high_tint{};
    std::array<float, 4> hue_bands{};
    std::array<float, 4> hue_warm{};
    std::array<float, 4> mono{};
    std::array<float, 4> mono_tone{};
    std::array<float, 4> film{};
    std::array<float, 4> halation_colour{};
    std::array<float, 2> isolate{};
    std::array<float, 4> finish{};
    std::array<float, 4> blur{};
    std::array<float, 2> focus{};
    std::array<float, 4> light{};
    std::array<float, 3> light_colour{};
    std::array<float, 2> light_dir{};
    std::array<float, 4> bars{};
    float seed = 0.0f;
    std::array<float, 3> panorama{};
};

constexpr std::array kConstants{
    OPENRAC_GPU_CONSTANT(Constants, texel),
    OPENRAC_GPU_CONSTANT(Constants, aspect),
    OPENRAC_GPU_CONSTANT(Constants, scale),
    OPENRAC_GPU_CONSTANT(Constants, tone),
    OPENRAC_GPU_CONSTANT(Constants, colour),
    OPENRAC_GPU_CONSTANT(Constants, grade_r),
    OPENRAC_GPU_CONSTANT(Constants, grade_g),
    OPENRAC_GPU_CONSTANT(Constants, grade_b),
    OPENRAC_GPU_CONSTANT(Constants, grade_curve),
    OPENRAC_GPU_CONSTANT(Constants, grade_lift),
    OPENRAC_GPU_CONSTANT(Constants, grade_gain),
    OPENRAC_GPU_CONSTANT(Constants, shadow_tint),
    OPENRAC_GPU_CONSTANT(Constants, high_tint),
    OPENRAC_GPU_CONSTANT(Constants, hue_bands),
    OPENRAC_GPU_CONSTANT(Constants, hue_warm),
    OPENRAC_GPU_CONSTANT(Constants, mono),
    OPENRAC_GPU_CONSTANT(Constants, mono_tone),
    OPENRAC_GPU_CONSTANT(Constants, film),
    OPENRAC_GPU_CONSTANT(Constants, halation_colour),
    OPENRAC_GPU_CONSTANT(Constants, isolate),
    OPENRAC_GPU_CONSTANT(Constants, finish),
    OPENRAC_GPU_CONSTANT(Constants, blur),
    OPENRAC_GPU_CONSTANT(Constants, focus),
    OPENRAC_GPU_CONSTANT(Constants, light),
    OPENRAC_GPU_CONSTANT(Constants, light_colour),
    OPENRAC_GPU_CONSTANT(Constants, light_dir),
    OPENRAC_GPU_CONSTANT(Constants, bars),
    OPENRAC_GPU_CONSTANT(Constants, seed),
    OPENRAC_GPU_CONSTANT(Constants, panorama),
};

struct State {
    gpu::Program program;
    FrameBuffer copy;  // the picture the shader reads
    bool failed = false;
};

// The look's GPU objects, made by the first apply (ready()) and freed by release(); null before.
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
    if (!state()->program.build({"Photo look", kVertex, kFragment, kConstants}, error)) {
        log::error("photo mode: the look is off: {}", error);
        state()->failed = true;
        return false;
    }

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

// Returns the shader's constants for `look` on a picture `width` x `height`.
Constants constants_for(const Look& look, int width, int height) {
    const Grade& g = look.grade;
    Constants c;

    c.texel = {1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height)};
    c.aspect = static_cast<float>(width) / static_cast<float>(height);
    c.scale = static_cast<float>(height) / 720.0f;
    c.tone = {std::exp2(look.exposure), look.contrast, look.highlights, look.shadows};
    c.colour = {look.saturation, look.temperature, look.tint, 0.0f};
    c.grade_r = {g.matrix[0], g.matrix[1], g.matrix[2]};
    c.grade_g = {g.matrix[3], g.matrix[4], g.matrix[5]};
    c.grade_b = {g.matrix[6], g.matrix[7], g.matrix[8]};
    c.grade_curve = {g.contrast, g.shoulder, g.saturation, g.vibrance};
    c.grade_lift = g.lift;
    c.grade_gain = g.gain;
    c.shadow_tint = g.shadow_tint;
    c.high_tint = g.high_tint;
    c.hue_bands = g.greens_blues;
    c.hue_warm = {g.oranges[0], g.oranges[1], 0.0f, 0.0f};
    c.mono = {g.mono, g.mono_weights[0], g.mono_weights[1], g.mono_weights[2]};
    c.mono_tone = {g.mono_tone[0], g.mono_tone[1], g.mono_tone[2], g.posterize};
    c.film = {g.halation, g.diffusion, g.halftone, g.ink};
    c.halation_colour =
        {g.halation_colour[0], g.halation_colour[1], g.halation_colour[2], g.grain_size};
    c.isolate = {look.isolate_hue, look.isolate};
    c.finish =
        {std::clamp(look.vignette + g.vignette, 0.0f, 1.0f),
         std::clamp(look.grain + g.grain, 0.0f, 1.0f),
         look.sharpen,
         look.aberration};
    c.blur = {look.blur, look.blur_round, look.focus_size, 0.0f};
    c.focus = look.focus;
    c.light = {look.shade, look.light, look.wash, look.glow};
    c.light_colour = look.light_colour;
    c.light_dir = {std::cos(look.light_angle), std::sin(look.light_angle)};
    c.bars = look.bars;
    c.seed = look.seed;
    c.panorama =
        {look.panorama, photo_projection::half_field(look.lens_tangent), look.lens_tangent};

    return c;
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
        framebuffer,
        state()->copy.id(),
        {{x, y}, {x + width, y + height}, {0, 0}, {width, height}, false}
    );

    const unsigned picture = state()->copy.colour_texture();
    const Constants constants = constants_for(look, width, height);

    const gpu::Draw draw{
        .program = &state()->program,
        .constants = gpu::constants_of(constants),
        .textures = {&picture, 1},
    };

    gpu::draw_pass(
        {.name = "photo look",
         .target = {framebuffer, target_width, target_height},
         .viewport = gpu::Rect{x, y, width, height}},
        {&draw, 1}
    );
}

void release() {
    // Never made: nothing to free.
    if (state() == nullptr) {
        return;
    }

    state()->program.release();
    state()->copy.release();
    state().reset();
}

}  // namespace openrac::renderer::ui::photo_look
