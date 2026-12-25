/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's multiplayer maps (the multiplayer executable, mp.c): the
 * host C of the rows mp/maps.py writes into mp/libraries.tsv. Each map's program carries its own
 * copy of the engine, translated at its own addresses (func_L<map>_...); the routines the port
 * does not run as the console did (the renderers, VIF0's chain, the WAD decompressor) are level
 * 39's copies, at the catalogue's place of each in each map (host/mp_maps.h). What they do is
 * render.c's for level 39 (kMultiplayer) and the single-player levels; their globals are level
 * 39's, relocated to the loaded map's through the two programs as the game read them
 * (OPENRAC_LDATA(39, ...): the next-program hook keeps them, hostgen.json "level_copies" pairs the
 * copies).
 *
 * Level 39's globals named here were found by pairing Veldin's copies of the same routines with
 * level 39's instruction by instruction (each formed by a lui and its low half in both): the sky's
 * shell matrix 0x0024C940 (Veldin's 0x001E0E10), the particle pool and its highest slot
 * 0x0024C188 / 0x0024C190 (0x001E0278 / 0x001E0280), the particles' texture table 0x002961C0
 * (0x00220A40), the effect textures' upload count and records 0x0024B9FC / 0x0025D9C0
 * (0x001DF97C / 0x001E7880), the screen glow's word 0x00245BB4 (0x001DBCA4), and the view context
 * 0x0025D6C0 (Veldin's 0x001E7580, profile.cpp's).
 *
 * The simulation also uses the map's speed scales and collision line. The latter runs the game's
 * own coll_line on a bounded gather with the original flags. No routine
 * here creates, updates, culls or removes a moby or a particle. */
#include <math.h>
#include <rac3_version.h>
#include <stdint.h>
#include <string.h>

#include "frame_list_owner.h"
#include "game/common/lib/wad_routine.h"
#include "mp/game_protos.h"
#include "mp_custom_map.h"
#include "mp_menus.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/picture.h"
#include "openrac/ui.h"
#include "pal60_data.h"
#include "rac3_coll_line.h"
#include "rac3_screen.h"
#include "split_view.h"
#include "ui2d.h"
#include "ui_adapter.h"

/* host/mp_foreign_class.c: once a map has its own classes, those it imports from other maps. */
void rac3_mp_foreign_classes_load(int map);

/* ---- Level 39's globals in the loaded map ---- */

/* Reads a global of level 39's program, in the map loaded now. */
#define L39(a) OPENRAC_LDATA(39, (gaddr)(a))

/* Level 39's globals the maps' copies of the renderers read, found as the file comment says
 * (seen in game code: the pairing of Veldin's copies with level 39's). */
#define MAP_GLOW_WORD RAC3_LADDR(39, 0x00245BB4u)
#define MAP_GLOW_BLUR RAC3_LADDR(39, 0x00245BD8u) /* the blur byte, 0x24 after the glow word */
#define MAP_SKY_MATRIX RAC3_LADDR(39, 0x0024C940u)
#define MAP_PARTICLE_POOL RAC3_LADDR(39, 0x0024C188u)
#define MAP_PARTICLE_HIGHEST RAC3_LADDR(39, 0x0024C190u)
#define MAP_PARTICLE_TEXTURES RAC3_LADDR(39, 0x002961C0u)
#define MAP_TEXTURE_UPLOADS RAC3_LADDR(39, 0x0024B9FCu)
#define MAP_TEXTURE_RECORDS RAC3_LADDR(39, 0x0025D9C0u)
#define MAP_LIST_POINTER RAC3_LADDR(39, 0x0024CAD0u)

/* The view context (UpdateViewContext's block, profile.cpp's view_context). */
#define MAP_VIEW_CONTEXT RAC3_LADDR(39, 0x0025D6C0u)

/* The view's half-angle tangents, across and up, in the view context. */
#define VIEW_TAN_X 0xB0u
#define VIEW_TAN_Y 0xB4u
#define VIEW_LOW 0x268u /* the layout row's `low` */

/* The view's scissor in the screen's pixels, as words of the view context, which the view layout
 * writes from its table: left, right (included), top and bottom (included). */
#define VIEW_SCISSOR_LEFT 0x240u
#define VIEW_SCISSOR_RIGHT 0x244u
#define VIEW_SCISSOR_TOP 0x248u
#define VIEW_SCISSOR_BOTTOM 0x24Cu

/* The view layouts the maps' loop asks for (seen in game code: level 39's 0x005771D0). Layout 0 is
 * the whole screen; a layout from 1 is a view of the first one that fits the players: 1 and 2
 * with two players, 3 to 5 with three, 6 to 9 with four. */
#define LAYOUT_TWO_PLAYERS 1
#define LAYOUT_THREE_PLAYERS 3
#define LAYOUT_FOUR_PLAYERS 6

/* The view layouts' table (view_layout_apply, Veldin's 0x00403168, reads a row by the layout). */
#define MAP_VIEW_LAYOUTS RAC3_LADDR(39, 0x00481AC0u)

/* The core's rectangle of the view being drawn, which every 2D routine of the game places by. */
#define VIEW_RECT RAC3_MADDR(0x00240300u)

/* The DMA channel register block of VIF0 (documented: the EE's memory map) and the mask that turns
 * a chain's address into the physical one the channel takes (seen in game code: KickVif0Chain). */
#define MAP_VIF0_CHANNEL 0x10008000u
#define MAP_PHYSICAL_MASK 0x0FFFFFFFu

/* ---- The renderers' shared steps ---- */

/* The draw passes of level 39's copy of the engine, which render.c runs natively (the terrain, the
 * ties, the shrubs, the mobys), and the steps it shares with the single-player levels (the sky,
 * the particles, the world quads). */
int func_L39_005F4690(void);
int func_L39_005F61A0(void);
int func_L39_005EDE28(void);
int func_L39_005B25C8(int a0, int a1, int a2, int a3);
int rac3_sky_draw_shell(int shell, gaddr matrix);
int rac3_part_proc(gaddr pool_word, gaddr highest_word, gaddr table);
void rac3_world_quad(gaddr record, gaddr matrix, gaddr uploads, gaddr records, gaddr list);
/* Sets the size the GUI's elements are fractions of (gui_set_screen_size). */
void mp_func_L39_006137E8(float width, float height);

/* water_plane.c: draws the water plane of `moby`, the map's callback at `copy`. */
void rac3_water_plane_map(int moby, gaddr copy);

/* The boot program's sceDmaSend (dma.c). */
void func_0012D938(gaddr channel, gaddr tag);

/* Sends a map's VIF0 chain through sceDmaSend, as KickVif0Chain does (dma.c). */
static inline void kick_vif0_chain(unsigned int chain) {
    func_0012D938(MAP_VIF0_CHANNEL, (gaddr)chain & MAP_PHYSICAL_MASK);
}

/* Unpacks a WAD stream for a map's copy of the decompressor; a gameplay file's 50 Hz numbers
 * become NTSC-U's. */
static inline int wad_decompress(int source, int destination) {
    const int written = openrac_wad_routine(source, destination, "Up Your Arsenal");

    rac3_pal60_settings((gaddr)source, (gaddr)destination, RAC3_PAL60_MP_BUFFER);

    mp_custom_unpacked((gaddr)source, (gaddr)destination, written);

    return written;
}

/* ---- The screen effects ---- */

/* Returns the screen glow's three globals, as the map's copy of level 39 holds them: the glow
 * word, the blur byte and the list pointer. The glow and the second effect are drawn natively as
 * the single-player levels' are (screen.c). */
static Rac3Glow map_glow(void) {
    const Rac3Glow g = {L39(MAP_GLOW_WORD), L39(MAP_GLOW_BLUR), L39(MAP_LIST_POINTER)};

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
    return rac3_screen_soften(L39(MAP_LIST_POINTER), L39(RAC3_LADDR(39, 0x0025D6C0u)));
}

/* ---- Mobys ---- */

/* Poses the moby at `a0` with the joint marks at `a1` through the window's evaluator, in the place
 * of the game's moby_anim_eval_chain (func_L01_00440090). The pose is for drawing only. Returns 0.
 */
static inline int moby_chain(int a0, int a1) {
    openrac_game_moby_chain((gaddr)a0, (gaddr)a1);
    return 0;
}

/* Poses a moby for level 39's own copy of moby_anim_eval_chain (the menus', which the loading ship
 * of the START screen runs). Its code writes the DMA registers in chain mode, which the port's
 * scratchpad copies do not model, so the window's evaluator runs instead. */
int mp_func_L39_005B0AE0(int a0, int a1) {
    return moby_chain(a0, a1);
}

/* Poses a moby for the executable's own copy (its loading screens' ship), as the boot program's
 * (func_003CA9C0, render.c). Returns 0. */
int mp_func_0029E1E0(int a0, int a1) {
    return moby_chain(a0, a1);
}

/* Answers level 39's copy of MobyAnimProc's draw side (func_L01_00441A98) with 0: the game's code
 * builds a scratchpad DMA chain, which the port does not send. */
float mp_func_L39_005B24E8(int a0, int a1) {
    (void)a0;
    (void)a1;
    return 0.0f;
}

/* Answers level 39's copy of the moby textures' DMA (func_L01_004417E8) with 0: the port has no
 * textures to send. */
int mp_func_L39_005B2238(int a0) {
    (void)a0;
    return 0;
}

/* Draws the moby list for level 39's own MobyProc (the menus'), with the maps' native drawing
 * (render.c), so its mobys appear with the camera the menu set. The profile editor's skin preview
 * (func_L39_006B7EB0) draws its two mobys with it, through func_L39_005ABFE8. Run as the game's, it
 * built VU1 packets the port does not draw, and the preview's box stayed empty.
 *
 * Returns `a1`, the job list's end as it came in: the caller keeps the result as the end
 * (0x0024BF58) and steps it back 0x10, and no job is queued because the draw side above runs none.
 * The boot program's copy hands it back the same way (render.c's func_003CB798). */
int mp_func_L39_005B25C8(int a0, int a1, int a2, int a3) {
    func_L39_005B25C8(a0, a1, a2, a3);
    return a1;
}

/* ---- Sky, particles and world quads ---- */

/* Draws sky shell `shell` with the map's copy of the shell matrix. */
static inline int sky_draw_shell(int shell) {
    return rac3_sky_draw_shell(shell, L39(MAP_SKY_MATRIX));
}

/* Draws the particles the game's PartProc keeps (rac3_part_proc, render.c), with the map's copy of
 * their pool and texture table. The pool is the game's own: this reads it and never adds or
 * removes a particle. */
static inline int part_proc(void) {
    return rac3_part_proc(
        L39(MAP_PARTICLE_POOL), L39(MAP_PARTICLE_HIGHEST), L39(MAP_PARTICLE_TEXTURES)
    );
}

/* Draws the particles of the menus' program (level 39) as the maps'. Returns 0. */
int mp_func_L39_005C4768(void) {
    return part_proc();
}

/* Draws the particles of the executable's own loading screens, from its pool, as the boot program's
 * (func_003CD790, render.c). Returns 0. */
int mp_func_0028F0A8(void) {
    return rac3_part_proc(
        RAC3_MADDR(0x00244528u), RAC3_MADDR(0x00244530u), RAC3_MADDR(0x0024D580u)
    );
}

/* The menus' DrawTfrag, tie pass and shrub pass, and the vertex lighting of their terrain and ties.
 * They show nothing, as when they ran the game's code: that built VU1 packets, which the port does
 * not draw, and what stands behind the menus is a map the port puts there (mp_backdrop_menu.c). Each
 * returns 0. */
int mp_func_L39_005F4690(void) {
    return 0;
}

int mp_func_L39_005F61A0(void) {
    return 0;
}

int mp_func_L39_005EDE28(void) {
    return 0;
}

int mp_func_L39_005F5720(int a0) {
    (void)a0;
    return 0;
}

int mp_func_L39_005F9F80(void) {
    return 0;
}

int mp_func_L39_005EFA10(void) {
    return 0;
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

/* ---- Split screen ---- */

/* Each frame the maps' view loop (level 39's 0x005771D0, map 50's 0x00454AD0) draws every local
 * player's view: RenderView (0x00576E48, map 50's 0x00454748) keeps the view's player, runs its
 * callback, lays the view out (the view layout routine, with the layout: 1 + the player for two
 * players, 3 + for three, 6 + for four, from the table it reads) and runs DrawFrame with that
 * player's camera. Then the loop lays out the whole screen (layout 0) and draws the lines between
 * the views over them (seen in game code).
 *
 * So a layout other than 0 starts a view of the frame recorder, and the next layout ends it, while
 * the game still holds the camera the view was drawn with; the one screen's world is recorded
 * otherwise (openrac/frame.h, frontend/split_views.cpp). The whole screen's size is the view
 * context's scissor at layout 0. */

/* The whole screen's width and height in pixels, 0 until a layout has given them. */
static float s_screen_w = 0.0f;
static float s_screen_h = 0.0f;

/* The shape (width over height) of the view being drawn as the window shows it, when it is one of two
 * players' (widen_view), else 0. */
static float s_view_aspect = 0.0f;

float rac3_view_wider(void) {
    const gaddr context = L39(MAP_VIEW_CONTEXT);

    const float tan_x = GREF(float, context + VIEW_TAN_X),
                tan_y = GREF(float, context + VIEW_TAN_Y);

    /* The whole screen's view opens as the picture does; so does one the game has not set up. */
    if (s_view_aspect <= 0.0f || !(tan_x > 0.01f && tan_y > 0.01f)) {
        return openrac_game_picture_wider();
    }

    /* A player's view keeps the game's vertical angle and opens across to its shape
     * (split_views.cpp): the game's horizontal angle for it is a few hundredths narrower. */
    return tan_y * s_view_aspect / tan_x;
}

/* A split-screen view's sides (rac3_view_sides), and whether one is being drawn. */
static float s_view_left, s_view_right;
static int s_in_view;

void rac3_view_sides(float* left, float* right) {
    const float width = (float)GREF(int16_t, rac3_ui_frame() + 0x150u);
    const float more = (openrac_game_picture_wider() - 1.0f) * width * 0.5f;

    *left = s_in_view ? s_view_left : -more;
    *right = s_in_view ? s_view_right : width + more;
}

/* The maps' list buffers: a picture's views are recorded as one (frame_list_owner.h). */
static rac3_map_lists s_map_lists;

/* Reads the view's scissor as left, top, right and bottom, the last two one past the last pixel. */
static void read_scissor(float out[4]) {
    const gaddr context = L39(MAP_VIEW_CONTEXT);

    out[0] = (float)GREF(int32_t, context + VIEW_SCISSOR_LEFT);
    out[1] = (float)GREF(int32_t, context + VIEW_SCISSOR_TOP);
    out[2] = (float)(GREF(int32_t, context + VIEW_SCISSOR_RIGHT) + 1);
    out[3] = (float)(GREF(int32_t, context + VIEW_SCISSOR_BOTTOM) + 1);
}

/* Returns the first layout of the group that holds `layout` (two, three or four players), so that
 * `layout` minus it is the view's player. */
static int first_layout_of_group(int layout) {
    if (layout >= LAYOUT_FOUR_PLAYERS) {
        return LAYOUT_FOUR_PLAYERS;
    }

    if (layout >= LAYOUT_THREE_PLAYERS) {
        return LAYOUT_THREE_PLAYERS;
    }

    return LAYOUT_TWO_PLAYERS;
}

/* Returns how many players share the screen in the group of layouts that holds `layout`. */
static int players_of_group(int layout) {
    if (layout >= LAYOUT_FOUR_PLAYERS) {
        return 4;
    }

    return layout >= LAYOUT_THREE_PLAYERS ? 3 : 2;
}

/* ---- Two players' views over the whole picture ---- */

/* The game gave two players a view each of two thirds of the screen's width, one up and left, one
 * down and right, with a panel beside each. The port gives each half of the whole picture instead,
 * one above the other or side by side, without panels. The game still draws its own views: the rows
 * of its layout table say where, and once it has read one the rectangle its 2D is placed by is set
 * for each part of the view (split_view.h). */

/* A row of the view layouts' table (seen in game code: view_layout_apply). */
typedef struct ViewLayout {
    /* The scissor's edges, in parts of the screen. */
    float left, right, top, bottom;
    /* The view's size and its middle from the screen's, in parts of the screen. */
    float width, height, middle_x, middle_y;
    /* Set for a view as wide as two thirds and half as high: the vertical angle is a quarter less. */
    int32_t low;
    /* What the camera's angle is multiplied by. */
    float angle;
} ViewLayout;

_Static_assert(sizeof(ViewLayout) == 40, "a row of the view layouts' table");

/* The size of the game's own view of two players: two thirds of the screen by half. */
#define GAME_VIEW_WIDTH 341
#define GAME_VIEW_HEIGHT 224

/* The camera's angle in a view beside another. A tall view shows the world less wide, so it opens
 * more than the game's 0.97 for a low one: about 53 degrees across at 16:9. */
#define TALL_VIEW_ANGLE 1.2f

/* The size of the match's HUD in a low view, where it would touch the radar under it. */
#define OVER_LOW_SCALE 0.78f

/* The right end and the bottom of the match's clock, which the game puts at the bottom left of the
 * whole screen for two players, in parts of it (seen in game code: mp_match_timer_start). */
#define TIMER_RIGHT 0.275f
#define TIMER_BOTTOM 0.926f

/* The clock stands beside the radar, as for one player: how far the radar reaches from a view's
 * right edge, and its bottom from the view's. */
#define RADAR_WIDTH 82.0f
#define RADAR_UP 9.0f

/* How far the match's HUD reaches from the right edge at its own size. */
#define MATCH_HUD_WIDTH 68.0f

/* Lines the scoreboard goes down in a tall view, to start under the match's HUD. */
#define SCOREBOARD_DOWN 14.0f

/* The two views of the picture being drawn. */
static struct {
    /* The players side by side, as the setting stood when the first view was laid out. */
    int beside;
    /* The view being drawn, -1 for none. */
    int player;
    /* Both views are drawn, and the match's HUD follows, now in this player's view. */
    int over, over_player;
    /* What the view covers: left, top, right, bottom in the screen's 2D pixels. */
    float rect[4];
    /* The canvas of the part being drawn, and what the port's 2D was told of it. */
    Rac3SplitCanvas canvas;
    openrac_ui_split_view view;
    /* A tall view's own vertical tangent while the HUD is drawn as in a low one, 0 otherwise. */
    float tan_y;
} s_split = {.player = -1};

/* Works out what `player`'s view covers of the picture, in the screen's 2D pixels: it reaches past
 * the screen's sides when the picture is wider than 4:3. */
static void split_rect(int player, float out[4]) {
    const float more = (openrac_game_picture_wider() - 1.0f) * s_screen_w * 0.5f;

    out[0] = -more;
    out[1] = 0.0f;
    out[2] = s_screen_w + more;
    out[3] = s_screen_h;

    /* The first player has the left or the upper half. */
    if (s_split.beside) {
        out[player == 0 ? 2 : 0] = s_screen_w * 0.5f;
    } else {
        out[player == 0 ? 3 : 1] = s_screen_h * 0.5f;
    }
}

/* Writes the game's layout row of `player`'s view, which it reads next. */
static void split_layout_write(int player) {
    const gaddr row =
        L39(MAP_VIEW_LAYOUTS) + (gaddr)(LAYOUT_TWO_PLAYERS + player) * (gaddr)sizeof(ViewLayout);
    float rect[4];

    split_rect(player, rect);

    ViewLayout v = {0.0f, 1.0f, 0.0f, 1.0f, 2.0f / 3.0f, 0.5f, 0.0f, 0.0f, 1, 30.0f / 31.0f};

    /* A tall view is drawn at the whole screen's size around its own middle; a low one at the
     * game's own, in the middle of its half. */
    if (s_split.beside) {
        v.left = player == 0 ? 0.0f : 0.5f;
        v.right = v.left + 0.5f;
        v.width = 1.0f;
        v.height = 1.0f;
        v.middle_x = (rect[0] + rect[2]) * 0.5f / s_screen_w - 0.5f;
        v.low = 0;
        v.angle = TALL_VIEW_ANGLE;
    } else {
        v.top = player == 0 ? 0.0f : 0.5f;
        v.bottom = v.top + 0.5f;
        v.middle_y = player == 0 ? -0.25f : 0.25f;
    }

    memcpy(G(row), &v, sizeof(v));
}

/* Moves the game's 2D to a rectangle `width` x `height` around (x, y) of the screen. */
static void view_rect_write(int width, int height, float x, float y) {
    const int left = (int)floorf(x - (float)width * 0.5f + 0.5f);
    const int top = (int)floorf(y - (float)height * 0.5f + 0.5f);
    int origin_x, origin_y;

    rac3_ui_origin(&origin_x, &origin_y);
    const int32_t rect[8] =
        {width,
         height,
         left + width / 2,
         top + height / 2,
         origin_x + left * 16,
         origin_y + top * 16,
         origin_x + (left + width) * 16,
         origin_y + (top + height) * 16};

    memcpy(G(VIEW_RECT), rect, sizeof(rect));
    mp_func_L39_006137E8((float)width, (float)height);
}

/* How much of the view is free on each side of a canvas `width` wide on the screen: with the HUD
 * kept in the middle (the player's setting) a low view counts as wide as the game's screen. */
static float split_side(float width) {
    float across = s_split.rect[2] - s_split.rect[0];

    if (!s_split.beside && openrac_game_hud_side() == 0) {
        across = s_screen_w;
    }

    return fmaxf((across - width) * 0.5f, 0.0f);
}

/* Draws the HUD's models in a tall view as high as in a low one, which the HUD is laid out for:
 * their height follows the view's vertical angle (seen in game code: view_projection_setup). */
static void split_hud_angle(void) {
    const gaddr context = L39(MAP_VIEW_CONTEXT);

    /* A low view has that angle already. */
    if (!s_split.beside || s_split.tan_y > 0.0f) {
        return;
    }

    s_split.tan_y = GREF(float, context + VIEW_TAN_Y);
    GREF(int32_t, context + VIEW_LOW) = 1;
}

/* Gives a tall view its own angle back. */
static void split_hud_angle_end(void) {
    const gaddr context = L39(MAP_VIEW_CONTEXT);

    /* Nothing to give back. */
    if (s_split.tan_y <= 0.0f) {
        return;
    }

    GREF(float, context + VIEW_TAN_Y) = s_split.tan_y;
    GREF(int32_t, context + VIEW_LOW) = 0;
    s_split.tan_y = 0.0f;
}

void rac3_split_part(Rac3SplitPart part) {
    if (s_split.player < 0) {
        return;
    }

    const float* const r = s_split.rect;
    const float across = r[2] - r[0], up = r[3] - r[1];
    const float x = (r[0] + r[2]) * 0.5f, y = (r[1] + r[3]) * 0.5f;
    /* A view narrower than the game's own, as two side by side are at 4:3, holds it smaller. */
    const float scale = part == RAC3_SPLIT_WORLD ? 1.0f : fminf(across / GAME_VIEW_WIDTH, 1.0f);
    int width = (int)(across + 0.5f), height = (int)(up / scale + 0.5f);

    /* The HUD's parts are placed in the game's own view, then go out to the edges. */
    if (part != RAC3_SPLIT_WORLD) {
        width = GAME_VIEW_WIDTH;
        height = part == RAC3_SPLIT_HUD ? GAME_VIEW_HEIGHT : height;
    }

    const Rac3SplitCanvas canvas = {
        .player = s_split.player,
        .beside = s_split.beside,
        .width = (float)width,
        .height = (float)height,
        .scale = scale,
        .side = split_side((float)width * scale) / scale,
        .down = fmaxf(up / scale - (float)height, 0.0f) * 0.5f,
        .match = MATCH_HUD_WIDTH * (s_split.beside ? 1.0f : OVER_LOW_SCALE) / scale,
        .middle_x = x,
        .middle_y = y,
        .cut =
            {fmaxf(r[0], 0.0f), fmaxf(r[1], 0.0f), fminf(r[2], s_screen_w), fminf(r[3], s_screen_h)}
    };
    openrac_ui_split_view view = {
        .rect = {r[0], r[1], r[2], r[3]},
        .canvas =
            {x - canvas.width * 0.5f,
             y - canvas.height * 0.5f,
             x + canvas.width * 0.5f,
             y + canvas.height * 0.5f},
        .scale = scale,
    };

    /* Only the game's HUD is placed by its elements; the port places its own panels. */
    if (part == RAC3_SPLIT_HUD) {
        view.side = canvas.side * scale;
        view.down = canvas.down * scale;
        split_hud_angle();
    }

    s_split.canvas = canvas;
    s_split.view = view;
    view_rect_write(width, height, x, y);
    openrac_ui_view(&view);
}

int rac3_split_canvas(Rac3SplitCanvas* out) {
    if (s_split.player < 0) {
        return 0;
    }

    *out = s_split.canvas;
    return 1;
}

void rac3_split_scoreboard(int on) {
    /* A low view has the room beside it. */
    if (s_split.player < 0 || !s_split.beside) {
        return;
    }

    openrac_ui_split_view view = s_split.view;

    /* The canvas goes up, so what is on it comes down. */
    if (on) {
        view.canvas[1] -= SCOREBOARD_DOWN;
        view.canvas[3] -= SCOREBOARD_DOWN;
    }

    openrac_ui_view(&view);
}

int rac3_split_over(void) {
    return s_split.over;
}

/* Puts what follows of the match's HUD in `player`'s view, drawn at `scale`: the point (x, y) of the
 * game's screen comes `in` pixels from the view's right edge and `up` lines from its top, or from its
 * bottom when `up` is negative. */
static void split_over_place(int player, float scale, float x, float y, float in, float up) {
    openrac_ui_split_view view = {.scale = scale};

    split_rect(player, view.rect);

    const float half_x = (view.rect[2] - view.rect[0]) * 0.5f / scale;
    const float half_y = (view.rect[3] - view.rect[1]) * 0.5f / scale;
    float right = view.rect[2];

    /* With the HUD kept in the middle, a low view's stays on the game's screen. */
    if (!s_split.beside && openrac_game_hud_side() == 0) {
        right = s_screen_w;
    }

    /* The canvas's middle is the view's. */
    const float from_middle = right - in - (view.rect[0] + view.rect[2]) * 0.5f;
    const float middle_x = x - from_middle / scale;
    const float middle_y = up < 0.0f ? y - up / scale - half_y : y - up / scale + half_y;

    view.canvas[0] = middle_x - half_x;
    view.canvas[1] = middle_y - half_y;
    view.canvas[2] = middle_x + half_x;
    view.canvas[3] = middle_y + half_y;
    openrac_ui_view(&view);
}

void rac3_split_over_view(int player) {
    /* Drawn in both: what follows is the whole screen's again. */
    if (player < 0) {
        openrac_ui_view(NULL);
        s_split.over = 0;
        return;
    }

    s_split.over_player = player;
    split_over_place(player, s_split.beside ? 1.0f : OVER_LOW_SCALE, s_screen_w, 0.0f, 0.0f, 0.0f);
}

void rac3_split_over_timer(int on) {
    /* The rest of the match's HUD goes on where it was. */
    if (!on) {
        rac3_split_over_view(s_split.over_player);
        return;
    }

    float rect[4];

    split_rect(s_split.over_player, rect);

    /* The radar is smaller in a view narrower than the game's own. */
    const float radar = fminf((rect[2] - rect[0]) / GAME_VIEW_WIDTH, 1.0f);

    split_over_place(
        s_split.over_player,
        OVER_LOW_SCALE,
        TIMER_RIGHT * s_screen_w,
        TIMER_BOTTOM * s_screen_h,
        RADAR_WIDTH * radar,
        -RADAR_UP * radar
    );
}

/* Draws the line between the two views, across the whole picture. */
static void split_divider(void) {
    static const uint32_t black[4] = {0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u};
    float first[4], second[4];

    split_rect(0, first);
    split_rect(1, second);

    openrac_ui_split_view whole = {
        .rect = {first[0], first[1], second[2], second[3]},
        .canvas = {first[0], first[1], second[2], second[3]},
        .scale = 1.0f,
    };
    float line[4] = {first[0], first[3] - 1.0f, second[2], first[3] + 1.0f};

    /* Between two views side by side it stands. */
    if (s_split.beside) {
        line[0] = first[2] - 1.0f;
        line[1] = first[1];
        line[2] = first[2] + 1.0f;
        line[3] = second[3];
    }

    openrac_ui_view(&whole);
    openrac_ui_draw_rect(NULL, line, NULL, black, OPENRAC_UI_FLAT);
    openrac_ui_view(NULL);
}

/* Starts `player`'s view, one of two players', once the game has laid it out. */
static void split_view_start(int player) {
    const float wider = openrac_game_picture_wider();
    const float more = (wider - 1.0f) * s_screen_w * 0.5f;

    s_split.player = player;
    split_rect(player, s_split.rect);

    const float* const r = s_split.rect;
    const openrac_frame_viewport rect = {(r[0] + more) / wider, r[1], (r[2] + more) / wider, r[3]};

    /* The game's screen is 4:3 whatever its pixels are. */
    s_view_aspect = (4.0f / 3.0f) * ((r[2] - r[0]) / s_screen_w) / ((r[3] - r[1]) / s_screen_h);
    s_view_left = r[0];
    s_view_right = r[2];
    s_in_view = 1;

    openrac_frame_screen(s_screen_w, s_screen_h);
    openrac_frame_view_begin(player, &rect);
    rac3_split_part(RAC3_SPLIT_WORLD);
}

/* Runs before the game's view layout `layout`: ends the view before it while the camera is still
 * the one it was drawn with, and takes the whole screen's size before a first view. */
static void view_layout_before(int layout) {
    split_hud_angle_end();
    s_view_aspect = 0.0f;
    s_in_view = 0;
    s_split.over = 0;
    s_split.player = -1;
    openrac_ui_view(NULL);
    openrac_frame_view_end();

    /* Before a first view the whole screen's size is taken, if layout 0 has not given it yet. */
    if (s_screen_w <= 0.0f && layout > 0) {
        float r[4];

        read_scissor(r);
        s_screen_w = r[2];
        s_screen_h = r[3];
    }

    /* Both views of a picture lie the same way: the setting is read with the first, which can be
     * either player's. */
    if (layout > 0 && !s_map_lists.in_views) {
        s_split.beside = openrac_game_option("game_split_screen", 0) != 0;
    }

    /* Two players' views are laid out by the port's rows. */
    if (layout > 0 && layout < LAYOUT_THREE_PLAYERS && s_screen_w >= 1.0f) {
        split_layout_write(layout - LAYOUT_TWO_PLAYERS);
    }
}

/* Runs after the game's view layout `layout`: layout 0 is the whole screen, any other a view of
 * it, which starts a view of the frame recorder. */
static void view_layout_after(int layout) {
    float r[4];

    read_scissor(r);

    /* Layout 0 is the whole screen: its scissor gives the screen's size, and no view starts. */
    if (layout <= 0) {
        s_screen_w = r[2];
        s_screen_h = r[3];

        /* After two players' views the game draws the frame round them, which the port's views
         * leave no room for: a line between them stands for it. The loop lays the whole screen out
         * again once the picture is sent. */
        s_split.over = s_map_lists.in_views == 2;
        rac3_ui2d_split_frame(s_split.over);
        if (s_split.over) {
            split_divider();
        }

        rac3_map_views_end(&s_map_lists);
        return;
    }
    /* Each RenderView but the last sends its list, and the loop sends the last after the lines,
     * with no vertical blank between them, then waits for one: the lists are one picture
     * (openrac/picture.h). Measured on Bakisi Isles: a header list, player 0's view in the other
     * buffer, then the header's buffer again with player 1's view, both HUDs, the black corners
     * and the divider. */
    openrac_game_picture_spans_sends();
    rac3_ui2d_split_frame(0);
    rac3_map_views_begin(&s_map_lists, players_of_group(layout));

    /* Without a screen size, or with an empty scissor, no view is started. */
    if (s_screen_w < 1.0f || s_screen_h < 1.0f || r[2] <= r[0] || r[3] <= r[1]) {
        return;
    }

    const int view = layout - first_layout_of_group(layout);

    /* Two players' views share the whole picture. */
    if (players_of_group(layout) == 2) {
        split_view_start(view);
        return;
    }

    /* Three or four players' are the game's own: in shares of the whole picture, `more` wider than
     * the screen on each side. */
    const openrac_frame_viewport rect = {r[0], r[1], r[2], r[3]};
    const float wider = openrac_game_picture_wider();
    const float more = (wider - 1.0f) * s_screen_w * 0.5f;

    s_view_left = rect.x0 * wider - more;
    s_view_right = rect.x1 * wider - more;
    s_in_view = 1;

    openrac_frame_screen(s_screen_w, s_screen_h);
    openrac_frame_view_begin(view, &rect);
}

/* ---- Who shares the screen ---- */

/* Pad reads a wish for two players lasts: the menus ask once a frame, a pause between two of their
 * screens lasts a few. */
#define WANT_READS 60

/* How many players the menus asked for, and the pad reads the wish still lasts. */
static int s_want, s_want_reads;

void rac3_local_players_want(int count) {
    s_want = count;
    s_want_reads = WANT_READS;
}

/* Says before each read of the first pad how many players share the screen: two when the menus asked
 * for it, and through the loading and the match that follow, whose count the game keeps. */
void rac3_local_players_say(void) {
    const gaddr count = GREF(gaddr, LOCAL_PLAYERS);
    const int playing = count != 0 && count <= GUEST_RAM_SIZE - 4u && (count & 3u) == 0
                        && GREF(int32_t, count) == 2;
    const int wanted = s_want_reads > 0 && s_want == 2;

    s_want_reads -= s_want_reads > 0;
    openrac_game_local_players(playing || wanted ? 2 : 1);
}

/* ---- The maps' rows ---- */

/* Writes one map's host C: the functions mp/maps.py CARRIED lists for map `m`, each at the place
 * of the map's own copy (the parameters name them, in CARRIED's order; mp_maps.h gives the places).
 * Each row's name in mp/libraries.tsv is mp_func_L<m>_<place>.
 *
 * - vif0, wad: KickVif0Chain and the WAD decompressor, as level 39's copies are (above).
 * - glow1, glow2, effect2: the screen glow and the second effect, drawn natively.
 * - tfrag, ties, shrubs, mobys: the draw passes, level 39's copies run natively (render.c).
 *   Use the menu's MobyProc adapter so the map's func_L39_005ABFE8 keeps its list cursor.
 * - draw_side, textures, anim_chain: the mobys' draw side and textures (nothing to send) and the
 *   pose evaluator.
 * - tfrag_light, tfrag_gifs, tie_colours, tie_gifs, shrub_light, shrub_gifs, moby_gifs: the
 *   console's packet patching and lighting, left to the extracted level; each answers 0.
 * - sky, particles, quad: the sky shell, the particles and the world quad, drawn natively.
 * - layout: the view layout, wrapped for the split screen (above).
 * - coll: func_L39_00550D48 uses flags zero on both consoles. In map 40's
 *   0044D138 bit zero skips world collision. Keep those flags on remote shots too.
 * - rate: func_L39_005A12B8 can request 50 Hz while loading a map. Run that map's own
 *   func_L39_005BA0F8 in 60 Hz mode, as mp_pal60.c does in the menu. Clearing the flag at
 *   frame end alone would leave the speed scales set for 50 Hz.
 *
 * MP_MAP_UI, MP_MAP_HUD and MP_MAP_VU0 lines of the same header belong to ui2d.c, hud.c,
 * textures.c and trig.c; here they expand to nothing. */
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
    coll,                                                                                          \
    rate,                                                                                          \
    list_init,                                                                                     \
    list_swap                                                                                      \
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
        return mp_func_L39_005B25C8(a0, a1, a2, a3);                                               \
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
        return rac3_coll_line(m, mp_func_L##m##_##coll##__game, a0, a1, a2, a3, a4);               \
    }                                                                                              \
    void mp_func_L##m##_##rate##__game(int fifty);                                                 \
    void mp_func_L##m##_##rate(int fifty) {                                                        \
        (void)fifty;                                                                               \
        mp_func_L##m##_##rate##__game(0);                                                          \
    }                                                                                              \
    void mp_func_L##m##_##list_init##__game(void);                                                 \
    void mp_func_L##m##_##list_init(void) {                                                        \
        rac3_map_list_rebuilt(                                                                     \
            &s_map_lists, mp_func_L##m##_##list_init##__game, L39(MAP_LIST_POINTER), 0             \
        );                                                                                         \
    }                                                                                              \
    void mp_func_L##m##_##list_swap##__game(void);                                                 \
    void mp_func_L##m##_##list_swap(void) {                                                        \
        rac3_map_list_rebuilt(                                                                     \
            &s_map_lists, mp_func_L##m##_##list_swap##__game, L39(MAP_LIST_POINTER), 1             \
        );                                                                                         \
    }

/* Each map's core load reports its classes' sizes once it has registered them, before it makes its
 * mobys: the classes the map imports from other maps are registered there (mp_foreign_class.c). */
#define MP_MAP_CLASSES(m, class_sizes)                                                             \
    int mp_func_L##m##_##class_sizes##__game(int entries, int count, int end);                     \
    int mp_func_L##m##_##class_sizes(int entries, int count, int end) {                            \
        const int result = mp_func_L##m##_##class_sizes##__game(entries, count, end);              \
        rac3_mp_foreign_classes_load(m);                                                           \
        return result;                                                                             \
    }
/* A map with open water round it (class 2871): its copy of the plane's draw callback
 * (water_plane.c). Maps without have no line. */
#define MP_MAP_WATER(m, water)                                                                     \
    void mp_func_L##m##_##water(int moby) {                                                        \
        rac3_water_plane_map(moby, 0x##water##u);                                                  \
    }
#include "mp_maps.h"
