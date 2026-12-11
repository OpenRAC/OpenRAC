/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Enhanced water on Pokitaru's ocean and Fleet's pools: tags in the level's draw chain that the
 * renderer reads, and nothing else. The game's own draws run unchanged. */
#include <stdint.h>
#include <stdio.h>

#include "rac1.h"

/* The level's VIF chain cursor (l11_gif_packet_cursor, D_L11_00161240; the same in level 17). */
#define L11_PACKET OPENRAC_LDATA(11, RAC1_LADDR(11, 0x00161240u))
#define L17_PACKET OPENRAC_LDATA(17, RAC1_LADDR(17, 0x00161240u))

/* effect_quad.c's switch: the ocean's quads are left out while it is on. */
void openrac_skip_ocean_quad(int skip);

/* The cursor's address comes from each version's rac1_version.h; PAL v1 and NTSC-J level 17's is
 * inferred from its neighbours. A tag is written only once the game's own draw is seen moving
 * the cursor forward through aligned packets, so a wrong address never gets a write. */
enum {
    CURSOR_UNKNOWN,
    CURSOR_GOOD,
    CURSOR_BAD
};

/* What is known of each cursor: 0 level 11's, 1 level 17's. The game's thread only. */
static int cursor_state[2];

/* Returns nonzero when `at` could be a packet in the chain: aligned, in RAM, with room for a
 * tag. */
static int packet_address(gaddr at) {
    return at != 0 && (at & 15u) == 0 && at < openrac_guest_ram_size - 64u;
}

/* Judges cursor `which` (of `level`) once, by how the game's own draw moved it from `before` to
 * `after`. */
static void cursor_seen(int which, int level, gaddr before, gaddr after) {
    /* Judged already, or the draw did not move it: nothing to learn. */
    if (cursor_state[which] != CURSOR_UNKNOWN || before == after) {
        return;
    }

    const int good = packet_address(before) && packet_address(after) && after > before
                     && after - before < 0x100000u;
    cursor_state[which] = good ? CURSOR_GOOD : CURSOR_BAD;

    /* Good once is good for the session; bad keeps its water plain. */
    if (good) {
        fprintf(stderr, "[info] enhanced water: level %d's packet cursor checked\n", level);
    } else {
        fprintf(
            stderr,
            "[warning] enhanced water: level %d's packet cursor is not where this version's "
            "table says (0x%08X moved to 0x%08X); its water stays plain\n",
            level,
            (unsigned)before,
            (unsigned)after
        );
    }
}

/* A harmless GS NOP that names the water surface the following packets draw (0 ends it). It
 * travels with the level's chain, including the one-tick display delay. */
static void water_level_marker(gaddr cursor, unsigned surface) {
    const gaddr at = GREF(gaddr, cursor);

    GREF(uint32_t, at) = 0x10000002u;
    GREF(uint32_t, at + 4) = 0;
    GREF(uint32_t, at + 8) = 0;
    GREF(uint32_t, at + 12) = 0x50000002u;
    GREF(uint64_t, at + 16) = 1ull | (1ull << 15) | (1ull << 60);
    GREF(uint64_t, at + 24) = 0xE;
    GREF(uint64_t, at + 32) = (0x5754ull << 48) | surface;
    GREF(uint64_t, at + 40) = 0x7F;
    GREF(gaddr, cursor) = at + 48;
}

/* Fleet draws each pool twice with different UV scroll. The enhanced material
 * composes transmission itself, so submit each physical strip only once. */
static int fleet_water_strips = -1;

/* Draws a Fleet pool with `draw`, between tags for `surface`, submitting `strips` strips once
 * each. */
static void fleet_water_draw(
    void (*draw)(unsigned int), unsigned int moby, unsigned surface, int strips
) {
    const gaddr before = GREF(gaddr, L17_PACKET);

    /* Enhanced water off, or the cursor not proven: the game's draw alone, which may prove it. */
    if (!openrac_game_enhanced_water() || cursor_state[1] != CURSOR_GOOD) {
        draw(moby);
        cursor_seen(1, 17, before, GREF(gaddr, L17_PACKET));
        return;
    }

    water_level_marker(L17_PACKET, surface);
    fleet_water_strips = strips;
    draw(moby);
    fleet_water_strips = -1;
    water_level_marker(L17_PACKET, 0);
}

/* draw_moby_radial_ripple_mesh_pair: the two landing pool strips. */
void func_L17_002F1FE0(unsigned int moby) {
    fleet_water_draw(func_L17_002F1FE0__game, moby, 1, 2);
}

/* draw_ripple_ring: both ring water callbacks. */
void func_L17_002F2458(unsigned int moby) {
    fleet_water_draw(func_L17_002F2458__game, moby, 2, 1);
}

/* DrawLightRing: the square pools. */
void func_L17_002F2BD8(unsigned int moby) {
    fleet_water_draw(func_L17_002F2BD8__game, moby, 3, 1);
}

/* draw_env_overlay_mesh: inside a Fleet pool's draw, only the first scroll pass. */
void func_L00_001FDE48(
    int count, unsigned int vertices, unsigned int colours, unsigned int uv, int mode
) {
    /* The pool's strips are all submitted: this second scroll pass is left out. */
    if (fleet_water_strips == 0) {
        return;
    }

    /* A strip of a pool's draw counts down; outside one (-1) nothing counts. */
    if (fleet_water_strips > 0) {
        --fleet_water_strips;
    }

    func_L00_001FDE48__game(count, vertices, colours, uv, mode);
}

/* draw_pokitaru_ocean: the original draw packets stay, the tag is local to the callback. */
void func_L11_0030BCD8(unsigned int moby) {
    const gaddr before = GREF(gaddr, L11_PACKET);
    const int enhanced = cursor_state[0] == CURSOR_GOOD ? openrac_game_enhanced_water() : 0;

    /* The tag opens only once the cursor is proven and enhanced water is on. */
    if (enhanced) {
        water_level_marker(L11_PACKET, 1);
    }

    /* A full ocean replacement (mode 2) also leaves the game's ocean quads out. */
    if (enhanced == 2) {
        openrac_skip_ocean_quad(1);
    }

    func_L11_0030BCD8__game(moby);
    cursor_seen(0, 11, before, GREF(gaddr, L11_PACKET));

    /* The ocean's quads come back after this callback. */
    if (enhanced == 2) {
        openrac_skip_ocean_quad(0);
    }

    /* The tag that opened is closed. */
    if (enhanced) {
        water_level_marker(L11_PACKET, 0);
    }
}
