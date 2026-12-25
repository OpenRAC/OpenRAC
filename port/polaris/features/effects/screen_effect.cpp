// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Implements screen_effect.h's post passes, with separate input and output textures at every size.
#include "polaris/features/effects/screen_effect.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <vector>

#include "common/log.h"
#include "common/stats.h"
#include "polaris/core/renderer.h"
#include "polaris/gpu/draw.h"
#include "renderer_shaders.h"

namespace openrac::renderer {
namespace {

// The shader's passes (screen_effect.frag `mode`).
constexpr int kCopy = 0;      // the frame, tinted, its pixels under the threshold left black
constexpr int kBlur = 1;      // a 3 x 3 binomial blur, from four bilinear reads
constexpr int kResample = 2;  // one bilinear read: a size from the next
constexpr int kAdd = 3;       // the frame with the blurred copy added
constexpr int kMix = 4;       // the frame mixed toward the blurred copy
constexpr int kLayer = 5;     // one distance layer of that mix, blended over the target

// The game's units: a colour or alpha of 0x80 is 1.0.
constexpr float kUnit = 128.0f;

// The blur passes at each size, as the game's glow builds them (rac3 0x004DDE98, 0x004DE5B0):
// the largest copy blurred again only when the game asks (`blur`), the quarter once more than
// that, the eighth five times (three blurs and two four-tap passes), and the half once more after
// the copy is made large again.
constexpr int kQuarterBlurs = 1;
constexpr int kEighthBlurs = 5;
constexpr int kHalfBlursAfter = 1;
// The second effect (rac3 0x004DF070): the half-size copy blurred twice.
constexpr int kSoftenBlurs = 2;

// The second effect's weight (rac3 0x004DF1B0): the depth turned over, its bits 8 to 14 the alpha
// (0x80 = 1.0), so 0x7F at the farthest, one less each 256 steps of the chip's depth nearer.
constexpr float kFarthestAlpha = 127.0f;
constexpr float kDepthPerAlpha = 256.0f;
// The chip's depth at the game's far plane, and what the near plane is above it (func_003873C0).
constexpr float kChipFar = 32.0f;
constexpr float kChipRange = 16776160.0f;
// The steps the weight is drawn in: triangles at fixed depths, which the depth test cuts by each
// sample, so the target may be multisampled and its depth need not be a texture.
constexpr int kDistanceLayers = 32;

// The distance, in world units, at which the game's planes give the chip's depth `chip`.
float chip_distance(float chip, const ScreenEffect& effect) {
    const float near_z = effect.near_plane;
    const float far_z = effect.far_plane;
    const float share = std::max(0.0f, chip - kChipFar) / kChipRange;

    return near_z * far_z / (share * (far_z - near_z) + near_z);
}

// The bytes of a 0xAABBGGRR colour as 0x80 = 1.0.
std::array<float, 4> channels(std::uint32_t rgba) {
    constexpr int kByte = 8;
    constexpr std::uint32_t kMask = 0xFFu;
    std::array<float, 4> out{};

    // One float per byte, red in the lowest byte.
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<float>((rgba >> (kByte * i)) & kMask) / kUnit;
    }

    return out;
}

// A pass's constants, by the shader's names.
struct PassConstants {
    std::array<float, 4> tint{};
    std::array<float, 2> texel{};
    float threshold = 0.0f;
    float strength = 0.0f;
    float layer_depth = 0.0f;
    int mode = kCopy;
};

constexpr std::array kPassConstants{
    OPENRAC_GPU_CONSTANT(PassConstants, tint),
    OPENRAC_GPU_CONSTANT(PassConstants, texel),
    OPENRAC_GPU_CONSTANT(PassConstants, threshold),
    OPENRAC_GPU_CONSTANT(PassConstants, strength),
    OPENRAC_GPU_CONSTANT(PassConstants, layer_depth),
    OPENRAC_GPU_CONSTANT(PassConstants, mode),
};

// Returns what a pass of `mode` reads of `effect`.
PassConstants constants_for(const ScreenEffect& effect, int mode) {
    return {
        .tint = channels(effect.tint),
        .threshold = static_cast<float>(effect.threshold) / kUnit,
        .strength = static_cast<float>(effect.strength) / kUnit,
        .mode = mode,
    };
}

}  // namespace

ScreenEffects::~ScreenEffects() {
    release();
}

void ScreenEffects::release() {
    m_program.release();
    release_pictures();
    m_retry = {};
    m_failed = false;
}

void ScreenEffects::release_pictures() {
    m_frame.release();

    // Every size gives back both of its buffers and starts again from the first.
    for (Level& level : m_levels) {
        level.buffers[0].release();
        level.buffers[1].release();
        level.current = 0;
    }
}

bool ScreenEffects::size_levels(int width, int height, std::string& error) {
    int w = width;
    int h = height;

    // Each size is half the one before it, down to one pixel.
    for (Level& level : m_levels) {
        w = std::max(1, w / 2);
        h = std::max(1, h / 2);

        // Each size is made again only when the target's changes.
        if (level.width() == w && level.height() == h) {
            continue;
        }

        // A size has two buffers, so each pass reads one and writes the other.
        for (FrameBuffer& buffer : level.buffers) {
            // Without every size the blur has no place to go.
            if (!buffer.create_colour(w, h, error)) {
                return false;
            }
        }

        level.current = 0;
    }

    return true;
}

bool ScreenEffects::build() {
    std::string error;

    // The program is built once, at the first effect.
    if (!m_program
        && !m_program.build(
            {"Screen effects",
             shaders::screen_effect_vert,
             shaders::screen_effect_frag,
             kPassConstants},
            error
        )) {
        log::error("Screen effects disabled: {}", error);
        m_failed = true;
        return false;
    }

    return true;
}

bool ScreenEffects::copy_target(const RenderTarget& target, unsigned readable, std::string& error) {
    // The target as drawn so far: every pass reads this copy, and the last writes the target.
    if (!m_frame.copy_from({readable, target.width, target.height})) {
        error = std::format("no memory for a {}x{} copy of the frame", target.width, target.height);
        return false;
    }

    return size_levels(target.width, target.height, error);
}

void ScreenEffects::pass(int mode, unsigned source, int width, int height, Level& into) {
    const FrameBuffer& out = into.buffers[into.current ^ 1];

    PassConstants constants = constants_for(m_effect, mode);

    constants.texel =
        {1.0f / static_cast<float>(std::max(width, 1)),
         1.0f / static_cast<float>(std::max(height, 1))};
    // The passes read one picture; the shader's other sampler gets it too.
    const std::array textures{source, source};

    const gpu::Draw draw{
        .program = &m_program,
        .constants = gpu::constants_of(constants),
        .textures = textures,
    };

    gpu::draw_pass(
        {.name = "screen effect",
         .target = {out.id(), out.width(), out.height()},
         .contents = gpu::Contents::Replace},
        {&draw, 1}
    );
    into.current ^= 1;
}

void ScreenEffects::blur(Level& level, int times) {
    // Each pass is one blur, from the level's current buffer into its other one.
    for (int i = 0; i < times; ++i) {
        pass(kBlur, level.texture(), level.width(), level.height(), level);
    }
}

void ScreenEffects::resample(const Level& from, Level& into) {
    pass(kResample, from.texture(), from.width(), from.height(), into);
}

void ScreenEffects::put_back(int mode, const RenderTarget& target) {
    const PassConstants constants = constants_for(m_effect, mode);
    const std::array textures{m_frame.id(), m_levels[0].texture()};

    const gpu::Draw draw{
        .program = &m_program,
        .constants = gpu::constants_of(constants),
        .textures = textures,
    };

    gpu::draw_pass({.name = "screen effect", .target = target}, {&draw, 1});
}

void ScreenEffects::mix_by_distance(const RenderTarget& target) {
    const float most = kFarthestAlpha / kUnit * static_cast<float>(m_effect.strength) / kUnit;
    std::vector<PassConstants> layers;
    float before = 0.0f;

    // From the nearest layer to the farthest: each brings what is behind it to its weight.
    for (int layer = 1; layer <= kDistanceLayers; ++layer) {
        const float weight = static_cast<float>(layer) / static_cast<float>(kDistanceLayers);
        // The layer starts where the game's weight is halfway to its own.
        const float middle = weight - 0.5f / static_cast<float>(kDistanceLayers);
        const float chip = kFarthestAlpha * (1.0f - middle) * kDepthPerAlpha;

        // In front of the effect's depth the game clears the weight.
        if (chip > static_cast<float>(m_effect.depth)) {
            continue;
        }

        const float now = std::min(most * weight, 1.0f);
        PassConstants& constants = layers.emplace_back(constants_for(m_effect, kLayer));

        constants.layer_depth =
            target.depth_lens[1] / chip_distance(chip, m_effect) - target.depth_lens[0];
        // What is left of the frame goes from 1 - before to 1 - now.
        constants.strength = before < 1.0f ? 1.0f - (1.0f - now) / (1.0f - before) : 0.0f;
        before = now;
    }

    const unsigned blurred = m_levels[0].texture();
    const std::array textures{blurred, blurred};
    std::vector<gpu::Draw> draws;

    // A layer covers what is at its distance or behind it.
    for (const PassConstants& constants : layers) {
        draws.push_back(
            {.program = &m_program,
             .constants = gpu::constants_of(constants),
             .textures = textures,
             .blend = gpu::kOver,
             .depth = gpu::Compare::GreaterEqual}
        );
    }

    gpu::draw_pass({.name = "screen effect", .target = target}, draws);
}

void ScreenEffects::draw_effect(const ScreenEffect& effect, const RenderTarget& target) {
    auto& [half, quarter, eighth] = m_levels;

    // The glow: its pixels shrunk and blurred down to an eighth, made large again and added.
    if (effect.kind == ScreenEffectKind::Glow) {
        pass(kCopy, m_frame.id(), target.width, target.height, half);
        blur(half, effect.blur);
        resample(half, quarter);
        blur(quarter, kQuarterBlurs + (effect.blur != 0 ? 1 : 0));
        resample(quarter, eighth);
        blur(eighth, kEighthBlurs);
        resample(eighth, quarter);
        resample(quarter, half);
        blur(half, kHalfBlursAfter);
        put_back(kAdd, target);
    } else {
        // A depth to weigh by but no world in the target: nothing lies behind it.
        if (effect.depth != 0 && target.depth_lens[1] <= 0.0f) {
            return;
        }

        // The second effect: the whole frame at half size, blurred, mixed back.
        pass(kResample, m_frame.id(), target.width, target.height, half);
        blur(half, kSoftenBlurs + effect.blur);

        // By distance where the game gives a depth, else over the whole frame.
        if (effect.depth != 0) {
            mix_by_distance(target);
        } else {
            put_back(kMix, target);
        }
    }
}

void ScreenEffects::apply(
    const ScreenEffect& effect,
    const RenderTarget& target,
    unsigned readable,
    gpu::AllocationRetry::Clock::time_point now
) {
    // Nothing to put back, or a program that would not build, draws nothing.
    if (m_failed || effect.kind == ScreenEffectKind::None || target.width <= 0
        || target.height <= 0) {
        return;
    }

    // After a refusal the effect is left out for a while: each try can hold the frame up.
    if (!m_retry.due(now) || !build()) {
        return;
    }

    const stats::Scope timing("Screen effect", stats::kGpu);

    std::string error;

    // Without all of its pictures the effect is left out, and the memory of the others given back.
    if (!copy_target(target, readable, error)) {
        release_pictures();

        // One line for the whole stretch without the effects.
        if (m_retry.refused(now)) {
            log::warn(
                "screen effects left out: {}; a lower render scale or anti-aliasing frees memory",
                error
            );
        }

        return;
    }

    // The effects were left out before and are drawn from now on.
    if (m_retry.made()) {
        log::info("screen effects are drawn again");
    }

    m_effect = effect;
    draw_effect(effect, target);
}

}  // namespace openrac::renderer
