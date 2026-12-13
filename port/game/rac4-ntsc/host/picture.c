/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Ratchet: Deadlocked's full-screen pictures, drawn natively through the frame recorder (modeled on
 * rac3-pal/host/picture.c). func_004E7E58 (main.elf) and func_L00_00679840 (levels) upload a 32-bit
 * RGBA picture from EE memory in 512x32 PSMCT32 strips and return its TEX0:
 * - Main menu (func_00437EB0): 512x416 Dreadzone stadium artwork into the active draw buffer
 *   (*(0x001DFCF4) = 0x001E8000, FBP 0xF4, block 0x1E80).
 * - Loading screen (func_004F5700 / func_L00_006878C8): 512x512 artwork into *(0x001DFCF4).
 * - Off-screen texture uploads (e.g. func_0054C8B0 -> 0x00300000): write to texture VRAM and are
 *   later sampled by textured sprites, so they fall through to the game's GS transfers.
 *
 * In a picture wider than 4:3, the sides are filled with a shrunk, blurred, darkened backdrop
 * drawn under the picture over the whole window. */
#include <stdint.h>
#include <string.h>

#include "openrac/frame.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"

int func_004E7E58__game(int pixels, int frame, int width, int height);
int func_L00_00679840__game(int pixels, int frame, int width, int height);

/* The active draw buffer's GS byte address (0x001E8000 on NTSC-U, FBP 0xF4, block 0x1E80). */
#define DRAW_BUFFER_ADDR 0x001DFCF4u
/* Display list write cursor: main.elf and level 0's relocated copy. */
#define MAIN_LIST_CURSOR 0x00221E20u
#define LEVEL_LIST_CURSOR OPENRAC_LDATA(0, 0x00222EE0u)

#define BACKDROP_PICTURE 0x52340002u
#define BACKDROP_SHRINK 8
#define BACKDROP_WIDTH (512 / BACKDROP_SHRINK)
#define BACKDROP_HEIGHT (512 / BACKDROP_SHRINK)
#define BACKDROP_LIGHT 224

static int s_backdrop_rows;
static uint32_t s_backdrop_hash;
static uint8_t s_backdrop[BACKDROP_WIDTH * BACKDROP_HEIGHT * 4];

static uint32_t picture_hash(const uint8_t* p, uint32_t bytes) {
    uint32_t h = 2166136261u;

    for (uint32_t k = 0; k < bytes; k += 4u * 61u) {
        uint32_t w;

        memcpy(&w, p + k, sizeof w);
        h = (h ^ w) * 16777619u;
    }

    return h;
}

static uint64_t picture_tex0(uint32_t frame, int width, int height) {
    uint64_t tw = 0, th = 0;

    while ((1 << tw) < width) {
        tw++;
    }

    while ((1 << th) < height) {
        th++;
    }

    return (uint64_t)((frame >> 8) & 0x3FFFu) | ((uint64_t)((width >> 6) & 0x3F) << 14) | (tw << 26)
           | (th << 30) | (1ull << 34);
}

static int make_backdrop(const uint8_t* from, int lines) {
    static int sums[BACKDROP_HEIGHT][BACKDROP_WIDTH][3];
    static int pass[BACKDROP_HEIGHT][BACKDROP_WIDTH][3];
    const int rows = (lines + BACKDROP_SHRINK - 1) / BACKDROP_SHRINK;

    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < BACKDROP_WIDTH; ++x) {
            int r = 0, g = 0, b = 0, n = 0;

            for (int py = y * BACKDROP_SHRINK; py < (y + 1) * BACKDROP_SHRINK && py < lines; ++py) {
                const uint8_t* p = from + ((size_t)py * 512u + (size_t)x * BACKDROP_SHRINK) * 4u;

                for (int px = 0; px < BACKDROP_SHRINK; ++px, p += 4, ++n) {
                    r += p[0];
                    g += p[1];
                    b += p[2];
                }
            }

            sums[y][x][0] = r / n;
            sums[y][x][1] = g / n;
            sums[y][x][2] = b / n;
        }
    }

    for (int round = 0; round < 3; ++round) {
        for (int y = 0; y < rows; ++y) {
            for (int x = 0; x < BACKDROP_WIDTH; ++x) {
                const int l = x > 0 ? x - 1 : x;
                const int r = x + 1 < BACKDROP_WIDTH ? x + 1 : x;

                for (int c = 0; c < 3; ++c) {
                    pass[y][x][c] = (sums[y][l][c] + sums[y][x][c] * 2 + sums[y][r][c]) / 4;
                }
            }
        }

        for (int y = 0; y < rows; ++y) {
            const int u = y > 0 ? y - 1 : y;
            const int d = y + 1 < rows ? y + 1 : y;

            for (int x = 0; x < BACKDROP_WIDTH; ++x) {
                for (int c = 0; c < 3; ++c) {
                    sums[y][x][c] = (pass[u][x][c] + pass[y][x][c] * 2 + pass[d][x][c]) / 4;
                }
            }
        }
    }

    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < BACKDROP_WIDTH; ++x) {
            uint8_t* p = s_backdrop + ((size_t)y * BACKDROP_WIDTH + (size_t)x) * 4u;

            for (int c = 0; c < 3; ++c) {
                p[c] = (uint8_t)(sums[y][x][c] * BACKDROP_LIGHT / 256);
            }

            p[3] = 0x80;
        }
    }

    return rows;
}

static int draw_picture(
    gaddr cursor, int pixels, int frame, int width, int height, uint64_t* tex0_out
) {
    if (!openrac_frame_native() || width <= 0 || height <= 0 || width > 1024 || height > 1024) {
        return 0;
    }

    /* Only intercept uploads targeting the active draw framebuffer; off-screen VRAM uploads (such
     * as 0x00300000 in func_0054C8B0) must still run the game's GS transfers. */
    if ((uint32_t)frame != GREF(uint32_t, DRAW_BUFFER_ADDR)) {
        return 0;
    }

    const gaddr src = openrac_guest_ram_address((gaddr)(uint32_t)pixels);
    const uint32_t bytes = (uint32_t)width * (uint32_t)height * 4u;

    if (src == 0 || bytes > openrac_guest_ram_size || src > openrac_guest_ram_size - bytes) {
        return 0;
    }

    openrac_frame_anchor_at(cursor);
    const float wider = openrac_game_picture_wider();

    if (wider > 1.001f && width == 512 && height <= BACKDROP_HEIGHT * BACKDROP_SHRINK) {
        const uint8_t* rgba = (const uint8_t*)G(src);
        const uint32_t hash = picture_hash(rgba, bytes);

        if (s_backdrop_rows == 0 || s_backdrop_hash != hash) {
            s_backdrop_rows = make_backdrop(rgba, height);
            s_backdrop_hash = hash;
        }

        openrac_frame_picture_set(BACKDROP_PICTURE, s_backdrop, BACKDROP_WIDTH, s_backdrop_rows);
        openrac_frame_picture(
            BACKDROP_PICTURE, NULL, 0x80808080u, OPENRAC_BLEND_OPAQUE | OPENRAC_PICTURE_WHOLE
        );
    }

    const openrac_game_ui_image image = {
        src,
        0,
        (uint16_t)width,
        (uint16_t)height,
        32,
        0,
        {0, 0},
    };
    openrac_frame_picture_image(&image, NULL, 0x80808080u, OPENRAC_BLEND_OPAQUE);
    *tex0_out = picture_tex0((uint32_t)frame, width, height);

    return 1;
}

int func_004E7E58(int pixels, int frame, int width, int height) {
    uint64_t tex0;

    if (!draw_picture(MAIN_LIST_CURSOR, pixels, frame, width, height, &tex0)) {
        return func_004E7E58__game(pixels, frame, width, height);
    }

    return (int)tex0;
}

int func_L00_00679840(int pixels, int frame, int width, int height) {
    uint64_t tex0;

    if (!draw_picture(LEVEL_LIST_CURSOR, pixels, frame, width, height, &tex0)) {
        return func_L00_00679840__game(pixels, frame, width, height);
    }

    return (int)tex0;
}
