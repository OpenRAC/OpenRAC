/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Going Commando: the screen-wide fades and tints RenderFrame (func_0027BD70) draws at the end of
 * every frame, as fills of the frame recorder instead of GS packets (docs/port/SCREEN_EFFECTS.md,
 * section 5.2).
 *
 * gfx_set_clear_color_packet (func_0027DDC0) appends two things to the display list: a register
 * write of RGBAQ (VU1_addGSregister(1, r | g << 8 | b << 16 | a << 24), 48 bytes) and a DMA call
 * of the 16-byte tag { 0x30000014, g_gfx_clear_packet_a, 0, 0x50000014 }. That packet (the same
 * words on the three discs, read from each program's data) writes TEST = 0x30000 (no alpha test,
 * depth test ALWAYS, depth written) and PRIM = 0x146 (a sprite, alpha blended, no texture, no fog),
 * then 16 sprites a pair of corners each, 32 pixels wide (x 0x6FF8 + i * 0x200), from
 * y 0x7FF8 - h * 8 to y 0x7FF8 + h * 8 for the game's picture height h (gfx_..., func_00284268):
 * the whole 512 x h picture in the colour set before it. Nothing in the list reads the sprites'
 * depth (0) after them: the frame ends with the stripe effect, which sets its own state.
 *
 * What RenderFrame's tail proves of the blend: after the frame's last DoGifPaging, with the layer
 * flag 0x40, it writes ALPHA (VU1_addGSregister(0x42, 0x8000000044): A = Cs, B = Cd, C = As,
 * D = Cd, source over) and then, in this order, the clear colour (when the level has one), the
 * black fade g_screen_fade * 128 and the white flash g_screen_flash_alpha * 128, each through
 * gfx_set_clear_color_packet. Here the game's own C runs, and when the list ends in exactly
 * { ALPHA = 0x44 register packet, RGBAQ register packet, the DMA call } with the ALPHA packet at
 * the end of that last DoGifPaging, a whole-picture source-over fill in the colour is recorded.
 *
 * The second proved shape is local to the call: gfx_write_clear_color_packets (func_0027B7E0)
 * right before the RGBAQ write, its list { call of g_gfx_clear_color_packet, call of
 * g_gs_draw_env_regs, register 0x3D } read back from the list and the two packets' own words
 * (ALPHA_1 = 0x44 source over, FBMSK 0, ZBUF 24-bit written; the same bytes on NTSC-U v1.00, v2.00
 * and PAL). That is the pause menu's dimming, the splash's fade and the other callers that put the
 * clear packets down first. Here the sprites' own depth (0, test ALWAYS, written) is recorded too,
 * as a depth fill, since later 2D of the same list is tested against it. Every other caller (the
 * wipes, the hud's letterbox, the levels' own) draws with the blend the list has set by then: its
 * sprites are recorded as one flat 2D quad, which draws with that blend and the packet's own TEST.
 *
 * gfx_queue_first_strip_packet (func_002852D8) and gfx_queue_second_strip_packet (func_00285338)
 * copy the large buffer to the small one the display reads. The window shows the picture it drew and
 * keeps neither buffer: only what they set is taken.
 *
 * gfx_append_draw_list_buffer_tag (func_00284F40) clears the draw buffer to the background colour: it
 * is recorded as a clear of the whole target.
 *
 * OPENRAC_UI_LOG logs each distinct fade once.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../common/lib/dma_call.h"
#include "../../common/lib/ui_quad.h"
#include "../../common/lib/ui_state.h"
#include "game_protos.h"
#include "openrac/frame.h"
#include "openrac/game_host.h"
#include "openrac/host_env.h"
#include "rac2.h"

enum {
    REGISTER_PACKET = 48u,               /* VU1_addGSregister's entry in the list */
    CALL_PACKET = 16u,                   /* the DMA call of the clear packet */
    CALL_TAG = 0x30000014u,              /* the call's DMA tag word */
    CALL_VIF = 0x50000014u,              /* the call's VIF word */
    ALPHA_REGISTER = 0x42u,              /* ALPHA_1's A+D address */
    RGBAQ_REGISTER = 0x01u,              /* RGBAQ's A+D address */
    ALPHA_SOURCE_OVER = 0x8000000044ull, /* ALPHA source over: A Cs, B Cd, C As, D Cd */
    PACKET_TEST = 0x30000u,              /* the clear packet's TEST value */
    PACKET_PRIM = 0x146u,                /* the clear packet's PRIM value */
    CORNERS = 64u,                       /* the clear packet's 16 sprites, two corners each */
    LAST_CORNER = CORNERS + 31u * 8u,    /* the last of them */
    REG_TEST_1 = 0x47u,                  /* TEST_1's A+D address */
    REG_PRIM = 0x00u                     /* PRIM's A+D address */
};

/* Where the list ended when the last DoGifPaging returned: the tail's ALPHA register begins there. */
static gaddr s_paged_end = UINT32_MAX;

/* Pages the list (the game's DoGifPaging). */
void func_0027C660__game(void);

/* Runs DoGifPaging and notes where the list ended, for the frame tail's ALPHA write that
 * follows. */
void func_0027C660(void) {
    func_0027C660__game();
    s_paged_end = GREF(gaddr, RAC2_LIST_CURSOR);
}

/* The A+D register write the game's VU1_addGSregister appended at `at`: its value and register, or
 * 0 when the 48 bytes are not that. */
static int register_packet(gaddr at, uint64_t* value, uint32_t* reg) {
    /* The tag, VIF and GIF words every such write starts with; anything else is another packet. */
    if (GREF(uint32_t, at) != 0x10000002u || GREF(uint32_t, at + 12u) != 0x50000002u
        || GREF(uint32_t, at + 16u) != 0x8001u || GREF(uint32_t, at + 20u) != 0x10000000u
        || GREF(uint32_t, at + 24u) != 0x0Eu) {
        return 0;
    }

    *value = GREF(uint64_t, at + 32u);
    *reg = GREF(uint32_t, at + 40u);

    return 1;
}

/* The state the game's clear packets leave. gfx_write_clear_color_packets (func_0027B7E0) appends
 * { a call of g_gfx_clear_color_packet (19 quadwords: ALPHA_1 and ALPHA_2 = 0x8000000044, TEST,
 * ...), a call of g_gs_draw_env_regs (FRAME, ZBUF, XYOFFSET, SCISSOR as the frame's) and the
 * register write 0x3D } and nothing else; a tint whose RGBAQ write follows at once draws with
 * source-over alpha, the draw environment's masks (FRAME's FBMSK 0, ZBUF 24-bit and written) and
 * the clear packet's own TEST, PRIM. Read from each program's data, not assumed. `at` is where
 * the RGBAQ write starts. */
static int clear_packets_state(gaddr at) {
    const gaddr reg = at - REGISTER_PACKET;
    const gaddr env_tag = reg - CALL_PACKET;
    const gaddr clear_tag = env_tag - CALL_PACKET;
    uint64_t value;
    uint32_t id;

    /* No room for the three packets, or they are not the clear packets' calls and register
     * write. */
    if (at < 3u * 16u + REGISTER_PACKET || !register_packet(reg, &value, &id) || id != 0x3Du
        || GREF(uint32_t, env_tag) != 0x3000000Bu || GREF(uint32_t, env_tag + 12u) != 0x5000000Bu
        || GREF(uint32_t, clear_tag) != 0x30000013u
        || GREF(uint32_t, clear_tag + 12u) != 0x50000013u) {
        return 0;
    }

    const gaddr clear = GREF(gaddr, clear_tag + 4u);
    const gaddr env = GREF(gaddr, env_tag + 4u);

    /* ALPHA_1 (0x42) = source over: the second quadword of the packet. */
    if (GREF(uint64_t, clear + 16u) != ALPHA_SOURCE_OVER || GREF(uint64_t, clear + 24u) != 0x42u) {
        return 0;
    }

    /* FRAME_1 with FBMSK 0 (qword 1), ZBUF_1 24-bit and written (qword 3). */
    if (GREF(uint64_t, env + 24u) != 0x4Cu || (GREF(uint64_t, env + 16u) >> 32) != 0u
        || GREF(uint64_t, env + 56u) != 0x4Eu) {
        return 0;
    }

    const uint64_t zbuf = GREF(uint64_t, env + 48u);

    return ((zbuf >> 24) & 0xFu) == 1u && (zbuf >> 32) == 0u;
}

/* Sets the clear colour (the game's gfx_set_clear_color_packet). */
void func_0027DDC0__game(int r, int g, int b, int a);

/* Records the sprites of the clear packet at `packet` as one flat quad of `rgba` where the list has
 * got to, drawn with the blend the list has set. */
static void record_quad(gaddr packet, uint32_t rgba) {
    const uint32_t first = GREF(uint32_t, packet + CORNERS);    /* the first sprite's top left */
    const uint32_t last = GREF(uint32_t, packet + LAST_CORNER); /* the last one's bottom right */
    const int x0 = (int)(first & 0xFFFFu), y0 = (int)(first >> 16);
    const int x1 = (int)(last & 0xFFFFu), y1 = (int)(last >> 16);
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));
    openrac_ui_rect(&q, x0, y0, x1, y1, 0, 0, 0, 0);
    q.rgba = rgba;
    q.flags = 2u | 8u; /* a sprite without a texture */

    openrac_ui_record(&q, RAC2_LIST_CURSOR);
}

/* Runs gfx_set_clear_color_packet and, when its packets draw in a proved state, records a fill. */
void func_0027DDC0(int r, int g, int b, int a) {
    const gaddr cursor = RAC2_LIST_CURSOR;
    const gaddr before = GREF(gaddr, cursor);
    const gaddr paged = s_paged_end;

    func_0027DDC0__game(r, g, b, a);
    openrac_ui_state_sent(before, GREF(gaddr, cursor));

    /* Without a window nothing is recorded. */
    if (!openrac_frame_native()) {
        return;
    }

    const gaddr after = GREF(gaddr, cursor);
    const gaddr anchor = openrac_frame_ram_cursor(before);

    /* Only the proved shape, one register write and one call, is read. */
    if (anchor == UINT32_MAX || after != before + REGISTER_PACKET + CALL_PACKET) {
        return;
    }

    uint64_t value;
    uint32_t reg;

    /* The register write must be RGBAQ, the fill's colour. */
    if (!register_packet(before, &value, &reg) || reg != RGBAQ_REGISTER) {
        return;
    }

    const gaddr call = before + REGISTER_PACKET;

    /* The call must be the clear packet's. */
    if (GREF(uint32_t, call) != CALL_TAG || GREF(uint32_t, call + 12u) != CALL_VIF) {
        return;
    }
    /* The packet the call names is the one proved: TEST (depth ALWAYS) and PRIM (blended sprite). */
    const gaddr packet = GREF(gaddr, call + 4u);

    /* Other TEST or PRIM words are not the proved state. */
    if (GREF(uint64_t, packet + 16u) != PACKET_TEST || GREF(uint64_t, packet + 24u) != REG_TEST_1
        || GREF(uint64_t, packet + 32u) != PACKET_PRIM
        || GREF(uint64_t, packet + 40u) != REG_PRIM) {
        return;
    }

    /* The colour is the four values the game packed, each a byte. */
    if (((unsigned)r | (unsigned)g | (unsigned)b | (unsigned)a) > 0xFFu) {
        return;
    }

    const uint32_t rgba = (uint32_t)r | (uint32_t)g << 8 | (uint32_t)b << 16 | (uint32_t)a << 24;

    /* The blend: either the frame tail's ALPHA write right after its last paging (the sprites'
     * depth is read by nothing after it), or the clear packets right before the RGBAQ write,
     * which put ALPHA_1 = 0x44 and the frame's draw environment back (clear_packets_state). */
    int depth_write = 0;

    /* The frame tail's shape: the ALPHA write ends the last paging and this write follows at
     * once. */
    if (paged != UINT32_MAX && before == paged + REGISTER_PACKET) {
        /* The tail's ALPHA must be source over, else a quad draws with the list's. */
        if (!register_packet(paged, &value, &reg) || reg != ALPHA_REGISTER
            || value != ALPHA_SOURCE_OVER) {
            record_quad(packet, rgba);
            return;
        }
    } else if (clear_packets_state(before)) {
        /* The clear packets' shape: their depth is written too. */
        depth_write = 1;
    } else {
        /* Any other caller's blend is the list's: a quad draws with it. */
        record_quad(packet, rgba);
        return;
    }

    openrac_frame_anchor(anchor);

    /* The clear packets write the sprites' depth too; the tail's depth is read by nothing. */
    if (depth_write) {
        /* The sprites' own depth, 0 written over the whole picture whatever was there. */
        const float all[4] = {0.0f, 0.0f, 512.0f, 448.0f};

        openrac_frame_fill_depth(
            all,
            rgba,
            OPENRAC_BLEND_MIX | OPENRAC_PICTURE_WHOLE,
            0,
            24,
            OPENRAC_DEPTH_ALWAYS,
            OPENRAC_WRITE_RED | OPENRAC_WRITE_GREEN | OPENRAC_WRITE_BLUE | OPENRAC_WRITE_DEPTH
        );
    } else {
        openrac_frame_fill(NULL, rgba, OPENRAC_BLEND_MIX | OPENRAC_PICTURE_WHOLE);
    }

    /* OPENRAC_UI_LOG: each distinct fade once, its alpha in steps of 16. */
    if (openrac_env_string("OPENRAC_UI_LOG") != NULL) {
        static uint32_t seen[16];
        static int count;
        const uint32_t key = (rgba & 0xFFFFFF00u) + (uint32_t)(a >> 4);

        /* A fade logged before is not logged again. */
        for (int i = 0; i < count; ++i) {
            /* This fade was logged already. */
            if (seen[i] == key) {
                return;
            }
        }

        /* At most 16 fades are kept to compare with. */
        if (count < 16) {
            seen[count++] = key;
            fprintf(stderr, "screen_fade: tint %d %d %d %d native\n", r, g, b, a);
        }
    }
}

/* Fades the shown picture to black over `frames` syncs (the game's FadeToBlack). */
void func_0027D330__game(int frames);

/* The game's vertical-sync count, which FadeToBlack steps once a sync. */
#define FADE_SYNC_COUNT OPENRAC_DATA(RAC2_ADDR(0x001B1598u))

/* One sync of FadeToBlack: wait for the chip, sync, count it. */
static void fade_sync(void) {
    func_002FC3C0(1);
    func_001261F0(0);
    GREF(int, FADE_SYNC_COUNT) += 1;
}

/* A whole-picture black fill with this alpha (0x80 opaque) at the list's cursor. */
static void fade_fill(int alpha) {
    const gaddr anchor = openrac_frame_ram_cursor(GREF(gaddr, RAC2_LIST_CURSOR));

    /* A cursor outside the frame being recorded has no place for the fill (assumed). */
    if (anchor == UINT32_MAX) {
        return;
    }

    openrac_frame_anchor(anchor);
    openrac_frame_fill(NULL, (uint32_t)alpha << 24, OPENRAC_BLEND_MIX | OPENRAC_PICTURE_WHOLE);
}

/* FadeToBlack (func_0027D330), the `frames`-step fade of the picture the console shows. Each step
 * sends a list that only darkens the shown buffer by the blend 128 - (n << 7) / (n + 1), n counting
 * down from frames - 1: the steps multiply, so after the step with n left the picture is n / frames
 * of the one that was showing. Here the same syncs and lists run, each list holding one black fill
 * of total alpha (frames - n) / frames over the picture the window shows (as rac1's port does),
 * without the packets that only move the console's two buffers (drawn, they cleared the picture).
 * The list it ends with draws nothing, and the console's screen stays black for the frame that
 * sends it; the port draws that frame's world itself, so it gets an opaque black fill (else the
 * first frame of the next mode flashed bright, after the Aranos thieves' cutscene). */
void func_0027D330(int frames) {
    /* No window: the game's own fade runs. */
    if (!openrac_frame_native()) {
        func_0027D330__game(frames);
        return;
    }

    fade_sync();
    func_002FC1D8();

    /* One step a sync, `n` counting down from frames - 1 to 0. */
    for (int n = frames - 1; n >= 0; --n) {
        fade_fill((frames - n) * 0x80 / frames);
        fade_sync();
        func_002FC280();
        func_002FC220();
    }

    fade_sync();
    func_002FC1D8();
    func_00284EA8();
    func_00284F40(1);
    fade_fill(0x80);
}

#undef FADE_SYNC_COUNT

/* The game's gfx_queue_first_strip_packet, the copy at the end of a level's frame, and
 * gfx_queue_second_strip_packet, the copy of the loading, splash and transition screens. */
void func_002852D8__game(void);
void func_00285338__game(void);
OPENRAC_SETTINGS_ROUTINE(RAC2_LIST_CURSOR, func_002852D8, func_002852D8__game, (void), ())
OPENRAC_SETTINGS_ROUTINE(RAC2_LIST_CURSOR, func_00285338, func_00285338__game, (void), ())

/* gfx_append_draw_list_buffer_tag: the call of the clear packet, or with `alternate` of its copy. */
void func_00284F40__game(int alternate);

void func_00284F40(int alternate) {
    const gaddr before = GREF(gaddr, RAC2_LIST_CURSOR);

    func_00284F40__game(alternate);
    openrac_ui_state_sent(before, GREF(gaddr, RAC2_LIST_CURSOR));

    /* Without a window nothing is recorded. */
    if (openrac_frame_native()) {
        openrac_record_clear_call(GREF(gaddr, RAC2_LIST_CURSOR));
    }
}
