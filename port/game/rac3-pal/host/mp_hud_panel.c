/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The match's own panels for the port's online HUD. Each map carries a copy of level 39's GUI
 * code (frontbin's element and container routines) and HUD code, so the port calls the loaded
 * map's copies through level 39's addresses (OPENRAC_LCODE: the catalogue's places). Nothing here
 * draws a shape of its own: the Players panel is the pause menu's (func_L39_005E3C18), the boxes
 * are the network-error box's (func_L39_00634F80). */
#include "mp_hud_panel.h"

#include <rac3_version.h>
#include <string.h>

#include "mp_tab.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"

/* Level 39's places of the routines (rac3-decomp's catalogue; NTSC-U's from config/us/map.tsv
 * and its own catalogue), and of the kill and departure lines' counts. */
#ifdef RAC3_PAL
#define GUI_CONTEXT 0x00611F88u   /* func_L01_00517688: the current GUI context */
#define GUI_PAGE 0x00610290u      /* func_003E6DE8: the manager's current page */
#define GUI_MANAGER 0x0024CD50u   /* D_L39_0024CD50: the GUI manager (func_L39_006121B0) */
#define GUI_USE 0x00611F40u       /* func_003E82F8: make a context current */
#define GUI_CONTAINER 0x005D77E0u /* func_003B5060: a container; 1 when made now */
#define GUI_MODEL 0x006129E8u     /* func_003E8EF0: a model element (made or updated) */
#define GUI_RECT 0x00612C30u      /* func_003E9138: a rectangle element */
#define GUI_TEXT 0x00612AE0u      /* func_003E8FE8: a text element */
#define GUI_ADD_FIVE 0x006126D0u  /* func_003E8AE8: five children into a container */
#define GUI_ADD 0x00612238u       /* func_003E8630: one child into a container */
#define GUI_ATTACH 0x00612030u    /* func_003E8348: a container into an empty slot */
#define GUI_RELEASE 0x00611FC0u   /* func_L01_00517918: empty a slot */
#define GUI_FLAGS 0x00611018u     /* func_L01_00516AA0: set or clear element flags */
#define GUI_POSITION 0x00610908u  /* func_L01_00516470 */
#define GUI_SIZE 0x00611BB8u      /* func_L01_00517538 */
#define MENU_SOUND 0x005F3548u    /* func_L39_005F3548: level_sound_play_mp */
#define FRAME 0x005A8CF8u         /* func_L01_00436020: a HUD frame model fitted to a box */
#define KILL_FEED 0x00352940u     /* D_L39_00352940; +0x1A8 the kill lines up */
#define DEPARTURES 0x0024CFA0u    /* D_L39_0024CFA0: departure lines up */
#define FEED_OFF 0x0024BD18u      /* D_L39_0024BD18: both feeds hidden */
#else
#define GUI_CONTEXT 0x0060F870u
#define GUI_PAGE 0x0060DB90u
#define GUI_MANAGER 0x0024CE50u
#define GUI_USE 0x0060F828u
#define GUI_CONTAINER 0x005D5270u
#define GUI_MODEL 0x006102D0u
#define GUI_RECT 0x00610518u
#define GUI_TEXT 0x006103C8u
#define GUI_ADD_FIVE 0x0060FFB8u
#define GUI_ADD 0x0060FB20u
#define GUI_ATTACH 0x0060F918u
#define GUI_RELEASE 0x0060F8A8u
#define GUI_FLAGS 0x0060E900u
#define GUI_POSITION 0x0060E1F0u
#define GUI_SIZE 0x0060F4A0u
#define MENU_SOUND 0x005F0E48u
#define FRAME 0x005A6EE0u
#define KILL_FEED 0x00352A40u
#define DEPARTURES 0x0024D0A0u
#define FEED_OFF 0x0024BE18u
#endif
#define LOST_CONNECTION_BOX RAC3_MADDR(0x00242A04u) /* D_L39_00242A04, as mp_dme.c */

/* The pause menu's slots are 0x10 (frame) and 0x11 (entries). 0x1E and 0x1F are free in every
 * map (no literal slot of the maps' code reaches them), so the panel never takes the pause
 * menu's place. Element ids sit in a group of their own. */
#define SLOT_FRAME 0x1E
#define SLOT_LIST 0x1F
#define ID(n) (0x7A0000 + (n))

enum {
    E_EDGE0,
    E_EDGE1,
    E_BODY,
    E_RIM,
    E_HIGHLIGHT,
    E_FRAME,
    E_LIST,
    E_TITLE,
    E_ROW0
};

/* The pause menu's places: its highlight at y 0.43 + 0.077 per entry (func_L39_005E3F08) inside a
 * body from 0.37 to 0.632. Four lines share it here: the player, then the three entries. */
static const float kTitleY = 0.405f, kRowY = 0.475f, kRowStep = 0.062f;

float mp_panel_row_y(int row) {
    return kRowY + kRowStep * (float)row;
}

float mp_panel_title_y(void) {
    return kTitleY;
}

/* func_L39_005E3F08 sizes and places the highlight by the players on the console
 * (*D_L39_00241120): with one, 0.45 x 0.05 on the entry's line (0.43 + 0.077 per entry, the line
 * the entries are written at); with two to four, the second and third sets of its .lit, the same
 * in both: 0.45 x 0.07 from 0.45, 0.02 below the line, as the split view's taller letters reach
 * further down (PAL's $gp - 0x457C to - 0x4558, D_001D8334_sda to D_001D8358_sda; NTSC-U's 0x18
 * lower, the same values; read from the level 39 and 40 programs). */
float mp_panel_highlight_y(int row, int views) {
    return mp_panel_row_y(row) + (views >= 2 ? 0.02f : 0.0f);
}

float mp_panel_highlight_h(int views) {
    return views >= 2 ? 0.07f : 0.05f;
}

static struct {
    int up;
    int64_t seen;
    int overlay;
    gaddr text; /* the title then the rows, 64 bytes each: the elements keep the pointer */
} panel[2];

static uint64_t call(gaddr l39, const uint64_t* ints, const float* floats) {
    float result;
    return openrac_guest_call_regs(OPENRAC_LCODE(39, l39), ints, floats, &result, 0);
}

static uint64_t call_i(gaddr l39, uint64_t a, uint64_t b, uint64_t c) {
    const uint64_t ints[8] = {a, b, c};
    const float floats[8] = {0};
    return call(l39, ints, floats);
}

static uint64_t call_f(gaddr l39, uint64_t a, uint64_t b, uint64_t c, const float* f) {
    const uint64_t ints[8] = {a, b, c};
    return call(l39, ints, f);
}

/* A map's copy: a level-39 place the catalogue does not pair stays as it is, which in a map is
 * no code of its own. */
static int reachable(void) {
    const int overlay = openrac_game_loaded_overlay();
    return overlay >= 40 && overlay <= 55 && OPENRAC_LCODE(39, GUI_TEXT) != GUI_TEXT
           && OPENRAC_LCODE(39, GUI_ATTACH) != GUI_ATTACH && OPENRAC_LCODE(39, FRAME) != FRAME;
}

static void text_element(int id, gaddr text, uint32_t colour, float x, float y, float scale) {
    const float f[8] = {x, y, scale, scale};
    call_f(GUI_TEXT, (uint32_t)id, text, colour, f);
    call_i(GUI_FLAGS, (uint32_t)id, 0x2040, 1); /* as the pause menu's entries */
}

static void copy_text(gaddr to, const char* text) {
    const size_t n = strnlen(text, 63);
    memcpy(G(to), text, n);
    GREF(char, to + n) = 0;
}

int mp_panel_players(
    int local,
    const char* title,
    uint32_t title_colour,
    const char* const rows[MP_PANEL_ROWS],
    const uint32_t colours[MP_PANEL_ROWS],
    int cursor
) {
    if ((unsigned)local >= 2 || !reachable()) {
        return 0;
    }
    if (!panel[local].text) {
        panel[local].text = openrac_guest_static(64 * (1 + MP_PANEL_ROWS));
        if (!panel[local].text) {
            return 0;
        }
    }
    const gaddr text = panel[local].text;
    const int previous = (int)call_i(GUI_CONTEXT, 0, 0, 0);
    call_i(GUI_USE, (uint32_t)local, 0, 0);

    /* The pause menu's frame: its four models and its highlight (func_L39_005E3C18). Making an
     * element that exists only sets it again. */
    static const struct {
        int model;
        uint32_t colour;
    } frame[4] = {{0x3D, 0x332299DE}, {0x3E, 0x332299DE}, {0x3F, 0x331465B7}, {0x40, 0x802299DE}};

    for (int i = 0; i < 4; ++i) {
        const float f[8] = {0.5f, 0.5f, 1.0f, 1.0f, 0.7f};
        call_f(GUI_MODEL, ID(E_EDGE0 + i), (uint32_t)frame[i].model, frame[i].colour, f);
    }
    const float rect[8] = {0.5f, 0.5f, 0.333333f, 0.025f};
    call_f(GUI_RECT, ID(E_HIGHLIGHT), 0x402299DE, 0, rect);
    if (call_i(GUI_CONTAINER, ID(E_FRAME), 0, 0)) {
        const uint64_t ints[8] =
            {ID(E_FRAME), ID(E_EDGE0), ID(E_EDGE1), ID(E_BODY), ID(E_RIM), ID(E_HIGHLIGHT)};
        const float none[8] = {0};
        call(GUI_ADD_FIVE, ints, none);
    }
    call_i(GUI_ATTACH, SLOT_FRAME, ID(E_FRAME), 0);

    copy_text(text, title);
    text_element(ID(E_TITLE), text, title_colour, 0.5f, kTitleY, 1.0f);
    for (int i = 0; i < MP_PANEL_ROWS; ++i) {
        copy_text(text + 64u * (unsigned)(i + 1), rows[i]);
        text_element(
            ID(E_ROW0 + i),
            text + 64u * (unsigned)(i + 1),
            colours[i],
            0.5f,
            mp_panel_row_y(i),
            1.0f
        );
    }
    if (call_i(GUI_CONTAINER, ID(E_LIST), 0, 0)) {
        call_i(GUI_ADD, ID(E_LIST), ID(E_TITLE), 0);
        for (int i = 0; i < MP_PANEL_ROWS; ++i) {
            call_i(GUI_ADD, ID(E_LIST), ID(E_ROW0 + i), 0);
        }
    }
    call_i(GUI_ATTACH, SLOT_LIST, ID(E_LIST), 0);

    /* func_L39_005E3F08's highlight, on the cursor's row. */
    const int views = openrac_online.hud.views;
    const float size[8] = {MP_PANEL_W, mp_panel_highlight_h(views)};
    call_f(GUI_SIZE, ID(E_HIGHLIGHT), 0, 0, size);
    const float place[8] = {MP_PANEL_X, mp_panel_highlight_y(cursor < 0 ? 0 : cursor, views)};
    call_f(GUI_POSITION, ID(E_HIGHLIGHT), 0, 0, place);
    call_i(GUI_FLAGS, ID(E_HIGHLIGHT), 1, cursor >= 0);

    call_i(GUI_USE, (uint32_t)previous, 0, 0);
    panel[local].up = 1;
    panel[local].seen = openrac_online.now();
    panel[local].overlay = openrac_game_loaded_overlay();
    return 1;
}

void mp_panel_players_hide(int local) {
    if ((unsigned)local >= 2 || !panel[local].up) {
        return;
    }
    panel[local].up = 0;
    /* A map that has gone took its contexts with it. */
    if (panel[local].overlay != openrac_game_loaded_overlay() || !reachable()) {
        return;
    }
    const int previous = (int)call_i(GUI_CONTEXT, 0, 0, 0);
    call_i(GUI_USE, (uint32_t)local, 0, 0);
    call_i(GUI_RELEASE, SLOT_FRAME, 0, 0);
    call_i(GUI_RELEASE, SLOT_LIST, 0, 0);
    call_i(GUI_USE, (uint32_t)previous, 0, 0);
}

/* The page's slots (func_003E5CE8, func_003E5DC0): 35 words at +0x50 of the block the page's
 * first word points to, each the element drawn there (func_003E60C8 draws them in order, once a
 * frame, after the reticle pass) or 0. */
#define PAGE_SLOTS 0x23
#define PAGE_SLOT(inner, n) ((inner) + 0x50u + 4u * (unsigned)(n))

/* The current page of player `local`'s context, its slots' block, or 0 when the manager has
 * none yet (func_L01_00517918's lookup). The caller has made the context current. */
static gaddr page_slots(void) {
    /* A map keeps its manager at a place of its own: level 39's place means no pairing. */
    const gaddr manager = OPENRAC_LDATA(39, GUI_MANAGER);
    if (manager == GUI_MANAGER || !GREF(int32_t, manager + 4u)) {
        return 0;
    }
    const gaddr page = (gaddr)call_i(GUI_PAGE, manager, 0, 0);
    const gaddr inner = page && page < 0x02000000u ? GREF(uint32_t, page) : 0;
    return inner && inner < 0x02000000u ? inner : 0;
}

uint32_t mp_panel_page(int local) {
    if ((unsigned)local >= 2 || !reachable()) {
        return 0;
    }
    const int previous = (int)call_i(GUI_CONTEXT, 0, 0, 0);
    call_i(GUI_USE, (uint32_t)local, 0, 0);
    const gaddr page = page_slots();
    call_i(GUI_USE, (uint32_t)previous, 0, 0);
    return page;
}

/* The HUD's places in the player's page while the composer covers them (0: none taken). The
 * slots are emptied by hand, not through func_L01_00517918: that drops the slot's reference and
 * then collects every element left without one (func_003E5DC0), which would free the HUD's
 * containers, made once per match. Kept here, each keeps its reference and goes back unchanged. */
static struct {
    int hidden;
    int64_t seen;
    int overlay;
    gaddr kept[PAGE_SLOTS];
} hud_state[2];

/* func_L39_005DF060 attaches the scoreboard to slot 0x18. func_003EDC80 tests flag 1
 * at +0xC. Keep following that element while the composer has the GUI slots put away. */
int mp_panel_scores(int local) {
    if ((unsigned)local >= 2 || !reachable()) {
        return 0;
    }
    const int previous = (int)call_i(GUI_CONTEXT, 0, 0, 0);
    call_i(GUI_USE, (uint32_t)local, 0, 0);
    const gaddr inner = page_slots();
    const int slot = 0x18;
    gaddr board = 0;
    if (inner && inner <= GUEST_RAM_SIZE - 0xDCu) {
        board = GREF(gaddr, PAGE_SLOT(inner, slot));
        if (!board && hud_state[local].hidden
            && hud_state[local].overlay == openrac_game_loaded_overlay()) {
            board = hud_state[local].kept[slot];
        }
    }
    call_i(GUI_USE, (uint32_t)previous, 0, 0);
    return board && board <= GUEST_RAM_SIZE - 16 && (GREF(uint32_t, board + 12) & 1u);
}

void mp_panel_hud(int local, int shown) {
    if ((unsigned)local >= 2 || (!shown && !reachable())) {
        return;
    }
    if (!shown) {
        /* Every frame, so an element the map's code attaches meanwhile comes off too. */
        const int previous = (int)call_i(GUI_CONTEXT, 0, 0, 0);
        call_i(GUI_USE, (uint32_t)local, 0, 0);
        const gaddr inner = page_slots();
        for (int n = 0; inner && n < PAGE_SLOTS; ++n) {
            const gaddr element = GREF(uint32_t, PAGE_SLOT(inner, n));
            if (n != SLOT_FRAME && n != SLOT_LIST && element) {
                hud_state[local].kept[n] = element;
                GREF(uint32_t, PAGE_SLOT(inner, n)) = 0;
            }
        }
        call_i(GUI_USE, (uint32_t)previous, 0, 0);
        hud_state[local].hidden = 1;
        hud_state[local].seen = openrac_online.now();
        hud_state[local].overlay = openrac_game_loaded_overlay();
        return;
    }
    if (!hud_state[local].hidden) {
        return;
    }
    hud_state[local].hidden = 0;
    /* A map that has gone took its contexts with it. */
    if (hud_state[local].overlay != openrac_game_loaded_overlay() || !reachable()) {
        memset(hud_state[local].kept, 0, sizeof hud_state[local].kept);
        return;
    }
    /* Back into each slot still empty; one the map has filled again keeps the map's. */
    const int previous = (int)call_i(GUI_CONTEXT, 0, 0, 0);
    call_i(GUI_USE, (uint32_t)local, 0, 0);
    const gaddr inner = page_slots();
    for (int n = 0; inner && n < PAGE_SLOTS; ++n) {
        if (hud_state[local].kept[n] && !GREF(uint32_t, PAGE_SLOT(inner, n))) {
            GREF(uint32_t, PAGE_SLOT(inner, n)) = hud_state[local].kept[n];
        }
    }
    memset(hud_state[local].kept, 0, sizeof hud_state[local].kept);
    call_i(GUI_USE, (uint32_t)previous, 0, 0);
}

void mp_panel_tick(void) {
    openrac_online.tab = mp_tab_services();
    if (!openrac_online.now) {
        return;
    }
    const int64_t now = openrac_online.now();
    for (int local = 0; local < 2; ++local) {
        if (panel[local].up && (now - panel[local].seen > 150 || !openrac_online.match)) {
            mp_panel_players_hide(local);
        }
        if (hud_state[local].hidden
            && (now - hud_state[local].seen > 150 || !openrac_online.match)) {
            mp_panel_hud(local, 1);
        }
    }
}

/* func_0038C3B0: seven flat boxes that cut the corners of the body, then func_L01_00436020
 * fits the HUD's frame model 0x33 to it. */
void mp_panel_box(const MpHud* hud, int top, int bottom, int left, int right) {
    const unsigned long long c = 0x500E5092ull; /* (0x50 << 24) | 0x500E5092 */
    hud->box(top, bottom, left, right, c);
    hud->box(top + 1, bottom - 1, left - 2, left, c);
    hud->box(top + 2, bottom - 2, left - 3, left - 2, c);
    hud->box(top + 4, bottom - 4, left - 4, left - 3, c);
    hud->box(top + 1, bottom - 1, right, right + 2, c);
    hud->box(top + 2, bottom - 2, right + 2, right + 3, c);
    hud->box(top + 4, bottom - 4, right + 3, right + 4, c);
    if (reachable()) {
        const float f[8] = {(float)top, (float)bottom, (float)left, (float)right};
        call_f(FRAME, 0x33, 0x332299DE, 0, f);
    }
}

void mp_panel_sound(int id) {
    if (id > 0 && reachable()) {
        call_i(MENU_SOUND, (uint32_t)id, 0, 0);
    }
}

void mp_panel_feed(int* kills, int* departures) {
    *kills = *departures = 0;
    if (GREF(int32_t, OPENRAC_LDATA(39, FEED_OFF))) {
        return;
    }
    const int k = GREF(int32_t, OPENRAC_LDATA(39, KILL_FEED) + 0x1A8u);
    const int d = GREF(int32_t, OPENRAC_LDATA(39, DEPARTURES));
    *kills = k < 0 ? 0 : k > 3 ? 3 : k;
    *departures = d < 0 ? 0 : d > 8 ? 8 : d;
}

int mp_panel_feed_raise(int lines) {
    const gaddr kills = OPENRAC_LDATA(39, KILL_FEED) + 0x1A8u;
    const int before = GREF(int32_t, kills);
    GREF(int32_t, kills) = lines;
    return before;
}

int mp_panel_lost_connection(void) {
    return GREF(int32_t, OPENRAC_LDATA(39, (gaddr)LOST_CONNECTION_BOX)) != 0;
}
