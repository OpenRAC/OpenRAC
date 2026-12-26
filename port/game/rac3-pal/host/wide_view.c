/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Up Your Arsenal: the view tests of the draw callbacks in a picture wider than the game's, as Going
 * Commando's (rac2/host/wide_view.c) and Ratchet & Clank's (rac1/host/wide_view.c says what they are
 * and why). The blocks have Going Commando's layout:
 *
 * - the camera block (Veldin's 0x001E2880, 0x160 before BuildViewMatrices' rows, its eye at +0x140 as
 *   MobyProc reads it): +0x100 the world-to-clip matrix that culls;
 * - the view context (Veldin's 0x001E7580, UpdateViewContext's): the sphere test reads its +0x280
 *   matrix and the clip constants at +0x2C0 (the tangents), +0x2E0 (the secants), as Going
 *   Commando's FastBSphereCheck (func_00283DB8) does, the same instructions as this game's
 *   (frontbin's func_0038DC20, Veldin's place func_L01_0040F5F0, 49 levels).
 *
 * DrawFrame (Veldin's 0x00403440) runs five draw callback lists, each by its own runner, the same
 * routines as Going Commando's five (func_0027CE18, func_0027D020, func_0027CEE0, func_0027CF58,
 * func_0027D0E8; the sizes line up one for one): a list is a count and tables of functions and
 * arguments 0x100 bytes apart (the fifth's 0x10 apart, of four). Each list's run is opened as wide as
 * the picture (game fix fix_wide_liquids), and each callback's argument is kept as the owner of the
 * world quads it draws (render.c: a moby's effects move with its body between ticks).
 *
 * The sphere test is also opened, outside the lists, while the nanotech cluster's update runs (the
 * orb on a nanotech crate, func_L01_00302118; Going Commando's func_003136D0, Ratchet & Clank's
 * NanotechBallUpdate): each tick it tests its centre (draw distance 64) and only when in view
 * registers its draw callback (the orb, halo and sheen) and spawns its eight glints. Against the 4:3
 * tangent, crates between the 4:3 edge and the picture's lost their orb (game fix
 * fix_wide_nanotech_orbs). Its state (homing in on the hero, the pickup) does not depend on the test.
 *
 * The two black bars of a boss fight in the Vid-comics (level 32's func_L32_003554C0, a draw callback)
 * are world quads laid across the view's sides at the hero's depth, by the view block's tangents
 * (+0xB0 across, +0xB4 up). They ended inside a wider picture, or one the Field of View opens, so
 * those two are opened while the bars are drawn, as the list's view tests are.
 *
 * Written with Veldin's copies, as render.c. The multiplayer maps have their own copies of the
 * runners and of the sphere test, which read the maps' own blocks (MP_MAP_LISTS below); they have no
 * nanotech cluster.
 */
#include <stdint.h>

#include "game_protos.h"
#include "mp_bot.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "rac3_screen.h"
#include "rac3_version.h"

/* A global of Veldin's program, in the program loaded now. */
#define VELDIN(a) OPENRAC_LDATA(1, (gaddr)(a))

/* A global of level 39's program, in the multiplayer map loaded now. */
#define MAP(a) OPENRAC_LDATA(39, (gaddr)(a))

/* 1 while the runner or the sphere test that runs is a multiplayer map's. */
static int g_multiplayer;

#define WIDE_CAMERA                                                                                \
    (g_multiplayer ? MAP(RAC3_LADDR(39, 0x0024DE20u)) - 0x160u : VELDIN(RAC3_LADDR(1, 0x001E2880u)))
#define WIDE_VIEW                                                                                  \
    (g_multiplayer ? MAP(RAC3_LADDR(39, 0x0025D6C0u)) : VELDIN(RAC3_LADDR(1, 0x001E7580u)))
#define WIDE_PICTURE rac3_view_wider()
#include "../../common/lib/wide_view_lists.h"

/* The running draw callback's argument and function, 0 outside them, and how many world quads it
 * has drawn so far (render.c: the quads' owner and ids). */
gaddr rac3_draw_owner;
gaddr rac3_draw_callback;
unsigned rac3_draw_ordinal;

static const unsigned char* g_fix_liquids;
static const unsigned char* g_fix_orbs; /* fix_wide_nanotech_orbs' switch */

/* How many updates whose sphere test stands for what the player sees are running (the nanotech
 * cluster's), and how much wider and taller the view is while they do. */
static int g_effects;
static float g_effect_wider = 1.0f;
static float g_effect_taller = 1.0f;

/* The count and the two tables a list's runner reads, from the runner's own instructions in the
 * loaded level: each level's program has its copy of the runner and of its tables at its own
 * addresses, which the runner forms with lui and %lo (lw for the count, addiu for each table). In
 * every runner they come in the same order: the count, the arguments, the functions. Relocating
 * Veldin's addresses through the data pairs put Obani Moons' tables 0x100 off: it called its
 * arguments, mobys, as functions. 0 when the code does not have that shape. */
static int runner_tables(gaddr code, gaddr* count_at, gaddr* functions, gaddr* arguments) {
    uint32_t hi[32] = {0};
    gaddr found[3];
    int n = 0;

    /* The three addresses are formed in the runner's first 30 instructions. */
    for (int i = 0; i < 30 && n < 3; ++i) {
        const uint32_t w = GREF(uint32_t, code + 4u * (gaddr)i);
        const unsigned op = w >> 26, rs = (w >> 21) & 31u, rt = (w >> 16) & 31u;
        const int32_t lo = (int16_t)(w & 0xFFFFu);

        /* A lui gives a register's high half for the addiu or lw that follows. */
        if (op == 0x0Fu) { /* lui */
            hi[rt] = w << 16;
            continue;
        }

        /* An addiu or lw from a register a lui set forms one of the addresses. */
        if ((op == 0x09u || op == 0x23u) && hi[rs] != 0) { /* addiu, lw */
            const gaddr at = hi[rs] + (gaddr)lo;
            int seen = 0;

            /* The same address formed twice counts once. */
            for (int k = 0; k < n; ++k) {
                seen |= found[k] == at;
            }

            /* A new address is kept in the order the runner forms it. */
            if (!seen) {
                found[n++] = at;
            }
        }
    }

    /* Without all three the runner's code has another shape, so its tables are unknown. */
    if (n != 3) {
        return 0;
    }

    *count_at = found[0];
    *arguments = found[1];
    *functions = found[2];

    return 1;
}

/* The runner whose list runs now: its code's place in the loaded program. */
static gaddr g_runner;

/* A list's run, as the game's runners (the count read again before each call, as a callback may add
 * one), each callback's argument kept as the owner of what it draws. */
static void run_callbacks(void) {
    gaddr count_at, functions, arguments;

    /* A runner whose tables are unknown leaves its list unrun. */
    if (!runner_tables(g_runner, &count_at, &functions, &arguments)) {
        return;
    }

    const gaddr outer = rac3_draw_owner, outer_callback = rac3_draw_callback;
    const unsigned outer_ordinal = rac3_draw_ordinal;

    /* The count is read again before each call, as a callback may add one. */
    for (int index = 0; index < GREF(int, count_at); ++index) {
        const gaddr argument = GREF(gaddr, arguments + (gaddr)index * 4u);
        const gaddr function = GREF(gaddr, functions + (gaddr)index * 4u);

        rac3_draw_owner = argument;
        rac3_draw_callback = function;
        rac3_draw_ordinal = 0;
        GFN(void (*)(int), function)((int)argument);
    }

    rac3_draw_owner = outer;
    rac3_draw_callback = outer_callback;
    rac3_draw_ordinal = outer_ordinal;
}

/* Runs the draw callback list of the runner at `runner` in the loaded program, its view opened as
 * wide as the picture (fix_wide_liquids). */
static void run_list(gaddr runner, int multiplayer) {
    /* The callbacks only draw, and nobody looks at a bot's picture. */
    if (multiplayer && mp_bot()) {
        return;
    }

    const gaddr outer = g_runner;
    float taller;
    const float wider = wide_wider_for(&g_fix_liquids, "fix_wide_liquids", &taller);

    g_multiplayer = multiplayer;
    g_runner = runner;
    wide_run_list(run_callbacks, wider, taller);
    g_runner = outer;
}

/* Runs DrawFrame's first draw callback list, opened wide. */
void func_L01_00404858(void) {
    run_list(OPENRAC_LCODE(1, RAC3_LADDR(1, 0x00404858u)), 0);
}

/* Runs DrawFrame's second draw callback list, opened wide. */
void func_L01_00404A60(void) {
    run_list(OPENRAC_LCODE(1, RAC3_LADDR(1, 0x00404A60u)), 0);
}

/* Runs DrawFrame's third draw callback list, opened wide. */
void func_L01_00404920(void) {
    run_list(OPENRAC_LCODE(1, RAC3_LADDR(1, 0x00404920u)), 0);
}

/* Runs DrawFrame's fourth draw callback list, opened wide. */
void func_L01_00404998(void) {
    run_list(OPENRAC_LCODE(1, RAC3_LADDR(1, 0x00404998u)), 0);
}

/* Runs DrawFrame's fifth draw callback list, opened wide. */
void func_L01_00404B28(void) {
    run_list(OPENRAC_LCODE(1, RAC3_LADDR(1, 0x00404B28u)), 0);
}

/* The sphere test: 1 in view, 0 across the guard band's edge, -1 culled; opened while a list runs,
 * and while an update below does. */
static int game_sphere(gaddr sphere, float far) {
    return func_L01_0040F5F0__game((int)sphere, far);
}

/* Runs the sphere test for `sphere` against a view as wide as the picture while a list runs. */
int func_L01_0040F5F0(int sphere, float far) {
    g_multiplayer = 0;
    return wide_sphere(game_sphere, (gaddr)sphere, far, g_effects, g_effect_wider, g_effect_taller);
}

/* Each multiplayer map's five runners and its sphere test (mp/maps.py CARRIED_LISTS). */
#define MP_MAP_LISTS(m, first, second, third, fourth, fifth, sphere_test)                          \
    void mp_func_L##m##_##first(void) {                                                            \
        run_list(0x##first##u, 1);                                                                 \
    }                                                                                              \
    void mp_func_L##m##_##second(void) {                                                           \
        run_list(0x##second##u, 1);                                                                \
    }                                                                                              \
    void mp_func_L##m##_##third(void) {                                                            \
        run_list(0x##third##u, 1);                                                                 \
    }                                                                                              \
    void mp_func_L##m##_##fourth(void) {                                                           \
        run_list(0x##fourth##u, 1);                                                                \
    }                                                                                              \
    void mp_func_L##m##_##fifth(void) {                                                            \
        run_list(0x##fifth##u, 1);                                                                 \
    }                                                                                              \
    int mp_func_L##m##_##sphere_test##__game(int sphere, float far);                               \
    static int game_sphere_##m(gaddr sphere, float far) {                                          \
        return mp_func_L##m##_##sphere_test##__game((int)sphere, far);                             \
    }                                                                                              \
    int mp_func_L##m##_##sphere_test(int sphere, float far) {                                      \
        g_multiplayer = 1;                                                                         \
        return wide_sphere(game_sphere_##m, (gaddr)sphere, far, 0, 1.0f, 1.0f);                    \
    }
#include "mp_maps.h"

/* The nanotech cluster's update (every level's copy): its sphere test runs against the picture's
 * sides, as Going Commando's (rac2/host/wide_view.c). */
void func_L01_00302118(gaddr moby) {
    /* The first of nested updates sets the widening; the ones inside it keep it. */
    if (g_effects++ == 0) {
        g_effect_wider = wide_wider_for(&g_fix_orbs, "fix_wide_nanotech_orbs", &g_effect_taller);
    }

    func_L01_00302118__game(moby);
    g_effects--;
}

/* Draws the Vid-comic boss fight's black bars out to the picture's sides, top and bottom: the
 * callback list that runs it has worked out how far the view is opened (fix_wide_liquids). */
void func_L32_003554C0(gaddr moby) {
    enum {
        VIEW_TAN_X = 0xB0, /* view block: half the view's width at a depth of 1 ... */
        VIEW_TAN_Y = 0xB4  /* ... and half its height */
    };

    const gaddr view = WIDE_VIEW;
    wide_opened opened;

    opened.count = 0;
    wide_put(&opened, view + VIEW_TAN_X, wide_get(view + VIEW_TAN_X) * g_wider);
    wide_put(&opened, view + VIEW_TAN_Y, wide_get(view + VIEW_TAN_Y) * g_taller);

    func_L32_003554C0__game(moby);
    wide_close_view(&opened);
}
