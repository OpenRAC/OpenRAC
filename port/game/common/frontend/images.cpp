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

// NOLINTNEXTLINE(readability-function-size): eight parameters, as frontend.h declares it for its callers outside this pass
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
    // No frontend runs (a test, or before the window opens), so there is nothing to send to.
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

    // A frame being drawn holds the pool; the image waits for the render to finish.
    if (render_pending()) {
        g->pending_images.push_back(image);
    } else if (g->render.renderer) {
        // With no frame in flight, the image goes to the pool at once.
        run_graphics([&] { g->render.renderer->textures().upload(image); });
    }

    // Some games draw the image again after the next display list; the profile keeps it for then.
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

    // With no renderer yet there is no pool; the picture is lost until the game sends it again.
    if (g->render.renderer) {
        run_graphics([&] {
            g->render.renderer->textures().set_picture(
                base, width_units, static_cast<int>(width), static_cast<int>(height), pixels
            );
        });
    }
}

void forget_picture(std::uint32_t base) {
    // The pool's pictures are read by the render thread: forgotten with no frame being drawn.
    if (!g || !finish_render()) {
        return;
    }

    // With no renderer there is no picture to forget.
    if (g->render.renderer) {
        run_graphics([=] { g->render.renderer->textures().forget_picture(base); });
    }
}

namespace {

// The draw buffer as the game left it: the last frame with its world in, or null.
const renderer::FrameBuffer* world_source() {
    const renderer::FrameBuffer* source = nullptr;

    // The last frame with its world in, else the frame as drawn; none without a frontend.
    if (g && g->render.last_world.id() != 0) {
        source = &g->render.last_world;
    } else if (g) {
        source = &g->render.frame;
    }

    return source != nullptr && source->id() != 0 && source->width() > 0 ? source : nullptr;
}

// Copies `source` into the frame snapshot (renderer::g_frame_snapshot), at its full resolution, on
// the graphics thread; `rgba`, when given, its pixels too (rows top first).
void keep_world(const renderer::FrameBuffer& source, std::vector<std::uint8_t>* rgba) {
    run_graphics([&] {
        using namespace openrac::gl;
        renderer::FrameSnapshot& snap = renderer::g_frame_snapshot;
        snap.answered.clear();

        // The snapshot's texture is made the first time a frame is kept.
        if (snap.texture == 0) {
            glGenTextures(1, &snap.texture);
        }
        glBindTexture(GL_TEXTURE_2D, snap.texture);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, source.resolved());

        // A frame of a new size needs the texture made again at that size.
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

        // The caller wants the pixels too, for the chip's copy.
        if (rgba != nullptr) {
            *rgba = source.read_rgba();
        }
    });
}

// The chip's width in pixels, which store_image answers reads at.
constexpr int kChipWidth = 512;

// Keeps `source` as the frame snapshot and scales it into `chip`: kChipWidth x `lines`, RGBA, top
// row first. OPENRAC_DUMP_SNAPSHOT=FILE.png writes the chip's copy, as the game gets it.
void keep_chip(const renderer::FrameBuffer& source, int lines, std::vector<std::uint8_t>& chip) {
    std::vector<std::uint8_t> full;

    keep_world(source, &full);
    renderer::g_frame_snapshot.picture = 0;
    const int fw = source.width();
    const int fh = source.height();

    chip.assign(static_cast<std::size_t>(kChipWidth) * lines * 4, 0);

    // Each chip pixel (4 bytes, RGBA) takes the frame pixel at its centre: (2 * cy + 1) / 2.
    for (int cy = 0; cy < lines; ++cy) {
        const int sy = std::min(fh - 1, (2 * cy + 1) * fh / (2 * lines));

        // The same along the row.
        for (int cx = 0; cx < kChipWidth; ++cx) {
            const int sx = std::min(fw - 1, (2 * cx + 1) * fw / (2 * kChipWidth));
            const std::uint8_t* p = full.data() + (static_cast<std::size_t>(sy) * fw + sx) * 4;

            std::uint8_t* q = chip.data() + (static_cast<std::size_t>(cy) * kChipWidth + cx) * 4;

            q[0] = p[0];
            q[1] = p[1];
            q[2] = p[2];
            q[3] = 0x80;  // the GS's full alpha (assumed)
        }
    }

    // OPENRAC_DUMP_SNAPSHOT=FILE.png: the answer, as the game gets it.
    if (const std::optional<std::string> dump = env_string(env::Var::DumpSnapshot)) {
        scene::write_png(*dump, kChipWidth, lines, chip);
        log::info("frame read back at window frame {}, written to {}", g->index, *dump);
    }
}

}  // namespace

namespace recorder {

void snapshot_world(std::uint32_t id) {
    // The picture must be the completed frame's, with its retained world image.
    if (!g || id == 0 || !finish_render()) {
        return;
    }

    const renderer::FrameBuffer* source = world_source();

    // No frame has been drawn with a world in it yet.
    if (source == nullptr) {
        return;
    }

    keep_world(*source, nullptr);
    renderer::g_frame_snapshot.picture = id;
}

}  // namespace recorder

// NOLINTNEXTLINE(readability-function-size): eight parameters, as frontend.h declares it for its callers outside this pass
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

    // Only 32-bit and 24-bit reads inside the draw buffer are answered; psm 0 is PSMCT32 (assumed)
    // and 1 PSMCT24, three bytes a pixel (Deadlocked's pause menu reads its frame back once and
    // puts it back in its draw buffer, under its darkening, every tick).
    if (source == nullptr || (psm != 0 && psm != 1)
        || !renderer::frame_pixel(base, width_units, x, y, fx, fy)) {
        return false;
    }

    // The last frame drawn, read once per frame however many strips the game reads: kept at full
    // resolution for drawing it back, and scaled to the chip's 512 x (the draw buffer's lines) for the answer.
    static std::uint64_t read_at = ~0ull;
    static std::vector<std::uint8_t> chip;  // 512 x the draw buffer's lines, RGBA, top row first
    const int lines = renderer::g_draw_buffer_lines;

    // A window frame's first read keeps the frame and makes the chip's copy; later strips reuse it.
    if (read_at != g->index) {
        keep_chip(*source, lines, chip);
        read_at = g->index;
    }

    // Each pixel asked for comes from the chip's copy, at the place frame_pixel maps it to.
    const std::size_t pixel = psm == 1 ? 3 : 4;

    // Each row of the rectangle asked for.
    for (int r = 0; r < height; ++r) {
        // The row's pixels, 4 bytes (RGBA) or 3 (RGB) each.
        for (int c = 0; c < width; ++c) {
            std::uint8_t* q = out.data() + (static_cast<std::size_t>(r) * width + c) * pixel;

            // A pixel outside the draw buffer reads as zero.
            if (renderer::frame_pixel(base, width_units, x + c, y + r, fx, fy)) {
                std::memcpy(
                    q, chip.data() + (static_cast<std::size_t>(fy) * kChipWidth + fx) * 4, pixel
                );
            } else {
                std::memset(q, 0, pixel);
            }
        }
    }

    renderer::g_frame_snapshot.answered.push_back(renderer::hash_bytes(out.data(), out.size()));

    return true;
}

}  // namespace openrac::frontend
