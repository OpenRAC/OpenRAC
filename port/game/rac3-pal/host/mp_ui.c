/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's binding and skin for the native multiplayer screens (port/mpui, through
 * openrac/mp_ui.h; docs/port/MULTIPLAYER_UI.md): which of level 39's lobby screens a native screen
 * sits on, where its rows come from, how its choices reach the game, and how it is drawn with the
 * game's own font, highlight bar and sounds.
 *
 * Level 39's lobby is a screen manager (its pointer at $gp - 0x6AC) with a stack of screen objects
 * and their ids; each frame its update (0x006862D0) reads one menu event from the pad (0x00686138)
 * and hands it to the current screen, then the render draws the GUI elements the screens placed
 * (0x005D69C0) (seen in game code: L39_006862D0, L39_00686138, L39_0067C9C0). Three wraps
 * (mp/libraries.tsv):
 *
 * - the event read: while a native screen has the cursor, the events it uses are its own and the
 *   game sees none; a choice that is the game's (join a game, choose a player) puts the game's own
 *   cursor there and hands the game Cross, so the game's own code joins, as on the console;
 * - the manager's update: afterwards, the screen on top decides which native screen is open, its
 *   tables are filled from the game's memory and the game widgets it replaces are hidden;
 * - the elements' render: the native screen's highlight bar, the game's own element, is placed
 *   where the native cursor is before the elements draw, and its text is printed after them, into
 *   the same 2D list.
 *
 * The rows are the game's: a game list's rows are its list widget's texts with their world ids
 * and the lobby's records (players), the staging room's are tNW_GameSettings' slots. A server's
 * description (rac3_mp_ui_describe) may change the columns, the rows shown and the screens; with
 * none, the vanilla one below keeps the game's own look: one column of game names.
 *
 * The game functions this file hooks or calls are matched C in rac3-decomp (PAL addresses; the
 * level 39 ones in src/levels/39_multiplayer_menu, the frontbin ones in src/frontbin). Each
 * function below names the one it stands beside, and so does this list:
 *
 * - func_L39_00686138 (L39_00686138.c): reads one menu event (1 Up to 16) from a pad record, with
 *   the menus' auto-repeat; 0 for none. Wrapped: mp_func_L39_00686138.
 * - func_L39_006862D0 (L39_006862D0.c): the screen manager's per-frame update. It reads the event,
 *   hands it to the current screen (or the top popup) and shows the network notices as message
 *   boxes; func_L39_00686E40 at its end opens and closes the screens that were asked for. Wrapped:
 *   mp_func_L39_006862D0.
 * - func_L39_00686768 (L39_00686768.c): the manager's draw, each screen's draw method (vtable
 *   +0x18) from the current screen to the top popup. Wrapped: mp_func_L39_00686768.
 * - func_L39_00686810 (same file): makes the screen object of an id (0 to 42); the screens are
 *   listed in docs/port/MULTIPLAYER_UI.md.
 * - func_003B3158 (frontbin, 3B3050.c; level 39's copy is func_L39_005D69C0): the GUI elements'
 *   render. Wrapped: mp_func_L39_005D69C0.
 * - func_L39_006C20B0 (L39_006C20B0.c): the staging screen's event handler, with its per-frame
 *   check func_L39_006C30A0. Wrapped: mp_func_L39_006C30A0.
 * - func_L39_0068A4A8 (mp_menu_row_bars_set): a column of row separator lines. Wrapped:
 *   mp_func_L39_0068A4A8.
 * - func_L39_0068B2F8 (mp_menu_select_item), func_L39_00689F00 (mp_menu_highlight_set),
 *   func_L39_00688340 (level_sound_play_now) and func_L39_00682028 (a list widget's SetCursor,
 *   L39_006818D0.c): called to move the game's cursor, place the bar and play the sounds.
 * - func_L39_006872E8 (mp_menu_message_box, L39_00686768.c): the game's message box, called for
 *   every message the port raises (show_boxes), and func_L39_006878A0 (same file): the host's
 *   player menu in the staging room (REQUEST TEAM CHANGE, KICK PLAYER), both as func_L39_006C1730
 *   calls them; func_L39_006878F0 (L39_006876A0.c): the team and skin picker (screen 34), as
 *   func_L39_006C38E0 opens it on Cross on your own row; func_L39_00687800 (same file): the titled
 *   list to pick from (screen 37), which shows a server's extra screens (show_screen).
 * - func_0038E150, func_0038E548 and func_0038E7E8 (frontbin: FontSelect, FontTextWidth, FontPrint;
 *   level 39's copies are L39_00591BA0, L39_00591F98 and L39_00592238) and func_00381FF0 (text_get;
 *   level 39's copy is L39_0059A970): the skin's font and the skins' names. */
#include "openrac/mp_ui.h"

#include <rac3_version.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "exec.h"
#include "mp/game_protos.h"
#include "mp_card.h"
#include "mp_filters.h"
#include "mp_log.h"
#include "mp_notice.h"
#include "mp_room.h"
#include "mp_text.h"
#include "mp_wide.h"
#include "mpui/edit.h"
#include "mpui/pointer.h"
#include "mpui/scoreboard.h"
#include "openrac/frame.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/host_env.h"
#include "openrac/openrac_mod.h"
#include "openrac/player_login.h"
#include "openrac/ui.h"
#include "ui2d.h"
#include "ui_adapter.h"

/* ---- The game's memory (PAL; seen in game code, L39_* in rac3-decomp's level 39) ---- */

/* Level 39's words: the screen manager, the active pad, tNW_GameSettings, the lobby context, the
 * font the GUI elements print with, and the text id of each skin's name (read by L39_0059A970).
 * rac3_mp_pairs.py pairs only the executable's code, so NTSC-U's come from the same instructions of
 * level 39's functions on both discs (measured: 296, 15, 104, 411, 2 and 1 sites agree). */
#ifdef RAC3_PAL
#define SCREEN_MANAGER 0x00247914u /* the manager object, 0 before the lobby is up */
#define ACTIVE_PAD 0x00241164u     /* the pad record the menus read */
#define GAME_SETTINGS 0x00241640u  /* tNW_GameSettings, 0 outside a room */
#define LOBBY_CONTEXT 0x0024D760u  /* the Medius lobby's context */
#define ELEMENT_FONT 0x0024CD5Cu   /* the font the GUI elements print in */
#define LOCAL_PROFILES 0x00240370u
#define SKIN_TEXT_IDS 0x004B1710u   /* the text id of each skin's name */
#define STAGING_COLUMNS 0x00249578u /* the staging rows' column places (L39_006C20B0) */
#else
#define SCREEN_MANAGER 0x00247A74u
#define ACTIVE_PAD 0x002412E4u
#define GAME_SETTINGS 0x002417C0u
#define LOBBY_CONTEXT 0x0024D860u
#define ELEMENT_FONT 0x0024CE5Cu
#define LOCAL_PROFILES 0x002404F0u
#define SKIN_TEXT_IDS 0x004B1540u
#define STAGING_COLUMNS 0x002496C8u
#endif
/* D_L39_00249584, a staging column's place, which func_L39_006C38E0 gives the team and skin picker */
#define PICKER_X (STAGING_COLUMNS + 0xCu)

/* The USB keyboard's keys this frame (level 39's 0x18 bytes at D_L39_0024D158): their count, then
 * up to five codes. The keyboard poll (L39_0067EC30) clears and fills them from the USB keyboard
 * library each frame, before the manager's update; the port has no USB keyboard, so they stay
 * empty. The on-screen keyboard (L39_006AAA08) types each: a Latin-1 character 0x20 to 0xFF, 8
 * Backspace, 9 two spaces, 10 done, 0x1B cancel. NTSC-U's sit 0x100 on, as the lobby context
 * (D_L39_0024D258 in rac3-decomp's us/levels/func_L39_0067C110.c and func_L39_006A80B8.c). */
#ifdef RAC3_PAL
#define KEYBOARD_KEYS 0x0024D158u
#else
#define KEYBOARD_KEYS 0x0024D258u
#endif
#define KEYBOARD_KEYS_MAX 5

/* The manager's fields: the stack of screen objects and their ids, the current screen's index and
 * the top popup's (-1 none; popups sit above the current screen). */
#define MGR_SCREENS 0x110u
#define MGR_IDS 0x1C0u
#define MGR_CURRENT 0x270u
#define MGR_POPUP 0x274u

/* A screen object's widgets (pointers), its focused widget's index, a widget's mode (0 hidden, 2
 * disabled, 3 normal, 4 focused) and rectangle (centre x, centre y, width, height, shares of the
 * picture). */
#define SCREEN_WIDGETS 0x110u
#define SCREEN_FOCUS 0x290u
#define SCREEN_BYTES 0x8768u /* the largest screen object (L39_00686810: the city lobby's) */
#define WIDGET_MODE 0x4u
#define WIDGET_RECT 0x50u
#define WIDGET_FONT 0xC4u /* a text widget's font: 1 selects font 1, else font 0 (L39_00683CE8) */

/* The screen ids the native screens sit on: the two game lists and the staging room. */
#define NET_BLOCK RAC3_MADDR(0x001A5CD0u)
#define SCREEN_CREATE 0x0C
#define SCREEN_FIND 0x0F
#define SCREEN_HUB 0x19
#define SCREEN_DETAILS 0x1B
#define SCREEN_CITY 0x1F
#define SCREEN_CLAN_LOBBY 0x20
#define SCREEN_STAGING 0x21
#define SCREEN_RESULTS 0x12
#define SCREEN_KEYBOARD 0x13 /* the on-screen keyboard popup (L39_006A9160, L39_006AAA08) */

/* The results screen's widgets: its eight rows are widgets 0x1A + 5r to 0x1E + 5r, their team
 * colour bars 0xD + r (L39_006A83B8); the rows come from the room (mp_room.c), which keeps the
 * results block the map leaves. */
#define RESULTS RAC3_MADDR(0x001FD7E8u)
#define RESULTS_FIRST_WIDGET 5
#define RESULTS_LAST_WIDGET (0x1E + 5 * (GS_SLOTS - 1))

/* A game list screen: its list widget (number 8), the rows shown and the world id of each. The list
 * widget: its row count, its rows (256 bytes of text each) and the rows it shows at once. */
#define LIST_WIDGET 8
#define LIST_ROWS_SHOWN 0x1057Cu
#define LIST_ROW_COUNT 0x64u
#define LIST_ROW_TEXT 0x68u
#define LIST_ROW_BYTES 0x100u
#define GAME_LIST_COUNT 0x2C0u
#define GAME_LIST_WORLDS 0x2C4u
#define CITY_COUNT 0x820Cu
#define CITY_RECORDS 0x8210u
#define GAME_LIST_MAX 0xE0

/* The lobby's game list: its state at context + 0x70, the group shown (-1 none) at + 0x18 and the
 * groups at + 0x2C, 12 bytes each (count at + 4, the records at + 8). A record is the server's
 * GameList reply: world id + 0x1C, player count + 0x20, max players + 0x24 (16 bits each). */
#define LOBBY_GAME_LIST 0x70u
#define GAME_LIST_GROUP 0x18u
#define GAME_LIST_GROUPS 0x2Cu
#define GROUP_BYTES 12u
#define RECORD_WORLD 0x1Cu
#define RECORD_PLAYERS 0x20u
#define RECORD_MAX_PLAYERS 0x24u

/* The game's eight staging rows: name widget 0xF + n, the other cells of row n up to the ready
 * tick 0x57 + n; the rows themselves are the room's (mp_room.c). */
#define GS_SLOTS 8
#define STAGING_NAME_WIDGET 0x0F
#define STAGING_START_WIDGET 4       /* the host's START, the last widget above the rows */
#define STAGING_START_ENABLED 0x2A8u /* the staging screen's byte: 1 when START may be pressed */
#define STAGING_LAST_WIDGET (0x57 + GS_SLOTS - 1)
/* The first row's other widgets, a row's eight apart (L39_006C20B0): the four skill icons, the voice
 * mark, the column the game always shows, the team's colour, the skin's name and the ready tick. */
#define STAGING_SKILL_WIDGET 0x17
#define STAGING_SKILL_ICONS 4
#define STAGING_VOICE_WIDGET 0x37
#define STAGING_MARK_WIDGET 0x3F
#define STAGING_TEAM_WIDGET 0x47
#define STAGING_SKIN_WIDGET 0x4F
#define STAGING_READY_WIDGET 0x57
/* The two numbers of a slot's skill in tNW_GameSettings, floats, for the game's eight slots. */
#define GS_NAME 0x000u
#define GS_CLAN 0x080u
#define GS_SKIN 0x0C0u
#define GS_TEAM 0x0D0u
#define GS_CLIENT 0x0E0u
#define GS_STATE 0x0F0u
#define GS_SKILL_A 0x110u
#define GS_SKILL_B 0x130u
/* A widget's functions: its table at + 0x60, then the setters for text, place and colour. */
#define WIDGET_TABLE 0x60u
#define WIDGET_SET_TEXT 0x24u
#define WIDGET_SET_PLACE 0x28u
#define WIDGET_SET_COLOUR 0x50u
/* A widget's modes: hidden, shown, and a text that can be picked. */
#define MODE_HIDDEN 0
#define MODE_SHOWN 1
#define MODE_PICKED 3
#define STAGING_LINES 8  /* the room's lines at the game's row pitch, to the panel's foot */
#define STAGING_W 412.0f /* the names' left to the scroll bar's right: the rows' lines' end */

/* The game's menu events (L39_00686138) and sounds (L39_00688340: 3 move, 4 select, 0x17 back;
 * 5 is played on refusals in the login screens, assumed to be the refusal). */
enum {
    GAME_UP = 1,
    GAME_DOWN,
    GAME_LEFT,
    GAME_RIGHT,
    GAME_TRIANGLE,
    GAME_CIRCLE,
    GAME_CROSS,
    GAME_SQUARE,
    GAME_SELECT,
    GAME_START,
    GAME_L1,
    GAME_L2,
    GAME_L3,
    GAME_R1
};

#define PAD_PRESSED 0x1C4u /* the pad record: pressed buttons (L39_006C20B0) */
#define PAD_CIRCLE 0x20u
#define PAD_WORD_CIRCLE 0x2000u /* Circle in libpad's word, which is active low */
#define SOUND_MOVE 3
#define SOUND_SELECT 4
#define SOUND_DENIED 5
#define SOUND_BACK 0x17

/* The picture the GUI works in, and the font's text colours (seen in game code: L39_00682308):
 * gold, grey for disabled, and the focused pulse's far colour, 0x25 frames a swing. */
#define PICTURE_W 512.0f
#ifdef RAC3_PAL
#define PICTURE_H 448.0f
#else
#define PICTURE_H 416.0f /* NTSC-U's menus: every height 416/448 of PAL's */
#endif
#define COLOUR_NORMAL 0x8066CCFFu
#define COLOUR_DISABLED 0x80808080u
#define COLOUR_OWN 0x803DE099u /* this console's name: 0.4 of the way from gold to green */
#define COLOUR_PULSE 0x66D6EEFAu
#define PULSE_FRAMES 0x25u
/* A modal screen's panel: black at 0x7C of full, nearly opaque, so the screen under it does not
 * show through, with the menus' gold edge. */
#define COLOUR_PANEL 0x7C000000u
/* The results screen's rows: the first row's centre, the pitch, and the table's left edge and width
 * (its frame, 0.5 +- 0.41 of the picture's width). */
#define RESULTS_TOP (230.0f / 448.0f * PICTURE_H)
#define RESULTS_PITCH (21.0f / 448.0f * PICTURE_H)
#define RESULTS_X 46.0f
#define RESULTS_W 420.0f
/* The modal area: the middle of the picture, as the game's message boxes sit. */
#define MODAL_X 88.0f
#define MODAL_Y (0.25f * PICTURE_H)
#define MODAL_W 336.0f
#define MODAL_H (0.5f * PICTURE_H)
/* FontPrint's flags word as the menus pass it, and the drop shadow's offset: one pixel, as the
 * staging room's column headings have it (two made small rows' text hard to read). */
#define PRINT_FLAGS 0x80000000ull
#define SHADOW_OFFSET 1.0f
/* The font's height at scale 1 (assumed from the staging room's 20.5-pixel rows at the element
 * scale the lobby uses), and the share of a row the highlight bar covers (staging: 0.035 of
 * 0.0458). */
#define FONT_HEIGHT 22.0f
#define BAR_SHARE 0.76f
#define TEXT_BYTES 128
/* The largest description file read (the schema's own limit). */
#define DESCRIPTION_BYTES 32768
/* The made-up players OPENRAC_RAC3_MP_UI_MOCK may add at most, and their first key (clear of the
 * game's client ids). */
#define MOCK_MAX 64
#define MOCK_KEY 1000u

/* mp_net.c: sends the server the UI action (`key`, `value`) a server-described screen chose. */
void rac3_mp_net_ui_action(const char* key, int value);
int32_t rac3_mp_net_session(void);
int rac3_mp_net_client_of(int32_t session);
int mp_net_log(void);
int mp_net_width(void);
int mp_net_max_players(void);
int rac3_mp_ui_max_players(int fallback);
int32_t rac3_mp_ui_screen(gaddr* object);

/* ---- State (the game's thread only) ---- */

static openrac_mp_ui* g_ui;  /* the native screens' context, made at the first lobby frame */
static int g_described;      /* 1 once a description (the vanilla one at least) is in force */
static int g_vanilla = 1;    /* 1 while the vanilla description is the one in force */
static int g_server_staging; /* 1 while a server's description has a staging screen of its own */
static int g_server_list;    /* The active list actually uses the supplied layout. */
static int g_server_scores;  /* 1 while a server's description has a scoreboard of its own */
static int g_bound = -1;     /* the game screen id the open native screen sits on, -1 none */
static gaddr g_screen;       /* that game screen's object */
static int g_hidden;         /* 1 while a popup covers the screen: the native one steps aside */
static uint32_t g_frame;     /* frames drawn, for the focused colour's pulse */
static int g_owner = -1;     /* current game screen, including screens with no overlay */
static int32_t g_session;
static gaddr g_find_parent;   /* The caller if the manager reused stack index zero for Find. */
static gaddr g_create_parent; /* The existing screen that owns Find's Create command. */
static float g_line = 20.0f;  /* the open screen's row pitch */
static int g_font = -1;       /* the open screen's font (FontSelect), -1 the GUI elements' */
static int g_text_pass;       /* 1 in the pass after the elements: text only, else the bar only */
static int g_modal_layer;     /* 1 while the modal layer draws */

/* The vanilla description: the game's own lists, a column of names, as many rows as the game's
 * list widget shows; in a room, the staging room's players, in the game's own row widgets
 * (dress_rows; the table's one column stays empty, it gives the cursor and the scrolling), with
 * the room's count against its limit and a status line (READY n/m, the START countdown); the
 * scores with a scroll bar past a page. The player's own picker and the host's boxes are the
 * game's, opened from the selected slot, independently of the server's description. */
static const char VANILLA[] =
    "{\"schema\": 1, \"name\": \"Up Your Arsenal\", \"screens\": ["
    "{\"id\": \"game_list\", \"columns\": [{\"field\": \"name\", \"width\": 100}],"
    " \"items\": [{\"kind\": \"table\", \"key\": \"games\", \"action\": \"game:join\"}]},"
    "{\"id\": \"staging\", \"columns\": [{\"field\": \"name\", \"width\": 100}],"
    " \"items\": [{\"kind\": \"table\", \"key\": \"players\", \"action\": \"game:select\"},"
    " {\"kind\": \"text\", \"key\": \"status\", \"label\": \" \"}]},"
    "{\"id\": \"scoreboard\", \"columns\": [{\"field\": \"name\", \"width\": 32},"
    " {\"field\": \"score\", \"width\": 15}, {\"field\": \"deaths\", \"width\": 16},"
    " {\"field\": \"objective\", \"width\": 16}, {\"field\": \"detail\", \"width\": 21}],"
    " \"items\": [{\"kind\": \"table\", \"key\": \"scores\"}]}]}";

#define SKIN_COUNT 22

/* The game address of a skin's name, 0 for none: text_get (func_00381FF0, level 39's copy
 * L39_0059A970) of the text number in the table SKIN_TEXT_IDS, which the staging room reads the
 * same way (func_L39_006C20B0). */
static gaddr skin_label(int skin) {
    if (skin < 0 || skin >= SKIN_COUNT) {
        return 0;
    }
    return (gaddr)mp_func_L39_0059A970(GREF(int32_t, SKIN_TEXT_IDS + 4u * (gaddr)skin));
}

/* A skin's name, the game's own text, or NULL past the last. */
static const char* skin_name(int skin) {
    const gaddr text = skin_label(skin);

    return text != 0 && GREF(uint8_t, text) != 0 ? (const char*)G(text) : NULL;
}

/* ---- The skin: the game's font, bar and sounds ---- */

/* The pulse between the focused colours, as the game's text widgets swing in mode 4 (their draw,
 * func_L39_00682308 in L39_006818D0.c). */
static uint32_t pulse_colour(void) {
    const uint32_t phase = g_frame % (2u * PULSE_FRAMES);
    const uint32_t step = phase < PULSE_FRAMES ? phase : 2u * PULSE_FRAMES - phase;
    uint32_t out = 0;

    /* Each of the four channels swings on its own. */
    for (int shift = 0; shift < 32; shift += 8) {
        const int from = (int)((COLOUR_NORMAL >> shift) & 0xFFu);
        const int to = (int)((COLOUR_PULSE >> shift) & 0xFFu);
        const int value = from + (to - from) * (int)step / (int)PULSE_FRAMES;

        out |= (uint32_t)value << shift;
    }

    return out;
}

/* The colour of a text style. */
static uint32_t style_colour(int style) {
    /* Only the focused text pulses; disabled text is grey. */
    switch (style) {
        case OPENRAC_MP_UI_FOCUSED:
            return pulse_colour();
        case OPENRAC_MP_UI_LOCAL:
            return COLOUR_OWN;
        case OPENRAC_MP_UI_DISABLED:
            return COLOUR_DISABLED;
        default: /* titles, headings and rows are the menus' gold */
            return COLOUR_NORMAL;
    }
}

/* The font scale that fills a row of the open screen. */
static float text_scale(void) {
    return g_line / FONT_HEIGHT;
}

/* Copies `length` bytes of `text` into game memory at `at` (TEXT_BYTES long), terminated. */
static int put_text(gaddr at, const char* text, size_t length) {
    /* A text longer than the buffer is cut, as the game's own prints would be. */
    if (length > TEXT_BYTES - 1) {
        length = TEXT_BYTES - 1;
    }

    memcpy(G(at), text, length);
    GREF(uint8_t, at + length) = 0;

    return (int)length;
}

/* Selects the open screen's font (FontSelect, func_0038E150): the one its game cells print in,
 * else the GUI elements' (ELEMENT_FONT). */
static void select_font(void) {
    mp_func_L39_00591BA0(g_font >= 0 ? g_font : GREF(int32_t, ELEMENT_FONT));
}

/* The skin's width of a text: the game's own measure (FontTextWidth, func_0038E548) at the rows'
 * scale. */
static float skin_text_width(void* user, const char* text, size_t length, int style) {
    (void)user, (void)style;
    GFRAME(buffer, TEXT_BYTES);
    const int n = put_text(buffer, text, length);

    select_font();

    return (float)mp_func_L39_00591F98((int)buffer, n, text_scale());
}

/* The skin's text: the game's own print (FontPrint, func_0038E7E8) in the GUI elements' font. */
static void skin_text(void* user, float x, float y, const char* text, size_t length, int style) {
    /* Text goes over the elements' panels, in the pass after them. */
    if (!g_text_pass) {
        return;
    }

    GFRAME(buffer, TEXT_BYTES);
    const int n = put_text(buffer, text, length);
    const float scale = text_scale();

    select_font();
    /* The print centres its text on x (measured: a left edge given came out half a width left). */
    x += (float)mp_func_L39_00591F98((int)buffer, n, scale) * 0.5f;
    (void)user;
    /* x, y, the scales (the elements' height is 1/0.9286 of their width, L39_00619B48), the colour,
     * the text and its length, 1, the drop shadow on, the flags, the shadow's offset. */
    mp_func_L39_00592238(
        x,
        y,
        scale,
        scale * 1.0769231f,
        (int)style_colour(style),
        (int)buffer,
        n,
        1,
        1,
        PRINT_FLAGS,
        SHADOW_OFFSET,
        SHADOW_OFFSET
    );
}

/* The skin's highlight bar: the game's own bar element over the row, placed with
 * mp_menu_highlight_set (func_L39_00689F00) as the staging room places its own. */
static void skin_highlight(void* user, float x, float y, float w, float h) {
    (void)user;

    /* The bar is an element: placed in the pass before the elements draw, a modal screen's too. */
    if (g_text_pass) {
        return;
    }
    /* The game's own bar (and its arrows) placed on the row: centre and size in shares of the
     * picture, the arrows a row's height apart (L39_00689F00, as the staging room calls it). */
    mp_func_L39_00689F00(
        (int)g_screen,
        0,
        3,
        3,
        (x + w * 0.5f) / PICTURE_W,
        (y + h * 0.5f) / PICTURE_H,
        w / PICTURE_W,
        h * BAR_SHARE / PICTURE_H,
        h / PICTURE_H
    );
}

/* The skin's filled rectangles: through the shared native 2D layer (openrac/ui.h) as colour alone,
 * in the game's 2D pixels as the skin's positions are, placed where level 39's list has got to. A
 * modal screen's panel and its edges draw in the pass before the elements, so the game's bar and the
 * text go over the panel; an overlay's (a table's scroll bar) in the pass after them, over the game
 * screen's own panels, which would cover it. */
static void skin_rect(void* user, float x, float y, float w, float h, uint32_t rgba) {
    (void)user;

    /* A modal panel draws in the bar pass, under the text; an overlay in the text pass, over it. */
    if (g_text_pass != !g_modal_layer) {
        return;
    }

    const float rect[4] = {x, y, x + w, y + h};
    const uint32_t colours[4] = {rgba, rgba, rgba, rgba};
    const gaddr at = GREF(gaddr, rac3_ui2d_mp_level().cursor);

    rac3_ui_adapter_install();
    openrac_frame_anchor(at < 0x02000000u ? at : 0);
    openrac_ui_draw_rect(NULL, rect, NULL, colours, OPENRAC_UI_FLAT);
}

/* The skin's images: none yet; they come with the game's image tables (P4's texture work). */
static void skin_sprite(void* user, float x, float y, float w, float h, int sprite) {
    (void)user, (void)x, (void)y, (void)w, (void)h, (void)sprite;
}

/* The skin's sounds: the menus' own, through level_sound_play_now (func_L39_00688340), in the
 * order of the contract's sounds (move, select, back, denied). */
static void skin_sound(void* user, int sound) {
    (void)user;
    static const int MENU_SOUNDS[] = {SOUND_MOVE, SOUND_SELECT, SOUND_BACK, SOUND_DENIED};

    mp_func_L39_00688340(MENU_SOUNDS[sound & 3], 0, 0);
}

/* The skin's layers: the modal one draws its own panel and bar. */
static void skin_layer(void* user, int modal) {
    (void)user;
    g_modal_layer = modal;
}

/* The skin table for the open screen's row pitch. */
static openrac_mp_ui_skin skin(void) {
    const openrac_mp_ui_skin s =
        {NULL,
         g_line,
         COLOUR_PANEL,
         COLOUR_NORMAL,
         skin_text_width,
         skin_text,
         skin_rect,
         skin_sprite,
         skin_highlight,
         skin_sound,
         skin_layer};

    return s;
}

/* OPENRAC_RAC3_MP_UI: a description file in place of the vanilla one, for trying one without a
 * server. A file that cannot be read, or is refused, leaves the vanilla one (logged). */
static void describe_from_file(void) {
    const char* path = openrac_env_string("OPENRAC_RAC3_MP_UI");

    /* Unset: the vanilla description stays. */
    if (path == NULL || path[0] == 0) {
        return;
    }

    FILE* file = fopen(path, "rb");

    /* A missing file is the developer's to fix; the game runs on with the game's screens. */
    if (file == NULL) {
        rac3_mp_log("[warning] rac3: lobby screens: cannot read %s\n", path);
        return;
    }

    static char json[DESCRIPTION_BYTES];
    const size_t size = fread(json, 1, sizeof json, file);

    fclose(file);
    if (size < sizeof json && openrac_mp_ui_describe_over(g_ui, json, size)) {
        g_vanilla = 0;
        g_server_staging = openrac_mp_ui_overrides(g_ui, "staging");
        g_server_scores = openrac_mp_ui_overrides(g_ui, "scoreboard");
    }
}

/* pad.c: the filter every pad word passes before the game reads it; make_ui installs ours. */
extern uint16_t (*rac3_pad_filter)(uint16_t word);
uint16_t rac3_mp_ui_pad_filter(uint16_t word);

/* ---- The game's message box ----
 *
 * Every message the port raises is shown in the game's own message box, the one its login
 * failures, network errors and server messages use: mp_menu_message_box (func_L39_006872E8,
 * L39_00686768.c). It puts the text into the manager's box (menus[11] at +0x90, made by
 * func_L39_00698C28 in L39_00697E10.c), shows one button per bit (Yes 1, No 2, OK 4, Cancel 8,
 * Retry 0x10, Disconnect 0x20; the game's texts 0x102B to 0x102F and 0xF5F) and runs the
 * manager modally until the player answers (mp_menu_run_overlay, func_L39_00687268: the box opens
 * and closes with the menus' own sounds 0x15 and 0x14), then returns the button's bit. The frame,
 * font, button glyphs, sounds and input are all the game's.
 *
 * The game raises its server messages at the top of the manager's update (func_L39_006862D0): only
 * with no popup up and never over the staging room (screen 0x21), with buttons 4, byte 1 and 1.6
 * (the tall layout, func_L39_006992D8); its errors from the lobby's event table with 4, 0 and 0.6.
 * The port's requests wait in a queue and are shown the same way, after the manager's update (so
 * the Cross that closes a box is not read again by the screen under it). A notice from the network
 * waits outside the staging room, as the game's server messages do; a box the player asked for in
 * the room (a kick, a team change) opens there, but never once the match is starting. */
#define MGR_MESSAGE_BOX 0x90u /* menus[11]: the message box screen, 0 before the lobby makes it */
/* menus[41]: a popup of two choices, their texts func_L39_006878A0's (func_L39_0069EAA8) */
#define MGR_CHOICE_BOX 0x108u
#define MGR_DETAILS 0xD0u     /* menus[27]: Player Details (func_L39_006B5288) */
#define MGR_SKIN_PICKER 0xECu /* menus[34]: the team and skin picker (func_L39_006878F0) */
#define MGR_LIST_BOX 0xF8u    /* menus[37]: a titled list to pick from (func_L39_00687800) */

/* Player Details (27, func_L39_006B3308): the picture (0), the name (1), then five rows of actions,
 * JOIN PLAYER (2), SEND MESSAGE (3), ADD BUDDY (4) or REMOVE BUDDY (5), IGNORE PLAYER (6) or
 * UNIGNORE PLAYER (7) and INVITE TO CLAN (8), REVOKE INVITE (9) or REMOVE FROM CLAN (10), the
 * alternatives of a row sharing its place. A widget's mode 2 is the game's disabled row (grey, never
 * focused) and 4 the focused one. */
#define DETAILS_NAME 1
#define DETAILS_JOIN 2
#define DETAILS_MESSAGE 3
#define DETAILS_BUDDY 4
#define DETAILS_IGNORE 6
#define DETAILS_UNIGNORE 7
#define DETAILS_CLAN 8
#define DETAILS_LAST_ACTION 10
#define MODE_DISABLED 2
#define MODE_FOCUSED 4
/* Commands with no service here: the hub's BUDDIES (4) and CLAN (5), the room's INVITE PLAYER. */
#define HUB_BUDDIES 4
#define HUB_CLAN 5
#define STAGING_INVITE 3

/* A screen object's popup byte, which the manager sets when it opens the screen as a popup over
 * another (func_L39_00686E40), and its methods' entry and exit (+0xEC, +0xF0 of the table at +0x60,
 * which the manager calls as it opens and closes the screen). The staging room's byte that has
 * func_L39_006C3AA8 lay its rows' lines again (mp_staging_open, func_L39_006C0F38, sets it). */
#define SCREEN_POPUP 0x29Cu
#define METHOD_ENTER 0xECu
#define METHOD_LEAVE 0xF0u
#define STAGING_REFRESH 0x2B5u

/* The menus' shared frame (D_L39_003D2880): its element ids, of which a full screen's entry
 * (func_L39_0068AAB8 without the popup byte) sets the six at 152 and its exit (func_L39_0068ADC8)
 * clears them; and the functions that dress it: mp_menu_frame_reset (func_L39_0068A9B8), the title
 * (func_L39_00689BD8), the left and right footers (func_L39_00689D28, func_L39_00689DB8) and a framed
 * panel (func_L39_0068A6D0). Called through their code addresses, NTSC-U's from rac3-decomp's
 * config/us/map.tsv. */
#ifdef RAC3_PAL
#define FRAME_IDS 0x003D2880u
#define FN_FRAME_RESET 0x0068A9B8u
#define FN_TITLE 0x00689BD8u
#define FN_FOOTER_LEFT 0x00689D28u
#define FN_FOOTER_RIGHT 0x00689DB8u
#define FN_PANEL 0x0068A6D0u
#else
#define FRAME_IDS 0x003D2980u
#define FN_FRAME_RESET 0x00687E10u
#define FN_TITLE 0x00687030u
#define FN_FOOTER_LEFT 0x00687180u
#define FN_FOOTER_RIGHT 0x00687210u
#define FN_PANEL 0x00687B28u
#endif
#define FRAME_BUSY 152u
#define FRAME_BUSY_COUNT 6

/* The menus' picture widget (type 4, func_L39_00681018 its create): its two elements (+0x64), the
 * double-buffered byte (+0x6C), the stream slot it holds (+0x70, -1 none) and its picture (+0x7C,
 * the game's 0x4A, none past them). func_L39_00681158 streams the picture into a free slot and
 * func_L39_00681330 frees it. A single picture takes slot 0 (owner D_001DBE08, buffer D_001DBE00);
 * a second one at once takes "slot 1", whose owner test reads the double buffer's (D_L39_0024751C)
 * and whose buffer, D_001DBE04, nothing sets: retail never shows two single pictures at once. */
#ifdef RAC3_PAL
#define FN_PICTURE_STREAM 0x00681158u
#define FN_PICTURE_RELEASE 0x00681330u
#else
#define FN_PICTURE_STREAM 0x0067E638u
#define FN_PICTURE_RELEASE 0x0067E810u
#endif
#define PICTURE_IDS 0x64u
#define PICTURE_SLOT 0x70u
#define PICTURE_IMAGE 0x7Cu
#define PICTURES 0x4Au
#define STAGING_PICTURE 6 /* the staging room's map picture, a single one (mp_staging_open) */

/* The level's picture streams move on once a frame, in the level's main loop: its resource group
 * (D_L39_0024CD50, resolved by func_003E6C08 until it is set up) updated by func_003E69F8, which
 * calls each stream's update (func_003B4588). A screen's exit runs the same (func_L39_0068ADC8).
 * Level 39's own copies of the two functions; NTSC-U's from rac3-decomp's config/us/levels. */
#ifdef RAC3_PAL
#define PICTURE_GROUP 0x0024CD50u
#define FN_GROUP_AT 0x00610098u
#define FN_GROUP_UPDATE 0x0060FE88u
#else
#define PICTURE_GROUP 0x0024CE50u
#define FN_GROUP_AT 0x0060D998u
#define FN_GROUP_UPDATE 0x0060D788u
#endif

#define FRAME_COLOUR 0x332299DE /* the panels' and lines' colour, as every screen passes it */
#define BOX_YES 1
#define BOX_NO 2
#define BOX_OK 4
#define BOX_TEXT_BYTES 0x400u /* as the game's server message buffer (NET_BLOCK + 0x87C) */
#define BOX_QUEUE 6
#define BOX_LONG 96 /* past this many characters, the tall layout of the game's server messages */

/* What a queued box asks: a notice (OK); in the staging room the host's player menu and kick, and
 * the player's own team and skin; a server's extra screen (its id the text, show_screen). */
enum {
    BOX_NOTICE,
    BOX_PLAYER_MENU,
    BOX_KICK,
    BOX_PLAYER_EDIT,
    BOX_SCREEN,
    BOX_CARD
};

typedef struct {
    int kind;
    int network;    /* 1: from the online layer; dropped with its session, waits outside staging */
    int game_text;  /* a notice in the game's own words: text_get's number, else 0 (`text`) */
    char text[512]; /* the notice; with `game_text`, a line of the port's under the game's words */
    int notice;     /* an operator's notice: NOTICE_INFO, NOTICE_WARNING or NOTICE_MAINTENANCE */
    char action[NOTICE_ACTION_KEY + 1]; /* its server key, "" none: asked YES/NO, sent on YES */
} box_request;

static box_request g_boxes[BOX_QUEUE];
static int g_box_count;

/* The game reuses one Player Details object and the server can reuse a client
 * number. Keep the selected identity across both modal loops. */
static struct {
    gaddr screen;
    int32_t session, host, owner;
    uint64_t account;
    int client, staging;
} g_details;

static int g_action_denied;
static int g_social = -1, g_social_wait; /* social_available's answer this session, -1 unasked */
static int g_room_box; /* 1 while a box opened over the staging room runs (closed by START) */
static char g_invite_selected[33]; /* the invitation's room code the game list's cursor went to */
static gaddr g_box_text;           /* the box's text in game memory (openrac_guest_static) */

static void printable_text(const char* text, char* out, size_t size);

/* The game's text `id` in the language it runs in (level 39's text_get, func_L39_0059A970), as it
 * is in game memory: port/tools/rac3_text.py lists the numbers. */
static const char* game_text(int id) {
    const gaddr text = (gaddr)mp_func_L39_0059A970(id);
    return text ? (const char*)G(text) : "";
}

/* Queues a box: `text`, or the game's text `game_text` when not 0. The same notice already waiting
 * is not queued twice; a full queue drops the oldest notice. Returns the box waiting. */
static box_request* queue_text_box(int kind, int network, int game_text, const char* text) {
    char printable[sizeof g_boxes[0].text] = "";
    if (text != NULL) {
        printable_text(text, printable, sizeof printable);
    }

    /* The same box already waiting. */
    for (int i = 0; i < g_box_count; i++) {
        if (g_boxes[i].kind == kind && g_boxes[i].game_text == game_text
            && !strcmp(g_boxes[i].text, printable) && !g_boxes[i].action[0]) {
            return &g_boxes[i];
        }
    }
    if (g_box_count == BOX_QUEUE) {
        memmove(g_boxes, g_boxes + 1, sizeof g_boxes[0] * (BOX_QUEUE - 1));
        g_box_count--;
    }

    /* A network notice waits outside staging. Do not strand the card,
     * picker or host action behind it for the rest of this room. */
    int at = g_box_count++;
    if (!network && g_bound == SCREEN_STAGING) {
        while (at > 0 && g_boxes[at - 1].network) {
            g_boxes[at] = g_boxes[at - 1];
            --at;
        }
    }
    box_request* box = &g_boxes[at];
    memset(box, 0, sizeof *box);
    box->kind = kind;
    box->network = network;
    box->game_text = game_text;
    snprintf(box->text, sizeof box->text, "%s", printable);
    return box;
}

static void queue_box(int kind, int network, const char* text) {
    queue_text_box(kind, network, 0, text);
}

/* A lost session's notices and screens go with it. */
static void drop_network_boxes(void) {
    int kept = 0;
    for (int i = 0; i < g_box_count; i++) {
        if (!g_boxes[i].network && g_boxes[i].kind == BOX_NOTICE) {
            g_boxes[kept++] = g_boxes[i];
        }
    }
    g_box_count = kept;
}

/* Shows `text` (game memory) and `second` (game memory or 0; the game joins the two with a blank
 * line) in the game's message box with `buttons`, the tall layout when `tall`. Returns the bit of
 * the button pressed, 0 without a box. */
static int message_box(gaddr mgr, gaddr text, gaddr second, int buttons, int tall) {
    /* func_L39_006872E8's C takes the height before the layout flag. The disc translator
     * lists the integer registers first, then the float register. */
    const float height = tall ? 1.6f : 0.6f;
#ifdef RAC3_PAL
    return mp_func_L39_006872E8(mgr, text, second, buttons, height, tall != 0);
#else
    return mp_func_L39_006872E8((int)mgr, (int)text, (int)second, buttons, tall != 0, height);
#endif
}

static void end_edit(void);

/* A lost or replaced server owns no screens, news, player limit or pending notice. The link
 * can also call this at teardown when two servers assign the same numeric session. */
void rac3_mp_ui_reset(void) {
    end_edit();
    openrac_mp_ui_destroy(g_ui);
    g_ui = NULL;
    g_action_denied = 0;
    g_invite_selected[0] = 0;
    g_social = -1;
    g_described = g_server_staging = g_server_scores = 0;
    g_vanilla = 1;
    g_owner = g_bound = -1;
    g_screen = g_find_parent = g_create_parent = 0;
    memset(&g_details, 0, sizeof g_details);
    drop_network_boxes();
    g_session = rac3_mp_net_session();
}

/* Check the link even on a server with no UI feature, before the next news or capacity read. */
static void sync_session(void) {
    if (g_session != rac3_mp_net_session()) {
        rac3_mp_ui_reset();
    }
}

/* Makes the context and gives it the vanilla description, once, and puts the pad filter in.
 * Returns 1 once the context exists and has a description, 0 without memory. */
static int make_ui(void) {
    sync_session();
    rac3_pad_filter = rac3_mp_ui_pad_filter;

    /* The context is made once, at the first lobby frame. */
    if (g_ui == NULL) {
        g_ui = openrac_mp_ui_create();
        /* A server's extra screens open in the game's own boxes (show_screen). */
        if (g_ui != NULL) {
            openrac_mp_ui_own_screens(g_ui, 1);
        }
    }

    /* The vanilla description is the one in force until a server's arrives. */
    if (g_ui != NULL && !g_described) {
        g_described = openrac_mp_ui_describe(g_ui, VANILLA, sizeof VANILLA - 1);
        openrac_mp_ui_set_modal_area(g_ui, MODAL_X, MODAL_Y, MODAL_W, MODAL_H);
        describe_from_file();
    }

    return g_ui != NULL && g_described;
}

/* ---- Reading the game ---- */

/* func_L39_006D34D8 normally translates channel 18 after a successful Medius
 * join. A server-side refusal skips that step. Keep the first pending dialog
 * in the same way as the original join loop. */
void rac3_mp_ui_join_error(int message) {
    const gaddr context = GREF(gaddr, LOBBY_CONTEXT);
    if (context) {
        GREF(int32_t, context + 0x10) = message;
        if (!GREF(int32_t, context + 0x14)) {
            GREF(int32_t, context + 0x14) = message;
        }
    }
}

/* Widget `n` of a lobby screen object. */
static gaddr widget(gaddr screen, int n) {
    return GREF(gaddr, screen + SCREEN_WIDGETS + 4u * (gaddr)n);
}

/* The lobby record of world `world` in the group shown, or 0. The records are the Medius lobby's
 * game list (the server's GameList reply, MP_PROTOCOL.md), which the game's list screens fill
 * their widget from. */
static gaddr game_record(int32_t world) {
    const gaddr context = GREF(gaddr, LOBBY_CONTEXT);

    /* No lobby context before the player logs in. */
    if (context == 0) {
        return 0;
    }

    const gaddr list = GREF(gaddr, context + LOBBY_GAME_LIST);
    const int32_t group = list != 0 ? GREF(int32_t, list + GAME_LIST_GROUP) : -1;

    /* No group: the list has not come back yet. */
    if (group < 0) {
        return 0;
    }

    const gaddr at = list + GAME_LIST_GROUPS + GROUP_BYTES * (gaddr)group;
    const int32_t count = GREF(int32_t, at + 4u);
    const gaddr records = GREF(gaddr, at + 8u);

    /* The group's records, in the server's order. */
    for (int32_t n = 0; n < count && records != 0; n++) {
        const gaddr record = GREF(gaddr, records + 4u * (gaddr)n);

        /* The one record of this world. */
        if (record != 0 && GREF(int32_t, record + RECORD_WORLD) == world) {
            return record;
        }
    }

    return 0;
}

/* func_L39_006A2A58 keeps world ids in Find. func_L39_006BE260 keeps filtered record
 * pointers in the city (also the clan lobby). Both use a real list at widget 8. The Online
 * Play hub's widget 8 is a picture and must never reach either reader. */
static int game_count(gaddr screen) {
    const gaddr list = widget(screen, LIST_WIDGET);
    int32_t count = GREF(int32_t, screen + (g_bound == SCREEN_FIND ? GAME_LIST_COUNT : CITY_COUNT));

    /* Never past the rows the list widget holds. */
    if (count > GREF(int32_t, list + LIST_ROW_COUNT)) {
        count = GREF(int32_t, list + LIST_ROW_COUNT);
    }

    /* Never past the screen's own tables. */
    if (count > GAME_LIST_MAX) {
        count = GAME_LIST_MAX;
    }

    return count;
}

static int32_t game_world(gaddr screen, int row) {
    const gaddr offset = 4u * (gaddr)row;

    if (g_bound == SCREEN_FIND) {
        return GREF(int32_t, screen + GAME_LIST_WORLDS + offset);
    }

    const gaddr record = GREF(gaddr, screen + CITY_RECORDS + offset);
    return record != 0 ? GREF(int32_t, record + RECORD_WORLD) : -1;
}

/* Re-resolve by id immediately before func_L39_006A21B8 or func_L39_006BBD80 reads the
 * cursor. A refresh or a vanished world must never join the row's new occupant. */
static int choose_game(uint32_t key) {
    const int count = game_count(g_screen);

    for (int row = 0; row < count; row++) {
        const int32_t world = game_world(g_screen, row);
        if (world >= 0 && (uint32_t)world == key) {
            mp_func_L39_00682028((int)widget(g_screen, LIST_WIDGET), row);
            return GAME_CROSS;
        }
    }

    if (mp_net_log()) {
        rac3_mp_log("[info] rac3: ui drop=vanished-world screen=%d world=%u\n", g_bound, key);
    }
    mp_func_L39_00688340(SOUND_DENIED, 0, 0);
    return 0;
}

/* The visible game list keyed by the world each original handler will open. */
static void fill_games(gaddr screen) {
    const gaddr list = widget(screen, LIST_WIDGET);
    const int count = game_count(screen);
    const int limit = mp_net_max_players();

    openrac_mp_ui_table_begin(g_ui, "games");

    /* One row a game the screen shows. */
    for (int32_t n = 0; n < count; n++) {
        const int32_t world = game_world(screen, n);
        char text[LIST_ROW_BYTES];

        memcpy(text, G(list + LIST_ROW_TEXT + LIST_ROW_BYTES * (gaddr)n), sizeof text);
        text[sizeof text - 1] = 0;
        const mp_listing* policy = mp_filters_listing(world);
        if (policy) {
            char row[LIST_ROW_BYTES], delay[20] = "";
            if (policy->latency_ms >= 0) {
                snprintf(delay, sizeof delay, "%dms ", policy->latency_ms);
            }
            snprintf(
                row,
                sizeof row,
                "%s%s%s%s%s%.203s",
                (policy->flags & MP_LOCKED) ? "[*] " : "",
                (policy->flags & MP_TRUSTED) ? "[T] " : "",
                (policy->flags & MP_VOICE) ? "[V] " : "",
                policy->phase               ? "[>] "
                : (policy->flags & MP_FULL) ? "[-] "
                                            : "",
                delay,
                text
            );
            snprintf(text, sizeof text, "%s", row);
        }
        const gaddr record = game_record(world);
        const int supported = !record || GREF(uint16_t, record + RECORD_MAX_PLAYERS) <= limit;
        openrac_mp_ui_table_row(g_ui, (uint32_t)world, world >= 0 && supported);
        if (!supported) {
            /* The game's MAX PLAYERS (0xFB8) with this console's limit, before the name. */
            char reason[LIST_ROW_BYTES];
            snprintf(reason, sizeof reason, "%.40s %d  %.200s", game_text(0xFB8), limit, text);
            openrac_mp_ui_table_cell(g_ui, "name", reason);
        } else {
            openrac_mp_ui_table_cell(g_ui, "name", text);
        }

        /* A row the lobby has no record of has no player count yet. */
        if (record != 0) {
            char players[16];

            snprintf(
                players,
                sizeof players,
                "%d/%d",
                GREF(uint16_t, record + RECORD_PLAYERS),
                GREF(uint16_t, record + RECORD_MAX_PLAYERS)
            );
            openrac_mp_ui_table_cell(g_ui, "players", players);
        }
    }

    openrac_mp_ui_table_end(g_ui);

    /* An invitation the player opened in the launcher names one of these games: the cursor goes
     * to its row and the focus to the list (FIND GAME keeps it on SEARCH), so Cross joins it.
     * That happens once, on the first list the game has enabled with no box open; until then each
     * new list tries again. Joining stays the player's choice. */
    const char* invitation = mp_filters_invitation();
    if (invitation[0] && strcmp(invitation, g_invite_selected) != 0) {
        const int32_t key = mp_filters_code_world(invitation);
        for (int row = 0; key >= 0 && row < count; row++) {
            if (game_world(screen, row) == key && openrac_mp_ui_select_row(g_ui, (uint32_t)key)) {
                mp_func_L39_00682028((int)list, row);
                const int focused =
                    GREF(int32_t, list + WIDGET_MODE) >= MODE_PICKED && !openrac_mp_ui_modal(g_ui);
                if (focused) {
                    mp_func_L39_0068B2F8((int)screen, LIST_WIDGET, 0);
                    snprintf(g_invite_selected, sizeof g_invite_selected, "%s", invitation);
                }
                if (mp_net_log()) {
                    rac3_mp_log(
                        "[info] rac3: ui invitation code=%s world=%d row=%d focused=%d\n",
                        invitation,
                        key,
                        row,
                        focused
                    );
                }
                break;
            }
        }
    }
}

/* OPENRAC_RAC3_MP_UI_MOCK: made-up players at the end of the table being filled, for trying the
 * lists past eight rows before the game's tables can hold more. Returns how many. */
static int add_mock_players(void) {
    const char* value = openrac_env_string("OPENRAC_RAC3_MP_UI_MOCK");
    int count = value != NULL ? atoi(value) : 0;

    /* A count past the limit is cut to it. */
    if (count > MOCK_MAX) {
        count = MOCK_MAX;
    }

    /* One row a made-up player, alternating teams. */
    for (int n = 0; n < count; n++) {
        char name[16];
        char score[8];

        snprintf(name, sizeof name, "PLAYER %d", n + 2);
        snprintf(score, sizeof score, "%d", (count - n) * 3);
        openrac_mp_ui_table_row(g_ui, MOCK_KEY + (uint32_t)n, 1);
        openrac_mp_ui_table_cell(
            g_ui, "name", g_bound == SCREEN_STAGING && !g_server_staging ? "" : name
        );
        openrac_mp_ui_table_cell(g_ui, "team", n % 2 == 0 ? "1" : "2");
        openrac_mp_ui_table_cell(g_ui, "kills", score);
        openrac_mp_ui_table_cell(g_ui, "score", score);
        openrac_mp_ui_table_cell(g_ui, "deaths", n % 4 == 0 ? "2" : "1");
        openrac_mp_ui_table_cell(g_ui, "ready", n % 3 == 0 ? "\x11" : "");
    }

    return count > 0 ? count : 0;
}

/* PAL replaces func_L39_005DF510 and each map copy as one set. NTSC-U
 * uses the original eight-player builder and its own map catalogue. */
#if defined(RAC3_PAL) && defined(RAC3_WIDE_LIVE_SCORES)

typedef struct {
    gaddr label;
    int32_t score, deaths, differential, team;
    gaddr first;
} live_group;

typedef struct {
    gaddr name;
    int32_t score, deaths, differential, slot, team;
    gaddr next;
} live_player;

_Static_assert(sizeof(live_group) == 0x18 && sizeof(live_player) == 0x1C, "HUD record stride");
_Static_assert(MPUI_SCORE_LIMIT == RAC3_ROOM_MAX, "HUD input limit");

/* func_L39_005DF8F8 supplies eight heads and eight linked nodes on its guest stack.
 * Never widen those arrays. Build from the current map's live heroes, then project
 * one page into the caller's storage, retaining its slot IDs for local highlighting. */
static int live_scores(gaddr a, gaddr b, int (*team_name)(int)) {
    const gaddr gs = GREF(gaddr, GAME_SETTINGS);
    if (!gs) {
        return 0;
    }
    const int teams = GREF(uint8_t, gs + 0x19Du) != 0;
    const int ctf = GREF(int32_t, gs + 0x180u) == 1;
    mpui_score rows[MPUI_SCORE_LIMIT];
    int count = 0;
    for (int i = 0; i < rac3_mp_wide_slots() && i < MPUI_SCORE_LIMIT; i++) {
        const gaddr hero = rac3_mp_wide_player(i);
        if (!hero) {
            continue;
        }
        const int team = GREF(int32_t, hero + 0x2548u);
        if (teams && (team < 0 || team >= MPUI_PAGE_SIZE)) {
            if (mp_net_log()) {
                rac3_mp_log("[info] rac3: ui drop=live-score slot=%d team=%d\n", i, team);
            }
            continue;
        }
        mpui_score row = {.slot = i, .team = team};
        if (ctf) {
            uint8_t captures = 0, returns = 0;
            rac3_mp_wide_mode_copy(0x48u, i, 1, &captures, 1);
            rac3_mp_wide_mode_copy(0x50u, i, 1, &returns, 1);
            row.score = captures;
            row.deaths = returns;
        } else {
            int16_t pair[2] = {0}, suicides = 0;
            rac3_mp_wide_mode_copy(0x18u, i, 1, (uint8_t*)pair, 1);
            rac3_mp_wide_mode_copy(0x198u, i, 1, (uint8_t*)&suicides, 1);
            row.score = pair[0] - suicides;
            row.deaths = pair[1];
        }
        rows[count++] = row;
    }

    /* func_L39_005DF8F8 reaches this builder only for a visible board.
     * Keep the original eight-node guest allocation and page the ranking. */
    static mpui_score_clock board;
    const int pages = (count + MPUI_PAGE_SIZE - 1) / MPUI_PAGE_SIZE;
    struct openrac_match_hud* hud = &openrac_online.hud;
    const openrac_input* input = openrac_mp_ui_input();
    const uint32_t tick = input ? input->tick : 0;
    if (tick - hud->score_tick > 1u) {
        hud->score_step = 0;
    }
    hud->score_tick = tick;
    hud->score_pages = pages;
    const unsigned page = mpui_score_turn(
        &board, GREF(uint32_t, NET_BLOCK + 0x128u), (unsigned)pages, hud->score_step
    );
    hud->score_step = 0;
    const mpui_score_page visible = mpui_live_page(rows, count, teams, page);
    live_group* heads = (live_group*)G(a);
    live_player* players = (live_player*)G(b);
    for (int i = 0; i < visible.group_count; i++) {
        const mpui_score total = visible.groups[i];
        const int first = visible.first[i], end = first + visible.length[i];
        heads[i] = (live_group){teams ? (gaddr)team_name(total.team) : 0,
                                total.score,
                                total.deaths,
                                total.score - total.deaths,
                                total.team,
                                b + (gaddr)first * sizeof(live_player)};
        for (int j = first; j < end; j++) {
            const mpui_score p = visible.players[j];
            const gaddr next = j + 1 == end ? 0 : b + (gaddr)(j + 1) * sizeof(live_player);
            players[j] = (live_player){rac3_mp_wide_settings(GS_NAME, p.slot),
                                       p.score,
                                       p.deaths,
                                       p.score - p.deaths,
                                       p.slot,
                                       p.team,
                                       next};
        }
    }
    return visible.group_count;
}

/* Each map has its own team text lookup as well as its own builder. */
#define LIVE_BOARD(builder, label)                                                                 \
    int builder(int a, int b) {                                                                    \
        return live_scores((gaddr)a, (gaddr)b, label);                                             \
    }

LIVE_BOARD(mp_func_L39_005DF510, mp_func_L39_0066C7D8)
LIVE_BOARD(mp_func_L40_004B1BF8, mp_func_L40_005400C8)
LIVE_BOARD(mp_func_L41_004B3D10, mp_func_L41_00542290)
LIVE_BOARD(mp_func_L42_004A95E8, mp_func_L42_00537B68)
LIVE_BOARD(mp_func_L43_004A6D80, mp_func_L43_00535250)
LIVE_BOARD(mp_func_L44_004A60D0, mp_func_L44_00534650)
LIVE_BOARD(mp_func_L45_004A3968, mp_func_L45_00531E38)
LIVE_BOARD(mp_func_L46_004A3960, mp_func_L46_00531690)
LIVE_BOARD(mp_func_L47_004A61E0, mp_func_L47_00533F10)
LIVE_BOARD(mp_func_L48_004A54E0, mp_func_L48_00533210)
LIVE_BOARD(mp_func_L49_004A4E60, mp_func_L49_00532B90)
LIVE_BOARD(mp_func_L50_004C2BF8, mp_func_L50_005510C8)
LIVE_BOARD(mp_func_L51_004C4D10, mp_func_L51_00553290)
LIVE_BOARD(mp_func_L52_004BA5E8, mp_func_L52_00548B68)
LIVE_BOARD(mp_func_L53_004B7D80, mp_func_L53_00546250)
#undef LIVE_BOARD
#endif

/* func_L39_006A83B8 changes the last two headings with the mode. Use the same
 * disc strings as the stock board, in the same columns as the native cells. */
static void score_heading(const char* field, int id) {
    const gaddr label = (gaddr)mp_func_L39_0059A970(id);
    if (label) {
        openrac_mp_ui_heading(g_ui, field, (const char*)G(label));
    }
}

static void score_headings(void) {
    const int mode = GREF(int32_t, RESULTS + 0x80Cu);
    score_heading("name", 0x1332);
    score_heading("score", 0x1336);
    score_heading("deaths", 0x1337);
    if (mode == 0 || mode == 1) {
        score_heading("objective", mode ? 0x1B73 : 0xF37);
        score_heading("detail", mode ? 0x1765 : 0x133D);
    }
}

static void score_number(const char* field, int value) {
    char number[16];
    snprintf(number, sizeof number, "%d", value);
    openrac_mp_ui_table_cell(g_ui, field, number);
}

static int g_score_slots[RAC3_ROOM_MAX];
static int g_score_count;

/* Display names never double as the unfiltered identity in the room. */
static void display_name(char* name, size_t size) {
    char clean[129];
    mp_text_clean(
        clean, (const uint8_t*)name, strlen(name), openrac_game_option("game_chat_filter", 1)
    );
    mp_text_game(name, size, clean);
}

/* func_L39_006A6FC8 and func_L39_006A83B8 use the results block. Read its
 * per-slot arrays directly, including every member past the eighth on one team. */
static void fill_scores(void) {
    const int mode = GREF(int32_t, RESULTS + 0x80Cu);
    const gaddr gs = GREF(gaddr, GAME_SETTINGS);
    const int teams = mode != 2 || (gs && GREF(uint8_t, gs + 0x19Du));
    const int winner = teams ? GREF(int32_t, RESULTS + 0x1A8u) : -1;
    mpui_score rows[RAC3_ROOM_MAX];
    int count = 0;
    float total = 0;
    for (int slot = 0; slot < rac3_mp_wide_slots() && slot < RAC3_ROOM_MAX; slot++) {
        if (!GREF(uint8_t, rac3_mp_wide_results(0, slot))) {
            continue;
        }
        const gaddr score = rac3_mp_wide_results(0x140u, slot);
        const int team = GREF(int32_t, rac3_mp_wide_results(0x120u, slot));
        const int net = GREF(int16_t, score) - GREF(int16_t, rac3_mp_wide_results(0x1B8u, slot));
        rows[count++] = (mpui_score){slot, team, net, GREF(int16_t, score + 2u)};
        if (mode == 0 && team == winner) {
            total += GREF(float, rac3_mp_wide_results(0x180u, slot));
        }
    }
    if (mode == 0 && winner >= 0 && winner < 2) {
        if (!(total > 0)) {
            total = 1;
        }
        if (GREF(int32_t, RESULTS + 0x818u) == 1) {
            const float base = GREF(float, RESULTS + 0x1A0u + (gaddr)winner * 4u);
            total += 5;
            if (base > total) {
                total = base;
            }
        }
    }

    mpui_rank(rows, count, winner, 0);
    g_score_count = count;
    openrac_mp_ui_table_begin(g_ui, "scores");
    for (int n = 0; n < count; n++) {
        const int slot = rows[n].slot, team = rows[n].team;
        char name[33] = {0};
        memcpy(name, G(rac3_mp_wide_results(0, slot)), 32);
        display_name(name, sizeof name);
        g_score_slots[n] = slot;
        openrac_mp_ui_table_row(g_ui, (uint32_t)slot, 1);
        const uint32_t colour = team >= 0 && team < 8 ? (uint32_t)mp_func_L39_0066C788(team) : 0;
        openrac_mp_ui_table_mark(g_ui, colour, GREF(int32_t, rac3_mp_wide_results(0x100u, slot)));
        openrac_mp_ui_table_cell(g_ui, "name", name);
        score_number("team", team + 1);
        score_number("score", rows[n].score);
        score_number("deaths", rows[n].deaths);
        score_number("kills", GREF(int16_t, rac3_mp_wide_results(0x140u, slot)));
        score_number("suicides", GREF(int16_t, rac3_mp_wide_results(0x1B8u, slot)));
        if (mode == 1) {
            score_number("objective", GREF(uint8_t, rac3_mp_wide_results(0x170u, slot)));
            score_number("detail", GREF(uint8_t, rac3_mp_wide_results(0x178u, slot)));
        } else if (mode == 0 && team >= 0 && team < 2) {
            score_number("objective", GREF(uint8_t, rac3_mp_wide_results(0x160u, slot)));
            const float damage = GREF(float, rac3_mp_wide_results(0x180u, slot));
            const float denominator =
                team == winner ? total : GREF(float, RESULTS + 0x1A0u + (gaddr)team * 4u);
            const float pct = denominator > 0 ? damage / denominator * 100.0f : 0;
            char percent[8];
            snprintf(
                percent,
                sizeof percent,
                "%d%%",
                !(pct > 0)   ? 0
                : pct >= 100 ? 100
                             : (int)(pct + 0.5f)
            );
            openrac_mp_ui_table_cell(g_ui, "detail", percent);
        }
    }
    add_mock_players();
    openrac_mp_ui_table_end(g_ui);
}

/* The staging table's rows as filled, for the game's widgets (dress_rows). */
typedef struct {
    char name[RAC3_ROOM_NAME];
    int team; /* from 0, -1 outside a team mode */
    int skin, ready, own;
    int slot, client, local;
    int reservation; /* 1 and 2 are the two host reservation counters. */
    int32_t session;
    uint32_t key;
} staging_row;

static staging_row g_rows[RAC3_ROOM_MAX + MOCK_MAX];
static int g_row_count;

static int g_focus_own;

/* func_L39_006C20B0 counts local players in slot order. Keep those siblings distinct and
 * retire their keys when the DME client number is reused by a different session. */
static uint32_t player_key(int client, int32_t session, int local) {
    static int32_t sessions[RAC3_ROOM_MAX];
    static uint32_t keys[RAC3_ROOM_MAX], next = MOCK_KEY + MOCK_MAX;
    if (keys[client] == 0 || sessions[client] != session) {
        sessions[client] = session;
        keys[client] = next;
        next += RAC3_ROOM_MAX;
    }
    return keys[client] + (uint32_t)local;
}

/* The original GUI skips disabled names. Give the whole native table a single enabled
 * widget, even when this console's first slot is beyond the eight disc widgets. */
static void staging_focus(int index) {
    if (index == STAGING_NAME_WIDGET) {
        GREF(int32_t, widget(g_screen, index) + WIDGET_MODE) = MODE_PICKED;
    }
    mp_func_L39_0068B2F8((int)g_screen, index, 0);
}

/* func_L39_006C20B0 compacts occupied slots, including both players of a split console.
 * The settings contain per-slot values, while the party identifies the owning session. */
static void fill_players(void) {
    int locals[RAC3_ROOM_MAX] = {0};
    uint32_t own = 0;
    g_row_count = 0;
    openrac_mp_ui_table_begin(g_ui, "players");

    for (int slot = 0; slot < rac3_room_width() && slot < RAC3_ROOM_MAX; slot++) {
        const gaddr id = rac3_mp_wide_settings(GS_CLIENT, slot);
        const int client = id ? GREF(int16_t, id) : -1;
        if (client < 0 || client >= RAC3_ROOM_MAX) {
            continue;
        }
        const int local = locals[client]++;
        const rac3_room_player* p = rac3_room_player_at(slot);
        if (!p) {
            continue;
        }

        staging_row* row = &g_rows[g_row_count++];
        /* A join can put this player on a previously reserved row. Replace
         * the entire record so Cross cannot still release a reservation. */
        *row = (staging_row){.client = client,
                             .local = local,
                             .session = p->session,
                             .key = player_key(client, p->session, local),
                             .slot = slot,
                             .own = client == rac3_room_my_client()};
        if (row->own && !local) {
            own = row->key;
        }
        memcpy(row->name, G(rac3_mp_wide_settings(GS_NAME, slot)), sizeof row->name);
        row->name[sizeof row->name - 1] = 0;
        if (!row->name[0]) {
            snprintf(row->name, sizeof row->name, "%s", p->name);
        }
        display_name(row->name, sizeof row->name);
        char clan[RAC3_ROOM_CLAN];
        memcpy(clan, G(rac3_mp_wide_settings(GS_CLAN, slot)), sizeof clan);
        clan[sizeof clan - 1] = 0;
        row->ready = p->ready;
        row->skin = p->skin;
        row->team = p->team;
        char team[8] = "";
        if (rac3_room_team_play() && row->team >= 0 && row->team < 8) {
            snprintf(team, sizeof team, "%d", row->team + 1);
        } else {
            row->team = -1;
        }
        const char* name = skin_name(row->skin);
        openrac_mp_ui_table_row(g_ui, row->key, 1);
        openrac_mp_ui_table_cell(g_ui, "name", g_server_staging ? row->name : "");
        openrac_mp_ui_table_cell(g_ui, "clan", clan);
        openrac_mp_ui_table_cell(g_ui, "team", team);
        openrac_mp_ui_table_cell(g_ui, "skin", name ? name : "");
        openrac_mp_ui_table_cell(g_ui, "ready", row->ready ? "\x11" : "");
    }

    /* func_L39_006C20B0 appends the host's two kinds of reservation in this order. */
    if (rac3_room_is_host()) {
        for (int type = 1; type <= 2; type++) {
            const int count = GREF(int32_t, NET_BLOCK + (type == 1 ? 0x138u : 0x13Cu));
            const gaddr label = (gaddr)mp_func_L39_0059A970(type == 1 ? 0x1668 : 0x1667);
            for (int j = 0;
                 j < count && g_row_count < RAC3_ROOM_MAX && g_row_count < rac3_room_width();
                 j++) {
                staging_row* row = &g_rows[g_row_count++];
                *row = (staging_row){.slot = -1,
                                     .client = -1,
                                     .reservation = type,
                                     .key = (uint32_t)(type * RAC3_ROOM_MAX + j)};
                snprintf(
                    row->name, sizeof row->name, "%s", label ? (const char*)G(label) : "RESERVED"
                );
                openrac_mp_ui_table_row(g_ui, row->key, 1);
                openrac_mp_ui_table_cell(g_ui, "name", g_server_staging ? row->name : "");
            }
        }
    }

    const int mocks = add_mock_players();
    for (int n = 0; n < mocks; n++) {
        staging_row* row = &g_rows[g_row_count++];
        *row = (staging_row){.slot = -1, .team = n % 2, .ready = n % 3 == 0};
        snprintf(row->name, sizeof row->name, "PLAYER %d", n + 2);
    }
    openrac_mp_ui_table_end(g_ui);

    if (g_focus_own && own && openrac_mp_ui_select_row(g_ui, own)) {
        g_focus_own = 0;
        GREF(uint8_t, g_screen + 0x2B6u) = 0;
        staging_focus(STAGING_NAME_WIDGET);
        if (mp_net_log()) {
            rac3_mp_log(
                "[info] rac3: ui focus client=%d row=%d count=%d\n",
                rac3_room_my_client(),
                openrac_mp_ui_cursor(g_ui),
                g_row_count
            );
        }
    }
}

/* The staging room's status line, left empty: the game itself shows who is ready (its READY
 * column), when the host may start (START picked or greyed, func_L39_006C2C40) and the countdown on
 * START ("Starting...%d", 0x1876). Square is the game's own there (the rules, func_L39_006C1730),
 * so the room has no key of the port's to name. */
static void fill_status(void) {
    openrac_mp_ui_set_text(g_ui, "status", "");
}

/* ---- Binding ---- */

/* The native screen a game screen id carries: Find Game and the city or clan lobby, the staging
 * room (33) and the results screen (18). NULL for every other id: the game's own screen stays. */
static const char* bound_screen(int id) {
    /* Each screen id with a native screen over it. */
    switch (id) {
        case SCREEN_FIND:
        case SCREEN_CITY:
        case SCREEN_CLAN_LOBBY:
            return "game_list";
        case SCREEN_STAGING:
            return "staging";
        case SCREEN_RESULTS:
            return "scoreboard";
        default:
            return NULL;
    }
}

/* The rectangle of game widget `n` of `screen` in the picture, and the pitch of its rows. */
static void widget_area(gaddr screen, int n, float out[4]) {
    const gaddr w = widget(screen, n) + WIDGET_RECT;
    const float cx = GREF(float, w), cy = GREF(float, w + 4u);
    const float width = GREF(float, w + 8u), height = GREF(float, w + 12u);

    out[0] = (cx - width * 0.5f) * PICTURE_W;
    out[1] = (cy - height * 0.5f) * PICTURE_H;
    out[2] = width * PICTURE_W;
    out[3] = height * PICTURE_H;
}

/* func_L39_006BBD80 selects a Medius id from Players on screens 31/32.
 * In a direct game it is the session. A hub assigns a different id. */
static void select_card(gaddr screen, const struct openrac_chat_member* player, int staging) {
    g_details.screen = screen;
    g_details.session = player->session;
    g_details.owner = openrac_online.session;
    g_details.account = player->account;
    g_details.host = openrac_online.host;
    g_details.client = player->client;
    g_details.staging = staging;
}

/* Opens the native screen for game screen `id` (`screen` its object), or none. */
static void open_for(int id, gaddr screen) {
    memset(&g_details, 0, sizeof g_details);
    if (id == SCREEN_DETAILS && screen) {
        /* Every card is dressed, also one of an account no console here holds (a buddy, a game's
         * roster): its messages, buddies and clans have no service either. */
        g_details.screen = screen;
        const int32_t id_in_list = GREF(int32_t, screen + 0x2A8u);
        for (int i = 0; i < openrac_online.count; ++i) {
            const struct openrac_chat_member* player = openrac_online.members + i;
            if (player->game_id == id_in_list) {
                select_card(screen, player, 0);
                break;
            }
        }
    }
    /* func_L39_00686E40 can replace index zero instead of pushing the
     * new screen. Keep that parent only while its Find screen is current. */
    g_find_parent =
        id == SCREEN_FIND
                && (g_owner == SCREEN_HUB || g_owner == SCREEN_CITY || g_owner == SCREEN_CLAN_LOBBY)
            ? g_screen
            : 0;
    openrac_mp_ui_close(g_ui);
    g_owner = id;
    g_screen = screen;
    g_bound = -1;
    g_server_list = 0;
    g_font = -1;
    g_line = 20.0f;

    /* The disc hides the hub's eighth command (func_L39_006B15F8) and never shows it again.
     * OPENRAC_RAC3_MP_NEWS=1 shows it, to walk the page it opens (the menu walker's mp-news). */
    const char* news = openrac_env_string("OPENRAC_RAC3_MP_NEWS");

    if (id == SCREEN_HUB && screen && news != NULL && *news != 0 && *news != '0') {
        GREF(int32_t, widget(screen, 7) + WIDGET_MODE) = MODE_PICKED;
    }
    const char* name = bound_screen(id);

    /* A screen with no native screen keeps the game's own. */
    if (screen == 0 || name == NULL) {
        return;
    }

    /* The staging room and the scoreboard are the port's room's (mp_room.c): without one (offline,
     * a disc whose tables stay 8) the game's own stay, as the staging rows come from the room alone
     * (a native staging screen with no room would hide the game's rows and show none). A server's
     * own scoreboard reads the results the map left, room or not. */
    if ((id == SCREEN_STAGING || (id == SCREEN_RESULTS && !g_server_scores))
        && !rac3_room_active()) {
        return;
    }

    /* Extended chat adds badges, never a different ranking or scoreboard.
     * Only extra slots or an explicit server layout replace the game rows. */
    if (id == SCREEN_RESULTS) {
        rac3_room_capture_results();
        const int slots = rac3_mp_wide_slots();
        const int retail = !g_server_scores && slots <= GS_SLOTS;
        if (mp_net_log()) {
            rac3_mp_log(
                "[info] rac3: ui results client=%d slots=%d retail=%d server=%d\n",
                rac3_room_my_client(),
                slots,
                retail,
                g_server_scores
            );
        }
        if (retail) {
            return;
        }
    }

    float area[4];

    /* The results screen's eight rows: 230 + 21r pixels down, header 208 (L39_006A69C0's tables). */
    if (id == SCREEN_RESULTS) {
        g_line = RESULTS_PITCH;
        area[0] = RESULTS_X, area[2] = RESULTS_W;
        area[1] = RESULTS_TOP - g_line * 1.5f;
        area[3] = g_line * (GS_SLOTS + 1);
    } else if (id == SCREEN_STAGING) {
        /* The eight name rows of the staging room, 0.648 + (n - 3) * 0.412 / 9 of the picture's
         * height, from the left of the names to the ready ticks (L39_006C1730). The room's rows
         * keep the game's pitch, a player a row: its eight lines down to the panel's foot hold six
         * rows, the room's count and the status line, and a longer room scrolls, its scroll bar
         * right of the ready ticks. */
        g_line = 0.412f / 9.0f * PICTURE_H;
        g_font = GREF(int32_t, widget(screen, STAGING_NAME_WIDGET) + WIDGET_FONT) == 1;
        area[0] = 50.0f, area[2] = STAGING_W;
        area[1] = (0.648f - 3.0f * 0.412f / 9.0f) * PICTURE_H - g_line * 0.5f;
        area[3] = g_line * (float)STAGING_LINES;
    } else {
        const gaddr list = widget(screen, LIST_WIDGET);
        int32_t shown = GREF(int32_t, list + LIST_ROWS_SHOWN);

        widget_area(screen, LIST_WIDGET, area);
        g_line = shown > 0 ? area[3] / (float)shown : 20.0f;
    }

    /* Only replace a panel if the complete description fits its widget. */
    if (openrac_mp_ui_open(g_ui, name, area[0], area[1], area[2], area[3], OPENRAC_MP_UI_OVERLAY)) {
        openrac_mp_ui_skin s = skin();
        const int custom = openrac_mp_ui_overrides(g_ui, name);
        if (custom && !openrac_mp_ui_fits(g_ui, &s)) {
            if (mp_net_log()) {
                rac3_mp_log(
                    "[info] rac3: ui drop=layout client=%d screen=%d\n", rac3_room_my_client(), id
                );
            }
            if (id == SCREEN_STAGING) {
                g_server_staging = 0;
            }
            if (id == SCREEN_RESULTS) {
                g_server_scores = 0;
                if (rac3_mp_wide_slots() <= GS_SLOTS) {
                    openrac_mp_ui_close(g_ui);
                    return;
                }
            }
            if (!openrac_mp_ui_open(
                    g_ui, name, area[0], area[1], area[2], area[3], OPENRAC_MP_UI_BASE_OVERLAY
                )) {
                return;
            }
        } else if (custom && id != SCREEN_STAGING && id != SCREEN_RESULTS) {
            g_server_list = 1;
        }
        g_bound = id;
        if (id == SCREEN_RESULTS) {
            score_headings();
        }
        g_focus_own = id == SCREEN_STAGING;
        openrac_mp_ui_set_wrap(g_ui, id != SCREEN_STAGING);
    }
}

/* Whether the native screen has the cursor: its game widget (the list, a staging name) is the
 * game screen's focus. */
static int native_focused(void) {
    if (g_bound < 0 || g_screen == 0) {
        return 0;
    }

    const int32_t focus = GREF(int32_t, g_screen + SCREEN_FOCUS);

    /* The results screen's rows take no cursor in the game: the native table always has it. */
    if (g_bound == SCREEN_RESULTS) {
        return 1;
    }

    /* Staging: the name cells; the lists: the list widget. */
    if (g_bound == SCREEN_STAGING) {
        return focus == STAGING_NAME_WIDGET;
    }

    return focus == LIST_WIDGET;
}

/* The game widgets the native screen draws in place of, at most HIDDEN_MAX: their pointers and
 * their modes while hidden. */
#define HIDDEN_MAX (STAGING_LAST_WIDGET - STAGING_NAME_WIDGET + 1)

/* Sets widget `n`'s text (a game address) with the widget's own setter (vtable +0x24). */
static void set_widget_text(int n, gaddr text) {
    const gaddr w = widget(g_screen, n);
    const gaddr setter = GREF(gaddr, GREF(gaddr, w + WIDGET_TABLE) + WIDGET_SET_TEXT);

    GFN(void (*)(int, int), setter)((int)w, (int)text);
}

/* Sets widget `n`'s colour with the widget's own setter (vtable +0x50). */
static void set_widget_colour(int n, uint32_t colour) {
    const gaddr w = widget(g_screen, n);
    const gaddr setter = GREF(gaddr, GREF(gaddr, w + WIDGET_TABLE) + WIDGET_SET_COLOUR);

    GFN(void (*)(int, int), setter)((int)w, (int)colour);
}

/* The skill icons of `row` on line `line`, placed as the game places them (func_L39_006C20B0): the
 * icon count comes from func_L39_006DF598 (L39_006DC228.c) of the slot's two skill floats. */
static void dress_skill(int line, const staging_row* row) {
    if (row->slot < 0) {
        return;
    }

    const int icons = mp_func_L39_006DF598(
        GREF(float, rac3_mp_wide_settings(GS_SKILL_A, row->slot)),
        GREF(float, rac3_mp_wide_settings(GS_SKILL_B, row->slot))
    );
    const float step =
        GREF(float, STAGING_COLUMNS + 4u * 2u) - GREF(float, STAGING_COLUMNS + 4u * 1u);
    const float shift = (icons & 1) != 0 ? step * 0.5f : 0.0f;
    const float y = ((float)line + 1.0f - 4.0f) * 0.412f / 9.0f + 0.648f;

    /* As many icons as the skill has, half a step right when their number is odd. */
    for (int n = 0; n < STAGING_SKILL_ICONS && n < icons; n++) {
        const gaddr w = widget(g_screen, STAGING_SKILL_WIDGET + n * GS_SLOTS + line);
        const gaddr setter = GREF(gaddr, GREF(gaddr, w + WIDGET_TABLE) + WIDGET_SET_PLACE);

        GFN(void (*)(int, float, float),
            setter)((int)w, GREF(float, STAGING_COLUMNS + 4u * (gaddr)(n + 1)) + shift, y);
        GREF(int32_t, w + WIDGET_MODE) = MODE_SHOWN;
    }
}

/* Fills the game's own row widgets with the room's players the table shows, from its first row.
 * Every row widget is hidden when this runs; the ones a player needs are shown. */
static void dress_rows(void) {
    openrac_mp_ui_skin s = skin();
    const int shown = openrac_mp_ui_prepare(g_ui, &s);
    const int first = openrac_mp_ui_first_row(g_ui);

    /* The table's page: a line a player, up to the count and the status line. */
    for (int line = 0; line < shown && line < GS_SLOTS && first + line < g_row_count; line++) {
        const staging_row* row = &g_rows[first + line];

        GFRAME(name, TEXT_BYTES);
        put_text(name, row->name, strlen(row->name));
        set_widget_text(STAGING_NAME_WIDGET + line, name);
        set_widget_colour(STAGING_NAME_WIDGET + line, row->own ? COLOUR_OWN : COLOUR_NORMAL);
        GREF(int32_t, widget(g_screen, STAGING_NAME_WIDGET + line) + WIDGET_MODE) = MODE_PICKED;

        if (row->reservation) {
            continue;
        }
        dress_skill(line, row);

        set_widget_colour(STAGING_MARK_WIDGET + line, COLOUR_NORMAL);
        GREF(int32_t, widget(g_screen, STAGING_MARK_WIDGET + line) + WIDGET_MODE) = MODE_SHOWN;

        /* A team's colour only in a team mode. */
        if (row->team >= 0) {
            set_widget_colour(
                STAGING_TEAM_WIDGET + line, (uint32_t)mp_func_L39_0066C788(row->team)
            );
            GREF(int32_t, widget(g_screen, STAGING_TEAM_WIDGET + line) + WIDGET_MODE) = MODE_SHOWN;
        }

        const gaddr label = skin_label(row->skin);
        if (label) {
            set_widget_text(STAGING_SKIN_WIDGET + line, label);
            GREF(int32_t, widget(g_screen, STAGING_SKIN_WIDGET + line) + WIDGET_MODE) = MODE_SHOWN;
        }
        GREF(int32_t, widget(g_screen, STAGING_READY_WIDGET + line) + WIDGET_MODE) =
            row->ready ? MODE_SHOWN : MODE_HIDDEN;
    }
}

/* func_L39_006A7178 fills the sorted indices on the game's Game Over
 * object. func_L39_006A83B8 skips slots with an empty name. Wider tables
 * keep the original slot through mpui_rank and the current scroll offset. */
static int score_slot(gaddr screen, int row, int retail) {
    if (!retail) {
        return (unsigned)row < (unsigned)g_score_count ? g_score_slots[row] : -1;
    }
    if ((unsigned)row >= GS_SLOTS) {
        return -1;
    }
    const int slot = GREF(int32_t, screen + 0x450u + (gaddr)row * 4u);
    return (unsigned)slot < GS_SLOTS && GREF(uint8_t, screen + 0x2A8u + (gaddr)slot * 16u) ? slot
                                                                                           : -1;
}

static int retail_results(void) {
    return g_owner == SCREEN_RESULTS && g_screen && g_bound < 0 && openrac_online.extended
           && rac3_room_active();
}

/* func_L39_006C20B0 lights the first seat's radio bright gold during
 * speech and half gold at rest. The separate inner team mark is untouched. */
static uint32_t radio_colour(const struct openrac_chat_member* p) {
    return p->speaking ? 0x706EC8FFu : p->voice == 2 ? 0x386EC8FFu : COLOUR_DISABLED;
}

static void row_icon(int n, uint32_t colour) {
    set_widget_colour(n, colour);
    GREF(int32_t, widget(g_screen, n) + WIDGET_MODE) = MODE_SHOWN;
}

/* Both passes consume exactly the same page. The rows' own sprites carry the badges: the speaker
 * and the card mark. No text of the port's goes beside a row: the gutter is outside the game's
 * panels, and card labels never go into names, which also serve as the game's lookup keys. */
static void dress_badges(void) {
    if (!openrac_online.extended || openrac_mp_ui_modal(g_ui)) {
        return;
    }
    const int staging = g_bound == SCREEN_STAGING;
    const int retail = retail_results();
    openrac_mp_ui_skin s = skin();
    const int shown = retail ? GS_SLOTS : openrac_mp_ui_prepare(g_ui, &s);
    const int first = retail ? 0 : openrac_mp_ui_first_row(g_ui);
    for (int line = 0; line < shown && line < GS_SLOTS; ++line) {
        const int row = first + line;
        const struct openrac_chat_member* p;
        int local;
        if (staging) {
            if (row >= g_row_count || g_rows[row].reservation) {
                continue;
            }
            p = mp_card_player(g_rows[row].session);
            if (!p || p->client != g_rows[row].client) {
                continue;
            }
            local = g_rows[row].local;
        } else {
            const int slot = score_slot(g_screen, row, retail);
            if (slot < 0) {
                continue;
            }
            p = mp_score_player(slot);
            local = openrac_online.results[slot].local;
        }
        const int radio = !local && p && (p->speaking || openrac_online.voice.revision);
        const uint32_t mark = p && p->card.visibility == 1 ? COLOUR_DISABLED : COLOUR_NORMAL;
        if (staging) {
            if (radio) {
                row_icon(STAGING_VOICE_WIDGET + line, radio_colour(p));
            }
            row_icon(STAGING_MARK_WIDGET + line, mark);
        } else {
            /* The outer disc is 5+n. 13+n is the team's inner disc. */
            row_icon(RESULTS_FIRST_WIDGET + line, radio ? radio_colour(p) : mark);
        }
    }
}

/* Hides the game widgets the native screen draws in place of, for the length of the screens' draw
 * only (mode 0 hides a widget's elements as its draw runs, L39_00682308). Their modes come back
 * before the next update: the game's focus skips a hidden widget, and the cursor must still reach
 * the list. Returns how many were hidden; `saved` gets their modes. */
static int hide_replaced(gaddr widgets[HIDDEN_MAX], int32_t saved[HIDDEN_MAX]) {
    int count = 0;

    /* Results: the rows' cells and colour bars; staging: every cell of the eight rows; the lists:
     * the list widget. */
    if (g_bound == SCREEN_RESULTS) {
        /* The replacement includes the flags, colour bars, headers and body. */
        for (int n = RESULTS_FIRST_WIDGET; n <= RESULTS_LAST_WIDGET; n++) {
            widgets[count++] = widget(g_screen, n);
        }
    } else if (g_bound == SCREEN_STAGING) {
        /* Name, skill, voice, team, skin and ready widgets of each row. */
        for (int n = STAGING_NAME_WIDGET; n <= STAGING_LAST_WIDGET; n++) {
            widgets[count++] = widget(g_screen, n);
        }
    } else {
        const gaddr list = widget(g_screen, LIST_WIDGET);

        /* An empty list keeps the game's own line saying so. */
        if (game_count(g_screen) > 0 || g_server_list) {
            widgets[count++] = list;
        }
    }

    /* Each widget hidden, its mode kept for after the draw. */
    for (int n = 0; n < count; n++) {
        saved[n] = GREF(int32_t, widgets[n] + WIDGET_MODE);
        GREF(int32_t, widgets[n] + WIDGET_MODE) = 0;
    }

    /* The room's players go into the game's own rows, unless the server draws its own. */
    if (g_bound == SCREEN_STAGING && !g_server_staging) {
        dress_rows();
    }

    if (g_bound == SCREEN_STAGING || g_bound == SCREEN_RESULTS) {
        dress_badges();
    }
    return count;
}

/* Returns the native event of a game event code, OPENRAC_MP_UI_NONE for one the native screens do
 * not read (the game's codes are func_L39_00686138's, 1 Up to 16). */
static int native_event(int game) {
    /* Game event codes (L39_00686138) to native ones. */
    switch (game) {
        case GAME_UP:
            return OPENRAC_MP_UI_UP;
        case GAME_DOWN:
            return OPENRAC_MP_UI_DOWN;
        case GAME_LEFT:
            return OPENRAC_MP_UI_LEFT;
        case GAME_RIGHT:
            return OPENRAC_MP_UI_RIGHT;
        case GAME_TRIANGLE:
            return OPENRAC_MP_UI_TRIANGLE;
        case GAME_CIRCLE:
            return OPENRAC_MP_UI_CIRCLE;
        case GAME_CROSS:
            return OPENRAC_MP_UI_CROSS;
        case GAME_SQUARE:
            return OPENRAC_MP_UI_SQUARE;
        case GAME_SELECT:
            return OPENRAC_MP_UI_SELECT;
        case GAME_START:
            return OPENRAC_MP_UI_START;
        case GAME_L1:
            return OPENRAC_MP_UI_L1;
        case GAME_R1:
            return OPENRAC_MP_UI_R1;
        default:
            return OPENRAC_MP_UI_NONE;
    }
}

/* A box owns the selected identity. Recheck the live slot before applying any
 * action because a network update can run while the box is on screen. */
static staging_row g_target;

static int live_target(const staging_row* row) {
    const int slot = row->slot;
    if (g_bound != SCREEN_STAGING || rac3_room_phase() != RAC3_ROOM_STAGING
        || GREF(gaddr, GAME_SETTINGS) == 0 || slot < 0 || slot >= rac3_room_width()
        || GREF(int32_t, g_screen + 0x2B8u) != 0
        || GREF(int16_t, rac3_mp_wide_settings(GS_STATE, 0)) >= 7) {
        return 0;
    }
    const rac3_room_player* p = rac3_room_player_at(slot);
    const int state = GREF(int16_t, rac3_mp_wide_settings(GS_STATE, slot));
    if (!p || p->session != row->session || (state != 0 && state != 6)
        || rac3_mp_net_client_of(row->session) != row->client
        || rac3_room_slot_client(slot) != row->client
        || GREF(int16_t, rac3_mp_wide_settings(GS_CLIENT, slot)) != row->client) {
        return 0;
    }
    int local = 0;
    for (int i = 0; i < slot; i++) {
        local += GREF(int16_t, rac3_mp_wide_settings(GS_CLIENT, i)) == row->client;
    }
    return local == row->local;
}

/* The teams the player may pick from, 0 when the team is fixed: func_L39_006C38E0 lets the picker
 * (screen 0x22) change it in team play unless the clan game locks it. */
static int team_choices(void) {
    if (!rac3_room_team_play() || !GREF(uint8_t, g_screen + 0x2E5u)
        || GREF(int32_t, g_screen + 0x2CCu) == 2) {
        return 0;
    }
    return GREF(int32_t, GREF(gaddr, GAME_SETTINGS) + 0x180u) == 2 ? 8 : 2;
}

/* The unlock flags of a local player's profile (+0x50 of its 0x1F0-byte record): 64 unlocks skin 18,
 * 128 skin 21, as func_L39_006C38E0 reads them for the picker. */
static int profile_flags(int local) {
    const int profile = GREF(int32_t, LOCAL_PROFILES + (gaddr)local * 4u);
    return profile >= 0 && profile < 8
               ? GREF(uint8_t, RAC3_MADDR(0x001FC6B0u) + (gaddr)profile * 0x1F0u + 0x50u)
               : 0;
}

static int selectable_skin(int id, int local) {
    const int flags = profile_flags(local);
    return id >= 0 && id < SKIN_COUNT && (id != 18 || (flags & 64)) && (id != 21 || (flags & 128));
}

/* Cross on your own row asks for the game's picker (edit_player), as the staging room does. */
static int ask_edit(void) {
    if (g_target.client != rac3_room_my_client() || g_target.local > 1) {
        return 0;
    }
    queue_box(BOX_PLAYER_EDIT, 0, NULL);
    return 1;
}

/* The player's own team and skin: the game's picker (menus[34], func_L39_006CB4D8: TEAM over the
 * eight team colours, SKIN over the 22 skin names), opened as the staging room opens it on Cross on
 * your own row (func_L39_006C1730, func_L39_006C38E0): func_L39_006878F0 with the picker's place
 * (the staging column D_L39_00249584, 0.6708889), the team and skin it edits in place, the pad (0,
 * the first), the teams on offer (8 in team Deathmatch, else 2), whether the team can change, and
 * the profile's unlocks of skins 21 and 18; it returns when the player backs out. The game then sends
 * the pair as its slot update (func_L39_006D4ED8); the port's room takes the same edits. */
static void edit_player(gaddr mgr) {
    const int choices = team_choices();
    const int teams =
        choices ? choices : (GREF(int32_t, GREF(gaddr, GAME_SETTINGS) + 0x180u) == 2 ? 8 : 2);
    const int local = g_target.local, flags = profile_flags(local);
    const gaddr team = g_box_text, skin = g_box_text + 4u;

    GREF(int32_t, team) = g_target.team >= 0 && g_target.team < teams ? g_target.team : 0;
    GREF(int32_t, skin) = selectable_skin(g_target.skin, local) ? g_target.skin : 0;
    GREF(uint8_t, g_screen + 0x2C8u + (gaddr)local) = 0;
    mp_func_L39_006878F0(
        (int)mgr,
        GREF(float, PICKER_X),
        0.6708889f,
        (int)team,
        (int)skin,
        0,
        teams,
        choices != 0,
        (flags >> 7) & 1,
        (flags >> 6) & 1
    );

    /* The slot may have changed hands while the picker was up. */
    if (!live_target(&g_target) || !g_target.own || g_target.client != rac3_room_my_client()) {
        return;
    }
    const int new_team = GREF(int32_t, team), new_skin = GREF(int32_t, skin);
    if (choices && new_team != g_target.team && new_team >= 0 && new_team < choices) {
        rac3_room_team_local(local, new_team);
    }
    if (new_skin != g_target.skin && selectable_skin(new_skin, local)) {
        rac3_room_skin_local(local, new_skin);
    }
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: ui edit client=%d slot=%d local=%d team=%d skin=%d\n",
            g_target.client,
            g_target.slot,
            local,
            choices ? new_team : g_target.team,
            new_skin
        );
    }
}

/* func_L39_006C1730 (Cross on another player's row, for the host) offers the game's player menu,
 * REQUEST TEAM CHANGE or KICK PLAYER (menus[41], func_L39_006878A0), in team games, and goes
 * straight to the kick's Yes/No otherwise. Both are the game's own boxes, queued (show_boxes). */
static int manage_player(void) {
    if (!rac3_room_is_host() || g_target.client == rac3_room_my_client()) {
        return 0;
    }
    queue_box(rac3_room_team_play() ? BOX_PLAYER_MENU : BOX_KICK, 0, NULL);
    return 1;
}

/* The host's answer still applies to the same player, and the host is still the host. */
static int host_target(void) {
    return rac3_room_is_host() && g_target.client != rac3_room_my_client()
           && live_target(&g_target);
}

static void log_host_action(const char* action) {
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: ui host=%s client=%d slot=%d local=%d\n",
            action,
            g_target.client,
            g_target.slot,
            g_target.local
        );
    }
}

/* func_L39_006C1730's kick: "Kick %s out of game." (0x15FF) over "Are you sure?" (0x1031) with Yes
 * and No. Only servers predating KICK use the local state 5 transition. */
static void ask_kick(gaddr mgr) {
    const gaddr format = (gaddr)mp_func_L39_0059A970(0x15FF);
    const char* from = format ? (const char*)G(format) : "Kick %s out of game.";
    char* out = (char*)G(g_box_text);
    size_t n = 0;

    /* The game's text as it is (its language's own letters), its one %s the player's name. */
    while (*from != 0 && n + 1 < BOX_TEXT_BYTES) {
        if (from[0] == '%' && from[1] == 's') {
            for (const char* c = g_target.name; *c != 0 && n + 1 < BOX_TEXT_BYTES; c++) {
                out[n++] = (unsigned char)*c < 0x20 ? ' ' : *c;
            }
            from += 2;
            continue;
        }
        out[n++] = *from++;
    }
    out[n] = 0;

    const gaddr sure = (gaddr)mp_func_L39_0059A970(0x1031);
    if (message_box(mgr, g_box_text, sure, BOX_YES | BOX_NO, 0) == BOX_YES && host_target()) {
        /* LEFT retires both local seats after the region accepts the kick. */
        const int sent = mp_filters_kick(g_target.session);
        if (!sent) {
            mp_func_L39_00688340(SOUND_DENIED, 0, 0);
            return;
        }
        if (sent < 0) {
            GREF(int16_t, rac3_mp_wide_settings(GS_STATE, g_target.slot)) = 5;
        }
        log_host_action("kick");
    }
}

/* func_L39_006C1730's team change: the request to the targeted player (func_L39_006C4360, which
 * takes the compacted row; it may have changed since the menu opened), then "Request sent."
 * (0x1720) with OK. */
static void request_team_change(gaddr mgr) {
    int row = 0;
    while (row < rac3_room_width() && rac3_room_row_slot(row) != g_target.slot) {
        row++;
    }
    if (row >= rac3_room_width()) {
        return;
    }
    mp_func_L39_006C4360((int)g_screen, row);
    log_host_action("request");
    message_box(mgr, (gaddr)mp_func_L39_0059A970(0x1720), 0, BOX_OK, 0);
}

/* The host's player menu: 0 REQUEST TEAM CHANGE, 1 KICK PLAYER, else back (func_L39_006C1730). */
static void player_menu(gaddr mgr) {
    const int choice = mp_func_L39_006878A0(
        (int)mgr, mp_func_L39_0059A970(0x16CB), mp_func_L39_0059A970(0x15FE), 0
    );
    if (choice == 0 && host_target() && rac3_room_team_play()) {
        request_team_change(mgr);
    } else if (choice == 1 && host_target()) {
        ask_kick(mgr);
    }
}

static int ask_card(void) {
    const struct openrac_chat_member* player = mp_card_player(g_target.session);
    if (!player || player->client != g_target.client || !live_target(&g_target)) {
        return 0;
    }
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: ui card session=%d client=%d slot=%d local=%d\n",
            g_target.session,
            g_target.client,
            g_target.slot,
            g_target.local
        );
    }
    queue_box(BOX_CARD, 0, NULL);
    return 1;
}

static int select_player(uint32_t key) {
    for (int i = 0; i < g_row_count; i++) {
        if (g_rows[i].key == key) {
            g_target = g_rows[i];
            if (g_target.reservation && rac3_room_is_host() && !GREF(int32_t, g_screen + 0x2B8u)
                && rac3_room_phase() == RAC3_ROOM_STAGING) {
                const gaddr counter = NET_BLOCK + (g_target.reservation == 1 ? 0x138u : 0x13Cu);
                const int ordinal = (int)key - g_target.reservation * RAC3_ROOM_MAX;
                if (ordinal < 0 || ordinal >= GREF(int32_t, counter)) {
                    return 0;
                }
                GREF(int32_t, counter)--;
                if (mp_net_log()) {
                    rac3_mp_log(
                        "[info] rac3: ui release client=%d type=%d remaining=%d\n",
                        rac3_room_my_client(),
                        g_target.reservation,
                        GREF(int32_t, counter)
                    );
                }
                return 1;
            }
            if (!live_target(&g_target)) {
                return 0;
            }
            if (g_target.own) {
                return ask_edit();
            }
            return rac3_room_is_host() ? manage_player() : ask_card();
        }
    }
    return 0;
}

static int room_action(const openrac_mp_ui_outcome* out) {
    if (g_bound != SCREEN_STAGING || out->action != OPENRAC_MP_UI_ACTION_GAME) {
        return 0;
    }
    const int modal = openrac_mp_ui_modal(g_ui);
    if (!modal && !strcmp(out->target, "select") && select_player(out->row_key)) {
        mp_func_L39_00688340(SOUND_SELECT, 0, 0);
    } else {
        if (mp_net_log()) {
            rac3_mp_log(
                "[info] rac3: ui drop=selection key=%u client=%d slot=%d\n",
                out->row_key,
                g_target.client,
                g_target.slot
            );
        }
        mp_func_L39_00688340(SOUND_DENIED, 0, 0);
        openrac_mp_ui_dismiss(g_ui);
    }
    return 1;
}

/* func_L39_006862D0 dispatches to the popup whenever +0x274 is nonnegative, even though
 * staging still gets an update with event zero. Never use the previous draw's visibility here. */
static int interactive(gaddr mgr) {
    if (mgr == 0 || mgr > GUEST_RAM_SIZE - MGR_POPUP - 4u || GREF(int32_t, mgr + MGR_POPUP) >= 0) {
        return 0;
    }

    gaddr screen = 0;
    const int id = rac3_mp_ui_screen(&screen);
    return id >= 0 && id == g_owner && screen == g_screen && mgr == GREF(gaddr, SCREEN_MANAGER);
}

static int staging_input(gaddr mgr) {
    return g_bound == SCREEN_STAGING && openrac_game_loaded_overlay() == 39 && interactive(mgr)
           && !openrac_mp_ui_modal(g_ui) && rac3_room_phase() == RAC3_ROOM_STAGING;
}

/* The scripted walks need to distinguish pictures with identical text (including
 * a popup over staging). Use the frame clock of menu_log.c rather than comparing
 * wall times in the network log. The negative position is reserved for metadata. */
void rac3_menu_log_text(float x, float y, gaddr text, int length);

/* Only the real top screen may take an event. In particular a message or
 * list opened by Player Details remains entirely under func_L39_006862D0. */
static int details_active(gaddr mgr) {
    if (!g_details.screen || mgr != GREF(gaddr, SCREEN_MANAGER) || !mgr
        || openrac_mp_ui_modal(g_ui)) {
        return 0;
    }
    if (!g_details.staging) {
        return g_owner == SCREEN_DETAILS && g_screen == g_details.screen && interactive(mgr);
    }
    const int top = GREF(int32_t, mgr + MGR_POPUP);
    return g_room_box && (unsigned)top < (MGR_IDS - MGR_SCREENS) / 4u
           && GREF(int32_t, mgr + MGR_IDS + 4u * (gaddr)top) == SCREEN_DETAILS
           && GREF(gaddr, mgr + MGR_SCREENS + 4u * (gaddr)top) == g_details.screen;
}

static const struct openrac_chat_member* detail_player(void) {
    const struct openrac_chat_member* p = mp_card_player(g_details.session);
    if (!p || !g_details.screen || g_details.owner != openrac_online.session
        || g_details.host != openrac_online.host || g_details.account != p->account
        || g_details.client != p->client || p->game_id != GREF(int32_t, g_details.screen + 0x2A8u)
        || (g_details.staging && (!live_target(&g_target) || g_target.session != p->session))) {
        return NULL;
    }
    return p;
}

/* func_L39_006B5498 writes the name into the value column of widget 1.
 * The other four rows are single-column commands (func_L39_006B3308).
 * Their setters copy the text before the guest frame is released. */
static void detail_label(int n, const char* text) {
    GFRAME(label, 80);
    mp_text_game(G(label), 80, text);
    const gaddr w = widget(g_details.screen, n);
    const gaddr table = GREF(gaddr, w + WIDGET_TABLE);
    const gaddr setter = GREF(gaddr, table + (n == 1 ? 0xB8u : WIDGET_SET_TEXT));
    GFN(void (*)(int, int), setter)((int)w, (int)label);
}

/* The port's mute is the card's IGNORE PLAYER: in the game an ignored player's lobby text is not
 * shown and the staging room mutes their headset (func_L39_006C1730 mutes ignored accounts), so
 * ignoring silences their chat and their voice, and UNIGNORE PLAYER brings both back. */
static int detail_voice(const struct openrac_chat_member* p) {
    return openrac_online.voice_mute && p->voice == 2;
}

static int detail_ignored(const struct openrac_chat_member* p) {
    return p->muted || (detail_voice(p) && openrac_online.voice_mute(p, 0));
}

static int detail_can_ignore(const struct openrac_chat_member* p) {
    return p && p->session != openrac_online.session && (openrac_online.mute || detail_voice(p));
}

static void toggle_ignore(const struct openrac_chat_member* p) {
    const int on = !detail_ignored(p);
    if (openrac_online.mute && (p->muted != 0) != on) {
        openrac_online.mute(p->session);
    }
    if (detail_voice(p) && (openrac_online.voice_mute(p, 0) != 0) != on) {
        openrac_online.voice_mute(p, 1);
    }
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: ui %s session=%d client=%d slot=%d\n",
            on ? "ignore" : "unignore",
            g_details.session,
            g_details.client,
            g_details.staging ? g_target.slot : -1
        );
    }
}

/* One row of actions (widgets first to last) as the game's disabled row: the alternative the game
 * shows, else the first, greyed; the others hidden. */
static void disabled_row(gaddr screen, int first, int last) {
    int shown = first;
    for (int n = first; n <= last; ++n) {
        if (GREF(int32_t, widget(screen, n) + WIDGET_MODE) != MODE_HIDDEN) {
            shown = n;
            break;
        }
    }
    for (int n = first; n <= last; ++n) {
        GREF(int32_t, widget(screen, n) + WIDGET_MODE) = n == shown ? MODE_DISABLED : MODE_HIDDEN;
    }
}

static int selectable(gaddr screen, int n) {
    const int32_t mode = GREF(int32_t, widget(screen, n) + WIDGET_MODE);
    return mode == MODE_PICKED || mode == MODE_FOCUSED;
}

/* After the game's own refresh (func_L39_006B5498) each frame: the card keeps the game's rows and
 * texts. JOIN PLAYER is the game's, except in the staging room, where the player is already in the
 * game (as GAME INFO opens the card, func_L39_006A3AB0: no following). Private messages have no
 * service here, so SEND MESSAGE is the game's disabled row; ADD BUDDY and INVITE TO CLAN are too
 * unless the launcher's social session answers (social_available) away from the staging room.
 * IGNORE PLAYER and UNIGNORE PLAYER are the port's mute of a connected player (toggle_ignore). */
static int social_available(void);

static void dress_details(void) {
    const struct openrac_chat_member* player = detail_player();
    const gaddr screen = g_details.screen;
    if (player) {
        detail_label(DETAILS_NAME, g_details.staging ? g_target.name : player->name);
    }
    if (g_details.staging) {
        GREF(int32_t, widget(screen, DETAILS_JOIN) + WIDGET_MODE) = MODE_DISABLED;
    }
    GREF(int32_t, widget(screen, DETAILS_MESSAGE) + WIDGET_MODE) = MODE_DISABLED;
    /* Over the staging room the card does not follow the game's other commands either. */
    if (g_details.staging || !social_available()) {
        disabled_row(screen, DETAILS_BUDDY, DETAILS_BUDDY + 1);
        disabled_row(screen, DETAILS_CLAN, DETAILS_LAST_ACTION);
    }
    const int focus = GREF(int32_t, screen + SCREEN_FOCUS);
    if (detail_can_ignore(player)) {
        const int shown = detail_ignored(player) ? DETAILS_UNIGNORE : DETAILS_IGNORE;
        const int other = shown == DETAILS_IGNORE ? DETAILS_UNIGNORE : DETAILS_IGNORE;
        GREF(int32_t, widget(screen, other) + WIDGET_MODE) = MODE_HIDDEN;
        GREF(int32_t, widget(screen, shown) + WIDGET_MODE) =
            focus == shown || focus == other ? MODE_FOCUSED : MODE_PICKED;
        if (focus == other) {
            mp_func_L39_0068B2F8((int)screen, shown, 0);
        }
    } else {
        disabled_row(screen, DETAILS_IGNORE, DETAILS_UNIGNORE);
    }
    if (focus >= DETAILS_JOIN && focus <= DETAILS_LAST_ACTION && !selectable(screen, focus)) {
        for (int n = DETAILS_JOIN; n <= DETAILS_LAST_ACTION; ++n) {
            if (selectable(screen, n)) {
                mp_func_L39_0068B2F8((int)screen, n, 0);
                break;
            }
        }
    }
}

static int screen_log_on(void);

static void trace_menu(gaddr mgr, int map) {
    if (!screen_log_on() || !openrac_env_string("OPENRAC_RAC3_MENU_LOG")) {
        return;
    }
    GFRAME(marker, 192);
    char* text = (char*)G(marker);
    if (map) {
        snprintf(text, 192, "@mp map=%d", map);
    } else {
        const int popup = GREF(int32_t, mgr + MGR_POPUP);
        const int valid = popup >= 0 && popup < (int)((MGR_IDS - MGR_SCREENS) / 4u);
        const int id = valid ? GREF(int32_t, mgr + MGR_IDS + 4u * (gaddr)popup) : -1;
        const gaddr active = valid ? GREF(gaddr, mgr + MGR_SCREENS + 4u * (gaddr)popup) : g_screen;
        const int focus = active && active < GUEST_RAM_SIZE - SCREEN_FOCUS - 4u
                              ? GREF(int32_t, active + SCREEN_FOCUS)
                              : -1;
        int locals = 0;
        if (g_owner == 0x17 && g_screen) {
            for (int i = 0; i < 4; i++) {
                locals += GREF(uint8_t, g_screen + 0x2D8u + (gaddr)i) != 0;
            }
        }
        const int staging = g_bound == SCREEN_STAGING;
        snprintf(
            text,
            192,
            "@mp screen=%d popup=%d focus=%d modal=%d locals=%d row=%d players=%d ready=%d "
            "phase=%d",
            g_owner,
            id,
            focus,
            openrac_mp_ui_modal(g_ui),
            locals,
            openrac_mp_ui_cursor(g_ui),
            staging ? rac3_room_count() : 0,
            staging ? rac3_room_ready_count() : 0,
            rac3_room_phase()
        );
    }
    rac3_menu_log_text(-1, -1, marker, -1);
}

/* READY by the room (rac3_room_toggle_ready): a Circle press on the staging screen is the room's on
 * every console and is left out of the pad word until the button is released, so the game's own
 * READY, which reads the pad's pressed bits each game tick, never sees it (a console too slow to
 * draw would run several ticks in the window frame of one press, and toggle each time). (libpad's
 * word is active low; Circle is bit 0x2000.) */
uint16_t rac3_mp_ui_pad_filter(uint16_t word) {
    static int down, taken;
    if (rac3_exec_program() != RAC3_EXEC_MULTIPLAYER) {
        down = taken = 0;
        return word;
    }
    if (screen_log_on()) {
        const int map = openrac_game_loaded_overlay();
        if (map >= 40 && map <= 55) {
            trace_menu(0, map);
        }
    }
    const int circle = (word & PAD_WORD_CIRCLE) == 0;

    /* A released Circle ends the press, so the next one is read anew. */
    if (!circle) {
        down = taken = 0;
    } else if (!down) {
        down = 1;
        taken = staging_input(GREF(gaddr, SCREEN_MANAGER)) && rac3_room_toggle_ready();
    }

    return taken ? (uint16_t)(word | PAD_WORD_CIRCLE) : word;
}

/* At either table edge, follow func_L39_006C2C40's enabled Invite, START and Details.
 * Returning from above lands on the first row and returning from below on the last. */
static int staging_move(int event) {
    if (g_bound != SCREEN_STAGING || (event != GAME_UP && event != GAME_DOWN)) {
        return event;
    }
    static const int order[] = {3, STAGING_START_WIDGET, 5, STAGING_NAME_WIDGET};
    const int focus = GREF(int32_t, g_screen + SCREEN_FOCUS);
    const int down = event == GAME_DOWN;
    int at = 0;
    while (at < 3 && order[at] != focus) {
        at++;
    }
    for (int i = 0; i < 4; i++) {
        at = (at + (down ? 1 : 3)) % 4;
        const int index = order[at];
        if (index == STAGING_NAME_WIDGET) {
            openrac_mp_ui_enter(g_ui, down);
        } else if (GREF(int32_t, widget(g_screen, index) + WIDGET_MODE) < MODE_PICKED) {
            continue;
        }
        staging_focus(index);
        mp_func_L39_00688340(SOUND_MOVE, 0, 0);
        break;
    }
    return 0;
}

/* START, the host's: the pad's Start button, and Cross on the game's START widget, ask the room
 * (rac3_room_start: every joiner ready; the settings are written for the match). When it agrees
 * the game's cursor goes to its START widget and Cross is the event it sees, so the game's own
 * START runs (its countdown, the map). */
static int room_start(int mgr, int* event) {
    if (!staging_input((gaddr)mgr) || !rac3_room_is_host()) {
        return 0;
    }

    const int32_t focus = GREF(int32_t, g_screen + SCREEN_FOCUS);
    if (*event != GAME_START && !(*event == GAME_CROSS && focus == STAGING_START_WIDGET)) {
        return 0;
    }

    /* The room refuses START while a joiner is not ready. */
    if (!rac3_room_start()) {
        mp_func_L39_00688340(SOUND_DENIED, 0, 0);
        *event = 0;
        return 1;
    }

    GREF(int32_t, widget(g_screen, STAGING_START_WIDGET) + WIDGET_MODE) = MODE_PICKED;
    staging_focus(STAGING_START_WIDGET);
    *event = GAME_CROSS;
    return 1;
}

/* OPENRAC_RAC3_MP_SCREENS=1: each change of level 39's screen stack in the log (the ids up to the
 * top popup, the current screen's index and its focused widget), to walk the lobby's menus
 * (docs/port/MULTIPLAYER_UI.md lists them). */
static int screen_log_on(void) {
    static int on = -1;

    /* Read once, on the first call. */
    if (on < 0) {
        const char* env = openrac_env_string("OPENRAC_RAC3_MP_SCREENS");

        on = env != NULL && *env != 0 && *env != '0';
    }

    return on;
}

/* Writes the screen stack of `mgr` to the log when it changed, while the log is on. */
static void screen_log(int mgr) {
    static char last[160];

    /* The log off: nothing to write. */
    if (!screen_log_on()) {
        return;
    }

    const int32_t current = GREF(int32_t, (gaddr)mgr + MGR_CURRENT);
    const int32_t popup = GREF(int32_t, (gaddr)mgr + MGR_POPUP);
    const int32_t top = popup > current ? popup : current;
    char line[160];
    int n = snprintf(line, sizeof line, "current %d popup %d ids", current, popup);

    /* The id of each screen up to the top one, sixteen at most, while the line has room. */
    for (int32_t i = 0; i <= top && i < 16 && n < (int)sizeof line - 8; i++) {
        n += snprintf(
            line + n,
            sizeof line - (size_t)n,
            " %#x",
            GREF(int32_t, (gaddr)mgr + MGR_IDS + 4u * (gaddr)i)
        );
    }

    /* The current screen's focused widget, while the line has room. */
    if (current >= 0 && n < (int)sizeof line - 16) {
        const gaddr screen = GREF(gaddr, (gaddr)mgr + MGR_SCREENS + 4u * (gaddr)current);

        /* A current screen that is set. */
        if (screen != 0) {
            snprintf(
                line + n, sizeof line - (size_t)n, " focus %d", GREF(int32_t, screen + SCREEN_FOCUS)
            );
        }
    }

    /* Only a stack that changed is logged. */
    if (strcmp(line, last) != 0) {
        memcpy(last, line, sizeof last);
        rac3_mp_log("[info] rac3: mp screens: %s\n", line);
    }
}

/* Returns the game's settings object, 0 outside a game being set up or played. Its pointer is the
 * executable's own memory, the same in the menus and in every map. */
gaddr rac3_mp_ui_settings(void) {
    return GREF(gaddr, GAME_SETTINGS);
}

/* Returns the id of the menus' current screen, and its object in `object`; -1 before the lobby is
 * up. Only while level 39 is loaded: the manager is its memory. */
int32_t rac3_mp_ui_screen(gaddr* object) {
    const gaddr mgr = GREF(gaddr, SCREEN_MANAGER);

    /* No manager yet, or a word the program has not written since it was loaded. */
    if (mgr == 0 || mgr > GUEST_RAM_SIZE - MGR_POPUP - 4u) {
        return -1;
    }

    const int32_t current = GREF(int32_t, mgr + MGR_CURRENT);

    /* No screen, or an index past the manager's table of them. */
    if (current < 0 || current >= (int32_t)((MGR_IDS - MGR_SCREENS) / 4u)) {
        return -1;
    }

    *object = GREF(gaddr, mgr + MGR_SCREENS + 4u * (gaddr)current);

    /* The same for the object: a screen in the making has none. */
    if (*object == 0 || *object >= GUEST_RAM_SIZE - SCREEN_BYTES) {
        return -1;
    }

    return GREF(int32_t, mgr + MGR_IDS + 4u * (gaddr)current);
}

/* The staging room's separator lines, as it asks for them (func_L39_006C20B0): the first line's y
 * and the pitch, in shares of the picture. */
#define STAGING_LINES_Y 0.48677778f
#define STAGING_LINES_PITCH 0.045777798f

/* The separator lines of a screen (mp_menu_row_bars_set, func_L39_0068A4A8: screen, group, count,
 * colour, x, first y, pitch, width), from a pool of 15 a group. The staging room asks for one
 * under each of its MaxPlayers rows (func_L39_006C20B0, at its own first line and pitch): eight in
 * the game, but a wider room's 15 ran past the panel's foot. Its panel holds eight lines, which
 * the native rows keep. */
void mp_func_L39_0068A4A8(
    gaddr screen, int group, int count, int colour, float x, float y, float pitch, float width
) {
    /* The staging room's row lines stop at its panel's foot. */
    if (y == STAGING_LINES_Y && pitch == STAGING_LINES_PITCH && count > STAGING_LINES) {
        count = STAGING_LINES;
    }

    mp_func_L39_0068A4A8__game(screen, group, count, colour, x, y, pitch, width);
}

/* func_L39_0069A630 enables password entry from checkbox 8. func_L39_0069AEF0
 * checks that same box on submit, even on a reused CREATE screen. The legacy offer
 * cannot enforce a password. Only then clear the flag and hide both controls. */
static void create_policy(void) {
    /* The online spinner is reused between logins. Limit both its range and its
     * current value, including when a smaller description arrives mid-edit. */
    const gaddr spinner = widget(g_screen, 3);
    const int max = mp_net_max_players();
    GREF(int32_t, spinner + 0x70u) = max;
    if (GREF(int32_t, spinner + 0x64u) > max) {
        GREF(int32_t, spinner + 0x64u) = max;
    }
    const gaddr check = widget(g_screen, 8);
    if (mp_filters_secure()) {
        if (GREF(int32_t, check + WIDGET_MODE) == MODE_HIDDEN) {
            GREF(int32_t, check + WIDGET_MODE) = MODE_PICKED;
        }
        return;
    }
    const gaddr setter = GREF(gaddr, GREF(gaddr, check + WIDGET_TABLE) + 0x60u);
    GFN(void (*)(int, int), setter)((int)check, 0);
    GREF(int32_t, check + WIDGET_MODE) = MODE_HIDDEN;
    GREF(int32_t, widget(g_screen, 9) + WIDGET_MODE) = MODE_HIDDEN;
    const int focus = GREF(int32_t, g_screen + SCREEN_FOCUS);
    if (focus == 8 || focus == 9) {
        mp_func_L39_0068B2F8((int)g_screen, 10, 0);
    }
}

/* func_L39_006BBD80 waits for the text check from widget 4. Restrict the
 * local send limit to that path so renaming a game never consumes chat credit. */
int rac3_mp_ui_public_chat(void) {
    return (g_owner == SCREEN_CITY || g_owner == SCREEN_CLAN_LOBBY) && g_screen
           && GREF(int32_t, g_screen + SCREEN_FOCUS) == 4;
}

/* The buddy, ignore and clan lists, clans and their invitations are answered by the launcher's
 * social session (mp_social.c, through the private pipe). While it answers, the hub's BUDDIES and
 * CLAN, their screens and the card's ADD BUDDY and INVITE TO CLAN are the game's own; without it (a
 * standalone run, a guest, an older launcher) they stay greyed. One request per session, again
 * every few hundred reads while it does not answer. */
static int social_available(void) {
    if (openrac_env_string("OPENRAC_RAC3_MP_BUDDIES") != NULL) {
        return 1;
    }
    if (g_social < 0 || (!g_social && ++g_social_wait >= 300)) {
        char answer[4096];
        g_social = openrac_player_social("buddies", answer, sizeof answer) != 0;
        g_social_wait = 0;
    }
    return g_social == 1;
}

/* The original actions below either echo locally or receive an empty success reply.
 * Intercept their entry points only. In particular keep func_L39_006B19E0's statistics,
 * game browsing, news and logout, and func_L39_006A74F8's offline replay. The game has no words
 * for a missing service, so a refused action only plays the game's refusal: the commands are
 * greyed where the game greys its own (grey_unavailable). */
static int unavailable_service(int event) {
    const int focus = GREF(int32_t, g_screen + SCREEN_FOCUS);
    const int lobby = g_owner == SCREEN_CITY || g_owner == SCREEN_CLAN_LOBBY;

    /* func_L39_006BBD80 handles the retail keyboard and echoes a successful
     * public line itself. Never turn a private action into a public send. Text chat is off in
     * Multiplayer, or a legacy server has no lobby chat. */
    if (lobby
        && (!openrac_online.extended || !openrac_game_option("game_chat", 1)
            || openrac_game_option("game_quick_only", 0))
        && (GREF(int32_t, KEYBOARD_KEYS) > 0
            || (event == GAME_CROSS && (focus == 3 || focus == 4)))) {
        GREF(int32_t, KEYBOARD_KEYS) = 0;
        return 1;
    }
    if (event != GAME_CROSS) {
        return 0;
    }
    /* A legacy server has no lobby player list. */
    if (lobby && focus == 9 && !openrac_online.extended) {
        return 1;
    }

    switch (g_owner) {
        case SCREEN_HUB: /* BUDDIES (4) and CLAN (5) */
            return (focus == HUB_BUDDIES || focus == HUB_CLAN) && !social_available();
        case SCREEN_STAGING: /* INVITE PLAYER */
            return focus == STAGING_INVITE;
        case SCREEN_RESULTS: /* a rematch invitation */
            return GREF(int32_t, NET_BLOCK + 0x174u) == 0
                   && ((GREF(uint8_t, g_screen + 0x474u) && GREF(int32_t, g_screen + 0x470u) == -1)
                       || GREF(int32_t, g_screen + 0x478u) >= 0);
        case 0x03: /* Alternate entries from social screens: buddies, ignored and recent players. */
        case 0x04:
        case 0x1E:
        case 0x05: /* clans, challenges and invitations */
        case 0x06:
        case 0x07:
        case 0x08:
        case 0x09:
        case 0x0A:
            return !social_available();
    }

    return 0;
}

/* The commands with no service, greyed as the game greys its own unavailable commands (mode 2,
 * which its cursor passes over): the hub's BUDDIES and CLAN and the room's INVITE PLAYER. A cursor
 * left on one goes to the command after them (the room's START), else the screen's first command
 * that can be picked. */
static void grey_unavailable(void) {
    int first = 0, last = -1;
    if (!g_screen || g_hidden) {
        return;
    }
    if (g_owner == SCREEN_HUB) {
        if (social_available()) {
            return;
        }
        first = HUB_BUDDIES;
        last = HUB_CLAN;
    } else if (g_owner == SCREEN_STAGING) {
        first = last = STAGING_INVITE;
    }
    for (int n = first; n <= last; n++) {
        const gaddr w = widget(g_screen, n);
        if (w && GREF(int32_t, w + WIDGET_MODE) >= MODE_PICKED) {
            GREF(int32_t, w + WIDGET_MODE) = MODE_DISABLED;
        }
    }
    const int focus = GREF(int32_t, g_screen + SCREEN_FOCUS);
    if (focus >= first && focus <= last) {
        const int32_t count = GREF(int32_t, g_screen + SCREEN_WIDGETS - 4u);
        const gaddr next = last + 1 < count ? widget(g_screen, last + 1) : 0;
        if (next && GREF(int32_t, next + WIDGET_MODE) >= MODE_PICKED) {
            mp_func_L39_0068B2F8((int)g_screen, last + 1, 0);
            return;
        }
        for (int n = 0; n < count && n < 0x60; n++) {
            const gaddr w = widget(g_screen, n);
            if (w && GREF(int32_t, w + WIDGET_MODE) >= MODE_PICKED) {
                mp_func_L39_0068B2F8((int)g_screen, n, 0);
                break;
            }
        }
    }
}

/* func_L39_006B19E0 (hub) and func_L39_006BBD80 (city) perform different
 * connection checks and initialize Create differently. Let that parent handle Cross.
 * Find itself has no Create widget, so first return to its actual parent. */
static int create_game(gaddr mgr) {
    if (g_owner == SCREEN_FIND) {
        const int current = GREF(int32_t, mgr + MGR_CURRENT);
        if (current == 0 && g_find_parent) {
            g_create_parent = g_find_parent;
            return GAME_TRIANGLE;
        }
        if (current > 0) {
            const gaddr prev = 4u * (gaddr)(current - 1);
            const int id = GREF(int32_t, mgr + MGR_IDS + prev);
            if (id == SCREEN_CITY || id == SCREEN_CLAN_LOBBY || id == SCREEN_HUB) {
                g_create_parent = GREF(gaddr, mgr + MGR_SCREENS + prev);
                return GAME_TRIANGLE;
            }
        }
    } else if (g_owner == SCREEN_CITY || g_owner == SCREEN_CLAN_LOBBY || g_owner == SCREEN_HUB) {
        const int item = g_owner == SCREEN_HUB ? 1 : 6;
        if (GREF(int32_t, widget(g_screen, item) + WIDGET_MODE) >= MODE_PICKED) {
            mp_func_L39_0068B2F8((int)g_screen, item, 0);
            return GAME_CROSS;
        }
    }
    mp_func_L39_00688340(SOUND_DENIED, 0, 0);
    return 0;
}

/* func_L39_006BBD80 enters the city's games through item 7. Widget 8 stays
 * disabled until that Cross. Setting focus to a disabled widget loses the cursor. */
static int focus_pointer_table(int click, int event) {
    if (native_focused() || openrac_mp_ui_modal(g_ui)) {
        return event;
    }
    if (g_bound == SCREEN_STAGING) {
        staging_focus(STAGING_NAME_WIDGET);
        return event;
    }
    if (g_bound == SCREEN_FIND || g_bound == SCREEN_CITY || g_bound == SCREEN_CLAN_LOBBY) {
        if (g_bound != SCREEN_FIND && GREF(int32_t, g_screen + SCREEN_FOCUS) == 10) {
            return 0;
        }
        const int enabled =
            GREF(int32_t, widget(g_screen, LIST_WIDGET) + WIDGET_MODE) >= MODE_PICKED;
        if (enabled) {
            mp_func_L39_0068B2F8((int)g_screen, LIST_WIDGET, 0);
            return event;
        }
        if (click && g_bound != SCREEN_FIND
            && GREF(int32_t, widget(g_screen, 7) + WIDGET_MODE) >= MODE_PICKED) {
            mp_func_L39_0068B2F8((int)g_screen, 7, 0);
            return GAME_CROSS;
        }
    }
    return 0;
}

/* func_L39_006862D0 gives input to exactly one screen. Do not route a
 * release, held key or clipboard request through a popup to its parent. */
static int top_screen(gaddr mgr, gaddr* screen) {
    *screen = 0;
    if (!mgr || mgr != GREF(gaddr, SCREEN_MANAGER) || mgr > GUEST_RAM_SIZE - MGR_POPUP - 4u) {
        return -1;
    }
    const int popup = GREF(int32_t, mgr + MGR_POPUP);
    const int top = popup >= 0 ? popup : GREF(int32_t, mgr + MGR_CURRENT);
    if (top < 0 || top >= (int)((MGR_IDS - MGR_SCREENS) / 4u)) {
        return -1;
    }
    const gaddr pointer = GREF(gaddr, mgr + MGR_SCREENS + 4u * (gaddr)top);
    if (!pointer || pointer >= GUEST_RAM_SIZE - SCREEN_BYTES) {
        return -1;
    }
    *screen = pointer;
    return GREF(int32_t, mgr + MGR_IDS + 4u * (gaddr)top);
}

static int input_active(const openrac_input* in) {
    return in && in->focused && !in->captured && !in->overlay;
}

static int key_edge(const openrac_input* in, int usage) {
    return (in->keys[usage] & OPENRAC_KEY_PRESSED) != 0;
}

static int shift_held(const openrac_input* in) {
    return (in->keys[0xE1] | in->keys[0xE5]) & OPENRAC_KEY_HELD;
}

#define EDIT_TEXT 0x2C8u
#define EDIT_LENGTH 0x390u
#define EDIT_LIMIT 0x394u
#define EDIT_BYTES 200

static struct {
    gaddr owner;
    int caret, anchor, selecting, follow;
    /* Cache the measured stops while the disc only blinks the caret. */
    char measured[EDIT_BYTES];
    int measured_at, first, last;
    float x[EDIT_BYTES];
    float y, height;
} g_edit;

static void end_edit(void) {
    if (g_edit.owner) {
        memset(&g_edit, 0, sizeof g_edit);
        openrac_game_text_input(0);
    }
}

static mpui_edit keyboard_edit(gaddr screen) {
    const int limit = GREF(int32_t, screen + EDIT_LIMIT);
    const mpui_edit e =
        {G(screen + EDIT_TEXT),
         limit < 0             ? 0
         : limit >= EDIT_BYTES ? EDIT_BYTES - 1
                               : limit,
         &g_edit.caret,
         &g_edit.anchor,
         1};
    return e;
}

/* func_L39_006AB7E0 appends a byte to the disc keyboard, checks leading
 * spaces and releases Shift. Insert at the selection by preserving the
 * suffix across that call. A double-byte key must fit in its entirety. */
static int keyboard_insert(gaddr screen, unsigned glyph) {
    mpui_edit e = keyboard_edit(screen);
    const int hi = (int)(glyph >> 8) & 0xFF;
    const int lo = (int)glyph & 0xFF;
    const int first = g_edit.caret < g_edit.anchor ? g_edit.caret : g_edit.anchor;
    const int last = g_edit.caret > g_edit.anchor ? g_edit.caret : g_edit.anchor;
    int32_t* length = G(screen + EDIT_LENGTH);
    if (!lo || first < 0 || last > *length || *length >= EDIT_BYTES
        || *length - last + first + 1 + ((hi & 0x80) != 0) > e.limit) {
        return 0;
    }
    char saved[EDIT_BYTES];
    const int n = *length;
    memcpy(saved, e.text, (size_t)n + 1);
    e.text[first] = 0;
    *length = first;
#ifdef RAC3_PAL
    if (hi & 0x80) {
        mp_func_L39_006AB7E0(screen, hi);
    }
    mp_func_L39_006AB7E0(screen, lo);
#else
    /* The NTSC-U program declares this function, and the ones cast below, with no parameters. */
    if (hi & 0x80) {
        ((void (*)(int, unsigned))mp_func_L39_006A8E90)((int)screen, hi);
    }
    ((void (*)(int, unsigned))mp_func_L39_006A8E90)((int)screen, lo);
#endif
    if (*length == first) {
        memcpy(e.text, saved, (size_t)n + 1);
        *length = n;
        return 0;
    }
    mpui_move(e, *length, 0);
    memcpy(e.text + *length, saved + last, (size_t)(n - last + 1));
    *length += n - last;
    return 1;
}

/* The USB path in func_L39_006AAA08 asks the disc which Latin-1
 * characters this keyboard supports and how to encode each one. */
static void keyboard_character(gaddr screen, uint32_t code) {
    if (code < 32 || code > 255 || (code >= 127 && code < 160)) {
        return;
    }
#ifdef RAC3_PAL
    if (code == 32 || mp_func_L39_006A90F0((int)code)) {
        keyboard_insert(screen, (unsigned)mp_func_L39_006A8FB0((short)code));
    }
#else
    if (code == 32 || ((int (*)(int))mp_func_L39_006A67A0)((int)code)) {
        keyboard_insert(screen, (unsigned)((int (*)(int))mp_func_L39_006A6660)((int)code));
    }
#endif
}

static void keyboard_key(gaddr screen, int key, int extend) {
    mpui_edit e = keyboard_edit(screen);
    mpui_edit_key(e, key, extend);
    GREF(int32_t, screen + EDIT_LENGTH) = (int32_t)strlen(e.text);
}

/* Leave ordinary pad input at the end, Shift, Caps, Done and Cancel with
 * func_L39_006AAA08. Editing in the middle uses the same keys and sounds. */
static int keyboard_pad(gaddr screen, int event) {
    if (!event || screen != g_edit.owner) {
        return event;
    }
    if (g_edit.caret == GREF(int32_t, screen + EDIT_LENGTH) && g_edit.caret == g_edit.anchor) {
        g_edit.follow = 1;
        return event;
    }
    const int n = event == GAME_CROSS ? GREF(int32_t, screen + SCREEN_FOCUS) : -1;
    if (n == 51 || event == GAME_SQUARE) {
        keyboard_key(screen, MPUI_BACKSPACE, 0);
        mp_func_L39_00688340(SOUND_DENIED, 0, 0);
    } else if (n == 49 || event == GAME_R1) {
        keyboard_insert(screen, 32);
        mp_func_L39_00688340(SOUND_MOVE, 0, 0);
    } else if (n >= 2 && n <= 46) {
        const uint8_t* p = G(widget(screen, n) + 0x14u);
        keyboard_insert(screen, p[0] & 0x80 ? (unsigned)p[0] * 256 + p[1] : p[0]);
        mp_func_L39_00688340(SOUND_SELECT, 0, 0);
    } else {
        return event;
    }
    return 0;
}

/* The edit line of func_L39_006AB8F8 uses the text widget's value setter
 * and measured bounds. Position its real blinking element on the prefix
 * (func_L39_006ABA80), then restore the visible run before the GUI draws. */
static void keyboard_layout(gaddr screen) {
    if (screen != g_edit.owner || !screen) {
        return;
    }
    const int n = GREF(int32_t, screen + EDIT_LENGTH);
    if (n < 0 || n >= EDIT_BYTES || (int)strnlen(G(screen + EDIT_TEXT), EDIT_BYTES) != n) {
        end_edit();
        return;
    }
    if (g_edit.follow || g_edit.caret > n || g_edit.anchor > n) {
        mpui_move(keyboard_edit(screen), n, 0);
        g_edit.follow = 0;
    }
    const gaddr w = widget(screen, 1);
    if (!w) {
        return;
    }
    const gaddr table = GREF(gaddr, w + WIDGET_TABLE);
    const gaddr setter = GREF(gaddr, table + 0xB8u);
    const gaddr measure = GREF(gaddr, table + 0x58u);
    const mpui_edit e = keyboard_edit(screen);
    GFRAME(buffer, EDIT_BYTES + 16);
    const gaddr bounds = buffer + EDIT_BYTES;
    float* r = G(bounds);
    int start = g_edit.first, end = g_edit.last;
    const int changed =
        !g_edit.height || g_edit.measured_at != g_edit.caret || strcmp(e.text, g_edit.measured);
    if (changed) {
        memcpy(g_edit.measured, e.text, (size_t)n + 1);
        g_edit.measured_at = g_edit.caret;
        start = 0;
        g_edit.x[0] = 0.20f;
        g_edit.y = 0.555f;
        g_edit.height = 0.04f;
        /* The width limit is the span from x=.20 to .80. Keep the caret in
     * view when a long chat message extends past either edge. */
        mp_func_L39_00591BA0(GREF(int32_t, ELEMENT_FONT));
        while (start < g_edit.caret
               && mp_func_L39_00591F98(
                      (int)(screen + EDIT_TEXT + (gaddr)start), g_edit.caret - start, 1.0f
                  ) > (int)(0.60f * PICTURE_W)) {
            start = mpui_next(e.text, start, 1);
        }
        for (int i = 0; i <= start; ++i) {
            g_edit.x[i] = 0.20f;
        }
        end = start;
        while (end < n) {
            const int next = mpui_next(e.text, end, 1);
            if (next <= end) {
                break;
            }
            if (next > g_edit.caret
                && mp_func_L39_00591F98(
                       (int)(screen + EDIT_TEXT + (gaddr)start), next - start, 1.0f
                   ) > (int)(0.60f * PICTURE_W)) {
                break;
            }
            end = next;
        }
        g_edit.first = start;
        g_edit.last = end;
    }
    if (!changed && g_edit.caret == n) {
        return;
    }
    memcpy(G(buffer), e.text + start, (size_t)(end - start));
    GREF(uint8_t, buffer + (gaddr)(end - start)) = 0;
    if (g_edit.caret != n) {
        const gaddr at = buffer + (gaddr)(g_edit.caret - start);
        const uint8_t save = GREF(uint8_t, at);
        GREF(uint8_t, at) = 0;
        GFN(void (*)(int, int), setter)((int)w, (int)buffer);
        GREF(int32_t, screen + EDIT_LENGTH) = g_edit.caret;
#ifdef RAC3_PAL
        mp_func_L39_006ABA80(screen);
#else
        ((void (*)(int))mp_func_L39_006A9130)((int)screen);
#endif
        GREF(int32_t, screen + EDIT_LENGTH) = n;
        GREF(uint8_t, at) = save;
    }
    /* At the end of the draft func_L39_006AB8F8 already placed the
     * visible text. Do not replace its clipping on the ordinary pad path. */
    if (g_edit.caret != n) {
        GFN(void (*)(int, int), setter)((int)w, (int)buffer);
    }
    if (!changed) {
        return;
    }
    if (end > start && GFN(int (*)(int, int), measure)((int)w, (int)bounds)) {
        g_edit.y = (r[1] + r[3]) * 0.5f;
        const int width = mp_func_L39_00591F98((int)buffer, end - start, 1.0f);
        const float scale = width > 0 ? (r[2] - r[0]) / (float)width : 0;
        g_edit.x[start] = r[0];
        for (int i = start; i < end;) {
            i = mpui_next(e.text, i, 1);
            g_edit.x[i] = r[0] + scale * (float)mp_func_L39_00591F98((int)buffer, i - start, 1.0f);
        }
    }
    for (int i = end + 1; i <= n; ++i) {
        g_edit.x[i] = g_edit.x[end];
    }
}

static void keyboard_pointer(gaddr screen, float x, int extend) {
    const mpui_edit e = keyboard_edit(screen);
    int i = 0;
    while (e.text[i]) {
        const int next = mpui_next(e.text, i, 1);
        if (x < (g_edit.x[i] + g_edit.x[next]) * 0.5f) {
            break;
        }
        i = next;
    }
    mpui_move(e, i, extend);
}

#define SCREEN_MESSAGE 11
#define SCREEN_OPTIONS 13
#define SCREEN_PICKER 34
#define SCREEN_CITIES 36
#define SCREEN_CHOICES 37
#define MAX_WIDGETS ((SCREEN_FOCUS - SCREEN_WIDGETS) / 4u)
#define LIST_FIRST_ROW 0x10580u
#define LIST_CURSOR 0x10168u

/* The server may order these references for Tab. Only the game supplies
 * the actual widget, its enabled state, label, position and callback. */
typedef struct {
    int id;
    const char* surface;
    const char* keys[STAGING_NAME_WIDGET + 1];
} menu_controls;

static const menu_controls* controls_for(int id) {
    static const menu_controls menus[] =
        {{SCREEN_HUB,
          "online_play",
          {"connect", "create", "find", "city", [6] = "stats", "tips", [10] = "players"}},
         {SCREEN_CITIES, "city_select", {[1] = "cities"}},
         {SCREEN_CITY, "lobby", {"city", [4] = "chat", "find", "create", "games", [9] = "players"}},
         {SCREEN_CREATE,
          "create_game",
          {"name",
           "map",
           "mode",
           "players",
           "friends",
           "clan",
           "local",
           "time",
           [10] = "options",
           "create"}},
         {SCREEN_DETAILS, "player", {[2] = "join", "actions"}},
         {SCREEN_STAGING, "staging", {[4] = "start", "details", [STAGING_NAME_WIDGET] = "players"}},
         {SCREEN_PICKER, "picker", {"team", "skin"}},
         {SCREEN_KEYBOARD, "chat", {"shift", "caps", "space", "done", "delete"}}};
    for (size_t i = 0; i < sizeof menus / sizeof menus[0]; ++i) {
        if (menus[i].id == (id == SCREEN_CLAN_LOBBY ? SCREEN_CITY : id)) {
            return &menus[i];
        }
    }
    return NULL;
}

static int lobby_screen(int id) {
    return id == SCREEN_CITY || id == SCREEN_CLAN_LOBBY;
}

static int list_control(int id, int n) {
    return (id == SCREEN_CITIES && n == 1) || ((lobby_screen(id) || id == SCREEN_HUB) && n == 10)
           || (lobby_screen(id) && n == 3)
           || ((id == SCREEN_FIND || lobby_screen(id)) && n == LIST_WIDGET);
}

static int widget_count(gaddr screen) {
    const int count = GREF(int32_t, screen + SCREEN_WIDGETS - 4u);
    return count >= 0 && count <= (int)MAX_WIDGETS ? count : 0;
}

/* A room's rows have one shared focus widget. The game lists use their
 * real anchor. A popup never inherits the covered screen's exclusions. */
static int can_focus(gaddr screen, int id, int n) {
    /* func_L39_006B19E0 never dispatches the hub picture or labels.
     * func_L39_006AAA08 navigates the keys, excluding its title and draft. */
    if ((id == SCREEN_HUB && n > 7 && n != 10) || (id == SCREEN_KEYBOARD && (n < 2 || n > 51))
        || (id == SCREEN_CHOICES && (n < 1 || n > 6))) {
        return 0;
    }
    const gaddr w = widget(screen, n);
    if (!w || GREF(int32_t, w + WIDGET_MODE) < MODE_PICKED) {
        return 0;
    }
    if (screen == g_screen && id == g_bound
        && ((id == SCREEN_STAGING && n > STAGING_NAME_WIDGET)
            || (id == SCREEN_RESULTS && n >= RESULTS_FIRST_WIDGET))) {
        return 0;
    }
    if (lobby_screen(id)) {
        const int focus = GREF(int32_t, screen + SCREEN_FOCUS);
        if ((focus == 8 || focus == 10) && focus != n) {
            /* Only the game's Triangle restores the heading and list modes. */
            return 0;
        }
    }
    return 1;
}

static void focus_widget(gaddr screen, int id, int n) {
    if (id == SCREEN_CHOICES) {
        /* func_L39_006CAAE8 has a second, absolute cursor. The returned
         * choice must be the line actually picked on the current page. */
        const int row = GREF(int32_t, screen + 0x6ACu) + n - 1;
        if (n < 1 || n > 6 || row < 0 || row >= GREF(int32_t, screen + 0x6A8u)) {
            return;
        }
        GREF(int32_t, screen + 0x6B0u) = row;
    }
    if (n != GREF(int32_t, screen + SCREEN_FOCUS)) {
        mp_func_L39_0068B2F8((int)screen, n, 0);
        mp_func_L39_00688340(SOUND_MOVE, 0, 0);
    }
}

static void tab_focus(gaddr screen, int id, int step, int edge) {
    const int count = widget_count(screen);
    const menu_controls* menu = controls_for(id);
    int order[MAX_WIDGETS], used[MAX_WIDGETS] = {0};
    int total = 0, current = -1;
    if (menu) {
        const int first = id == SCREEN_KEYBOARD ? 47 : 0;
        for (int i = 0; i < count; ++i) {
            const char* key = openrac_mp_ui_navigation(g_ui, menu->surface, i);
            if (!key) {
                break;
            }
            for (int n = first; n < count && n - first <= STAGING_NAME_WIDGET; ++n) {
                const char* name = menu->keys[n - first];
                if (!used[n] && name && !strcmp(name, key) && can_focus(screen, id, n)) {
                    order[total++] = n;
                    used[n] = 1;
                }
            }
        }
    }
    for (int n = 0; n < count; ++n) {
        if (!used[n] && can_focus(screen, id, n)) {
            order[total++] = n;
        }
    }
    if (!total) {
        return;
    }
    const int focus = GREF(int32_t, screen + SCREEN_FOCUS);
    for (int i = 0; i < total; ++i) {
        if (order[i] == focus) {
            current = i;
        }
    }
    const int next =
        edge || current < 0 ? (step > 0 ? 0 : total - 1) : (current + total + step) % total;
    focus_widget(screen, id, order[next]);
    if (screen == g_screen && native_focused()) {
        openrac_mp_ui_enter(g_ui, step > 0);
    }
}

static void list_cursor(gaddr w, int row) {
    const int count = GREF(int32_t, w + LIST_ROW_COUNT);
    if (count > 0 && count <= 256) {
        row = row < 0 ? 0 : row >= count ? count - 1 : row;
        if (row != GREF(int32_t, w + LIST_CURSOR)) {
            mp_func_L39_00682028((int)w, row);
            mp_func_L39_00688340(SOUND_MOVE, 0, 0);
        }
    }
}

/* Home/End, Tab and page keys follow the same focus as the pad. The disc
 * list handler uses L1/L2 for pages. ScreenView uses L1/R1. */
static int navigate(gaddr screen, int id, const openrac_input* in, int event) {
    const int focus = GREF(int32_t, screen + SCREEN_FOCUS);
    const int table = screen == g_screen && (native_focused() || openrac_mp_ui_modal(g_ui));
    const int tab = key_edge(in, 0x2B);
    const int home = id != SCREEN_KEYBOARD && key_edge(in, 0x4A);
    const int end = id != SCREEN_KEYBOARD && key_edge(in, 0x4D);
    if (tab || home || end) {
        const int forward = tab ? !shift_held(in) : home;
        if (table) {
            openrac_mp_ui_skin s = skin();
            openrac_mp_ui_outcome out;
            const int key = tab ? (forward ? OPENRAC_MP_UI_NEXT : OPENRAC_MP_UI_PREVIOUS)
                                : (home ? OPENRAC_MP_UI_HOME : OPENRAC_MP_UI_END);
            openrac_mp_ui_event(g_ui, &s, key, &out);
            if (out.consumed) {
                return 0;
            }
        }
        if (!tab && list_control(id, focus)) {
            list_cursor(widget(screen, focus), home ? 0 : 255);
        } else if (!tab && id == SCREEN_CHOICES) {
            const int row = home ? 0 : GREF(int32_t, screen + 0x6A8u) - 1;
            if (row >= 0 && row < 256) {
#ifdef RAC3_PAL
                mp_func_L39_006CAAE8(screen, row);
#else
                ((void (*)(int, int))mp_func_L39_006C7FF8)((int)screen, row);
#endif
            }
        } else {
            tab_focus(screen, id, forward ? 1 : -1, !tab);
        }
        return 0;
    }
    if (id == SCREEN_KEYBOARD) {
        return event;
    }
    if (key_edge(in, 0x29)) {
        return GAME_TRIANGLE;
    }
    if (key_edge(in, 0x28) || key_edge(in, 0x58)) {
        return openrac_online.room_chat.pending ? 0 : GAME_CROSS;
    }
    if (key_edge(in, 0x52)) {
        return GAME_UP;
    }
    if (key_edge(in, 0x51)) {
        return GAME_DOWN;
    }
    if (key_edge(in, 0x50)) {
        return GAME_LEFT;
    }
    if (key_edge(in, 0x4F)) {
        return GAME_RIGHT;
    }
    if (key_edge(in, 0x4B)) {
        return GAME_L1;
    }
    if (key_edge(in, 0x4E)) {
        return table ? GAME_R1 : GAME_L2;
    }
    return event;
}

/* func_L39_0069A630 lays out the create fields from their left edge.
 * func_L39_006992D8 gives a message button a .20 x .05 bar, even when
 * its text object reports a full-screen bounding box. */
static void control_area(gaddr screen, int id, int n, float r[4]) {
    widget_area(screen, n, r);
    if ((id == SCREEN_CREATE && n < 8) || id == SCREEN_OPTIONS || id == SCREEN_PICKER
        || (id == SCREEN_CHOICES && n >= 1)) {
        r[0] += r[2] * 0.5f;
    }
    if (lobby_screen(id) && (n == 7 || n == 9)) {
        r[0] += r[2] * 0.5f;
        r[2] = 0.33f * PICTURE_W;
    }
    if (!list_control(id, n)) {
        const float h = 0.05f * PICTURE_H;
        const float w = id == SCREEN_MESSAGE ? 0.20f * PICTURE_W : 0.40f * PICTURE_W;
        if (id == SCREEN_MESSAGE || r[2] > 0.90f * PICTURE_W) {
            r[0] += (r[2] - w) * 0.5f;
            r[2] = w;
        }
        if (id == SCREEN_MESSAGE || r[3] > 0.12f * PICTURE_H) {
            r[1] += (r[3] - h) * 0.5f;
            r[3] = h;
        }
    }
}

/* func_L39_006B19E0, func_L39_006C84E8 and func_L39_006BBD80 read
 * the list's cursor before looking up a player, city or world id. */
static int point_widgets(
    gaddr screen, int id, float x, float y, int click, int rows, int horizontal
) {
    const int count = widget_count(screen);
    const int bound = screen == g_screen && id == g_bound;
    for (int n = 0; n < count; ++n) {
        if (bound
            && ((id == SCREEN_STAGING && n >= STAGING_NAME_WIDGET)
                || (id == SCREEN_RESULTS && n >= RESULTS_FIRST_WIDGET)
                || ((id == SCREEN_FIND || lobby_screen(id)) && n == LIST_WIDGET))) {
            continue;
        }
        const gaddr w = widget(screen, n);
        if (!w || !GREF(int32_t, w + WIDGET_MODE)) {
            continue;
        }
        const int list = list_control(id, n);
        if (!list && !can_focus(screen, id, n)) {
            continue;
        }
        float r[4];
        control_area(screen, id, n, r);
        if (!(x >= r[0] && y >= r[1] && x < r[0] + r[2] && y < r[1] + r[3])) {
            continue;
        }
        if (id == SCREEN_CHOICES && rows) {
            return rows < 0 ? GAME_UP : GAME_DOWN;
        }
        if (horizontal) {
            if (!can_focus(screen, id, n)) {
                return 0;
            }
            focus_widget(screen, id, n);
            return horizontal;
        }
        if (list) {
            if (rows && lobby_screen(id) && n == 3) {
                /* The history scrolls independently of the chat entry. */
                list_cursor(w, GREF(int32_t, w + LIST_CURSOR) + rows);
                return 0;
            }
            const int row = mpui_list_hit(
                (y - r[1]) / r[3],
                GREF(int32_t, w + LIST_FIRST_ROW),
                GREF(int32_t, w + LIST_ROWS_SHOWN),
                GREF(int32_t, w + LIST_ROW_COUNT)
            );
            if (row < 0 && !rows) {
                break;
            }
            if (!can_focus(screen, id, n)) {
                if (lobby_screen(id) && (n == 8 || n == 10) && click
                    && can_focus(screen, id, n - 1)) {
                    focus_widget(screen, id, n - 1);
                    return GAME_CROSS;
                }
                break;
            }
            list_cursor(w, rows ? GREF(int32_t, w + LIST_CURSOR) + rows : row);
        }
        focus_widget(screen, id, n);
        if ((id == SCREEN_CREATE && n >= 3 && n <= 7) || (id == SCREEN_PICKER && n <= 1)
            || (id == SCREEN_OPTIONS && (n == 7 || n >= 9))) {
            if (rows) {
                return rows < 0 ? GAME_LEFT : GAME_RIGHT;
            }
            if (click) {
                return x < r[0] + r[2] * 0.5f ? GAME_LEFT : GAME_RIGHT;
            }
        }
        if (rows && !list) {
            return rows < 0 ? GAME_UP : GAME_DOWN;
        }
        return click ? GAME_CROSS : 0;
    }
    if (id == SCREEN_RESULTS && !bound && click && x >= RESULTS_X && x < RESULTS_X + RESULTS_W
        && y >= RESULTS_TOP - RESULTS_PITCH && y < RESULTS_TOP + GS_SLOTS * RESULTS_PITCH) {
        return GAME_CROSS;
    }
    if (click && mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: ui drop=outside client=%d screen=%d focus=%d\n",
            rac3_room_my_client(),
            id,
            GREF(int32_t, screen + SCREEN_FOCUS)
        );
    }
    return 0;
}

/* A native modal or the manager's top screen owns each edge once. Touch
 * pans at the starting control. An idle pointer never pulls pad focus back. */
static int pointer_event(gaddr mgr, gaddr screen, int id, int event) {
    static uint32_t tick;
    static float last_x, last_y;
    static int thumb;
    const openrac_input* in = openrac_mp_ui_input();
    if (id < 0 || !in || tick == in->tick) {
        return event;
    }
    tick = in->tick;
    const int parent = GREF(int32_t, mgr + MGR_POPUP) < 0;
    if (!input_active(in) || (parent && !interactive(mgr))) {
        openrac_mp_ui_blur();
        thumb = g_edit.selecting = 0;
        return event;
    }
    const int modal = parent && openrac_mp_ui_modal(g_ui);
    const int table = parent && (modal || g_bound >= 0);
    openrac_mp_ui_skin s = skin();
    openrac_mp_ui_contact c = {0};
    const int touch = openrac_mp_ui_contact_read(g_ui, screen, &c);
    const int moved = in->pointer_x != last_x || in->pointer_y != last_y;
    last_x = in->pointer_x;
    last_y = in->pointer_y;
    const uint32_t buttons = touch || !in->pointer_inside ? 0 : in->mouse_pressed;
    const int click = touch ? c.tap : (buttons & OPENRAC_MOUSE_LEFT) != 0;
    const int press = touch ? c.pressed : click;
    const int held = touch ? c.held : (in->mouse_held & OPENRAC_MOUSE_LEFT) != 0;
    const float px = touch ? c.x : last_x, py = touch ? c.y : last_y;
    const int wheel = !touch && in->pointer_inside && (in->wheel_x != 0 || in->wheel_y != 0);
    if (mpui_back(id == SCREEN_KEYBOARD, key_edge(in, 0x2A), buttons & OPENRAC_MOUSE_RIGHT)) {
        return GAME_TRIANGLE;
    }
    if (buttons & OPENRAC_MOUSE_MIDDLE) {
        return GAME_CIRCLE;
    }
    if (buttons & OPENRAC_MOUSE_BACK) {
        return GAME_SQUARE;
    }
    if (buttons & OPENRAC_MOUSE_FORWARD) {
        return GAME_START;
    }
    if (!touch && !in->pointer_inside && (in->mouse_pressed & OPENRAC_MOUSE_LEFT)
        && event == GAME_CROSS) {
        return 0;
    }
    const int key = navigate(screen, id, in, event);
    if (key_edge(in, 0x2B) || key_edge(in, 0x4A) || key_edge(in, 0x4D)
        || (key && !wheel && !(click && key == GAME_CROSS))) {
        openrac_mp_ui_blur();
        g_edit.selecting = thumb = 0;
        return key;
    }
    if (id == SCREEN_KEYBOARD && screen == g_edit.owner) {
        if (press) {
            g_edit.selecting =
                px >= 0.18f && px <= 0.82f && fabsf(py - g_edit.y) < g_edit.height * 0.5f;
        }
        if (g_edit.selecting) {
            if (press || held || click) {
                keyboard_pointer(screen, px, !press || (!touch && shift_held(in)));
            }
            g_edit.selecting = held;
            return 0;
        }
    }
    if (press) {
        thumb = 0;
    }
    if (table && openrac_mp_ui_drag(g_ui, &s, px * PICTURE_W, py * PICTURE_H, press, held)) {
        thumb = held;
        return focus_pointer_table(press, 0);
    }
    if (thumb) {
        thumb = 0;
        return 0;
    }
    if (touch && c.back) {
        return GAME_TRIANGLE;
    }
    if (touch ? (!press && !click && !c.rows)
              : (!in->pointer_inside || (!click && !wheel && !moved))) {
        return key;
    }
    const float x = (touch && c.rows ? c.start_x : px) * PICTURE_W;
    const float y = (touch && c.rows ? c.start_y : py) * PICTURE_H;
    const int horizontal =
        wheel && (in->wheel_x != 0 || ((in->keys[0xE2] | in->keys[0xE6]) & OPENRAC_KEY_HELD));
    const float dy = wheel ? -in->wheel_y : 0;
    const int rows = touch               ? c.rows
                     : horizontal || !dy ? 0
                     : dy >= 256         ? 256
                     : dy <= -256        ? -256
                     : dy > 0            ? (int)ceilf(dy)
                                         : (int)floorf(dy);
    if (table) {
        if (rows && openrac_mp_ui_scroll(g_ui, &s, x, y, rows)) {
            return focus_pointer_table(0, 0);
        }
        if (click && !modal && g_bound == SCREEN_STAGING && !g_server_staging && x >= 50
            && x < 50 + STAGING_W) {
            const float bottom = 0.648f * PICTURE_H + 4.5f * g_line;
            if (y >= bottom - g_line && y < bottom) {
                if (x >= 50 + STAGING_W * 0.65f && openrac_online.count) {
                    return focus_pointer_table(1, GAME_SQUARE);
                }
                if (rac3_room_is_host() && x >= 50 + STAGING_W * 0.35f
                    && rac3_room_ready_count() == rac3_room_count()) {
                    return GAME_START;
                }
                return GAME_CIRCLE;
            }
        }
        const int hit = rows ? OPENRAC_MP_UI_NONE : openrac_mp_ui_point(g_ui, &s, x, y);
        if (hit != OPENRAC_MP_UI_NONE) {
            int action = 0;
            if (horizontal) {
                action = in->wheel_x > 0 || dy > 0 ? GAME_RIGHT : GAME_LEFT;
            } else if (click) {
                switch (hit) {
                    case OPENRAC_MP_UI_LEFT:
                        action = GAME_LEFT;
                        break;
                    case OPENRAC_MP_UI_RIGHT:
                        action = GAME_RIGHT;
                        break;
                    case OPENRAC_MP_UI_L1:
                        action = GAME_L1;
                        break;
                    case OPENRAC_MP_UI_R1:
                        action = GAME_R1;
                        break;
                    default:
                        action = GAME_CROSS;
                        break;
                }
            }
            return focus_pointer_table(click, action);
        }
        if (modal) {
            return 0;
        }
    }
    const int direction = horizontal ? (in->wheel_x > 0 || dy > 0 ? GAME_RIGHT : GAME_LEFT) : 0;
    return point_widgets(screen, id, x, y, click, rows, direction);
}

/* func_L39_006CBC70 polls a specified local pad again after the manager's
 * read. In that case only the second read reaches the team/skin picker. */
static int g_manager_read;

static int owns_input(gaddr mgr, gaddr pad, int id, gaddr screen) {
    if (mgr != GREF(gaddr, SCREEN_MANAGER) || !screen) {
        return 0;
    }
    const int first = !g_manager_read;
    g_manager_read = 1;
    if (id == SCREEN_PICKER && GREF(gaddr, screen + 0x2B0u)) {
        return !first && pad == GREF(gaddr, screen + 0x2B0u);
    }
    return pad == GREF(gaddr, ACTIVE_PAD);
}

/* The menu event read (func_L39_00686138, L39_00686138.c: a pad's buttons as one event code, with
 * the menus' auto-repeat). Here the native screen's reading, while it has the cursor: it takes
 * the events it uses and the game sees none. Also the host's START and the room's READY on the
 * staging screen, which never reach the game as such. State read: the active pad (ACTIVE_PAD), the
 * manager's screen ids and the staging screen's focus. */
int mp_func_L39_00686138(gaddr mgr, gaddr pad) {
    int event = mp_func_L39_00686138__game(mgr, pad);

    gaddr screen = 0;
    const int id = top_screen((gaddr)mgr, &screen);
    if (g_ui && owns_input((gaddr)mgr, (gaddr)pad, id, screen)) {
        event = pointer_event((gaddr)mgr, screen, id, event);
        if (id == SCREEN_KEYBOARD) {
            event = keyboard_pad(screen, event);
        }
    }

    /* Each event the game read goes to the screen log while it is on. */
    if (event != 0 && screen_log_on()) {
        rac3_mp_log("[info] rac3: mp screens: event %d\n", event);
    }

    /* Cross on IGNORE PLAYER or UNIGNORE PLAYER is the port's (toggle_ignore); over the staging room
     * the card's other Cross and Square stay off the game's handler, whose JOIN PLAYER would follow
     * the player into the game this console is already in. */
    if (g_ui && (gaddr)pad == GREF(gaddr, ACTIVE_PAD) && details_active((gaddr)mgr)
        && (event == GAME_CROSS || (event == GAME_SQUARE && g_details.staging))) {
        const int focus = GREF(int32_t, g_details.screen + SCREEN_FOCUS);
        const struct openrac_chat_member* player = detail_player();
        if (event == GAME_CROSS && (focus == DETAILS_IGNORE || focus == DETAILS_UNIGNORE)) {
            if (detail_can_ignore(player)) {
                toggle_ignore(player);
                mp_func_L39_00688340(SOUND_SELECT, 0, 0);
            } else {
                mp_func_L39_00688340(SOUND_DENIED, 0, 0);
            }
            return 0;
        }
        if (g_details.staging) {
            return 0;
        }
    }

    /* Other pads and original popups always get the game's event, including Circle. */
    if (g_ui == NULL || (gaddr)pad != GREF(gaddr, ACTIVE_PAD) || !interactive((gaddr)mgr)) {
        return event;
    }

    const int modal = openrac_mp_ui_modal(g_ui);
    if (g_create_parent && g_owner != SCREEN_FIND) {
        const int return_to_parent = g_screen == g_create_parent && !modal && !event;
        g_create_parent = 0;
        if (return_to_parent) {
            return create_game((gaddr)mgr);
        }
    }
    if (g_owner == SCREEN_CREATE) {
        create_policy();
    }

    /* func_L39_006B2120 wraps at 6 even when the eighth command is enabled. */
    if (!modal && g_owner == SCREEN_HUB && (event == GAME_DOWN || event == GAME_UP)
        && GREF(int32_t, widget(g_screen, 7) + WIDGET_MODE) >= MODE_PICKED) {
        const int focus = GREF(int32_t, g_screen + SCREEN_FOCUS);
        if ((focus == 6 && event == GAME_DOWN) || (focus == 0 && event == GAME_UP)
            || (focus == 7 && event == GAME_DOWN)) {
            mp_func_L39_0068B2F8((int)g_screen, focus == 7 ? 0 : 7, 0);
            mp_func_L39_00688340(SOUND_MOVE, 0, 0);
            return 0;
        }
    }
    if (!modal && unavailable_service(event)) {
        if (mp_net_log()) {
            rac3_mp_log(
                "[info] rac3: ui drop=unavailable screen=%d focus=%d client=%d\n",
                g_owner,
                GREF(int32_t, g_screen + SCREEN_FOCUS),
                rac3_room_my_client()
            );
        }
        mp_func_L39_00688340(SOUND_DENIED, 0, 0);
        return 0;
    }

    if (g_bound == SCREEN_STAGING) {
        const gaddr pressed = (gaddr)pad + PAD_PRESSED;
        const int circle = (GREF(uint32_t, pressed) & PAD_CIRCLE) != 0;

        /* func_L39_006C30A0 also reads the raw edge. A native modal owns that edge too. */
        if (modal || !staging_input((gaddr)mgr)) {
            GREF(uint32_t, pressed) &= ~(uint32_t)PAD_CIRCLE;
            if (!modal) {
                return 0;
            }
        } else if ((event == GAME_CIRCLE || circle) && rac3_room_toggle_ready()) {
            GREF(uint32_t, pressed) &= ~(uint32_t)PAD_CIRCLE;
            return 0;
        } else if (room_start(mgr, &event)) {
            return event;
        }
    }

    /* A modal screen takes every event; else only a native screen with the cursor reads them. */
    if (!modal && (g_bound < 0 || !native_focused())) {
        return staging_move(event);
    }

    const int mapped = native_event(event);

    /* An event the native screens do not read: the game's, unless a modal screen is up. */
    if (mapped == OPENRAC_MP_UI_NONE) {
        return modal ? 0 : event;
    }

    openrac_mp_ui_skin s = skin();
    openrac_mp_ui_outcome out;

    openrac_mp_ui_event(g_ui, &s, mapped, &out);

    /* An event the native screen did not use goes on to the game, never past a modal screen. */
    if (!out.consumed && !modal) {
        return staging_move(event);
    }

    /* A server button can only request the same transition as its pad equivalent. */
    if (!modal && out.action == OPENRAC_MP_UI_ACTION_GAME) {
        if (!strcmp(out.target, "create")) {
            return create_game((gaddr)mgr);
        }
        if (staging_input((gaddr)mgr)) {
            if (!strcmp(out.target, "leave")) {
                return GAME_TRIANGLE;
            }
            if (!strcmp(out.target, "start")) {
                int start = GAME_START;
                if (room_start(mgr, &start)) {
                    return start;
                }
                mp_func_L39_00688340(SOUND_DENIED, 0, 0);
                return 0;
            }
            if (!strcmp(out.target, "ready")) {
                mp_func_L39_00688340(rac3_room_toggle_ready() ? SOUND_SELECT : SOUND_DENIED, 0, 0);
                return 0;
            }
        }
    }
    if (room_action(&out)) {
        return 0;
    }

    /* Any other game action the native screen chose goes to the game's cursor. */
    if (out.action == OPENRAC_MP_UI_ACTION_GAME) {
        if (!modal && strcmp(out.target, "join") == 0
            && (g_bound == SCREEN_FIND || g_bound == SCREEN_CITY || g_bound == SCREEN_CLAN_LOBBY)) {
            return choose_game(out.row_key);
        }

        if (mp_net_log()) {
            rac3_mp_log("[info] rac3: ui drop=action screen=%d action=%s\n", g_bound, out.target);
        }
        mp_func_L39_00688340(SOUND_DENIED, 0, 0);
        return 0;
    }

    /* A server's action goes to the server; its extra screen opens in the game's boxes. */
    if (out.action == OPENRAC_MP_UI_ACTION_SERVER) {
        rac3_mp_net_ui_action(out.target, out.value);
    } else if (out.action == OPENRAC_MP_UI_ACTION_OPEN) {
        queue_box(BOX_SCREEN, 0, out.target);
    }

    return 0;
}

/* The staging room's per-frame check (func_L39_006C30A0 in L39_006C20B0.c, which its event handler
 * runs before it reads the START byte): the game enables the host's START when the ready players
 * it counts, slots 1 to 7 and itself, are all the players (GameSettings +0x178). In the room the
 * byte (screen +0x2A8) is the room's: every joiner of every slot ready. */
int mp_func_L39_006C30A0(gaddr screen_object) {
    const int result = mp_func_L39_006C30A0__game(screen_object);

    /* func_L39_006C20B0 rewrites all eight widget modes on each update. Keep the
     * anchor selectable through the game's subsequent focus repair. */
    if (g_bound == SCREEN_STAGING && (gaddr)screen_object == g_screen) {
        GREF(int32_t, widget(g_screen, STAGING_NAME_WIDGET) + WIDGET_MODE) = MODE_PICKED;
    }

    /* Only the host's room enables START; without a room the game's own check stands. */
    if (GREF(gaddr, GAME_SETTINGS) == 0 || !rac3_room_is_host()) {
        return result;
    }

    const int ready = rac3_room_ready_count(), count = rac3_room_count();

    GREF(uint8_t, (gaddr)screen_object + STAGING_START_ENABLED) = ready == count;
    static int last = -1;

    /* The count is logged only when it changes. */
    if (ready != last) {
        last = ready;
        rac3_mp_log(
            "[info] rac3: room: %d ready of %d players: START %s\n",
            ready,
            count,
            ready == count ? "enabled" : "greyed"
        );
    }

    return result;
}

/* func_L39_006AAA08 still owns USB Return and Escape, including the
 * caller's buffer, its result flag and the manager's pop request. */
static void keyboard_typing(gaddr mgr) {
    static uint32_t last_tick;
    gaddr screen = 0;
    const openrac_input* in = openrac_mp_ui_input();
    if (top_screen(mgr, &screen) != SCREEN_KEYBOARD || !input_active(in)) {
        end_edit();
        return;
    }
    const mpui_edit e = keyboard_edit(screen);
    const int length = GREF(int32_t, screen + EDIT_LENGTH);
    if (length < 0 || length >= EDIT_BYTES || (int)strnlen(e.text, EDIT_BYTES) != length) {
        end_edit();
        return;
    }
    openrac_game_text_input(1);
    if (g_edit.owner != screen || g_edit.caret > length || g_edit.anchor > length) {
        g_edit.owner = screen;
        g_edit.height = 0;
        g_edit.selecting = 0;
        mpui_move(e, length, 0);
    }
    if (last_tick == in->tick) {
        return;
    }
    last_tick = in->tick;
    if ((in->keys[0xE0] | in->keys[0xE4] | in->keys[0xE3] | in->keys[0xE7]) & OPENRAC_KEY_HELD
        && key_edge(in, 0x04)) {
        keyboard_key(screen, MPUI_ALL, 0);
    }
    if (key_edge(in, 0x50)) {
        keyboard_key(screen, MPUI_LEFT, shift_held(in));
    }
    if (key_edge(in, 0x4F)) {
        keyboard_key(screen, MPUI_RIGHT, shift_held(in));
    }
    if (key_edge(in, 0x4A)) {
        keyboard_key(screen, MPUI_HOME, shift_held(in));
    }
    if (key_edge(in, 0x4D)) {
        keyboard_key(screen, MPUI_END, shift_held(in));
    }
    if (key_edge(in, 0x4C)) {
        keyboard_key(screen, MPUI_DELETE, 0);
    }
    char paste[801];
    if (g_ui && openrac_mp_ui_take_paste(g_ui, screen, paste, sizeof paste)) {
        for (const char* p = paste; *p;) {
            uint32_t code;
            const int n = mpui_character(p, &code);
            if (n) {
                keyboard_character(screen, code);
            }
            p += n ? n : 1;
        }
    }
    memset(G(KEYBOARD_KEYS), 0, 4 * (KEYBOARD_KEYS_MAX + 1));
    for (int i = 0; i < KEYBOARD_KEYS_MAX; ++i) {
        uint32_t code;
        if (openrac_game_text_take(&code, 1) != 1) {
            break;
        }
        if (code == 10 || code == 27) {
            GREF(int32_t, KEYBOARD_KEYS) = 1;
            GREF(uint32_t, KEYBOARD_KEYS + 4u) = code;
            break;
        }
        if (code == 8) {
            keyboard_key(screen, MPUI_BACKSPACE, 0);
        } else if (code != 9) {
            /* Tab moves focus. Never insert controls as text. */
            keyboard_character(screen, code);
        }
    }
}

/* The manager's screen-change requests (func_L39_00686E40 applies them; 0x2D is none): a box asked
 * for while one is pending would be passed over by it, so the box waits a frame. */
#define MGR_REQUESTS 0x284u
#define MGR_NO_REQUEST 0x2D
#define MGR_BACK 0x2C

/* ---- A server's extra screens, in the game's boxes ----
 *
 * An extra screen of a server's description (an `open:` button) holds texts, buttons and choices
 * (mpui/description.cpp refuses a table on one). The game has a form for each: its texts go in the
 * message box under the screen's title, with OK; its buttons and choices in the titled list the
 * lobby picks from (menus[37], func_L39_00687800, as the game's TYPE list uses it, func_L39_006B2120:
 * the title, the entries' texts, their count and the entry selected first; it returns the entry
 * chosen, or -1 for Triangle). A choice shows "NAME: VALUE" and opens a second list of its values;
 * a pick sends the server its value and the screen's list comes back. A server button sends its
 * action and closes the screen; an `open:` one goes on to that screen; a back button is the list's
 * Triangle. */
#define LIST_ENTRIES 24    /* a screen's items at most (mpui/description.cpp) */
#define LIST_BYTES 0x1000u /* the pointers, a title and every entry at their longest */
#define LIST_HOPS 8        /* `open:` steps followed from one screen */
#define CHOICE_MEMORY 16

static gaddr g_list; /* the list's texts in game memory: the pointers, the title, then the texts */

static struct {
    char key[64];
    int value;
} g_choices[CHOICE_MEMORY]; /* a server choice's last value picked, by key, for this session */

static int g_choice_count;
static int32_t g_choice_session;

/* The value choice `key` shows: the last picked this session, else the description's. */
static int choice_value(const char* key, int fallback) {
    if (g_choice_session != rac3_mp_net_session()) {
        g_choice_session = rac3_mp_net_session();
        g_choice_count = 0;
    }
    for (int i = 0; i < g_choice_count; i++) {
        if (!strcmp(g_choices[i].key, key)) {
            return g_choices[i].value;
        }
    }
    return fallback;
}

static void remember_choice(const char* key, int value) {
    int i = 0;
    while (i < g_choice_count && strcmp(g_choices[i].key, key)) {
        i++;
    }
    if (i == CHOICE_MEMORY) {
        memmove(g_choices, g_choices + 1, sizeof g_choices[0] * (CHOICE_MEMORY - 1));
        i = CHOICE_MEMORY - 1;
    } else if (i == g_choice_count) {
        g_choice_count++;
    }
    snprintf(g_choices[i].key, sizeof g_choices[i].key, "%s", key);
    g_choices[i].value = value;
}

/* Copies `text` to game memory at `at`, cut short of `end`; returns the bytes used. */
static gaddr put_text_at(gaddr at, gaddr end, const char* text) {
    const size_t room = at < end ? (size_t)(end - at) : 0;
    const size_t length = room ? strnlen(text, room - 1) : 0;
    if (room) {
        memcpy(G(at), text, length);
        GREF(uint8_t, at + length) = 0;
    }
    return (gaddr)(room ? length + 1 : 0);
}

/* Puts `title` and the `n` texts in game memory (cut to fit; a server's UTF-8 made printable, text
 * already in the game's encoding, `game`, as it is) and shows the game's list with entry `first`
 * selected. Returns the entry picked, -1 for none. */
static int list_box(
    gaddr mgr, const char* title, const char* const* texts, int n, int first, int game
) {
    if (g_list == 0) {
        g_list = openrac_guest_static(LIST_BYTES);
    }
    gaddr at = g_list + 4u * LIST_ENTRIES;
    const gaddr end = g_list + LIST_BYTES;
    char line[128];

    if (game) {
        snprintf(line, sizeof line, "%s", title);
    } else {
        printable_text(title, line, sizeof line);
    }
    const gaddr title_at = at;
    at += put_text_at(at, end, line);
    for (int i = 0; i < n && i < LIST_ENTRIES; i++) {
        if (game) {
            snprintf(line, sizeof line, "%s", texts[i]);
        } else {
            printable_text(texts[i], line, sizeof line);
        }
        GREF(gaddr, g_list + 4u * (gaddr)i) = at;
        at += put_text_at(at, end, line);
    }
    return mp_func_L39_00687800((int)mgr, (int)title_at, (int)g_list, n, first);
}

/* Player Details over the staging room is the game's full screen. The manager opens a screen asked
 * for as a popup (+0x28C, func_L39_00687268) with its popup byte set, and a popup's panels, lines
 * and highlight all fall on the one element it makes for itself (func_L39_0068A6D0,
 * func_L39_0068A4A8, func_L39_00689F00): the card's five framed panels, its rows' lines and its
 * highlight bar would collapse into one box. Every screen the game itself opens the card from (the
 * hub's buddies, BUDDIES, a clan, GAME INFO, a city) pushes it as a full screen (+0x284). So the
 * card leaves (its method +0xF0) and enters again (+0xEC) without the popup byte, as the manager
 * enters a pushed screen; it stays a popup over the room, which keeps its update. Its entry
 * dresses the shared frame (mp_menu_frame_reset and its panels) and takes the six shared ids at 152
 * from the room: they and the room's frame come back when the card closes (staging_frame). */
static struct {
    int full;
    int32_t busy[FRAME_BUSY_COUNT];
} g_card_frame;

static void card_full_screen(gaddr mgr) {
    const int top = GREF(int32_t, mgr + MGR_POPUP);
    if (!g_details.staging || g_card_frame.full || !g_details.screen
        || (unsigned)top >= (MGR_IDS - MGR_SCREENS) / 4u
        || GREF(int32_t, mgr + MGR_IDS + 4u * (gaddr)top) != SCREEN_DETAILS
        || GREF(gaddr, mgr + MGR_SCREENS + 4u * (gaddr)top) != g_details.screen
        || !GREF(uint8_t, g_details.screen + SCREEN_POPUP)) {
        return;
    }
    const gaddr screen = g_details.screen;
    const gaddr methods = GREF(gaddr, screen + WIDGET_TABLE);
    for (gaddr i = 0; i < FRAME_BUSY_COUNT; ++i) {
        g_card_frame.busy[i] = GREF(int32_t, FRAME_IDS + 4u * (FRAME_BUSY + i));
    }
    GFN(int (*)(int), GREF(gaddr, methods + METHOD_LEAVE))((int)screen);
    GREF(uint8_t, screen + SCREEN_POPUP) = 0;
    GFN(int (*)(int), GREF(gaddr, methods + METHOD_ENTER))((int)screen);
    g_card_frame.full = 1;
}

/* The staging room's frame again after the card, as mp_staging_open (func_L39_006C0F38) dresses it:
 * the shared frame reset, STAGING with its footers, its five panels (the host's name, the map and
 * mode, INVITE PLAYER and START, the map's picture, the players) and the line between INVITE
 * PLAYER and START; the players' lines come from func_L39_006C3AA8, which the room's byte asks to
 * lay them again. Both discs' entries pass the same numbers. */
static void staging_frame(gaddr mgr) {
    static const float panels[5][4] = {
        {0.5f, 0.163f, 0.825f, 0.05f},
        {0.287f, 0.248f, 0.4f, 0.104f},
        {0.287f, 0.366f, 0.4f, 0.118f},
        {0.704f, 0.31f, 0.42f, 0.23f},
        {0.5f, 0.648f, 0.825f, 0.432f},
    };
    const int current = GREF(int32_t, mgr + MGR_CURRENT);
    if (!g_card_frame.full) {
        return;
    }
    g_card_frame.full = 0;
    for (gaddr i = 0; i < FRAME_BUSY_COUNT; ++i) {
        GREF(int32_t, FRAME_IDS + 4u * (FRAME_BUSY + i)) = g_card_frame.busy[i];
    }
    if ((unsigned)current >= (MGR_IDS - MGR_SCREENS) / 4u
        || GREF(int32_t, mgr + MGR_IDS + 4u * (gaddr)current) != SCREEN_STAGING) {
        return;
    }
    const gaddr room = GREF(gaddr, mgr + MGR_SCREENS + 4u * (gaddr)current);
    GFN(int (*)(int), FN_FRAME_RESET)(0);
    GFN(int (*)(int, int), FN_TITLE)((int)room, mp_func_L39_0059A970(0xFF4));
    GFN(int (*)(int, int), FN_FOOTER_LEFT)((int)room, mp_func_L39_0059A970(0x124));
    GFN(int (*)(int, int), FN_FOOTER_RIGHT)((int)room, mp_func_L39_0059A970(0xCD5));
    for (int n = 0; n < 5; ++n) {
        GFN(int (*)(int, int, int, float, float, float, float), FN_PANEL)(
            (int)room, n, FRAME_COLOUR, panels[n][0], panels[n][1], panels[n][2], panels[n][3]
        );
    }
    mp_func_L39_0068A4A8((int)room, 0, 1, FRAME_COLOUR, 0.287f, 0.365f, 0.048999995f, 0.38f);
    GREF(uint8_t, room + STAGING_REFRESH) = 1;
}

/* The staging room's map picture, the room being the screen shown, or 0. */
static gaddr staging_picture(gaddr mgr) {
    const int current = GREF(int32_t, mgr + MGR_CURRENT);
    if ((unsigned)current >= (MGR_IDS - MGR_SCREENS) / 4u
        || GREF(int32_t, mgr + MGR_IDS + 4u * (gaddr)current) != SCREEN_STAGING) {
        return 0;
    }
    const gaddr room = GREF(gaddr, mgr + MGR_SCREENS + 4u * (gaddr)current);
    return room ? widget(room, STAGING_PICTURE) : 0;
}

/* func_L39_006BBD80 opens Player Details on the city stack. Over staging it is
 * a modal, so the room keeps updating underneath it and START can dismiss it
 * through the manager's ordinary Back request. No following from the room.
 *
 * The card's picture is a single one too: with the room's map in slot 0 it would stream into the
 * slot that has no buffer and stay blank (see PICTURE_SLOT). Every screen the game opens the card
 * from leaves when the card is pushed, its picture freed with it; the room stays, so its picture
 * gives the slot up for the card's time and streams again afterwards, as its create would. */
static void staging_card(gaddr mgr) {
    const gaddr screen = GREF(gaddr, mgr + MGR_DETAILS);
    const struct openrac_chat_member* player = mp_card_player(g_target.session);
    if (!screen || !live_target(&g_target) || !player || player->client != g_target.client) {
        return;
    }
    gaddr picture = staging_picture(mgr);
    if (picture && GREF(int32_t, picture + PICTURE_SLOT) >= 0) {
        GFN(void (*)(int), FN_PICTURE_RELEASE)((int)picture);
    }
    select_card(screen, player, 1);
    mp_func_L39_006B5288((int)screen, player->game_id, 0);
    mp_func_L39_00687268((int)mgr, SCREEN_DETAILS);
    staging_frame(mgr);
    memset(&g_details, 0, sizeof g_details);

    /* The room's picture again, in the slot the card's left. */
    picture = staging_picture(mgr);
    if (picture && GREF(int32_t, picture + PICTURE_SLOT) != 0) {
        if (GREF(int32_t, picture + PICTURE_SLOT) >= 0) {
            GFN(void (*)(int), FN_PICTURE_RELEASE)((int)picture);
        }
        if (GREF(int32_t, picture + PICTURE_IDS) >= 0
            && GREF(uint32_t, picture + PICTURE_IMAGE) < PICTURES) {
            GFN(void (*)(int), FN_PICTURE_STREAM)((int)picture);
        }
    }
}

/* Shows the server's extra screen `first` (see above), following its `open:` buttons. */
static void show_screen(gaddr mgr, const char* first) {
    char id[64], title[64];
    snprintf(id, sizeof id, "%s", first);

    for (int hop = 0; hop < LIST_HOPS; hop++) {
        const char* named = g_ui ? openrac_mp_ui_screen_title(g_ui, id) : NULL;
        if (named == NULL) {
            return;
        }
        snprintf(title, sizeof title, "%s", named);

        /* The texts, one line each (the game's line break, 1, between), and the list's items. */
        char text[BOX_TEXT_BYTES] = "", line[BOX_TEXT_BYTES];
        int entries[LIST_ENTRIES], n = 0;
        openrac_mp_ui_item item;
        for (int i = 0; openrac_mp_ui_screen_item(g_ui, id, i, &item); i++) {
            if (item.kind == OPENRAC_MP_UI_ITEM_TEXT && item.label[0] != 0) {
                const size_t used = strlen(text);
                printable_text(item.label, line, sizeof line);
                snprintf(text + used, sizeof text - used, "%s%s", used ? "\x01" : "", line);
            } else if (n < LIST_ENTRIES
                       && (item.kind == OPENRAC_MP_UI_ITEM_CHOICE
                           || (item.kind == OPENRAC_MP_UI_ITEM_BUTTON
                               && (item.action == OPENRAC_MP_UI_ACTION_SERVER
                                   || item.action == OPENRAC_MP_UI_ACTION_OPEN)))) {
                entries[n++] = i;
            }
        }
        if (text[0] != 0 || n == 0) {
            printable_text(title, (char*)G(g_box_text), 64);
            snprintf((char*)G(g_box_text + 64u), BOX_TEXT_BYTES - 64u, "%s", text);
            const int titled = GREF(uint8_t, g_box_text) != 0;
            message_box(
                mgr,
                titled ? g_box_text : g_box_text + 64u,
                titled && text[0] ? g_box_text + 64u : 0,
                BOX_OK,
                strlen(text) > BOX_LONG
            );
        }

        /* The list until a button is chosen or the player backs out. */
        int selected = 0;
        while (n > 0) {
            char labels[LIST_ENTRIES][80];
            const char* texts[LIST_ENTRIES];
            for (int e = 0; e < n; e++) {
                if (!openrac_mp_ui_screen_item(g_ui, id, entries[e], &item)) {
                    return; /* a new description took the screen away */
                }
                const char* value =
                    item.kind == OPENRAC_MP_UI_ITEM_CHOICE
                        ? openrac_mp_ui_screen_choice(
                              g_ui, id, entries[e], choice_value(item.target, item.value)
                          )
                        : NULL;
                if (value != NULL) {
                    snprintf(labels[e], sizeof labels[e], "%s: %s", item.label, value);
                } else {
                    snprintf(labels[e], sizeof labels[e], "%s", item.label);
                }
                texts[e] = labels[e];
            }
            selected = list_box(mgr, title, texts, n, selected, 0);
            if (selected < 0 || selected >= n
                || !openrac_mp_ui_screen_item(g_ui, id, entries[selected], &item)) {
                return;
            }
            if (item.kind == OPENRAC_MP_UI_ITEM_CHOICE) {
                char key[64], name[64];
                const char* values[16];
                char copies[16][64];
                const int count = item.choices < 16 ? item.choices : 16;
                if (count == 0) {
                    continue;
                }
                snprintf(key, sizeof key, "%s", item.target);
                snprintf(name, sizeof name, "%s", item.label);
                for (int c = 0; c < count; c++) {
                    const char* v = openrac_mp_ui_screen_choice(g_ui, id, entries[selected], c);
                    snprintf(copies[c], sizeof copies[c], "%s", v ? v : "");
                    values[c] = copies[c];
                }
                const int shown = choice_value(key, item.value);
                const int value =
                    list_box(mgr, name, values, count, shown >= 0 && shown < count ? shown : 0, 0);
                if (value >= 0 && value < count) {
                    remember_choice(key, value);
                    rac3_mp_net_ui_action(key, value);
                }
                continue;
            }
            if (item.action == OPENRAC_MP_UI_ACTION_SERVER) {
                rac3_mp_net_ui_action(item.target, 0);
                return;
            }
            snprintf(id, sizeof id, "%s", item.target); /* open: the next screen */
            break;
        }
        if (n == 0) {
            return;
        }
    }
}

/* func_L39_006AA0F0 selects the disc's keyboard page. Save the printable keys
 * before the map replaces level 39, in the order of its four rows. Convert
 * them through the same alphabet as func_L39_006DA090. No guest pointers
 * or keyboard events survive the program change. */
#define CHAT_KEYS RAC3_MADDR(0x004B0A98u)

static void remember_keyboard(void) {
    static const uint8_t order[] = {26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 43, 44, 16, 22, 4,
                                    17, 19, 24, 20, 8,  14, 15, 41, 42, 0,  18, 3,  5,  6,  7,
                                    9,  10, 11, 39, 40, 25, 23, 2,  21, 1,  13, 12, 36, 37, 38};
    /* As in options.c, the console puts Spanish before German. The game
     * reverses them. Screen 19 uses English for unknown languages. */
    static const uint8_t tables[] = {0, 0, 1, 3, 2, 4};
    struct openrac_match_hud* hud = &openrac_online.hud;
    const unsigned language = (unsigned)openrac_game_language;
    const int table = language < sizeof tables ? tables[language] : 0;
    mp_func_L39_00595020();
    for (int c = 0xA1; c < 256; c++) {
        const int code = mp_func_L39_00595430(c);
        hud->glyphs[c] = code > 32 && (code < 127 || (code & 0x8000)) ? (uint16_t)code : 0;
    }
    GFRAME(buf, 32);
    /* func_L39_006A77A0 on NTSC-U has no accented English pages. */
#ifdef RAC3_NTSC
    static const uint8_t pages[] = {2, 3, 3, 3, 4};
#else
    static const uint8_t pages[] = {4, 3, 3, 3, 4};
#endif
    hud->pages = pages[table];
    for (int page = 0; page < hud->pages; page++) {
        for (int key = 0; key < 45; key++) {
            const gaddr at = CHAT_KEYS + 520u * table + 10u * order[key] + 2u * page;
            const unsigned c = GREF(uint16_t, at);
            const unsigned glyph = c < 127 ? c : c < 256 ? hud->glyphs[c] : 0;
            char* out = hud->keys[page][key];
            memset(out, 0, 4);
            if (glyph > 32) {
                GREF(uint8_t, buf) = glyph > 255 ? (uint8_t)(glyph >> 8) : (uint8_t)glyph;
                GREF(uint8_t, buf + 1) = glyph > 255 ? (uint8_t)glyph : 0;
                GREF(uint8_t, buf + 2) = 0;
                mp_func_L39_005958A0((int)buf + 8, (int)buf, 2);
                memcpy(out, G(buf + 8), 3);
            }
        }
    }
}

/* Reuse the city's keyboard (func_L39_006BBD80) and the game's titled list. Screen 19
 * copies the text back only on acceptance. Either popup can outlive its party or the
 * start of the match, so check the room again before sending anything. */
static void room_chat(gaddr mgr) {
    const int32_t session = openrac_online.session, host = openrac_online.host;
    const gaddr entry = g_box_text + 64u;
    int quick = -1;
    if (openrac_online.room_chat.quick) {
        if (!openrac_online.extended || !GREF(gaddr, mgr + MGR_LIST_BOX)) {
            return;
        }
        char labels[8][64];
        const char* items[9];
        for (int i = 0; i < 8; i++) {
            const int id = openrac_online.room_chat.order[i];
            mp_text_game(labels[i], sizeof labels[i], openrac_online.quick[id]);
            items[i] = labels[i];
        }
        /* The game's words: Chat (0xF86) over the phrases, then Chat Message (0xF84) for the
         * keyboard. */
        items[8] = game_text(0xF84);
        const int n = openrac_game_option("game_quick_only", 0) ? 8 : 9;
        const int pick = list_box(mgr, game_text(0xF86), items, n, 0, 1);
        if (pick < 0 || pick >= n || !staging_input(mgr) || session != openrac_online.session
            || host != openrac_online.host) {
            return;
        }
        if (pick < 8) {
            quick = openrac_online.room_chat.order[pick];
        }
    }
    if (quick < 0) {
        put_text_at(g_box_text, entry, game_text(0xF84));
        GREF(uint8_t, entry) = 0;
        mp_func_L39_00687450((int)mgr, (int)g_box_text, (int)entry, 0, 0x3E, 0, 0);
    }
    if (!openrac_online.active || session != openrac_online.session || host != openrac_online.host
        || !rac3_room_active() || !staging_input(mgr)) {
        return;
    }
    /* func_L39_006DA090 converts the game's glyphs to UTF-8 for its public send.
     * Leave room for the keyboard's 0xC8-byte buffer and the expanded line. */
    const gaddr utf8 = entry + 0x100u;
    if (quick < 0) {
        if (!GREF(uint8_t, entry)) {
            return;
        }
        mp_func_L39_005958A0((int)utf8, (int)entry, 0x40);
    }
    if (!openrac_online.send(0, quick, quick < 0 ? (const char*)G(utf8) : NULL)) {
        mp_func_L39_00688340(SOUND_DENIED, 0, 0);
    }
}

/* func_L39_006A3AB0 uses text 0x1183 and the masked 16-character keyboard.
 * It can pump a disconnect or city change. Keep its input separate from queued
 * notices and pause only the original Medius wait timed by func_L39_006D8AD8. */
void rac3_mp_ui_channel_password(void) {
    static gaddr entry;
    static int active;
    const gaddr mgr = GREF(gaddr, SCREEN_MANAGER);
    if (active || g_room_box || !mgr || GREF(int32_t, mgr + MGR_POPUP) >= 0
        || !GREF(gaddr, mgr + 0xB0)) {
        return;
    }
    const unsigned token = mp_filters_keyboard_begin();
    if (!token) {
        return;
    }
    active = 1;
    if (!entry) {
        entry = openrac_guest_static(MP_PASSWORD_BYTES + 1);
    }
    memset(G(entry), 0, MP_PASSWORD_BYTES + 1);
    const gaddr context = GREF(gaddr, LOBBY_CONTEXT);
    const uint32_t start = context ? GREF(uint32_t, context + 8) : 0;
    const uint32_t before = (uint32_t)mp_func_L39_0067CEA0();
    mp_func_L39_00687450((int)mgr, mp_func_L39_0059A970(0x1183), (int)entry, 0, 0x11, 1, 0);
    if (start && context == GREF(gaddr, LOBBY_CONTEXT) && GREF(uint8_t, context + 1)
        && start == GREF(uint32_t, context + 8)) {
        GREF(uint32_t, context + 8) += (uint32_t)mp_func_L39_0067CEA0() - before;
    }
    mp_filters_keyboard_end(token, (const char*)G(entry));
    memset(G(entry), 0, MP_PASSWORD_BYTES + 1);
    active = 0;
}

/* Shows the first queued box, if the game could raise one of its own now (see "The game's message
 * box" above): the lobby's manager up, its box made, no popup and no screen change pending; in the
 * staging room only boxes the player asked for, and none once the match is starting. Runs the box
 * (and any box its answer leads to) to its end. */
static void show_boxes(gaddr mgr) {
    /* Closing an overlay re-enters the manager before the modal call
     * returns. Finish validating its target before considering another. */
    if (g_room_box) {
        return;
    }
    /* A waiting network notice stays queued until we leave staging. A player action
     * already in the queue has priority over a simultaneous chat shortcut. */
    const int chat = openrac_online.room_chat.pending && openrac_online.staging
                     && (!g_box_count || g_boxes[0].network);
    openrac_online.room_chat.pending = 0;
    const int permission = openrac_online.hud.permission == 1 && !g_box_count && !chat && g_ui
                           && !openrac_mp_ui_modal(g_ui);
    const int32_t locked = mp_filters_prompt();
    if ((!g_box_count && !chat && !permission && !locked) || mgr == 0
        || mgr != GREF(gaddr, SCREEN_MANAGER) || GREF(int32_t, mgr + MGR_POPUP) >= 0
        || GREF(gaddr, mgr + MGR_MESSAGE_BOX) == 0) {
        return;
    }
    for (gaddr n = 0; n < 3u; n++) {
        if (GREF(int32_t, mgr + MGR_REQUESTS + 4u * n) != MGR_NO_REQUEST) {
            return;
        }
    }

    gaddr screen = 0;
    const int id = rac3_mp_ui_screen(&screen);
    if (permission) {
        if (!interactive(mgr)
            || (id != SCREEN_HUB && id != SCREEN_CITY && id != SCREEN_CLAN_LOBBY
                && !staging_input(mgr))) {
            return;
        }
        openrac_online.hud.permission = 2;
        /* The disc has no words for a microphone: a short line in the game's manner. */
        queue_box(
            BOX_NOTICE,
            0,
            "Microphone access denied. Please allow microphone access in your system settings "
            "to talk."
        );
    }
    const box_request* first = &g_boxes[0];
    if (id < 0 || (chat && id != SCREEN_STAGING)
        || (id == SCREEN_STAGING
            && ((!chat && first->network) || rac3_room_phase() != RAC3_ROOM_STAGING))) {
        return;
    }
    if (g_box_text == 0) {
        g_box_text = openrac_guest_static(BOX_TEXT_BYTES);
    }
    if (locked) {
        rac3_mp_ui_channel_password();
        return;
    }
    if (chat) {
        g_room_box = 1;
        openrac_online.staging = 0;
        room_chat(mgr);
        g_room_box = 0;
        return;
    }

    /* Taken off the queue first: the box runs the manager's update (this function) every frame. */
    const box_request box = *first;
    memmove(g_boxes, g_boxes + 1, sizeof g_boxes[0] * (size_t)(--g_box_count));

    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: ui box kind=%d screen=%d game_text=0x%X text=%s\n",
            box.kind,
            id,
            (unsigned)box.game_text,
            box.text
        );
    }
    if (box.kind == BOX_NOTICE && box.game_text) {
        /* The game's own text, from its text table (text_get), as its lobby errors are shown. A
         * line of the port's goes under it, the second text the box joins after a blank line (as
         * the kick's "Are you sure?" goes under its name, func_L39_006C1730). */
        gaddr detail = 0;
        if (box.text[0]) {
            snprintf((char*)G(g_box_text), BOX_TEXT_BYTES, "%s", box.text);
            detail = g_box_text;
        }
        g_room_box = id == SCREEN_STAGING;
        message_box(mgr, (gaddr)mp_func_L39_0059A970(box.game_text), detail, BOX_OK, 0);
        g_room_box = 0;
    } else if (box.kind == BOX_NOTICE) {
        snprintf((char*)G(g_box_text), BOX_TEXT_BYTES, "%s", box.text);
        g_room_box = id == SCREEN_STAGING;
        /* An operator's warning or maintenance notice takes the tall layout of the game's server
         * messages whatever its length; an information notice is sized as any other. A notice
         * with an action asks YES/NO in the same box: only YES sends it (never its arrival). */
        const int tall = box.network
                         && (strlen(box.text) > BOX_LONG || box.notice == NOTICE_WARNING
                             || box.notice == NOTICE_MAINTENANCE);
        const int pressed =
            message_box(mgr, g_box_text, 0, box.action[0] ? BOX_YES | BOX_NO : BOX_OK, tall);
        g_room_box = 0;
        if (box.action[0] && mp_net_log()) {
            rac3_mp_log(
                "[info] rac3: ui notice action=%s choice=%s\n",
                box.action,
                pressed == BOX_YES ? "yes" : "no"
            );
        }
        if (box.action[0] && pressed == BOX_YES) {
            rac3_mp_net_ui_action(box.action, 0);
        }
    } else if (box.kind == BOX_SCREEN) {
        if (GREF(gaddr, mgr + MGR_LIST_BOX) != 0) {
            show_screen(mgr, box.text);
        }
    } else if (box.kind == BOX_CARD) {
        if (id == SCREEN_STAGING && staging_input(mgr)) {
            g_room_box = 1;
            staging_card(mgr);
            g_room_box = 0;
        }
    } else if (box.kind == BOX_PLAYER_EDIT) {
        /* The player's own team and skin, for the slot still theirs. */
        if (id == SCREEN_STAGING && GREF(gaddr, mgr + MGR_SKIN_PICKER) != 0
            && live_target(&g_target) && g_target.own) {
            g_room_box = 1;
            edit_player(mgr);
            g_room_box = 0;
        }
    } else if (id == SCREEN_STAGING && host_target()) {
        /* The host's player menu or kick, for the player still in that slot. */
        g_room_box = 1;
        if (box.kind == BOX_PLAYER_MENU && GREF(gaddr, mgr + MGR_CHOICE_BOX) != 0) {
            player_menu(mgr);
        } else {
            ask_kick(mgr);
        }
        g_room_box = 0;
    }
}

static void screen_update(gaddr mgr);

/* Player Details over the staging room runs in func_L39_00687268's own loop (staging_card), which
 * updates the manager and the network but not the level's picture streams: the card's picture
 * would wait there for ever, blank. While it is up, its manager update moves them on once a frame,
 * as the level's main loop does. */
static void card_pictures(void) {
    gaddr group = PICTURE_GROUP;
    if (GREF(int32_t, group + 4u) == 0) {
        group = (gaddr)GFN(int (*)(int), FN_GROUP_AT)((int)group);
    }
    GFN(int (*)(int), FN_GROUP_UPDATE)((int)group);
}

/* The screen manager's update (func_L39_006862D0, L39_006862D0.c): afterwards, the native screen
 * follows the game's, then a queued box is shown (show_boxes). */
void mp_func_L39_006862D0(gaddr mgr) {
    /* START closes a box the port opened over the staging room, as Triangle would (the request
     * 0x2C, back, that the picker's own update makes, func_L39_006CBC70), before the map loads. */
    if (g_room_box && rac3_room_phase() != RAC3_ROOM_STAGING && GREF(int32_t, mgr + MGR_POPUP) >= 0
        && GREF(int32_t, mgr + MGR_REQUESTS) == MGR_NO_REQUEST) {
        GREF(int32_t, mgr + MGR_REQUESTS) = MGR_BACK;
    }
    if (g_ui) {
        card_full_screen((gaddr)mgr);
    }
    if (g_card_frame.full) {
        card_pictures();
    }
    screen_update(mgr);
    show_boxes(mgr);
}

/* Before the game's update, the keys typed go to the game's on-screen keyboard (keyboard_typing).
 * After it, reads the manager's current screen and top popup (MGR_*), the screen's widgets and, per
 * bound screen, the rows each fill_* function reads. */
static void screen_update(gaddr mgr) {
    sync_session();
    /* A receipt may arrive on a map. Only the lobby manager owns this
     * context. Deliver the denial through its original pending event slot. */
    if (g_action_denied && GREF(int32_t, mgr + MGR_POPUP) < 0) {
        const gaddr context = GREF(gaddr, LOBBY_CONTEXT);
        if (context && !GREF(int32_t, context + 0x14)) {
            GREF(int32_t, context + 0x14) = 1;
            g_action_denied = 0;
        }
    }
    keyboard_typing(mgr);
    g_manager_read = 0;
    mp_func_L39_006862D0__game(mgr);

    screen_log(mgr);

    /* Without memory there are no native screens; the game's run as ever. */
    if (!make_ui()) {
        return;
    }

    gaddr screen = 0;
    const int id = rac3_mp_ui_screen(&screen);
    g_hidden = GREF(int32_t, mgr + MGR_POPUP) >= 0;

    if (g_create_parent && (g_hidden || (id != SCREEN_FIND && screen != g_create_parent))) {
        g_create_parent = 0;
    }
    /* Even a game-only screen owns a valid highlight element for a modal screen. */
    const int lost_room = g_bound == SCREEN_STAGING && !rac3_room_active();
    const int joined = id == SCREEN_STAGING && g_bound < 0 && rac3_room_active();
    if (id != g_owner || screen != g_screen || lost_room || joined) {
        open_for(id, id >= 0 ? screen : 0);
        if (g_bound == SCREEN_STAGING && openrac_online.active) {
            remember_keyboard();
        }
    }
    grey_unavailable();
    /* Bind the live stack entry after the game has applied its requests.
     * A transition can replace the object in the same stack slot. */
    gaddr top;
    const int active = top_screen(mgr, &top);
    static gaddr previous;
    static int previous_id = -1;
    if (top != previous || active != previous_id) {
        if (mp_net_log()) {
            rac3_mp_log(
                "[info] rac3: ui bind client=%d screen=%d object=%08x focus=%d popup=%d\n",
                rac3_room_my_client(),
                active,
                top,
                top ? GREF(int32_t, top + SCREEN_FOCUS) : -1,
                g_hidden
            );
        }
        openrac_mp_ui_blur();
        previous = top;
        previous_id = active;
    }
    if (active != SCREEN_KEYBOARD || top != g_edit.owner) {
        end_edit();
    }
    if (active >= 0 && input_active(openrac_mp_ui_input())) {
        openrac_mp_ui_bind(g_ui, 39, top, active == SCREEN_KEYBOARD);
        if (active == SCREEN_KEYBOARD) {
            keyboard_layout(top);
        }
    } else {
        openrac_mp_ui_blur();
    }
    if (details_active((gaddr)mgr)) {
        dress_details();
    }
    openrac_online.staging = !g_room_box && staging_input(mgr);

    if (id == SCREEN_CREATE && g_screen != 0) {
        create_policy();
    }

    /* Close child dialogs on START, before loading a map over the screen objects. */
    if (g_bound == SCREEN_STAGING && rac3_room_phase() == RAC3_ROOM_STARTING
        && openrac_mp_ui_modal(g_ui)) {
        openrac_mp_ui_dismiss(g_ui);
    }

    trace_menu(mgr, 0);
    /* No native screen over this one. */
    if (g_bound < 0) {
        return;
    }

    /* Each bound screen reads its own rows. */
    if (g_bound == SCREEN_RESULTS) {
        fill_scores();
    } else if (g_bound == SCREEN_STAGING) {
        fill_players();
        fill_status();
    } else {
        fill_games(g_screen);
    }
}

/* 1 while the Player Details card (27) is open over the staging room (33), on top or under a
 * message box of its own. The card's panel is see-through, so the room's widgets (header, rows,
 * team dots, buttons) would print through its name and stats: the card is drawn alone over the
 * menu's backdrop. */
static int covered_staging(gaddr mgr) {
    const int32_t popup = GREF(int32_t, mgr + MGR_POPUP);
    const int32_t current = GREF(int32_t, mgr + MGR_CURRENT);
    const int32_t slots = (int32_t)((MGR_IDS - MGR_SCREENS) / 4u);
    if (popup < 0 || popup >= slots || current < 0 || current >= slots || !g_ui
        || GREF(int32_t, mgr + MGR_IDS + 4u * (gaddr)current) != SCREEN_STAGING
        || GREF(gaddr, mgr + MGR_SCREENS + 4u * (gaddr)current) == 0) {
        return 0;
    }
    for (int32_t level = current + 1; level <= popup; level++) {
        if (GREF(int32_t, mgr + MGR_IDS + 4u * (gaddr)level) == SCREEN_DETAILS) {
            return 1;
        }
    }
    return 0;
}

/* The manager's draw with every widget of the staging screen hidden, their modes back after. */
static void cover_staging_draw(gaddr mgr) {
    const gaddr screen =
        GREF(gaddr, mgr + MGR_SCREENS + 4u * (gaddr)GREF(int32_t, mgr + MGR_CURRENT));
    int32_t count = GREF(int32_t, screen + SCREEN_WIDGETS - 4u);
    if (count < 0 || count > 0x60) {
        count = 0;
    }
    int32_t saved[0x60];
    for (int n = 0; n < count; n++) {
        const gaddr w = widget(screen, n);
        saved[n] = w ? GREF(int32_t, w + WIDGET_MODE) : 0;
        if (w) {
            GREF(int32_t, w + WIDGET_MODE) = MODE_HIDDEN;
        }
    }
    mp_func_L39_00686768__game(mgr);
    for (int n = 0; n < count; n++) {
        const gaddr w = widget(screen, n);
        if (w) {
            GREF(int32_t, w + WIDGET_MODE) = saved[n];
        }
    }
}

/* The screen manager's draw (func_L39_00686768, L39_00686768.c), where each screen's draw method
 * runs and its widgets update their elements: the game widgets a native screen replaces are hidden
 * for it alone. */
void mp_func_L39_00686768(gaddr mgr) {
    if (g_ui) {
        card_full_screen((gaddr)mgr);
    }
    /* Nothing replaced while no native screen is up, or under a game popup. */
    if (g_ui && !g_hidden && retail_results() && interactive((gaddr)mgr)) {
        dress_badges();
    }
    if (g_ui && g_hidden && covered_staging((gaddr)mgr)) {
        cover_staging_draw(mgr);
        return;
    }
    if (g_ui == NULL || g_bound < 0 || g_hidden) {
        mp_func_L39_00686768__game(mgr);
        return;
    }

    gaddr widgets[HIDDEN_MAX];
    int32_t saved[HIDDEN_MAX];
    const int count = hide_replaced(widgets, saved);
    mp_func_L39_00686768__game(mgr);

    /* Their modes back, before the next update reads them. */
    for (int n = 0; n < count; n++) {
        GREF(int32_t, widgets[n] + WIDGET_MODE) = saved[n];
    }
}

/* The GUI elements' render (frontbin func_003B3158, level 39's copy L39_005D69C0): draws the 2D
 * elements every screen placed. The native screen is drawn twice, its highlight bar (the game's
 * own element) placed before the elements draw and its text printed after them, over the screen's
 * panels. */
int mp_func_L39_005D69C0(int a0) {
    /* Only with the lobby up and nothing over its screen. */
    if (g_ui != NULL && (g_bound >= 0 || openrac_mp_ui_modal(g_ui)) && !g_hidden
        && interactive(GREF(gaddr, SCREEN_MANAGER))) {
        openrac_mp_ui_skin s = skin();

        openrac_mp_ui_set_active(g_ui, native_focused());
        g_text_pass = 0;
        openrac_mp_ui_draw(g_ui, &s);
        const int result = mp_func_L39_005D69C0__game(a0);

        g_text_pass = 1;
        openrac_mp_ui_draw(g_ui, &s);
        g_frame++;
        return result;
    }

    const int result = mp_func_L39_005D69C0__game(a0);
    /* The selection is only a translucent strip over the active draft.
     * The keyboard itself supplies the glyphs and the blinking caret. */
    gaddr top;
    if (g_edit.owner && g_edit.anchor != g_edit.caret
        && top_screen(GREF(gaddr, SCREEN_MANAGER), &top) == SCREEN_KEYBOARD
        && top == g_edit.owner) {
        const float a = g_edit.x[g_edit.anchor], b = g_edit.x[g_edit.caret];
        g_text_pass = 1;
        g_modal_layer = 0;
        skin_rect(
            NULL,
            fminf(a, b) * PICTURE_W,
            (g_edit.y - 0.017f) * PICTURE_H,
            fabsf(a - b) * PICTURE_W,
            0.034f * PICTURE_H,
            0x332299DEu
        );
    }
    return result;
}

/* A server's description (the online layer hands it on): the screens open again with it. It goes
 * over the vanilla one: the screens it names are the server's, and the ones it leaves out stay the
 * vanilla's, so the staging room and the scoreboard stay the room's under a server that describes
 * only its lists (the OpenRAC server's built-in rac3.json names only the game list; with it, the
 * staging room went back to the game's eight rows, without READY's status line). */
int rac3_mp_ui_describe(const char* json, size_t size) {
    /* No interface to describe into. */
    if (!make_ui()) {
        return 0;
    }
    /* The contract parses and merges against the base before dropping any live state. */
    if (!openrac_mp_ui_describe_over(g_ui, json, size)) {
        if (mp_net_log()) {
            rac3_mp_log(
                "[info] rac3: ui drop=description client=%d screen=%d bytes=%zu\n",
                rac3_room_my_client(),
                g_owner,
                size
            );
        }
        return 0;
    }

    g_server_staging = openrac_mp_ui_overrides(g_ui, "staging");
    g_server_scores = openrac_mp_ui_overrides(g_ui, "scoreboard");
    g_owner = g_bound = -1;
    g_screen = g_find_parent = g_create_parent = 0;
    g_vanilla = 0;

    return 1;
}

/* The players a room holds by the server's description, or `fallback`. */
int rac3_mp_ui_max_players(int fallback) {
    sync_session();
    const int disc = mp_net_width();
    const char* setting = openrac_env_string("OPENRAC_RAC3_MAX_PLAYERS");
    const int configured = setting ? atoi(setting) : 0;
    int limit = g_ui ? openrac_mp_ui_max_players(g_ui, disc) : disc;
    if (configured >= 2 && configured < limit) {
        limit = configured;
    }
    if (fallback >= 2 && fallback < limit) {
        limit = fallback;
    }
    return limit < disc ? limit : disc;
}

/* The ASCII letter of each of U+00C0 to U+00FF (the Latin-1 letters), for the game's font. */
static const char LATIN1_LETTERS[] =
    "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";

/* `text` (a server's, UTF-8) in what the game's font prints: ASCII and the button tokens (0x10 to
 * 0x1F) as they are, a Latin-1 letter as its plain one (an accent the font has no glyph for would
 * print as two wrong ones), anything else as '?', a control character as a space. */
static void printable_text(const char* text, char* out, size_t size) {
    size_t n = 0;
    const unsigned char* p = (const unsigned char*)text;

    /* Each byte of the text, while `out` has room. */
    while (*p != 0 && n + 1 < size) {
        const unsigned c = *p++;

        /* ASCII: as it is, a control character a space. */
        if (c < 0x80) {
            out[n++] = (c >= 0x10 && c != 0x7F) ? (char)c : ' ';
            continue;
        }

        /* A sequence's lead byte: the character it starts. Its continuation bytes go with it. */
        if (c < 0xC0) {
            continue;
        }

        out[n++] = c == 0xC3 && (*p & 0xC0) == 0x80 ? LATIN1_LETTERS[*p & 0x3F] : '?';

        /* The character's continuation bytes are passed over. */
        while ((*p & 0xC0) == 0x80) {
            p++;
        }
    }

    out[n] = 0;
}

/* The server's lobby text `n` (its description's message of the day, then its announcements) in
 * what the game's font prints, into `out`. Returns 0 past the last; an empty one is "". */
int rac3_mp_ui_news(int n, char* out, size_t size) {
    sync_session();
    const char* text = g_ui != NULL && !g_vanilla ? openrac_mp_ui_text(g_ui, n) : NULL;

    /* Past the last text, or the vanilla screens: no more texts. */
    if (text == NULL) {
        return 0;
    }

    printable_text(text, out, size);

    return 1;
}

/* A message from the online layer (a server's NOTICE, a refusal, a lost connection): shown in the
 * game's own message box with OK, as the game shows its server messages (show_boxes). It waits for
 * the lobby's screens, and outside the staging room; a lost session drops those still waiting. */
void rac3_mp_ui_notice(const char* text) {
    sync_session();
    queue_box(BOX_NOTICE, 1, text);
}

/* An operator's structured notice (EXT_NOTICES): the same box, its kind choosing the layout, and an
 * action (a server key) offered as YES/NO. Nothing is sent until the player answers YES. */
void rac3_mp_ui_server_notice(const char* text, int kind, const char* action) {
    sync_session();
    box_request* box = queue_text_box(BOX_NOTICE, 1, 0, text);
    box->notice = kind;
    snprintf(box->action, sizeof box->action, "%s", action ? action : "");
}

/* func_L39_006C1730 acknowledges a player request with "Request sent."
 * This confirmation belongs to the staging screen even when another notice waits. */
void rac3_mp_ui_action_result(int accepted) {
    sync_session();
    if (accepted) {
        queue_text_box(BOX_NOTICE, 0, 0x1720, NULL);
    } else {
        g_action_denied = 1;
    }
}

/* The same for a message the game has its own words for: text `text` of its text table (text_get,
 * func_00381FF0), read when the box opens, in the player's language. */
void rac3_mp_ui_game_notice(int text) {
    sync_session();
    queue_text_box(BOX_NOTICE, 1, text, NULL);
}

/* The game's words for what happened (text `text`, "Login failed", "Connection failed") over a
 * short line of the port's saying why, where the game has no words for the reason (mods, an
 * incompatible version, a server's rules). An empty `detail` shows the game's text alone. */
void rac3_mp_ui_game_notice_detail(int text, const char* detail) {
    sync_session();
    queue_text_box(BOX_NOTICE, 1, text, detail);
}
