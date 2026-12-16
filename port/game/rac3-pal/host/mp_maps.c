/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's multiplayer maps (levels 40 to 53 of the multiplayer executable, mp.c): the
 * host C of the rows mp/maps.py writes into mp/libraries.tsv. Each map's program carries its own
 * copy of the engine, translated at its own addresses (func_L<map>_...); the routines the port
 * does not run as the console did (the renderers, VIF0's chain, the WAD decompressor) are level
 * 39's copies, at the catalogue's place of each in each map (host/mp_maps.h). What they do is
 * render.c's for level 39 (kMultiplayer) and the single-player levels; their globals are level 39's,
 * relocated to the loaded map's through the two programs as the game read them (OPENRAC_LDATA(39,
 * ...): the next-program hook keeps them, hostgen.json "level_copies" pairs the copies).
 *
 * Level 39's globals named here were found by pairing Veldin's copies of the same routines with
 * level 39's instruction by instruction (each formed by a lui and its low half in both): the sky's
 * shell matrix 0x0024C940 (Veldin's 0x001E0E10), the particle pool and its highest slot
 * 0x0024C188 / 0x0024C190 (0x001E0278 / 0x001E0280), the particles' texture table 0x002961C0
 * (0x00220A40), the effect textures' upload count and records 0x0024B9FC / 0x0025D9C0
 * (0x001DF97C / 0x001E7880), the screen glow's word 0x00245BB4 (0x001DBCA4), and the view context
 * 0x0025D6C0 (Veldin's 0x001E7580, profile.cpp's). */
#include <stdint.h>

#include "game/common/lib/wad_routine.h"
#include "mp/game_protos.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/picture.h"
#include "pal60_data.h"
#include "rac3_coll_line.h"
#include "rac3_screen.h"
#include "rac3_version.h"

/* host/mp_fixes.c: the flags a map's collision line runs with (wall sniping's fix). */
int rac3_mp_fix_coll_flags(int map, int from, int flags, int moby);

/* A global of level 39's program, in the map loaded now. */
#define L39(a) OPENRAC_LDATA(39, (gaddr)(a))

#define MAP_GLOW_WORD RAC3_LADDR(39, 0x00245BB4u)
#define MAP_SKY_MATRIX RAC3_LADDR(39, 0x0024C940u)
#define MAP_PARTICLE_POOL RAC3_LADDR(39, 0x0024C188u)
#define MAP_PARTICLE_HIGHEST RAC3_LADDR(39, 0x0024C190u)
#define MAP_PARTICLE_TEXTURES RAC3_LADDR(39, 0x002961C0u)
#define MAP_TEXTURE_UPLOADS RAC3_LADDR(39, 0x0024B9FCu)
#define MAP_TEXTURE_RECORDS RAC3_LADDR(39, 0x0025D9C0u)
#define MAP_LIST_POINTER RAC3_LADDR(39, 0x0024CAD0u)
/* The view context (UpdateViewContext's block, profile.cpp's view_context): the view's scissor in
 * the screen's pixels at +0x240 (left), +0x244 (right, included), +0x248 (top), +0x24C (bottom,
 * included), which the view layout writes from its table. */
#define MAP_VIEW_CONTEXT RAC3_LADDR(39, 0x0025D6C0u)

/* render.c's level 39 copies and shared steps. */
int func_L39_005F4690(void);
int func_L39_005F61A0(void);
int func_L39_005EDE28(void);
int func_L39_005B25C8(int a0, int a1, int a2, int a3);
int rac3_sky_draw_shell(int shell, gaddr matrix);
int rac3_part_proc(gaddr pool_word, gaddr highest_word, gaddr table);
void rac3_world_quad(gaddr record, gaddr matrix, gaddr uploads, gaddr records, gaddr list);
void func_0012D938(gaddr channel, gaddr tag); /* sceDmaSend (dma.c) */

/* Sends a map's VIF0 chain through sceDmaSend, as KickVif0Chain does (dma.c). */
static inline void kick_vif0_chain(unsigned int chain) {
    func_0012D938(0x10008000u, (gaddr)chain & 0x0FFFFFFFu);
}

/* Unpacks a WAD stream for a map's copy of the decompressor; a gameplay file's 50 Hz numbers
 * become NTSC-U's. */
static inline int wad_decompress(int source, int destination) {
    const int written = openrac_wad_routine(source, destination, "Up Your Arsenal");

    rac3_pal60_settings((gaddr)source, (gaddr)destination, RAC3_PAL60_MP_BUFFER);

    return written;
}

/* The screen glow and the second effect, drawn natively as the single-player levels' are
 * (screen.c), from the map's copy of level 39's globals: the glow word, the blur byte 0x24 after
 * it, the list pointer. */
static Rac3Glow map_glow(void) {
    const Rac3Glow g =
        {L39(MAP_GLOW_WORD), L39(RAC3_LADDR(39, 0x00245BD8u)), L39(MAP_LIST_POINTER)};
    return g;
}

/* Starts the map's screen glow for the frame. */
static inline int glow_copy(void) {
    const Rac3Glow g = map_glow();

    return rac3_screen_glow(&g);
}

/* Ends the map's screen glow for the frame. */
static inline int glow_add(void) {
    const Rac3Glow g = map_glow();

    return rac3_screen_glow_end(&g);
}

/* Draws the map's second screen effect. */
static inline int soften(void) {
    return rac3_screen_soften(L39(MAP_LIST_POINTER));
}

/* Poses the moby at `a0` with the joint marks at `a1` through the window's evaluator. Returns 0. */
static inline int moby_chain(int a0, int a1) {
    openrac_game_moby_chain((gaddr)a0, (gaddr)a1);
    return 0;
}

/* Level 39's own copy (the menu's, which START's loading ship runs): its code writes the DMA tag chain's
 * registers in chain mode, which the port's scratchpad copies do not model. */
int mp_func_L39_005B0AE0(int a0, int a1) {
    return moby_chain(a0, a1);
}

/* Answers level 39's copy of MobyAnimProc's draw side with 0: its code runs a scratchpad DMA
 * chain. */
float mp_func_L39_005B24E8(int a0, int a1) {
    (void)a0;
    (void)a1;
    return 0.0f;
}

/* Answers level 39's copy of the moby textures' DMA with 0: there is nothing to send. */
int mp_func_L39_005B2238(int a0) {
    (void)a0;
    return 0;
}

/* Level 39's own MobyProc (the menu's): the maps' (render.c's), so its mobys are drawn natively with
 * the camera the menu set. The profile editor's skin preview (func_L39_006B7EB0) draws its two
 * mobys with it, through func_L39_005ABFE8. Run as the game's, it built VU1 packets the port does
 * not draw, and the preview's box stayed empty. Its caller keeps what it returns as the job list's
 * end (0x0024BF58) and steps it back 0x10: the end as it came, no job queued (the draw side above
 * runs none), as the boot program's copy hands it back (render.c's func_003CB798). */
int mp_func_L39_005B25C8(int a0, int a1, int a2, int a3) {
    func_L39_005B25C8(a0, a1, a2, a3);
    return a1;
}

/* Draws sky shell `shell` with the map's copy of the shell matrix. */
static inline int sky_draw_shell(int shell) {
    return rac3_sky_draw_shell(shell, L39(MAP_SKY_MATRIX));
}

/* Runs the particles with the map's copy of their pool and texture table. */
static inline int part_proc(void) {
    return rac3_part_proc(
        L39(MAP_PARTICLE_POOL), L39(MAP_PARTICLE_HIGHEST), L39(MAP_PARTICLE_TEXTURES)
    );
}

/* Draws the world quad at `a0` with matrix `a1`, from the map's copy of the effect textures.
 * Returns 0. */
static inline int world_quad(int a0, int a1) {
    rac3_world_quad(
        (gaddr)a0,
        (gaddr)a1,
        L39(MAP_TEXTURE_UPLOADS),
        L39(MAP_TEXTURE_RECORDS),
        L39(MAP_LIST_POINTER)
    );

    return 0;
}

/* Split screen. Each frame the maps' view loop (level 39's 0x005771D0, map 50's 0x00454AD0) draws
 * every local player's view: RenderView (0x00576E48, map 50's 0x00454748) keeps the view's player,
 * runs its callback, lays the view out (this routine, with the layout: 1 + the player for two
 * players, 3 + for three, 6 + for four, from the table it reads) and runs DrawFrame with that
 * player's camera; then the loop lays out the whole screen (layout 0) and draws the lines between
 * the views over them. So a layout other than 0 starts a view of the frame recorder, and the next
 * layout ends it, while the game still holds the camera the view was drawn with; the one screen's
 * world otherwise (openrac/frame.h, frontend/split_views.cpp). The whole screen's size is the
 * view context's scissor at layout 0. */
static float s_screen_w = 0.0f, s_screen_h = 0.0f;

/* Reads the view's scissor as left, top, right and bottom, the last two one past the last pixel. */
static void read_scissor(float out[4]) {
    const gaddr context = L39(MAP_VIEW_CONTEXT);

    out[0] = (float)GREF(int32_t, context + 0x240u);
    out[1] = (float)GREF(int32_t, context + 0x248u);
    out[2] = (float)(GREF(int32_t, context + 0x244u) + 1);
    out[3] = (float)(GREF(int32_t, context + 0x24Cu) + 1);
}

/* Before the game's layout: the view before ends while its camera is the game's, and the whole
 * screen is known before a first view. */
static void view_layout_before(int layout) {
    openrac_frame_view_end();

    /* Before a first view the whole screen's size is taken, if layout 0 has not given it yet. */
    if (s_screen_w <= 0.0f && layout > 0) {
        float r[4];

        read_scissor(r);
        s_screen_w = r[2];
        s_screen_h = r[3];
    }
}

/* After it: layout 0 is the whole screen, any other a view of it. */
static void view_layout_after(int layout) {
    float r[4];

    read_scissor(r);

    /* Layout 0 is the whole screen: its scissor gives the screen's size, and no view starts. */
    if (layout <= 0) {
        s_screen_w = r[2];
        s_screen_h = r[3];
        return;
    }
    /* Each RenderView but the last sends its list, and the loop sends the last after the lines,
     * with no vertical blank between them, then waits for one: the lists are one picture
     * (openrac/picture.h). Measured on Bakisi Isles: a header list, player 0's view in the other
     * buffer, then the header's buffer again with player 1's view, both HUDs, the black corners
     * and the divider. */
    openrac_game_picture_spans_sends();

    /* Without a screen size, or with an empty scissor, no view is started. */
    if (s_screen_w < 1.0f || s_screen_h < 1.0f || r[2] <= r[0] || r[3] <= r[1]) {
        return;
    }

    const int view = layout - (layout >= 6 ? 6 : layout >= 3 ? 3 : 1);
    const openrac_frame_viewport rect = {r[0], r[1], r[2], r[3]};

    openrac_frame_screen(s_screen_w, s_screen_h);
    openrac_frame_view_begin(view, &rect);
}

/* One map's rows, in mp/maps.py CARRIED's order. */
#define MP_MAP(                                                                                    \
    m,                                                                                             \
    vif0,                                                                                          \
    wad,                                                                                           \
    glow1,                                                                                         \
    glow2,                                                                                         \
    effect2,                                                                                       \
    tfrag,                                                                                         \
    ties,                                                                                          \
    shrubs,                                                                                        \
    mobys,                                                                                         \
    draw_side,                                                                                     \
    textures,                                                                                      \
    anim_chain,                                                                                    \
    tfrag_light,                                                                                   \
    tfrag_gifs,                                                                                    \
    tie_colours,                                                                                   \
    tie_gifs,                                                                                      \
    shrub_light,                                                                                   \
    shrub_gifs,                                                                                    \
    moby_gifs,                                                                                     \
    sky,                                                                                           \
    particles,                                                                                     \
    quad,                                                                                          \
    layout,                                                                                        \
    coll                                                                                           \
)                                                                                                  \
    void mp_func_L##m##_##vif0(unsigned int chain) {                                               \
        kick_vif0_chain(chain);                                                                    \
    }                                                                                              \
    int mp_func_L##m##_##wad(int source, int destination) {                                        \
        return wad_decompress(source, destination);                                                \
    }                                                                                              \
    int mp_func_L##m##_##glow1(void) {                                                             \
        return glow_copy();                                                                        \
    }                                                                                              \
    int mp_func_L##m##_##glow2(void) {                                                             \
        return glow_add();                                                                         \
    }                                                                                              \
    int mp_func_L##m##_##effect2(void) {                                                           \
        return soften();                                                                           \
    }                                                                                              \
    int mp_func_L##m##_##tfrag(void) {                                                             \
        return func_L39_005F4690();                                                                \
    }                                                                                              \
    int mp_func_L##m##_##ties(void) {                                                              \
        return func_L39_005F61A0();                                                                \
    }                                                                                              \
    int mp_func_L##m##_##shrubs(void) {                                                            \
        return func_L39_005EDE28();                                                                \
    }                                                                                              \
    int mp_func_L##m##_##mobys(int a0, int a1, int a2, int a3) {                                   \
        return func_L39_005B25C8(a0, a1, a2, a3);                                                  \
    }                                                                                              \
    int mp_func_L##m##_##draw_side(int a0, int a1) {                                               \
        (void)a0;                                                                                  \
        (void)a1;                                                                                  \
        return 0;                                                                                  \
    }                                                                                              \
    int mp_func_L##m##_##textures(int a0) {                                                        \
        (void)a0;                                                                                  \
        return 0;                                                                                  \
    }                                                                                              \
    int mp_func_L##m##_##anim_chain(int a0, int a1) {                                              \
        return moby_chain(a0, a1);                                                                 \
    }                                                                                              \
    int mp_func_L##m##_##tfrag_light(int a0) {                                                     \
        (void)a0;                                                                                  \
        return 0;                                                                                  \
    }                                                                                              \
    int mp_func_L##m##_##tfrag_gifs(void) {                                                        \
        return 0;                                                                                  \
    }                                                                                              \
    int mp_func_L##m##_##tie_colours(void) {                                                       \
        return 0;                                                                                  \
    }                                                                                              \
    int mp_func_L##m##_##tie_gifs(void) {                                                          \
        return 0;                                                                                  \
    }                                                                                              \
    int mp_func_L##m##_##shrub_light(void) {                                                       \
        return 0;                                                                                  \
    }                                                                                              \
    int mp_func_L##m##_##shrub_gifs(void) {                                                        \
        return 0;                                                                                  \
    }                                                                                              \
    int mp_func_L##m##_##moby_gifs(void) {                                                         \
        return 0;                                                                                  \
    }                                                                                              \
    int mp_func_L##m##_##sky(int shell) {                                                          \
        return sky_draw_shell(shell);                                                              \
    }                                                                                              \
    int mp_func_L##m##_##particles(void) {                                                         \
        return part_proc();                                                                        \
    }                                                                                              \
    int mp_func_L##m##_##quad(int a0, int a1) {                                                    \
        return world_quad(a0, a1);                                                                 \
    }                                                                                              \
    void mp_func_L##m##_##layout(int a0, int a1, int a2, int a3) {                                 \
        view_layout_before(a0);                                                                    \
        mp_func_L##m##_##layout##__game(a0, a1, a2, a3);                                           \
        view_layout_after(a0);                                                                     \
    }                                                                                              \
    int mp_func_L##m##_##coll##__game(int a0, int a1, int a2, int a3, int a4);                     \
    int mp_func_L##m##_##coll(int a0, int a1, int a2, int a3, int a4) {                            \
        const int flags = rac3_mp_fix_coll_flags(m, a0, a2, a3);                                   \
        return rac3_coll_line(mp_func_L##m##_##coll##__game, a0, a1, flags, a3, a4);               \
    }

#define MP_MAP_UI(...)
#define MP_MAP_HUD(...)
#define MP_MAP_VU0(...)
#include "mp_maps.h"
