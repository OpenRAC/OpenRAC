// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "renderer/ui/photo_look.h"

#include <cmath>
#include <memory>
#include <string>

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
        log::error("Photo mode's look is off: {}", error);
        s->failed = true;
        return false;
    }
    glGenVertexArrays(1, &s->vao);
    return true;
}

// Sets the shader's uniforms from `look` for a picture `width` x `height`.
void set_uniforms(const Look& look, int width, int height) {
    const auto at = [](const char* name) {
        return s->shader.uniform(name);
    };
    glUniform2f(at("texel"), 1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height));
    glUniform1f(at("aspect"), static_cast<float>(width) / static_cast<float>(height));
    glUniform4f(at("tone"), std::exp2(look.exposure), look.contrast, look.highlights, look.shadows);
    glUniform4f(at("colour"), look.saturation, look.temperature, look.tint, look.filter_strength);
    const auto& m = look.filter_matrix;
    glUniform3f(at("filter_r"), m[0], m[1], m[2]);
    glUniform3f(at("filter_g"), m[3], m[4], m[5]);
    glUniform3f(at("filter_b"), m[6], m[7], m[8]);
    glUniform4f(
        at("filter_extra"),
        look.filter_add[0],
        look.filter_add[1],
        look.filter_add[2],
        look.filter_grey
    );
    glUniform2f(at("filter_more"), look.filter_fade, look.filter_posterize);
    glUniform2f(at("isolate"), look.isolate_hue, look.isolate_hue >= 0.0f ? 1.0f : 0.0f);
    glUniform4f(at("finish"), look.vignette, look.grain, look.sharpen, look.aberration);
    glUniform4f(
        at("blur"), static_cast<float>(look.blur), look.blur_strength, look.focus_size, 0.0f
    );
    glUniform2f(at("focus"), look.focus[0], look.focus[1]);
    glUniform4f(at("light"), look.shade, look.light, look.wash, look.glow);
    glUniform3f(
        at("light_colour"), look.light_colour[0], look.light_colour[1], look.light_colour[2]
    );
    glUniform2f(at("light_dir"), std::cos(look.light_angle), std::sin(look.light_angle));
    glUniform4f(at("bars"), look.bars[0], look.bars[1], look.bars[2], look.bars[3]);
    glUniform4f(
        at("border"),
        look.border_colour[0],
        look.border_colour[1],
        look.border_colour[2],
        look.border
    );
    glUniform1f(at("seed"), look.seed);
}

}  // namespace

bool neutral(const Look& look) {
    const Look none;
    const bool filter_off = look.filter_strength <= 0.0f;
    return look.exposure == none.exposure && look.contrast == none.contrast
           && look.highlights == none.highlights && look.shadows == none.shadows
           && look.saturation == none.saturation && look.temperature == none.temperature
           && look.tint == none.tint && filter_off && look.isolate_hue < 0.0f
           && look.vignette == 0.0f && look.grain == 0.0f && look.sharpen == 0.0f
           && look.aberration == 0.0f && look.blur == 0 && look.shade == 0.0f && look.light == 0.0f
           && look.light_colour == none.light_colour && look.wash == 0.0f && look.glow == 0.0f
           && look.bars == none.bars && look.border == 0.0f;
}

void apply(
    int window_width, int window_height, int x, int y, int width, int height, const Look& look
) {
    // Nothing to change, nothing to draw on, or no shader.
    if (neutral(look) || width <= 0 || height <= 0 || !ready()) {
        return;
    }
    // Without a copy to read, the picture stays as the game drew it.
    if (!fit(s->copy, width, height)) {
        s->failed = true;
        log::error("Photo mode's look is off: its framebuffer is incomplete");
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return;
    }
    blit_colour(
        "photo look copy",
        0,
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
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(x, y, width, height);
    const RasterTexture input{s->copy.texture};
    raster_pass(
        "photo look",
        {0, window_width, window_height},
        {{}, {&input, 1}, ColourAttachments::Colour},
        [&] {
            glViewport(x, y, width, height);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
    );
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindVertexArray(0);
    glViewport(0, 0, window_width, window_height);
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
