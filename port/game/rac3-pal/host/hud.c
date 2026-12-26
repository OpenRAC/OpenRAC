/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Up Your Arsenal: the level's HUD, as Going Commando's (rac2/host/hud.c, ui2d.c). Every level's
 * program carries the same HUD code as Going Commando's core, paired instruction by instruction
 * with Veldin's copies (IDENTIFIED.tsv), which hostgen names after Veldin's places:
 *
 * - its sprites, a HUD texture by its number drawn as a sprite (func_0028E868, func_0028ECD8,
 *   func_0028F078 and the gradient func_0028EA58 there), go to the window as records through the
 *   shared 2D layer (openrac/ui.h), placed by the list's cursor with nothing written into the
 *   list, so nothing of the HUD is drawn from the game's packets;
 * - its 13 slots (0x90 bytes each, Veldin's at 0x002E60D0), whose update (func_L01_0041FE80, Going
 *   Commando's func_0028E458, from DrawFrame) runs each slot's draw: with the player's "HUD: Edges"
 *   the slots anchored left or right are drawn out at the sides of a picture wider than the game's
 *   (game/common/lib/hud_edges.h), what Ratchet & Clank's and Going Commando's ports do.
 */
#include <stdint.h>
#include <string.h>

#include "../../common/lib/hud_edges.h"
#include "game_protos.h"
#include "mp/game_protos.h"
#include "mp_hud_panel.h"
#include "mp_ping.h"
#include "openrac/frame.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/mp_ui.h"
#include "openrac/ui.h"
#include "rac3_version.h"
#include "save_marks.h"
#include "split_view.h"
#include "textures.h"
#include "ui2d.h"
#include "ui_adapter.h"

int rac3_level_mode(uint32_t* mode); /* tools.c */

/* Draws the HUD's slots through the game's own routine. */
static void draw_slots(void) {
    func_L01_0041FE80__game();
}

/* The HUD's slots: Veldin's at 0x002E60D0, the loaded level's through OPENRAC_LDATA. */
void func_L01_0041FE80(void) {
    openrac_hud_edges(OPENRAC_LDATA(1, RAC3_LADDR(1, 0x002E60D0u)), draw_slots);
}

/* HUD texture `tex` of copy `u` over the rectangle `at` (its left, top, right and bottom in 16ths of
 * a pixel), its first `tw` x `th` texels, a colour a corner: through the shared 2D layer, its image
 * by the HUD bank's own tables as the game sent it (rac3_hud_image, textures.c), placed by the
 * list's cursor, from the whole screen's top left, so a split-screen view's HUD lands in its own
 * view. False when the window does not draw it. */
static int hud_quad(
    const Rac3Ui2d* u,
    int tex,
    const int at[4],
    int tw,
    int th,
    const uint32_t colours[4],
    uint32_t flags
) {
    openrac_ui_quad quad;

    memset(&quad, 0, sizeof(quad));

    /* A bank not loaded yet has no image. */
    if (!rac3_hud_image(u->hud_entries, tex, &quad.image)) {
        return 0;
    }

    int left, top;
    rac3_ui_origin(&left, &top);

    /* The corners as a strip: left and right, along the top, then along the bottom. */
    for (int i = 0; i < 4; ++i) {
        const int right = i & 1, bottom = i >> 1;

        quad.x[i] = (float)(rac3_ui2d_screen_x(at[right ? 2 : 0]) - left) / 16.0f;
        quad.y[i] = (float)(rac3_ui2d_screen_y(at[bottom ? 3 : 1]) - top) / 16.0f;
        quad.u[i] = right ? (float)tw : 0.0f;
        quad.v[i] = bottom ? (float)th : 0.0f;
        quad.rgba[i] = colours[i];
    }

    quad.flags = flags;
    rac3_ui_adapter_install();
    const gaddr list = GREF(gaddr, u->cursor);

    openrac_frame_anchor(list < 0x02000000u ? list : 0);

    return rac3_ui2d_draw_quad(&quad);
}

/* hud_quad in one colour. */
static int hud_flat(
    const Rac3Ui2d* u, int tex, const int at[4], int tw, int th, int alpha, uint32_t rgb
) {
    const uint32_t rgba = ((uint32_t)alpha << 24) | (rgb & 0xFFFFFFu);
    const uint32_t colours[4] = {rgba, rgba, rgba, rgba};

    return hud_quad(u, tex, at, tw, th, colours, 0);
}

/* The grey the HUD's sprites are drawn in. */
#define HUD_GREY 0x7F7F7Fu

/* DrawHudSprite: the whole of a HUD texture at (x, y), w x h pixels, with alpha. */
static int hud_sprite(const Rac3Ui2d* u, int tex, int x, int y, int w, int h, int alpha) {
    const int at[4] = {x * 16, y * 16, (x + w) * 16, (y + h) * 16};

    int tw, th;

    rac3_ui2d_hud_size(u, tex, &tw, &th);

    return hud_flat(u, tex, at, tw, th, alpha, HUD_GREY);
}

/* DrawHudBar: hud_sprite with one texel a pixel, whatever the texture's size: a bar cut to a
 * length. */
static int hud_bar(const Rac3Ui2d* u, int tex, int x, int y, int w, int h, int alpha) {
    const int at[4] = {x * 16, y * 16, (x + w) * 16, (y + h) * 16};

    return hud_flat(u, tex, at, w, h, alpha, HUD_GREY);
}

/* DrawHudGradient: hud_sprite with a colour for each corner (`colours`: four RGBA words), shaded
 * between them. */
static int hud_gradient(const Rac3Ui2d* u, int tex, int x, int y, int w, int h, gaddr colours) {
    const int at[4] = {x * 16, y * 16, (x + w) * 16, (y + h) * 16};
    uint32_t corners[4];

    int tw, th;

    /* Each corner takes its own colour word. */
    for (int i = 0; i < 4; ++i) {
        corners[i] = GREF(uint32_t, colours + 4u * (gaddr)i);
    }

    rac3_ui2d_hud_size(u, tex, &tw, &th);

    return hud_quad(u, tex, at, tw, th, corners, OPENRAC_UI_SHADED);
}

/* A program's copy of one of these: the texture's getter first, as the game's code calls it, which
 * sends an image not sent yet; then the sprite, by the game's own routine when the window does not
 * draw it. `last` is the alpha or the colours. */
#define HUD_COPY(name, draw, copy, tex0_fn, last_type)                                             \
    void name(int tex, int x, int y, int w, int h, last_type last) {                               \
        const Rac3Ui2d u = copy();                                                                 \
        tex0_fn(tex);                                                                              \
        if (!draw(&u, tex, x, y, w, h, last)) {                                                    \
            name##__game(tex, x, y, w, h, last);                                                   \
        }                                                                                          \
    }

/* The levels' (Going Commando's func_0028E868, func_0028ECD8 and func_0028EA58), the boot program's
 * and frontbin's. */
HUD_COPY(func_L01_004202A8, hud_sprite, rac3_ui2d_level, func_L01_00420080, int)
HUD_COPY(func_L01_00420720, hud_bar, rac3_ui2d_level, func_L01_00420080, int)
HUD_COPY(func_L01_00420498, hud_gradient, rac3_ui2d_level, func_L01_00420080, gaddr)
HUD_COPY(func_00397040, hud_sprite, rac3_ui2d_boot, func_00396E18, int)
HUD_COPY(func_003974B8, hud_bar, rac3_ui2d_boot, func_00396E18, int)
HUD_COPY(func_00397230, hud_gradient, rac3_ui2d_boot, func_00396E18, gaddr)
HUD_COPY(func_00396C60__frontbin, hud_sprite, rac3_ui2d_boot, func_00396A38__frontbin, int)
HUD_COPY(func_003970D8__frontbin, hud_bar, rac3_ui2d_boot, func_00396A38__frontbin, int)
HUD_COPY(func_00396E50__frontbin, hud_gradient, rac3_ui2d_boot, func_00396A38__frontbin, gaddr)

/* A HUD texture at (x, y), w x h in 16ths of a pixel, in a colour (func_0028F078). */
void func_L01_004208E0(int tex, int x, int y, int w, int h, int alpha, unsigned int colour) {
    const Rac3Ui2d u = rac3_ui2d_level();
    const int at[4] = {x, y, x + w, y + h};

    int tw, th;

    func_L01_00420080(tex);
    rac3_ui2d_hud_size(&u, tex, &tw, &th);

    /* When the window does not draw the sprite, the game's own routine sends it. */
    if (!hud_flat(&u, tex, at, tw, th, alpha, colour)) {
        func_L01_004208E0__game(tex, x, y, w, h, alpha, colour);
    }
}

/* How far out the GUI's screens go: the HUD's width in play, 0 under a page that fills the screen
 * (the pause menu and the ship's galactic map, the vendor). Such a page is one picture: its parts,
 * told apart by their boxes, went out on their own, and the galactic map's went right as a whole,
 * its picture being wider than the window it is cut to. */
static int screens_side(void) {
    enum {
        MODE_PAUSE = 3,
        MODE_VENDOR = 5
    };

    uint32_t mode = 0;

    /* Without a mode word the HUD's setting stands. */
    if (rac3_level_mode(&mode) && (mode == MODE_PAUSE || mode == MODE_VENDOR)) {
        return 0;
    }

    return openrac_game_hud_side();
}

/*
 * The weapon, ammunition, health and bolts are not slots: as Going Commando's func_0034E4F8, Veldin's
 * func_L01_004D24C0 (the same calls one for one: the bolts counter func_L01_004D1700, Going
 * Commando's func_0034DB98; the messages func_L01_004CF120, func_00338F58) updates a tree of
 * widgets with places of their own, from func_L01_004365A0 (func_0029C108). Unlike Going
 * Commando's, it does not draw them: the GUI's screens are drawn once a frame, all of them, by
 * func_L01_00478B10 (the boot program's func_003B3158, frontbin's row; its root at Veldin's
 * 0x001E15E0), the HUD's panels and texts, the help messages and the pause menu's pages. With
 * "HUD: Edges" that draw is a placement of the shared 2D layer (openrac_ui_place_begin, carried on
 * each item it draws; nothing is written into the game's list): what it draws left or right of the
 * middle goes out to the picture's sides, as Going Commando's port moves its widgets: the bolts'
 * panel in the top right goes right; the weapon's panel in the top middle, the messages and the
 * pause menu, across the middle, stay.
 *
 * The widget tree's update draws some widgets itself, the quick select's ring among them (its
 * shaded boxes through func_L01_00407080, from func_L01_004CCE80): the same placement goes around
 * it, so the ring, anchored left, goes out to the left with its slot (3, whose texts
 * func_L01_0041FE80 moves) and does not stay at its 4:3 place.
 */
int func_L01_00478B10(int a0) {
    openrac_ui_place_begin(screens_side());
    const int result = func_L01_00478B10__game(a0);

    openrac_ui_place_end();

    /* The card page's badges go over the screens drawn above, outside the HUD's placement. */
    rac3_save_marks_draw_level();

    return result;
}

/* The group of elements in a GUI page's slot (frontbin's func_003E60C8 draws them in turn). */
static gaddr page_slot(gaddr page, unsigned slot) {
    return GREF(gaddr, page + 0x50u + 4u * slot);
}

/* Draws one element of a level's GUI. With "HUD: Edges" two of them stay in the picture's middle, where
 * the game puts them: the health (slot 7, 0x90000), whose panel touches the weapon's, and the
 * Vid-comics' timer (0x100039, func_L30_00359F30), whose panel touches their health's. Each went left
 * with its neighbour. The other levels may give the timer's number to something else. */
void func_L01_0051D588(gaddr element, int page) {
    enum {
        FIRST_VIDCOMIC = 30,
        LAST_VIDCOMIC = 36,
        SLOT_HEALTH = 0x07,
        VIDCOMIC_TIMER = 0x100039
    };

    const int level = GREF(int, RAC3_ADDR(0x001D545Cu));

    const int timer = level >= FIRST_VIDCOMIC && level <= LAST_VIDCOMIC
                      && element == mp_hud_element((gaddr)page, VIDCOMIC_TIMER);

    /* A group's own parts are drawn through here too, and keep the hold. */
    const int middle = timer || (element != 0 && element == page_slot((gaddr)page, SLOT_HEALTH));

    if (middle) {
        openrac_ui_place_hold(1);
    }

    func_L01_0051D588__game(element, page);

    if (middle) {
        openrac_ui_place_hold(0);
    }
}

/* Updates the HUD's widget tree inside the same placement as its draw. */
void func_L01_004D24C0(gaddr a0) {
    openrac_ui_place_begin(screens_side());
    func_L01_004D24C0__game(a0);
    openrac_ui_place_end();
}

/* The battles' radar: its arrow and dots, which an object draws by itself, go where the GUI's
 * screens put its frame. */
void func_L01_003287D8(void) {
    openrac_ui_place_begin(screens_side());
    func_L01_003287D8__game();
    openrac_ui_place_end();
}

/* Tyhrranosis has a radar of its own, drawn the same way. */
void func_L09_00317D00(void) {
    openrac_ui_place_begin(screens_side());
    func_L09_00317D00__game();
    openrac_ui_place_end();
}

/* The Aquatos sewers' count of crystals, at the bottom right, which draws itself too. */
int func_L28_00309958(void) {
    openrac_ui_place_begin(screens_side());
    const int result = func_L28_00309958__game();

    openrac_ui_place_end();

    return result;
}

/* The gauge at the right (the Suck Cannon's hold, among others), which draws itself too: its frame
 * and its bar go out to the side together. */
unsigned char func_L01_00421A30(void) {
    openrac_ui_place_begin(screens_side());
    const unsigned char result = func_L01_00421A30__game();

    openrac_ui_place_end();

    return result;
}

/*
 * Some of the 2D code has its places for NTSC-U's 416 lines and scales them to the picture's height
 * by the 50 Hz flag: 1.0769 (448 lines over 416) with it, else 1. The port runs PAL's 448 lines at
 * 60 Hz, so it is 1.0769 here too; 1 left those parts too high, away from the frames, whose places
 * are PAL's own.
 */

/* The height of the quick select's ring (func_003AB398): its icons and ammunition bars keep NTSC-U's
 * places on both discs, so the ring keeps NTSC-U's 416-line height too, less the frames' own
 * factor at 60 Hz (rac3_pal60.py, FULL_HEIGHT). PAL at 50 Hz has 0.9. */
#define RING_HEIGHT (416.0f / 448.0f / 1.00463f)

/* Sets the HUD's scale as a level starts: the gauge at the right (func_L01_00421A30), the troops'
 * wheel (frontbin's func_00395478) and the other readers of 0x001E11A4. */
void func_L01_00436718(int a0) {
    func_L01_00436718__game(a0);

#ifndef RAC3_NTSC
    GREF(float, OPENRAC_LDATA(1, (gaddr)RAC3_LADDR(1, 0x001E11A4u))) = 448.0f / 416.0f;
    GREF(float, OPENRAC_LDATA(1, (gaddr)RAC3_LADDR(1, 0x001E11A8u))) = RING_HEIGHT;
#endif /* RAC3_NTSC */
}

/* Opens a vendor (0 weapons, 2 ship upgrades, 3 armour, 5 skins), which sets its item strip's. */
void func_L01_004BB4E0(int kind) {
    func_L01_004BB4E0__game(kind);

#ifndef RAC3_NTSC
    GREF(float, OPENRAC_LDATA(1, (gaddr)RAC3_LADDR(1, 0x001E0FD0u))) = 448.0f / 416.0f;
#endif /* RAC3_NTSC */
}

/* The multiplayer executable's level 39 (the menus, the map's loading screen: the weapons' icons)
 * and the maps (mp/maps.py, host/mp_maps.h): their copies, with level 39's tables relocated to the
 * program loaded (rac3_ui2d_mp_level). */
#define MP_HUD(sprite_fn, gradient_fn, tex0_fn)                                                    \
    HUD_COPY(sprite_fn, hud_sprite, rac3_ui2d_mp_level, tex0_fn, int)                              \
    HUD_COPY(gradient_fn, hud_gradient, rac3_ui2d_mp_level, tex0_fn, gaddr)
MP_HUD(mp_func_L39_0059CB38, mp_func_L39_0059CD28, mp_func_L39_0059C910)

/* How far out a match's HUD goes in the view being drawn. A match has the single-player HUD's
 * widgets, and its screens are drawn by each map's copy of func_003B3158, so they go out as
 * func_L01_00478B10's do. The pause menu, the respawn map and the reticles are across the middle and
 * stay; what the port draws of a match's HUD itself (mp_chat_hud.c, mp_ping_hud.c) adds the same
 * width to its own places. */
static int match_side(void) {
    float width, height;
    Rac3SplitCanvas view;

    /* A split-screen view has its own width, whatever the HUD's setting. */
    if (rac3_split_canvas(&view)) {
        return (int)view.side;
    }

    return mp_hud_size(&width, &height) ? (int)mp_hud_side(width) : 0;
}

/* How far down the lines at a view's bottom go: 0 but in a split-screen view taller than the game's.
 */
static float match_down(void) {
    Rac3SplitCanvas view;

    return rac3_split_canvas(&view) ? view.down : 0.0f;
}

/* Draws a map's HUD screens through `game`: a view's, or once over both views of a split screen,
 * where each player gets the match's part at the edge of their own view. */
static int draw_screens(int view, int (*game)(int)) {
    int result = 0;

    /* The split screen's own frame, left out, ends here. */
    rac3_ui2d_split_frame(0);

    if (!rac3_split_over()) {
        rac3_split_part(RAC3_SPLIT_HUD);
        openrac_ui_place_begin(match_side());
        result = game(view);
        openrac_ui_place_end();
        return result;
    }

    /* The same screens, in each of the two views. */
    for (int player = 0; player < 2; ++player) {
        /* The chat's writing page takes the whole view. */
        if (openrac_online.match && openrac_online.hud.visible
            && openrac_online.hud.editor[player].open) {
            continue;
        }

        rac3_split_over_view(player);
        result = game(view);
    }

    rac3_split_over_view(-1);
    return result;
}

/* The two counts of captures start at the left edge of their boxes (func_L39_005D7FF8). The game fix
 * fix_mp_capture_counts puts each in the middle of its box. */
static void centre_captures(gaddr page) {
    static const unsigned char* fix;

    static const struct {
        uint32_t count, box;
    } CAPTURES[] = {{0x70018, 0x70016}, {0x70019, 0x70017}};

    const uint32_t middle = 3u << 9; /* an element's anchor across, in its flags */

    /* The fix's switch is looked up once and read on every call. */
    if (!fix) {
        fix = openrac_game_fix("fix_mp_capture_counts");
    }
    if (!*fix) {
        return;
    }

    /* Each count takes its box's place across. */
    for (int i = 0; i < 2; ++i) {
        const gaddr count = mp_hud_element(page, CAPTURES[i].count);
        const gaddr box = mp_hud_element(page, CAPTURES[i].box);

        if (count != 0 && box != 0) {
            GREF(uint32_t, count + 0x0Cu) |= middle;
            GREF(float, count + 0x10u) = GREF(float, box + 0x10u);
        }
    }
}

/* Draws one element of a match's HUD. With "HUD: Edges" two groups stay in the picture's middle: the
 * health (func_L39_005D6DC8), whose panel touches the weapon's and went left with it, and the map
 * (mp_map_moby_position.c), which kept the timer and the score it covers from their side. */
static void draw_element(gaddr element, gaddr page, void (*game)(int, int)) {
    enum {
        SLOT_PANELS = 0x00,
        SLOT_HEALTH = 0x07,
        SLOT_TIMER = 0x16,
        SLOT_MAP = 0x17,
        SLOT_SCORES = 0x18,
        SLOT_MATCH = 0x19
    };

    if (element == page_slot(page, SLOT_MATCH)) {
        centre_captures(page);
    }

    /* A group's own parts are drawn through here too, and keep the hold. */
    const int health = element == page_slot(page, SLOT_HEALTH);
    Rac3SplitCanvas view;
    /* A split-screen view's scoreboard stays one table, in the middle. */
    const int scores = element == page_slot(page, SLOT_SCORES) && rac3_split_canvas(&view);
    const int middle = scores || element == page_slot(page, SLOT_MAP);

    /* The panels the game puts beside two players' views have no place in the port's. */
    if (rac3_split_over() && element == page_slot(page, SLOT_PANELS)) {
        return;
    }

    /* The health still goes up to the edge of a tall split-screen view. */
    if (health) {
        openrac_ui_place_hold_across(1);
    }

    /* The clock's place on the whole screen is in one player's view alone. */
    const int timer = rac3_split_over() && element == page_slot(page, SLOT_TIMER);

    if (timer) {
        rac3_split_over_timer(1);
    }

    if (scores) {
        rac3_split_scoreboard(1);
    }

    if (middle) {
        openrac_ui_place_hold(1);
    }

    game((int)element, (int)page);

    if (middle) {
        openrac_ui_place_hold(0);
    }

    if (scores) {
        rac3_split_scoreboard(0);
    }

    if (timer) {
        rac3_split_over_timer(0);
    }

    if (health) {
        openrac_ui_place_hold_across(0);
    }
}

/* Lines down the picture's left side, printed one by one, long ones past its middle: each moves by
 * the HUD's width, not by where its own middle lies. The network-error box covers their places:
 * the departures go above it, and the kills wait. */
#define MP_LEFT_LINES(name, departures)                                                            \
    int name(void) {                                                                               \
        const int lost = mp_panel_lost_connection();                                               \
        if (lost && !departures) {                                                                 \
            return 0;                                                                              \
        }                                                                                          \
        const int kills = lost ? mp_panel_feed_raise(MP_PANEL_LOST_LINES) : 0;                     \
        rac3_ui2d_text_shift((float)-match_side(), match_down());                                  \
        const int result = name##__game();                                                         \
        rac3_ui2d_text_shift(0, 0);                                                                \
        if (lost) {                                                                                \
            mp_panel_feed_raise(kills);                                                            \
        }                                                                                          \
        return result;                                                                             \
    }

#define MP_MAP_HUD(                                                                                \
    m, sprite, gradient, tex0, send_image, picture, screens, element, kills, leavers               \
)                                                                                                  \
    MP_HUD(mp_func_L##m##_##sprite, mp_func_L##m##_##gradient, mp_func_L##m##_##tex0)              \
    int mp_func_L##m##_##screens(int view) {                                                       \
        return draw_screens(view, mp_func_L##m##_##screens##__game);                               \
    }                                                                                              \
    void mp_func_L##m##_##element(int item, int page) {                                            \
        draw_element((gaddr)item, (gaddr)page, mp_func_L##m##_##element##__game);                  \
    }                                                                                              \
    MP_LEFT_LINES(mp_func_L##m##_##kills, 0)                                                       \
    MP_LEFT_LINES(mp_func_L##m##_##leavers, 1)
#include "mp_maps.h"
