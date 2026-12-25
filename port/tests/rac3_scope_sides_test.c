/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/* The strips that carry the Flux Rifle's scope on to a wide picture's sides
 * (game/rac3-pal/host/scope_sides.h). Invented places; no game bytes. */

#include <stdio.h>
#include <string.h>

#include "scope_sides.h"

static int failures;

#define CHECK(what)                                                                                \
    do {                                                                                           \
        if (!(what)) {                                                                             \
            printf("%s:%d: %s\n", __FILE__, __LINE__, #what);                                      \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

/* A 512 pixel wide screen from 1792 on the chip, its corners half a pixel before it. */
enum {
    ORIGIN = 1792 * 16,
    EDGE = ORIGIN - 8,
    WIDTH = 512 * 16
};

/* A quarter from `outer` to `inner` across, 128 texels of its texture over it. */
static openrac_game_ui_rect quarter(int outer, int inner) {
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));

    for (int i = 0; i < 4; ++i) {
        q.x[i] = (uint32_t)((i & 1) == 0 ? outer : inner);
        q.y[i] = (uint32_t)(i < 2 ? 100 : 900);
        q.u[i] = (i & 1) == 0 ? 0u : 127u * 16u;
        q.v[i] = i < 2 ? 0u : 127u * 16u;
    }

    q.rgba = 0x50101010u;
    q.tex0 = 0x1234u;

    return q;
}

int main(void) {
    openrac_game_ui_rect strip = {0};
    const openrac_game_ui_rect left = quarter(EDGE, EDGE + WIDTH / 2);
    const openrac_game_ui_rect right = quarter(EDGE + WIDTH, EDGE + WIDTH / 2);

    /* At 4:3 the quarters reach the sides: nothing more is drawn. */
    CHECK(!rac3_scope_side(&left, ORIGIN, ORIGIN + WIDTH, &strip));
    CHECK(!rac3_scope_side(&right, ORIGIN, ORIGIN + WIDTH, &strip));

    /* 16:9 has 85 1/3 pixels more on each side. */
    const int more = 1365;

    CHECK(rac3_scope_side(&left, ORIGIN - more, ORIGIN + WIDTH + more, &strip));
    CHECK((int)strip.x[0] <= ORIGIN - more && strip.x[2] == strip.x[0]);
    CHECK(strip.x[1] == left.x[0] && strip.x[3] == left.x[0]);

    CHECK(rac3_scope_side(&right, ORIGIN - more, ORIGIN + WIDTH + more, &strip));
    CHECK((int)strip.x[0] >= ORIGIN + WIDTH + more && strip.x[2] == strip.x[0]);
    CHECK(strip.x[1] == right.x[0] && strip.x[3] == right.x[0]);

    /* It repeats the texels at the quarter's edge, at the quarter's height and in its colour. */
    for (int i = 0; i < 4; ++i) {
        CHECK(strip.u[i] == right.u[0]);
        CHECK(strip.v[i] == right.v[i] && strip.y[i] == right.y[i]);
    }

    CHECK(strip.rgba == right.rgba && strip.tex0 == right.tex0);

    /* One of four players' views: only the picture's side is past it, not the view beside it. */
    const openrac_game_ui_rect inner = quarter(EDGE + WIDTH / 2, EDGE + WIDTH / 4);

    CHECK(!rac3_scope_side(&inner, ORIGIN - more, ORIGIN + WIDTH / 2, &strip));

    return failures != 0;
}
