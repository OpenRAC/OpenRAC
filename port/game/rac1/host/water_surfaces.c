/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Enhanced water on Pokitaru's ocean and Fleet's pools: the frame recorder is told which strips
 * draw them (openrac_frame_water_surface). The game's own draws run unchanged. */
#include "openrac/frame.h"
#include "rac1.h"
#include "strips.h"

/* The level's VIF chain cursor (l11_gif_packet_cursor, D_L11_00161240; the same in level 17). */
#define L11_PACKET OPENRAC_LDATA(11, RAC1_LADDR(11, 0x00161240u))
#define L17_PACKET OPENRAC_LDATA(17, RAC1_LADDR(17, 0x00161240u))

/* effect_quad.c's switch: the ocean's quads are left out while it is on. */
void openrac_skip_ocean_quad(int skip);

/* The strips the list at `cursor` gets from here on are water surface `surface`; 0 ends it. */
static void water_surface(gaddr cursor, unsigned surface) {
    openrac_frame_anchor_at(cursor);
    openrac_frame_water_surface(surface);
}

/* Fleet draws each pool twice with different UV scroll. The enhanced material
 * composes transmission itself, so submit each physical strip only once. */
static int fleet_water_strips = -1;

/* Draws a Fleet pool with `draw` as `surface`, submitting its `strips` strips once each. */
static void fleet_water_draw(
    void (*draw)(unsigned int), unsigned int moby, unsigned surface, int strips
) {
    /* Enhanced water off: the game's draw alone. */
    if (!openrac_game_enhanced_water()) {
        draw(moby);
        return;
    }

    water_surface(L17_PACKET, surface);
    fleet_water_strips = strips;
    draw(moby);
    fleet_water_strips = -1;
    water_surface(L17_PACKET, 0);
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

int rac1_water_strip_left_out(void) {
    /* The pool's strips are all submitted: this is the second scroll pass. */
    if (fleet_water_strips == 0) {
        return 1;
    }

    /* A strip of a pool's draw counts down; outside one (-1) nothing counts. */
    if (fleet_water_strips > 0) {
        --fleet_water_strips;
    }

    return 0;
}

/* draw_pokitaru_ocean: the strips it draws are the ocean's. */
void func_L11_0030BCD8(unsigned int moby) {
    const int enhanced = openrac_game_enhanced_water();

    /* Enhanced water off: the game's draw alone. */
    if (!enhanced) {
        func_L11_0030BCD8__game(moby);
        return;
    }

    /* A full ocean replacement (mode 2) also leaves the game's ocean quads out. */
    openrac_skip_ocean_quad(enhanced == 2);
    water_surface(L11_PACKET, 1);
    func_L11_0030BCD8__game(moby);
    water_surface(L11_PACKET, 0);
    openrac_skip_ocean_quad(0);
}
