// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Implements screen_effect.h's post passes, with separate input and output textures at every size.
#include "renderer/effects/screen_effect.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "common/log.h"
#include "common/stats.h"
#include "renderer/frame/raster_pass.h"
#include "renderer/gl/gl.h"
#include "renderer/renderer.h"
#include "renderer_shaders.h"

namespace openrac::renderer {
using namespace openrac::gl;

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

}  // namespace

ScreenEffects::~ScreenEffects() {
    release();
}

void ScreenEffects::release() {
    m_shader.release();

    // The vertex array and the frame's copy exist only once an effect has run.
    if (m_vao != 0) {
        glDeleteVertexArrays(1, &m_vao);
        m_vao = 0;
    }

    // The same for the frame's copy.
    if (m_frame != 0) {
        glDeleteTextures(1, &m_frame);
        m_frame = 0;
    }

    m_frame_width = m_frame_height = 0;

    // Every size gives back both of its buffers and starts again from the first.
    for (Level& level : m_levels) {
        level.buffers[0].release();
        level.buffers[1].release();
        level.current = 0;
    }

    m_failed = false;
}

void ScreenEffects::size_frame(int width, int height) {
    // The frame's copy follows the target's size.
    if (m_frame == 0 || m_frame_width != width || m_frame_height != height) {
        // The texture name is made once; a new size only reallocates its storage.
        if (m_frame == 0) {
            glGenTextures(1, &m_frame);
        }

        glBindTexture(GL_TEXTURE_2D, m_frame);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr
        );
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(GL_LINEAR));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(GL_LINEAR));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, static_cast<GLint>(GL_CLAMP_TO_EDGE));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, static_cast<GLint>(GL_CLAMP_TO_EDGE));
        m_frame_width = width;
        m_frame_height = height;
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
            // A buffer that cannot be made turns the effects off.
            if (!buffer.create_colour(w, h, error)) {
                log::error("Screen effects disabled: {}", error);
                m_failed = true;
                return false;
            }
        }

        level.current = 0;
    }

    return true;
}

bool ScreenEffects::prepare(int width, int height) {
    std::string error;

    // The program is built once, at the first effect.
    if (!m_shader.id()
        && !m_shader.build(
            "Screen effects", shaders::screen_effect_vert, shaders::screen_effect_frag, error
        )) {
        log::error("Screen effects disabled: {}", error);
        m_failed = true;
        return false;
    }

    // The passes have no vertex buffers, but GL core needs a bound vertex array.
    if (m_vao == 0) {
        glGenVertexArrays(1, &m_vao);
    }

    size_frame(width, height);

    return size_levels(width, height, error);
}

void ScreenEffects::pass(int mode, unsigned source, int width, int height, Level& into) {
    const FrameBuffer& out = into.buffers[into.current ^ 1];

    glBindFramebuffer(GL_FRAMEBUFFER, out.id());
    glViewport(0, 0, out.width(), out.height());
    // Both samplers belong to one program; an unused sampler must not retain the next blur output.
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, source);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, source);
    glUniform1i(m_shader.uniform("mode"), mode);
    glUniform2f(
        m_shader.uniform("texel"),
        1.0f / static_cast<float>(std::max(width, 1)),
        1.0f / static_cast<float>(std::max(height, 1))
    );
    const RasterTexture read{source};
    const RenderTarget target{out.id(), out.width(), out.height()};

    raster_pass("screen effect", target, {{}, {&read, 1}, ColourAttachments::ColourOverwrite}, [] {
        glDrawArrays(GL_TRIANGLES, 0, 3);
    });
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
    const Level& half = m_levels[0];

    glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
    glViewport(0, 0, target.width, target.height);
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, half.texture());
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_frame);
    glUniform1i(m_shader.uniform("mode"), mode);
    glUniform1f(m_shader.uniform("strength"), static_cast<float>(m_effect.strength) / kUnit);
    const RasterTexture reads[]{{m_frame}, {half.texture()}};

    raster_pass("screen effect", target, {{}, reads, ColourAttachments::Colour}, [] {
        glDrawArrays(GL_TRIANGLES, 0, 3);
    });
}

void ScreenEffects::mix_by_distance(const RenderTarget& target) {
    const unsigned blurred = m_levels[0].texture();

    glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
    glViewport(0, 0, target.width, target.height);
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, blurred);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, blurred);
    glUniform1i(m_shader.uniform("mode"), kLayer);
    // The world's depth is reversed: a layer covers what is at its distance or behind it.
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
    const RasterTexture read{blurred};

    raster_pass("screen effect", target, {{}, {&read, 1}, ColourAttachments::ColourDepthRead}, [&] {
        const float most = kFarthestAlpha / kUnit * static_cast<float>(m_effect.strength) / kUnit;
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
            const float distance = chip_distance(chip, m_effect);

            glUniform1f(
                m_shader.uniform("layer_depth"),
                target.depth_lens[1] / distance - target.depth_lens[0]
            );
            // What is left of the frame goes from 1 - before to 1 - now.
            glUniform1f(
                m_shader.uniform("strength"),
                before < 1.0f ? 1.0f - (1.0f - now) / (1.0f - before) : 0.0f
            );
            glDrawArrays(GL_TRIANGLES, 0, 3);
            before = now;
        }
    });
    glUniform1f(m_shader.uniform("layer_depth"), 0.0f);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
}

void ScreenEffects::copy_frame(const RenderTarget& target, unsigned readable) {
    // World renderers may leave another unit active; the post pass owns only units zero and one.
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_frame);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, readable);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, target.width, target.height);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
}

void ScreenEffects::bind_state(const ScreenEffect& effect) {
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    // The 2D renderer's samplers would override the copies' own linear, clamped reads.
    glBindSampler(0, 0);
    glBindSampler(1, 0);
    glBindVertexArray(m_vao);
    m_shader.use();
    glUniform1i(m_shader.uniform("tex_T0"), 0);
    glUniform1i(m_shader.uniform("tex_T1"), 1);
    glUniform1f(m_shader.uniform("layer_depth"), 0.0f);
    const std::array<float, 4> tint = channels(effect.tint);

    glUniform4f(m_shader.uniform("tint"), tint[0], tint[1], tint[2], tint[3]);
    glUniform1f(m_shader.uniform("threshold"), static_cast<float>(effect.threshold) / kUnit);
}

void ScreenEffects::draw_effect(const ScreenEffect& effect, const RenderTarget& target) {
    auto& [half, quarter, eighth] = m_levels;

    // The glow: its pixels shrunk and blurred down to an eighth, made large again and added.
    if (effect.kind == ScreenEffectKind::Glow) {
        pass(kCopy, m_frame, target.width, target.height, half);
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
        pass(kResample, m_frame, target.width, target.height, half);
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
    const ScreenEffect& effect, const RenderTarget& target, unsigned readable
) {
    // Nothing to put back, or a program that would not build, draws nothing.
    if (m_failed || effect.kind == ScreenEffectKind::None || target.width <= 0
        || target.height <= 0) {
        return;
    }

    // Resource creation must not overwrite a texture unit owned by the preceding world renderer.
    glActiveTexture(GL_TEXTURE0);

    // prepare() logs creation failures and latches them until release().
    if (!prepare(target.width, target.height)) {
        return;
    }

    const stats::Scope timing("Screen effect", stats::kGpu);

    m_effect = effect;
    // The target as drawn so far: every pass reads this copy, and the last writes the target.
    copy_frame(target, readable);

    bind_state(effect);
    draw_effect(effect, target);
    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
}

}  // namespace openrac::renderer
