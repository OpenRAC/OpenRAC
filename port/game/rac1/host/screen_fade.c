/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Ratchet & Clank: the screen-wide fades, tints, stripes and clears as commands of the frame
 * recorder (docs/port/SCREEN_EFFECTS.md, section 5). The game's own routines run and append their
 * packets, which the window does not draw; what they set is kept for the 2D after them
 * (ui_state.h).
 *
 * emit_rgba_draw_packet (func_001F55C0) is the one routine behind every screen-wide tint: the
 * death and white fades, the underwater tint, FadeToBlack's black, the dimmed pause and freeze
 * dialogs. Its packet sets RGBAQ and draws the 16 strips of a screen-wide sprite, source-over
 * with the draw environment's alpha (the default mix), no texture. The same fill is recorded at the
 * cursor the packet began at.
 *
 * AA_BlurPass (func_001FB848) blurs the frame into the console's small buffer. The window draws at
 * its own resolution and keeps no such buffer: only what the pass sets is taken.
 *
 * append_gif_transfer_packet (func_001FB530) clears the draw buffer to the background colour: it is
 * recorded as a clear of the whole target.
 *
 * append_scrolling_textured_quad (func_00232A00) draws the caption's backdrop of the story flight to
 * a planet: it is recorded as a 2D quad, and the clear the flight's frame starts with as a clear.
 */
#include <stdio.h>
#include <string.h>

#include "../../common/lib/dma_call.h"
#include "../../common/lib/ui_quad.h"
#include "openrac/frame.h"
#include "openrac/host_env.h"
#include "rac1.h"
#include "screen_cover.h"
#include "ui_rects.h"

/* The 2D list's write cursor, which the tints and stripes append at. */
#define LIST_CURSOR RAC1_ADDR(0x00161000u)

/* The list cursor the last screen-wide tint left and the frame it was in:
 * draw_screen_effect tells from them whether a tint ran right before it (screen_effect below). */
static gaddr s_tint_end __attribute__((unused));
static int s_tint_frame __attribute__((unused)) = -1;

#if !RAC1_OMIT(func_001F55C0)
#define SCREEN_EXTENT RAC1_ADDR(0x0013E600u)
/* The game's vertical-sync counter (game_frame_counter): one step a displayed frame. */
#define FRAME_COUNTER RAC1_ADDR(0x0015F538u)
/* What one tint appends: a register write and the sprites' DMA call. */
#define TINT_PACKET 0x40u

/* emit_rgba_draw_packet: runs the game's tint, then records it. */
void func_001F55C0(int r, int g, int b, int a) {
    const gaddr cursor = OPENRAC_DATA(LIST_CURSOR);
    const gaddr before = GREF(gaddr, cursor);

    func_001F55C0__game(r, g, b, a);
    openrac_ui_state_sent(before, GREF(gaddr, cursor));
    s_tint_end = GREF(gaddr, cursor);
    s_tint_frame = GREF(int, OPENRAC_DATA(FRAME_COUNTER));

    /* Without a window nothing is recorded. */
    if (!openrac_frame_native()) {
        return;
    }

    const gaddr anchor = openrac_frame_ram_cursor(before);
    uint32_t rgba;

    /* The packet must be one tint's, in a colour of four bytes. */
    if (anchor == UINT32_MAX || s_tint_end != before + TINT_PACKET
        || !rac1_cover_colour(r, g, b, a, &rgba)) {
        return;
    }

    const gaddr extent = OPENRAC_DATA(SCREEN_EXTENT);
    const rac1_cover_view view = {GREF(int, extent), GREF(int, extent + 4u), NULL, anchor, 1};
    /* Source-over; the console's depth write of the sprite (Z 0, test always) is not kept: the
     * 2D layer after a tint tests with GEQUAL at depths of its own. */
    const int recorded = rac1_cover_fill(&view, NULL, rgba, OPENRAC_BLEND_MIX);

    /* OPENRAC_UI_LOG: each tint, once per colour, in the log. */
    if (openrac_env_string("OPENRAC_UI_LOG") != NULL) {
        static uint32_t seen[16];
        static int count;

        /* A tint already logged is not logged again. */
        for (int i = 0; i < count; ++i) {
            /* The colour and the alpha step make the key. */
            if (seen[i] == (rgba & 0xFFFFFF00u) + (uint32_t)(a >> 4)) {
                return;
            }
        }

        /* Only the first 16 colours are logged, the size of the seen list. */
        if (count < 16) {
            seen[count++] = (rgba & 0xFFFFFF00u) + (uint32_t)(a >> 4);
            fprintf(
                stderr,
                "screen_fade: tint %d %d %d %d %s\n",
                r,
                g,
                b,
                a,
                recorded ? "recorded" : "refused"
            );
        }
    }
}

#undef SCREEN_EXTENT
#undef FRAME_COUNTER
#endif

#if !RAC1_OMIT(func_001FB848)
/* AA_BlurPass: what it sets holds for the 2D after it. */
OPENRAC_SETTINGS_ROUTINE(OPENRAC_DATA(LIST_CURSOR), func_001FB848, func_001FB848__game, (void), ())
#endif

#if !RAC1_OMIT(func_001FB530)
/* append_gif_transfer_packet (func_001FB530): the DMA call of fs_aa_clear_packet, which clears the
 * draw buffer to the background's colour (SetBackgroundColor writes the packet's RGBAQ word). With
 * a window the clear is recorded where the call was. */
void func_001FB530(void) {
    const gaddr before = GREF(gaddr, OPENRAC_DATA(LIST_CURSOR));

    func_001FB530__game();
    openrac_ui_state_sent(before, GREF(gaddr, OPENRAC_DATA(LIST_CURSOR)));

    /* Without a window nothing is recorded. */
    if (openrac_frame_native()) {
        openrac_record_clear_call(GREF(gaddr, OPENRAC_DATA(LIST_CURSOR)));
    }
}
#endif

#if !RAC1_OMIT(func_00232A00)
#define SCREEN_EXTENT RAC1_ADDR(0x0013E600u)

/* second_clear_packet: TEST and PRIM, then 16 sprites. */
#define SLIDES_CLEAR_QUADWORDS 0x14u

/* The clear play_level_loading_slides appends itself, right before a frame's first backdrop quad:
 * the DMA call of second_clear_packet, 16 sprites over the whole buffer at depth 0, black with the
 * alpha 0x80 the loop set, which is opaque. `end` is the list cursor after it; at any other
 * packet nothing happens. */
static void slides_clear(gaddr end) {
    const gaddr tag = openrac_dma_call(end, SLIDES_CLEAR_QUADWORDS);

    /* No such call: the frame's second backdrop quad. */
    if (tag != 0) {
        openrac_frame_anchor(tag);
        openrac_frame_clear(0x80000000u, OPENRAC_CLEAR_COLOUR | OPENRAC_CLEAR_DEPTH);
    }
}

/* A texel coordinate of the game's 0..1 float `t` in a texture of 1 << `log2` texels, in 16ths of a
 * texel. */
static int texel_16ths(float t, uint32_t log2) {
    return (int)(t * (float)(16u << log2) + 0.5f);
}

/* append_scrolling_textured_quad: a w x h rectangle at (x, y) with the texture `tex` (TEX0) from
 * (u0, v0) to (u1, v1), as floats, in colour `rgba`. */
void func_00232A00(
    int x,
    int y,
    int w,
    int h,
    unsigned long long rgba,
    unsigned long long tex,
    float u0,
    float u1,
    float v0,
    float v1
) {
    const gaddr cursor = OPENRAC_DATA(LIST_CURSOR);

    /* Without a window the game's own routine runs. */
    if (!openrac_frame_native()) {
        func_00232A00__game(x, y, w, h, rgba, tex, u0, u1, v0, v1);
        return;
    }

    slides_clear(GREF(gaddr, cursor));

    const gaddr extent = OPENRAC_DATA(SCREEN_EXTENT);
    const int left = GREF(int, extent + 0x10u) - 8, top = GREF(int, extent + 0x14u) - 8;
    const uint32_t tw = (uint32_t)(tex >> 26) & 0xFu, th = (uint32_t)(tex >> 30) & 0xFu;
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));
    openrac_ui_rect(
        &q,
        x * 16 + left,
        y * 16 + top,
        (x + w) * 16 + left,
        (y + h) * 16 + top,
        texel_16ths(u0, tw),
        texel_16ths(v0, th),
        texel_16ths(u1, tw),
        texel_16ths(v1, th)
    );
    q.z = 0xFFFFF0u;
    q.rgba = (uint32_t)rgba;
    q.tex0 = (uint64_t)tex;

    /* A quad the recorder does not take is drawn from the game's packet. */
    if (!openrac_ui_record(&q, cursor)) {
        func_00232A00__game(x, y, w, h, rgba, tex, u0, u1, v0, v1);
    }
}

#undef SCREEN_EXTENT
#endif

#if !RAC1_OMIT(func_001F5368)
#define SCREEN_EXTENT RAC1_ADDR(0x0013E600u)
/* The game's vertical-sync counter (game_frame_counter): one step a displayed frame. */
#define FRAME_COUNTER RAC1_ADDR(0x0015F538u)
/* draw_screen_effect (func_001F5368): the tail of the frame fills the screen in vertical stripes
 * from the table the pointer at 0x0015F450 names (a colour for the whole screen, then stripes of
 * two widths and colours, each with an optional ALPHA word). Its own C runs, then the rectangles
 * it appended are recorded as fills at the cursor it began at.
 *
 * The state a stripe is drawn in, from the C: DrawRectOverlay's triangle strip at depth 0xFFFFF0
 * of the 24-bit buffer, no texture, FRAME and ZBUF masks as the frame's draw environment (colour
 * and depth written), the blend the last ALPHA word names (0x44, source over, until a stripe table
 * word sets another). The depth test is the frame's own, GEQUAL (the level's TEST packet, as the
 * letterbox proof in docs/port/RAC1_COVERS.md reads it), unless a screen-wide tint ran right
 * before: its packet leaves the test at ALWAYS (resident packet 0x0013CD90). Only the two blends
 * the cover helper has (source over, 0x44, and the colour taken as it is, 0x64) are drawn: a
 * table with any other word is not recorded. */
#define STRIPES_POINTER RAC1_ADDR(0x0015F450u)

/* The stripes' depth and its buffer's bits, and the two ALPHA words the helper draws. */
enum {
    STRIPE_DEPTH = 0xFFFFF0,
    STRIPE_DEPTH_BITS = 24,
    ALPHA_MIX = 0x44,
    ALPHA_COPY = 0x64
};

/* The blend of an ALPHA word (low byte and FIX byte masked as the game does), or -1. */
static int stripe_blend(uint64_t word) {
    const unsigned mode = (unsigned)(word & 0xFFu);
    const unsigned fix = (unsigned)(word >> 32) & 0xFFu;

    /* Source over, the game's default mix. */
    if (mode == ALPHA_MIX) {
        return OPENRAC_BLEND_MIX;
    }

    /* The colour taken as it is, only with the full FIX alpha the game sets with it. */
    if (mode == ALPHA_COPY && fix == 0x80u) {
        return OPENRAC_BLEND_OPAQUE;
    }

    return -1;
}

/* One fill of the stripe table; 0 when the helper would not take it. */
static int stripe_fill(
    const rac1_cover_view* view, const int* rect, uint32_t colour, int blend, int test
) {
    return rac1_cover_fill_depth(
        view,
        rect,
        colour,
        blend,
        STRIPE_DEPTH,
        STRIPE_DEPTH_BITS,
        test,
        OPENRAC_WRITE_COLOUR | OPENRAC_WRITE_DEPTH
    );
}

/* draw_screen_effect: runs the game's C, then records its stripes natively (the comment above
 * the enum). */
void func_001F5368(void) {
    const gaddr cursor = OPENRAC_DATA(LIST_CURSOR);
    const gaddr before = GREF(gaddr, cursor);

    const int tinted =
        s_tint_frame == GREF(int, OPENRAC_DATA(FRAME_COUNTER)) && s_tint_end == before;
    /* The stripes are recorded below, wide enough for the window. */
    rac1_ui_rects_off(1);
    func_001F5368__game();
    rac1_ui_rects_off(0);

    /* OPENRAC_UI_LOG: the first stripe tables, for comparing with the console. */
    if (openrac_env_string("OPENRAC_UI_LOG") != NULL) {
        static int logged;

        /* Three lines are enough to see the table and whether a tint ran first. */
        if (logged++ < 3) {
            fprintf(
                stderr,
                "screen_fade: stripes table %#x, %u bytes of packets, %s\n",
                (unsigned)GREF(gaddr, OPENRAC_DATA(STRIPES_POINTER)),
                (unsigned)(GREF(gaddr, cursor) - before),
                tinted ? "after a tint" : "no tint"
            );
        }
    }

    /* Without a window nothing is recorded. */
    if (!openrac_frame_native()) {
        return;
    }

    const gaddr anchor = openrac_frame_ram_cursor(before);
    const gaddr after = GREF(gaddr, cursor);
    const gaddr table = GREF(gaddr, OPENRAC_DATA(STRIPES_POINTER));

    /* A cursor the frame has not seen, a cursor that went back, or no table: nothing to record. */
    if (anchor == UINT32_MAX || after < before || table == 0) {
        return;
    }

    /* The game appended nothing this frame, so there is nothing to record. */
    if (after == before) {
        return; /* it drew nothing */
    }

    const gaddr extent = OPENRAC_DATA(SCREEN_EXTENT);
    const int w = GREF(int, extent), h = GREF(int, extent + 4u);
    const int test = tinted ? OPENRAC_DEPTH_ALWAYS : OPENRAC_DEPTH_GEQUAL;
    const rac1_cover_view whole = {w, h, NULL, anchor, 1};
    const rac1_cover_view picture = {w, h, NULL, anchor, 0};

    /* The table, as draw_screen_effect reads it. */
    const uint32_t colour = GREF(uint32_t, table + 4u);
    const uint64_t enable = GREF(uint64_t, table + 8u);
    const int step0 = GREF(int, table + 0x10u), step1 = GREF(int, table + 0x20u);
    const uint32_t colour0 = GREF(uint32_t, table + 0x14u), colour1 = GREF(uint32_t, table + 0x24u);
    const uint64_t enable0 = GREF(uint64_t, table + 0x18u), enable1 = GREF(uint64_t, table + 0x28u);

    /* An empty screen or stripe widths that cannot advance the walk are no stripes. */
    if (w <= 0 || h <= 0 || step0 < 0 || step1 < 0 || step0 + step1 <= 0) {
        return;
    }

    /* First every word, so that nothing is recorded for a table the helper cannot draw. */
    int blend = OPENRAC_BLEND_MIX;
    const uint64_t words[3] = {enable, enable0, enable1};

    /* Each ALPHA word of the table. */
    for (int i = 0; i < 3; ++i) {
        /* Any word the helper cannot blend stops the check here. */
        if (words[i] != 0 && stripe_blend(words[i]) < 0) {
            return;
        }
    }

    /* The walk, with the blend as the stripes leave it. */
    if (enable != 0) {
        blend = stripe_blend(enable);
    }

    /* The whole-screen colour is drawn only when its alpha byte is set. */
    if ((colour & 0xFF000000u) != 0 && !stripe_fill(&whole, NULL, colour, blend, test)) {
        return;
    }

    /* The stripes cover the screen from left to right; the loop ends at its width. */
    for (int x = 0; x < w;) {
        const int widths[2] = {step0, step1};
        const uint32_t colours[2] = {colour0, colour1};
        const uint64_t enables[2] = {enable0, enable1};

        /* Each pass draws one stripe of each of the two widths. */
        for (int k = 0; k < 2; ++k) {
            /* A stripe with an ALPHA word changes the blend for it and the stripes after it. */
            if (enables[k] != 0) {
                blend = stripe_blend(enables[k]);
            }

            const int x1 = x + widths[k] < w - 1 ? x + widths[k] : w - 1;
            const int rect[4] = {x, 0, x1, h};

            /* A stripe is drawn only when its alpha byte is set. */
            if ((colours[k] & 0xFF000000u) != 0
                && !stripe_fill(&picture, rect, colours[k], blend, test)) {
                return;
            }

            x += widths[k];
        }
    }
}

#undef SCREEN_EXTENT
#undef FRAME_COUNTER
#endif

#if !RAC1_OMIT(func_001F4E08)
#define SCREEN_EXTENT RAC1_ADDR(0x0013E600u)
/* The game's vertical-sync counter (game_frame_counter): one step a displayed frame. */
#define FRAME_COUNTER RAC1_ADDR(0x0015F538u)

/* FadeToBlack (func_001F4E08), the `frames`-step fade of the picture the console is showing. On
 * the console each step darkens the small buffer the display reads (the blend of the black sprite
 * second_clear_packet draws with the alpha 0x80 - (n << 7) / (n + 1), n counting down from
 * frames - 1) while the black the large buffer gets goes unseen; the steps multiply, so after the
 * step that has n left the picture is n / frames of the one that was showing, black at n = 0.
 * Here the same loop of syncs, clock steps and sent lists runs, and each list holds one recorded
 * black fill of the whole target with that total alpha, (frames - n) / frames, over the picture
 * the window shows, with none of the buffer packets (they only move the console's two buffers). The
 * tint packet of emit_rgba_draw_packet is the unseen large buffer's: it is not drawn. */
void func_001F4E08(int frames) {
    /* Without a window the game's loop runs. */
    if (!openrac_frame_native()) {
        func_001F4E08__game(frames);
        return;
    }

    const gaddr cursor = OPENRAC_DATA(LIST_CURSOR);
    const gaddr counter = OPENRAC_DATA(FRAME_COUNTER);
    const gaddr extent = OPENRAC_DATA(SCREEN_EXTENT);

    func_00234AC8(1);
    func_00122598(0);
    GREF(int, counter) += 1;
    func_002348E8();

    /* One step a frame, n counting down to 0, black at the last. */
    for (int n = frames - 1; n >= 0; --n) {
        const gaddr anchor = openrac_frame_ram_cursor(GREF(gaddr, cursor));
        const rac1_cover_view view = {GREF(int, extent), GREF(int, extent + 4u), NULL, anchor, 1};
        const int alpha = (frames - n) * 0x80 / frames;
        uint32_t rgba;

        /* The step is recorded only when the frame has seen the cursor and the colour can be
         * drawn. */
        if (anchor != UINT32_MAX && rac1_cover_colour(0, 0, 0, alpha, &rgba)) {
            rac1_cover_fill(&view, NULL, rgba, OPENRAC_BLEND_MIX);
        }

        func_00234AC8(1);
        func_00122598(0);
        GREF(int, counter) += 1;
        func_002349B8();
        func_00234948();
    }

    func_00234AC8(1);
    func_00122598(0);
    GREF(int, counter) += 1;
    func_002348E8();
    func_001FB498();
    func_001FB530();
}

#undef SCREEN_EXTENT
#undef FRAME_COUNTER
#endif
