// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The images the game moves between its memory and the GS outside the display list, a slice of
// frontend/state.h: the images it sends (upload_image), kept for every renderer made, and the
// frame it reads back (store_image), answered from the last frame drawn with its world in, scaled
// to the chip's pixels.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "common/env.h"
#include "common/log.h"
#include "frontend.h"
#include "game/common/frontend/state.h"
#include "renderer/direct/direct.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/gl.h"
#include "renderer/textures/texture_pool.h"
#include "scene/screenshot.h"

namespace openrac::frontend {

void upload_image(
    std::uint32_t base,
    std::uint32_t width_units,
    std::uint8_t psm,
    std::uint32_t x,
    std::uint32_t y,
    std::uint32_t width,
    std::uint32_t height,
    std::span<const std::uint8_t> pixels
) {
    if (!g) {
        return;
    }

    log::debug(
        "library image to block {:#x} width {} psm {:#x} at {},{} size {}x{}",
        base,
        width_units,
        psm,
        x,
        y,
        width,
        height
    );
    renderer::ImageUpload image;

    image.dbp = base;
    image.dbw = width_units;
    image.dpsm = psm;
    image.x = x;
    image.y = y;
    image.width = width;
    image.height = height;
    image.data.assign(pixels.begin(), pixels.end());
    // A later image to the same rectangle replaces the earlier one.
    std::erase_if(g->images, [&](const renderer::ImageUpload& old) {
        return old.dbp == base && old.dpsm == psm && old.x == x && old.y == y && old.width == width
               && old.height == height;
    });

    if (render_pending()) {
        g->pending_images.push_back(image);
    } else if (g->render.renderer) {
        run_graphics([&] { g->render.renderer->textures().upload(image); });
    }

    if (g->render.profile->images_outlast_list()) {
        g->images_after_list.push_back(image);
    }

    g->images.push_back(std::move(image));
}

void upload_picture(
    std::uint32_t base,
    std::uint32_t width_units,
    std::uint32_t width,
    std::uint32_t height,
    std::span<const std::uint8_t> pixels
) {
    // The pool's pictures are read by the render thread: set with no frame being drawn. Not an
    // upload_image: a movie frame each blank would be hashed, converted and given a new texture.
    if (!g || !finish_render()) {
        return;
    }

    if (g->render.renderer) {
        run_graphics([&] {
            g->render.renderer->textures().set_picture(
                base, width_units, static_cast<int>(width), static_cast<int>(height), pixels
            );
        });
    }
}

void forget_picture(std::uint32_t base) {
    if (!g || !finish_render()) {
        return;
    }

    if (g->render.renderer) {
        run_graphics([=] { g->render.renderer->textures().forget_picture(base); });
    }
}

namespace {

// The draw buffer as the game left it: the last frame with its world in, or null.
const renderer::FrameBuffer* world_source() {
    const renderer::FrameBuffer* source = g && g->render.last_world.id() != 0
                                              ? &g->render.last_world
                                          : g ? &g->render.frame
                                              : nullptr;

    return source != nullptr && source->id() != 0 && source->width() > 0 ? source : nullptr;
}

// Copies `source` into the frame snapshot (renderer::g_frame_snapshot), at its full resolution, on
// the graphics thread; `rgba`, when given, its pixels too (rows top first).
void keep_world(const renderer::FrameBuffer& source, std::vector<std::uint8_t>* rgba) {
    run_graphics([&] {
        using namespace openrac::gl;
        renderer::FrameSnapshot& snap = renderer::g_frame_snapshot;
        snap.answered.clear();

        if (snap.texture == 0) {
            glGenTextures(1, &snap.texture);
        }
        glBindTexture(GL_TEXTURE_2D, snap.texture);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, source.resolved());

        if (snap.width != source.width() || snap.height != source.height()) {
            snap.width = source.width();
            snap.height = source.height();
            glTexImage2D(
                GL_TEXTURE_2D,
                0,
                GL_RGBA8,
                snap.width,
                snap.height,
                0,
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                nullptr
            );
        }
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, snap.width, snap.height);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);

        if (rgba != nullptr) {
            *rgba = source.read_rgba();
        }
    });
}

}  // namespace

namespace recorder {

void snapshot_world(std::uint32_t id) {
    // The picture must be the completed frame's, with its retained world image.
    if (!g || id == 0 || !finish_render()) {
        return;
    }

    const renderer::FrameBuffer* source = world_source();

    if (source == nullptr) {
        return;
    }

    keep_world(*source, nullptr);
    renderer::g_frame_snapshot.picture = id;
}

}  // namespace recorder

bool store_image(
    std::uint32_t base,
    std::uint32_t width_units,
    std::uint8_t psm,
    int x,
    int y,
    int width,
    int height,
    std::span<std::uint8_t> out
) {
    // Readbacks must see the completed snapshot, including its retained world image.
    if (!finish_render()) {
        return false;
    }

    int fx = 0;
    int fy = 0;
    const renderer::FrameBuffer* source = world_source();

    if (source == nullptr || psm != 0 || !renderer::frame_pixel(base, width_units, x, y, fx, fy)) {
        return false;
    }

    // The last frame drawn, read once per frame however many strips the game reads: kept at full
    // resolution for drawing it back, and scaled to the chip's 512 x (the draw buffer's lines) for the answer.
    static std::uint64_t read_at = ~0ull;
    static std::vector<std::uint8_t> chip;  // 512 x the draw buffer's lines, RGBA, top row first
    constexpr int kChipWidth = 512;
    const int lines = renderer::g_draw_buffer_lines;

    if (read_at != g->index) {
        std::vector<std::uint8_t> full;

        keep_world(*source, &full);
        renderer::g_frame_snapshot.picture = 0;
        read_at = g->index;
        const int fw = source->width();
        const int fh = source->height();

        chip.assign(static_cast<std::size_t>(kChipWidth) * lines * 4, 0);

        for (int cy = 0; cy < lines; ++cy) {
            const int sy = std::min(fh - 1, (2 * cy + 1) * fh / (2 * lines));

            for (int cx = 0; cx < kChipWidth; ++cx) {
                const int sx = std::min(fw - 1, (2 * cx + 1) * fw / (2 * kChipWidth));
                const std::uint8_t* p = full.data() + (static_cast<std::size_t>(sy) * fw + sx) * 4;

                std::uint8_t* q =
                    chip.data() + (static_cast<std::size_t>(cy) * kChipWidth + cx) * 4;
                q[0] = p[0];
                q[1] = p[1];
                q[2] = p[2];
                q[3] = 0x80;
            }
        }

        // OPENRAC_DUMP_SNAPSHOT=FILE.png: the answer, as the game gets it.
        if (const std::optional<std::string> dump = env_string(env::Var::DumpSnapshot)) {
            scene::write_png(*dump, kChipWidth, lines, chip);
            log::info("frame read back at window frame {}, written to {}", g->index, *dump);
        }
    }

    for (int r = 0; r < height; ++r) {
        for (int c = 0; c < width; ++c) {
            std::uint8_t* q = out.data() + (static_cast<std::size_t>(r) * width + c) * 4;

            if (renderer::frame_pixel(base, width_units, x + c, y + r, fx, fy)) {
                std::memcpy(
                    q, chip.data() + (static_cast<std::size_t>(fy) * kChipWidth + fx) * 4, 4
                );
            } else {
                std::memset(q, 0, 4);
            }
        }
    }

    renderer::g_frame_snapshot.answered.push_back(renderer::hash_bytes(out.data(), out.size()));

    return true;
}

}  // namespace openrac::frontend
