/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Going Commando's options: the game's own 16:9, which the port keeps off, and the Sound page, which
 * a console forgets at power off and the port remembers between runs.
 *
 * The 16:9 option (the title's Options page, "16:9 (widescreen)", 0x001A7BB1): on, UpdateViewContext
 * narrows the vertical view by a quarter for a television that stretches the picture back. The
 * window's picture has the player's shape (settings `aspect`, the Graphics menu's Picture) and keeps
 * the game's vertical view, wider pictures showing more to the sides; on as well, the world would be
 * squeezed. So the flag is kept off, each frame.
 *
 * The Sound page (func_002D7DB8 draws it): the playback mode (0x001A7B98, a flag: stereo or mono),
 * the music volume (0x001A7B9C) and the sound volume (0x001A7BA0), both 0 to 0x400, the same three
 * words in the same order as Ratchet & Clank's (rac1/host/options.c), under the same keys of the
 * settings file. func_002E4860 hands the volumes to the mixer's groups and the sound's reset
 * (func_002E48E8) both; the remembered values go in before its first run.
 *
 * The language (0x001A7BB4, a byte: the game's own index, which the menus' action type 9 sets) holds
 * its data's value, 0, from the start on USA v1.01. PAL InitOnce picks it from the console language
 * after the sound reset. The remembered index goes in with the Sound page, and also becomes the
 * console language so PAL's subsequent initialization keeps it. Each frame keeps that console
 * setting current too: returning to the title runs PAL InitOnce again.
 *
 * A loaded save carries all of them: the memory card's load (func_00298F00) copies each block of
 * the save into its place (func_0029B168, rac1's memcard_restore_data, the table at D_00256138),
 * the options as block 0x26, 0x28 bytes from 0x001A7B90 (the Sound page at +8, the language at
 * +0x24). The player's language and Sound page stay, as in rac1.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "game_protos.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/host_env.h"
#include "openrac/openrac_mod.h"
#include "options_language.h"
#include "rac2.h"

/* The option words of the file comment: the 16:9 byte, the Sound page's three words (the playback
 * mode first), the loudest volume, and the language byte. */
#define WIDESCREEN RAC2_ADDR(0x001A7BB1u)
#define SOUND RAC2_ADDR(0x001A7B98u)
#define SOUND_WORDS 3
#define SOUND_WORD(i) (SOUND + 4u * (i))
#define SOUND_PLAYBACK 0u
#define LOUDEST 0x400
#define LANGUAGE RAC2_ADDR(0x001A7BB4u)
#define LANGUAGES 6 /* the indexes the sound and text tables have room for (func_002B6120's rows) */

/* The settings file's keys for the Sound page's words, in their order. */
static const char* const sound_keys[SOUND_WORDS] =
    {"game_playback", "game_music_volume", "game_sound_volume"};

/* Whether the Sound page has the remembered values: from the sound's first reset on. */
static int sound_put;

/* The sound's reset: at the game's start it gives the mixer the Sound page's values, so the
 * remembered ones go in first. */
void func_002E48E8(void) {
    /* Only the first reset takes the remembered values; later ones keep the player's. */
    if (!sound_put) {
        sound_put = 1;

        /* Each Sound page word from the settings file. */
        for (unsigned i = 0; i < SOUND_WORDS; ++i) {
            const int value = openrac_game_option(sound_keys[i], -1);

            /* None remembered (-1), or a volume past the loudest in a hand-edited file: the game's
             * own value stays. */
            if (value >= 0 && (i == SOUND_PLAYBACK || value <= LOUDEST)) {
                GREF(int, SOUND_WORD(i)) = value;
            }
        }

        const int language = openrac_game_option("game_language_index", -1);

        /* None remembered, or an index the game has no tables for: the game's own stays. */
        if (language >= 0 && language < LANGUAGES) {
            GREF(uint8_t, LANGUAGE) = (uint8_t)language;
            rac2_remember_console_language(language);
        }
    }

    func_002E48E8__game();
}

/*
 * The port's Video page, in the 16:9 page's place on the title's Options page (Going Commando's
 * menus are not the front end's widgets of options_menu.cpp, so the page is drawn here, with the
 * same rows, through game_host.h's openrac_game_option_*). The 16:9 option is kept off (above), so
 * its page has nothing to show; as rac1's PAL page gave its 50/60 Hz row's place to the port's rows,
 * this page gives its place to them, and its name, in the Options list, the page's title and here,
 * is "Video".
 *
 * The page is an object of the boot program's menus (the front end's block at D_001A8CFC + 0x3DE60;
 * func_0029C8B0 updates it with the menus' buttons this tick, func_0029C8F0 draws it). Its update,
 * func_0033C2D8, moves its panel (object + 8, to the place at *(object + 0x2AC)) and on Cross,
 * once the panel is in place (object + 0x2A8 zero), flips the 16:9 byte; its draw, func_0033C378,
 * draws the panel (func_0033AF48) and one line centred, "16:9 (widescreen): Off" (func_0027FAA8,
 * the menus' font, x the line's middle, the page's 512 by 416). Here the panel moves as before, and
 * the port's rows are drawn in it as the Camera page draws its own (page_rows.c), RAC2_PAGE_SHOWN
 * at a time, the one under the cursor brighter: Up and Down move the cursor, Cross and Right step
 * its row to the next value, Left to the one before.
 * A level's pause menu shows the same rows from a Video item of its own in Options (below).
 */
/* "16:9 (widescreen)": the Options item, the page's title. The host table
 * check reads this RAC2_K on one line (measured). */
#define TEXT_WIDESCREEN RAC2_K(TEXT_WIDESCREEN, 0x31E4, func_0033C738)
#define TEXT_PLANETS 0x7F01    /* no text of the disc: the developer mode's Planets (below) */
#define TEXT_VIDEO 0x7F02      /* no text of the disc: the pause Options list's Video row (below) */
#define TEXT_VIDEO_HELP 0x7F03 /* no text of the disc: that row's description */
#define MENU_CROSS 0x40u       /* the menus' buttons (the pad block's word at +0x1C4) */
#define MENU_UP 0x1000u
#define MENU_RIGHT 0x2000u
#define MENU_DOWN 0x4000u
#define MENU_LEFT 0x8000u
#define SOUND_MOVE 3 /* func_002E5E58's sounds, as the menus' pages play them */
#define SOUND_CHOOSE 4
#define PAGE_ROWS RAC2_PAGE_SHOWN /* the Planets page's jump on Left and Right */
/* The room for one text in the page's guest buffers, terminator included. */
#define TEXT_BYTES 96
/* The page object's cursor, 0 once its panel is in place (func_0033C2D8, func_0033C738). */
#define CAMERA_CURSOR RAC2_K(CAMERA_CURSOR, 0x2A8u, func_0033C738)

static int page_cursor; /* The Video row under the cursor. */
static int page_top;    /* The first Video row in the window shown. */
/* The page's name, one row's line, the Planets item's name and the Video row's description, in game
 * memory for the game's print. */
static gaddr page_text;
/* The game's Controls row's text id, shown as "Controller" (its name in the fifth buffer). */
static int controls_text = -1;

/* Returns the page's five text buffers in guest memory, made on first use. */
static gaddr page_buffers(void) {
    /* The buffers are taken once and kept for the rest of the run. */
    if (page_text == 0) {
        page_text = openrac_guest_static(5 * TEXT_BYTES);
        memset(G(page_text), 0, 5 * TEXT_BYTES);
    }

    return page_text;
}

/* The game's text lookup: the 16:9 page's name is the port page's in the boot program, whose
 * Options page it is in. A level's pages are its own (their 16:9 row says what the byte holds). */
/* The pause Options list's description of the row under its cursor: the game reads it from a table
 * of eight, by the row (below). */
static int video_text(int id);
/* The same for the Specials list's mod row (below). */
static int specials_text(int id);

/* The mods' text slots (rac2.text.by_id, sdk/include/openrac/games/rac2.h): ids 0x7F10 to 0x7F17,
 * TEXT_BYTES each, in game memory the port owns. */
#define TEXT_MOD_SLOT 0x7F10
#define TEXT_MOD_SLOTS 8
/* The mods' text slots in guest memory, made when a mod first asks for one. */
static gaddr mod_slots;

/* Returns the text for `id`: the port's own texts and the mods' slots, else the game's. */
gaddr func_00288FB8(int id) {
    /* The pause list's descriptions move with its extra rows (video_text): the mods' rows' are
     * mod_pages.c's texts, as their labels are. */
    id = video_text(id);
    id = specials_text(id);
    const uint32_t label = rac2_mod_pages_text(id);

    /* A mod page label or description. */
    if (label != 0) {
        return (gaddr)label;
    }

    /* The pause list's description of the Video row. */
    if (id == TEXT_VIDEO_HELP) {
        const gaddr help = page_buffers() + 3 * TEXT_BYTES;

        snprintf((char*)G(help), TEXT_BYTES, "Display, picture and frame rate settings.");
        return help;
    }

    /* The Controls row, named as the port's Controller. */
    if (id == controls_text && controls_text >= 0) {
        const gaddr name = page_buffers() + 4 * TEXT_BYTES;

        openrac_game_option_word("Controller", (char*)G(name), TEXT_BYTES);
        return name;
    }

    /* The developer mode's Planets item. */
    if (id == TEXT_PLANETS) {
        const gaddr name = page_buffers() + 2 * TEXT_BYTES;

        snprintf((char*)G(name), TEXT_BYTES, "Planets");
        return name;
    }

    /* The pause Options list's Video row. */
    if (id == TEXT_VIDEO) {
        const gaddr name = page_buffers();

        openrac_game_option_word("Video", (char*)G(name), TEXT_BYTES);
        return name;
    }

    /* The title's 16:9 item and page are the port's Video page. */
    if (id == TEXT_WIDESCREEN && openrac_game_loaded_overlay() == OPENRAC_OVERLAY_EXE) {
        const gaddr name = page_buffers();

        openrac_game_option_word("Video", (char*)G(name), TEXT_BYTES);
        return name;
    }

    /* The port's slots for a mod's own texts (rac2.text.by_id): a mod writes its text into one and
     * returns its address from its replacement. */
    if (id >= TEXT_MOD_SLOT && id < TEXT_MOD_SLOT + TEXT_MOD_SLOTS) {
        /* The slots are taken once and kept for the rest of the run. */
        if (mod_slots == 0) {
            mod_slots = openrac_guest_static(TEXT_MOD_SLOTS * TEXT_BYTES);
            memset(G(mod_slots), 0, TEXT_MOD_SLOTS * TEXT_BYTES);
        }

        return mod_slots + (gaddr)(id - TEXT_MOD_SLOT) * TEXT_BYTES;
    }

    /* The mods' hook point, rac2.text.by_id: the game's text with none. */
    return func_00288FB8__hooked(id);
}

/* The Video rows' cursor: Up and Down move it (wrapping), the window of rows follows it, and when
 * `can_step` Cross and Right step its row to the next value, Left to the one before. */
static void video_rows_update(unsigned pressed, int can_step) {
    const int rows = openrac_game_option_rows();

    /* With no rows there is nothing to move or step. */
    if (rows <= 0) {
        return;
    }

    const int was = page_cursor;

    /* Up and Down move the cursor, wrapping at the ends; Up wins when both are pressed. */
    if (pressed & MENU_UP) {
        page_cursor = page_cursor > 0 ? page_cursor - 1 : rows - 1;
    } else if (pressed & MENU_DOWN) {
        page_cursor = page_cursor < rows - 1 ? page_cursor + 1 : 0;
    }

    /* The rows may have become fewer since the cursor was last moved. */
    if (page_cursor >= rows) {
        page_cursor = rows - 1;
    }

    /* A move sounds as the game's menus do. */
    if (page_cursor != was) {
        func_002E5E58(SOUND_MOVE, 0, 0);
    }

    /* Cross and Right step forward, Left back, nothing else steps. */
    const int by = (pressed & (MENU_CROSS | MENU_RIGHT)) ? 1 : (pressed & MENU_LEFT) ? -1 : 0;

    /* A step waits until the panel is in place. */
    if (by != 0 && can_step) {
        openrac_game_option_step(page_cursor, by);
        func_002E5E58(SOUND_CHOOSE, 0, 0);
    }
}

/* The Video rows, the window of them that holds the cursor. */
static void video_rows_draw(void) {
    const int rows = openrac_game_option_rows();

    /* The rows may have become fewer; the cursor stays on the last, or 0 for none. */
    if (page_cursor >= rows) {
        page_cursor = rows > 0 ? rows - 1 : 0;
    }

    const int shown = rac2_page_rows_window(rows, page_cursor, &page_top);
    char label[TEXT_BYTES];
    char value[TEXT_BYTES];
    char line[2 * TEXT_BYTES + 2];

    /* Each row in the window, "name: value", the cursor's row brighter. */
    for (int slot = 0; slot < shown; ++slot) {
        const int row = page_top + slot;

        openrac_game_option_row_text(row, label, value, TEXT_BYTES);
        /* A row with no value shows its name alone. */
        snprintf(line, sizeof line, value[0] != 0 ? "%s: %s" : "%s", label, value);
        rac2_page_row_draw(
            slot, shown, row == page_cursor ? RAC2_PAGE_ROW_CHOSEN : RAC2_PAGE_ROW_OTHER, line
        );
    }

    rac2_page_marks_draw(page_top, shown, rows);
}

/*
 * The developer mode's level select (OPENRAC_DEVELOPER, the launcher's developer tools), as Ratchet
 * & Clank's port has it: the title's Options list gets a "Planets" item, which opens a page listing
 * the levels by name; Cross on one starts a new game in it (tools.c, the developer menu's
 * start_level). Without the developer mode the menus are the game's own.
 *
 * The Options page's enter (func_002D58A0) gives its list (the front end's block + 0x3E1D8, a list
 * widget: func_00342380 sets its items) the items at D_00261590, 20 bytes each ({scale, text id,
 * action, argument, 0}, ended by one without a text) of which action 3 opens the page its argument
 * describes (func_002D5E98: g_menuScreenBlock + 0x18, the page shown next; + 0x14 the page shown).
 * Planets is one more item of action 3, its text an id no text of the disc has (the lookup's wrap
 * above names it), opening a copy of the 16:9 page's description: the same panel and object
 * (func_0033C2D8 and func_0033C378 above), which show the levels while that copy is the page.
 */
#define OPTIONS_LIST_OFFSET RAC2_K(OPTIONS_LIST_OFFSET, 0x3E1D8u, func_002D58A0)
#define OPTIONS_ITEMS OPENRAC_DATA(RAC2_ADDR(0x00261590u))
/* g_menuScreenBlock: + 0x14 the page shown, + 0x18 the next. */
#define MENU_SCREEN OPENRAC_DATA(RAC2_ADDR(0x001F2840u))
#define GUI OPENRAC_DATA(RAC2_ADDR(0x001A8CFCu)) /* g_guiInstance: the front end's block */
/* An item's size and its fields: text id, action, argument (described above). */
#define ITEM_BYTES 20u
#define ITEM_TEXT 4u
#define ITEM_ACTION 8u
#define ITEM_ARGUMENT 12u
#define ACTION_PAGE 3     /* the action that opens the page its argument describes */
#define PAGE_BYTES 0x130u /* a page's description: 14 boxes, then parent, kind and objects */
#define MAX_ITEMS 8u      /* the most Options items counted before the zero item */

static gaddr planets_page;     /* The Planets page's copy of the 16:9 page's description. */
static gaddr planets_items;    /* The Options items with Planets, 0 until built. */
static int planets_cursor;     /* The level row under the cursor. */
static int planets_top;        /* The first level row in the window shown. */
static int planets_level = -1; /* The level chosen and not yet started, -1 for none. */

/* Returns whether OPENRAC_DEVELOPER is set to anything but "0". */
static int developer(void) {
    const char* value = openrac_env_string("OPENRAC_DEVELOPER");

    return value != NULL && value[0] != 0 && !(value[0] == '0' && value[1] == 0);
}

/* The levels the front end lists (tools.c), by the game's numbers: the unnamed ones are skipped. */
static int planets_count(void) {
    const openrac_front_end* fe = openrac_game_front_end;
    int count = 0;

    /* Counts the named levels. */
    for (int i = 0; fe != NULL && i < fe->levels; ++i) {
        count += fe->level_names[i] != NULL;
    }

    return count;
}

/* Returns the level number of the `n`th named level, -1 past the last. */
static int planets_nth(int n) {
    const openrac_front_end* fe = openrac_game_front_end;

    /* Walks the levels, counting `n` down on each named one. */
    for (int i = 0; fe != NULL && i < fe->levels; ++i) {
        /* The named level where the count runs out is the one asked for. */
        if (fe->level_names[i] != NULL && n-- == 0) {
            return i;
        }
    }

    return -1;
}

/* Returns whether the Planets page is shown or coming in on the title. */
static int planets_shown(void) {
    return planets_page != 0 && openrac_game_loaded_overlay() == OPENRAC_OVERLAY_EXE
           && (GREF(gaddr, MENU_SCREEN + 0x14u) == planets_page
               || GREF(gaddr, MENU_SCREEN + 0x18u) == planets_page);
}

/* The Options items, then Planets, opening a copy of the first item's page (the 16:9 page). */
static void planets_build(void) {
    /* The list is built once; later entries reuse it. */
    if (planets_items != 0) {
        return;
    }

    unsigned count = 0;

    /* Counts the game's items up to the first with no text, which ends the list. */
    while (count < MAX_ITEMS
           && GREF(int32_t, OPTIONS_ITEMS + ITEM_BYTES * count + ITEM_TEXT) != 0) {
        ++count;
    }

    /* No items, or a first item that opens no page: there is no page to copy. */
    if (count == 0 || GREF(int32_t, OPTIONS_ITEMS + ITEM_ACTION) != ACTION_PAGE) {
        return;
    }

    planets_page = openrac_guest_static(PAGE_BYTES);
    memcpy(G(planets_page), G(GREF(gaddr, OPTIONS_ITEMS + ITEM_ARGUMENT)), PAGE_BYTES);
    planets_items = openrac_guest_static(ITEM_BYTES * (count + 2));
    memcpy(G(planets_items), G(OPTIONS_ITEMS), ITEM_BYTES * (count + 1));
    const gaddr item = planets_items + ITEM_BYTES * count;

    memcpy(G(item), G(item - ITEM_BYTES), ITEM_BYTES); /* the last item's scale */
    GREF(int32_t, item + ITEM_TEXT) = TEXT_PLANETS;
    GREF(int32_t, item + ITEM_ACTION) = ACTION_PAGE;
    GREF(gaddr, item + ITEM_ARGUMENT) = planets_page;
    memset(G(item + ITEM_BYTES), 0, ITEM_BYTES);
}

/* The Options page's enter: the port's Video item sized as the others, and Planets added. */
int func_002D58A0(void) {
    /* The first item, the game's "16:9 (widescreen)" drawn smaller (0.9) to fit, is the port's
     * "Video": as large as the others. */
    if (openrac_game_loaded_overlay() == OPENRAC_OVERLAY_EXE
        && GREF(int32_t, OPTIONS_ITEMS + ITEM_TEXT) == TEXT_WIDESCREEN) {
        GREF(float, OPTIONS_ITEMS) = 1.0f;
    }

    const int result = func_002D58A0__game();
    const gaddr gui = GREF(gaddr, GUI);

    /* The title's page only: a level's pause menu has its own copy of the enter. */
    if (gui != 0 && developer() && openrac_game_loaded_overlay() == OPENRAC_OVERLAY_EXE) {
        planets_build();

        /* A failed build leaves the game's own list. */
        if (planets_items != 0) {
            func_00342380(gui + OPTIONS_LIST_OFFSET, planets_items);
        }
    }

    return result;
}

/* The level a Cross on the page chose, once (tools.c starts it at the next frame), or -1. */
int rac2_planets_take(void) {
    const int level = planets_level;

    planets_level = -1;
    return level;
}

/* Moves the Planets cursor by the menus' `pressed` buttons, and on Cross chooses its level when
 * `can_choose` (the panel in place). */
static void planets_update(unsigned pressed, int can_choose) {
    const int rows = planets_count();

    /* With no levels there is nothing to move or choose. */
    if (rows <= 0) {
        return;
    }

    const int was = planets_cursor;

    /* Up and Down move one row, wrapping at the ends. */
    if (pressed & MENU_UP) {
        planets_cursor = planets_cursor > 0 ? planets_cursor - 1 : rows - 1;
    } else if (pressed & MENU_DOWN) {
        planets_cursor = planets_cursor < rows - 1 ? planets_cursor + 1 : 0;
    } else if (pressed & MENU_LEFT) {
        /* Left jumps a window up, stopping at the first row. */
        planets_cursor = planets_cursor >= PAGE_ROWS ? planets_cursor - PAGE_ROWS : 0;
    } else if (pressed & MENU_RIGHT) {
        /* Right jumps a window down, stopping at the last row. */
        planets_cursor = planets_cursor + PAGE_ROWS < rows ? planets_cursor + PAGE_ROWS : rows - 1;
    }

    /* A move sounds as the game's menus do. */
    if (planets_cursor != was) {
        func_002E5E58(SOUND_MOVE, 0, 0);
    }

    /* One choice at a time: a level already waiting to start is not replaced. */
    if ((pressed & MENU_CROSS) != 0 && can_choose && planets_level < 0) {
        planets_level = planets_nth(planets_cursor);
        func_002E5E58(SOUND_CHOOSE, 0, 0);
    }
}

/* Draws the window of level rows, "number  name", the cursor's row brighter. */
static void planets_draw(void) {
    const openrac_front_end* fe = openrac_game_front_end;
    const int rows = fe != NULL ? planets_count() : 0;
    const int shown = rac2_page_rows_window(rows, planets_cursor, &planets_top);
    char line[TEXT_BYTES];

    /* Each level row in the window. */
    for (int slot = 0; slot < shown; ++slot) {
        const int row = planets_top + slot;
        const int level = planets_nth(row);

        snprintf(line, sizeof line, "%d  %s", level, fe->level_names[level]);
        rac2_page_row_draw(
            slot, shown, row == planets_cursor ? RAC2_PAGE_ROW_CHOSEN : RAC2_PAGE_ROW_OTHER, line
        );
    }

    rac2_page_marks_draw(planets_top, shown, rows);
}

/* The title's 16:9 page update: a mod's page, the Planets page or the Video rows take the pad. */
int func_0033C2D8(gaddr object, int buttons) {
    const unsigned pressed = (unsigned)buttons;

    /* A mod's page (mod_pages.c): the panel's move only, the pad is the port's. */
    if (rac2_mod_pages_tick()) {
        func_0033C2D8__game(object, 0);
        return 0;
    }

    /* The Planets page takes the pad; the panel moves without the 16:9 byte's Cross. */
    if (planets_shown()) {
        planets_update(pressed, GREF(int, object + CAMERA_CURSOR) == 0);
        func_0033C2D8__game(object, (int)(pressed & ~MENU_CROSS));
        return (int)((pressed >> 6) & 1u);
    }

    video_rows_update(pressed, GREF(int, object + CAMERA_CURSOR) == 0);
    /* The panel's move, without the 16:9 byte's Cross. */
    func_0033C2D8__game(object, (int)(pressed & ~MENU_CROSS));

    return (int)((pressed >> 6) & 1u);
}

/* The panels' hint lines, Cross and Triangle (the title's 16:9 page and the Camera page set them). */
#define TEXT_PAGE_TOGGLE RAC2_K(TEXT_PAGE_TOGGLE, 0x2D4E, func_0033C468)
#define TEXT_PAGE_EXIT RAC2_K(TEXT_PAGE_EXIT, 0x2D4F, func_0033C468)

/* The title's 16:9 page object's hint lines (Toggle, Exit): none while a mod's page is drawn in it,
 * whose footer is drawn in their place (mod_pages.c), the game's again after. */
static gaddr hints_cleared;

/* Sets the page object's hint lines for a mod's page, or the game's own, when that changed. */
static void title_hints(gaddr object, int mod_page) {
    /* The lines are set again only when the page drawn changes kind. */
    if (mod_page == (hints_cleared == object)) {
        return;
    }

    hints_cleared = mod_page ? object : 0;
    /* A mod's page gets its own hints, any other the game's Toggle and Exit. */
    func_0033B050(
        object + 8,
        (int)page_buffers(),
        mod_page ? (int)rac2_mod_pages_hint(0) : func_00288FB8(TEXT_PAGE_TOGGLE),
        mod_page ? (int)rac2_mod_pages_hint(1) : func_00288FB8(TEXT_PAGE_EXIT)
    );
}

/* The title's 16:9 page draw: the panel, then a mod's page, the Planets page or the Video rows. */
void func_0033C378(gaddr object) {
    func_0033AF48(object + 8);
    /* The page's title prints the name the text lookup gave it when the page opened, which is in
     * page_buffers(): the Planets page is a copy of this one, so the name is put there each frame. */
    const gaddr name = page_buffers();

    title_hints(object, rac2_mod_pages_tick());

    /* A mod's page was drawn in the panel. */
    if (rac2_mod_pages_draw((char*)G(name), TEXT_BYTES)) {
        return;
    }

    /* The Planets page shares this page's object. */
    if (planets_shown()) {
        snprintf((char*)G(name), TEXT_BYTES, "Planets");
        planets_draw();
        return;
    }

    openrac_game_option_word("Video", (char*)G(name), TEXT_BYTES);
    video_rows_draw();
}

/*
 * The pause menu's Options list (func_00341610's list 1) has a Video row after Camera and the mods'
 * rows under Controls (row_kind): a copy of the game's items and icons with more, and the rows
 * drawn closer, so that nine fit in the panel made for eight. The row opens a copy of the Camera
 * page's description, whose tick and draw (func_002D2CE8, func_0033C590, func_0033C738: each level
 * has its own copy of them, and of the object they work on, and the port runs the executable's C
 * for all of them, so these wraps hold in every level) show the port's rows when that copy is the
 * page on screen. Triangle goes back to Options as from any page. The Camera page keeps its three
 * camera rows; the game's fourth, 16:9, is kept off (above) and is not shown or reached.
 */
/* The pause menu's lists: Options is list 1, its icons and row count are at these offsets in the
 * list object (seen in game code: func_00341610). */
#define PAUSE_OPTIONS_LIST 1
#define PAUSE_OPTIONS_ROWS RAC2_K(PAUSE_OPTIONS_ROWS, 8, func_00341610) /* PAL's list has 7 */
#define PAUSE_LIST_ICONS RAC2_K(PAUSE_LIST_ICONS, 0x1C8u, func_00341610)
#define PAUSE_LIST_COUNT RAC2_K(PAUSE_LIST_COUNT, 0x1CCu, func_00341610)
/* The Camera row's text id (seen in game code: func_0033C468). */
#define TEXT_CAMERA_ROW RAC2_K(TEXT_CAMERA_ROW, 0x2D98, func_0033C468)
#define VIDEO_ROW_AFTER 5              /* Camera's row */
#define CONTROLS_ROW 3                 /* Controls' row */
#define MOD_ROWS_AT (CONTROLS_ROW + 1) /* the mods' rows: under Controls */
#define LIST_LABEL_WIDTH 156           /* the room a row's label has before its icon, at scale 1 */
/* The title's Options list's icons: their sheet and their table (func_00341CE0 sets them). */
#define TITLE_ICON_SHEET RAC2_K(TITLE_ICON_SHEET, 0xEAA6, func_00342118)
#define TITLE_ICONS OPENRAC_DATA(RAC2_ADDR(0x001AE138u))
/* The list's spacing: the cursor's, the rows' and the icons'. */
#define LIST_CURSOR_STEP OPENRAC_DATA(RAC2_ADDR(0x001AE0E0u))
#define LIST_ROW_STEP OPENRAC_DATA(RAC2_ADDR(0x001AE0F4u))
#define LIST_ICON_STEP OPENRAC_DATA(RAC2_ADDR(0x001AE128u))

/* The Video row's page copy, the pause list's items with the port's rows, and its icons. */
static gaddr video_page, video_items, video_icons;
/* Each mod row's copy of the Camera page's description. */
static gaddr mod_pages[OPENRAC_UI_PAUSE_ITEMS_MAX];
/* The game's cursor, row and icon steps, kept before the list's are changed; 0 until read. */
static float list_steps[3];
/* The mods' rows after Video (openrac_api.ui_pause_item, mod_pages.c), each opening a copy of the
 * Camera page's description that shows the mod's page; how many the list has, once it has them. */
static int mod_rows = -1;

/* Returns how many rows the port adds to the pause Options list: Video and the mods'. */
static int extra_rows(void) {
    return 1 + (mod_rows > 0 ? mod_rows : 0);
}

/* The list's rows: the game's down to Controls, the mods' (settings pages), the game's Sound to
 * Camera, Video, then the rest of the game's. What row `row` is: a game's row (its row
 * in the game's list in `*index`), Video, or a mod's (its item in `*index`). */
enum {
    ROW_GAME,
    ROW_VIDEO,
    ROW_MOD
};

/* Returns how many mod rows the list has, 0 before it has them. */
static int mods_shown(void) {
    return mod_rows > 0 ? mod_rows : 0;
}

/* Returns the Video row's place in the list: after Camera, below the mods' rows. */
static int video_row(void) {
    return VIDEO_ROW_AFTER + 1 + mods_shown();
}

/* Returns what row `row` of the list is (ROW_GAME, ROW_VIDEO or ROW_MOD), its index in `*index`. */
static int row_kind(int row, int* index) {
    const int mods = mods_shown();

    /* The game's rows down to Controls keep their places. */
    if (row < MOD_ROWS_AT) {
        *index = row;
        return ROW_GAME;
    }

    /* Then the mods' rows. */
    if (row < MOD_ROWS_AT + mods) {
        *index = row - MOD_ROWS_AT;
        return ROW_MOD;
    }

    /* Then the game's rows from Sound to Camera, moved down by the mods' rows. */
    if (row < video_row()) {
        *index = row - mods;
        return ROW_GAME;
    }

    /* Then Video. */
    if (row == video_row()) {
        *index = 0;
        return ROW_VIDEO;
    }

    *index = row - extra_rows();

    return ROW_GAME;
}

/* The game's row step, before the list's is changed (func_00341610 keeps it). */
static float list_row_step(void) {
    return list_steps[1] != 0.0f ? list_steps[1] : GREF(float, LIST_ROW_STEP);
}

/* The rows' step with the extra rows: whole lines, as tab_menu_update_list hands the text its step
 * as an int (a step a hair under 32 would be 31, a line short each row). */
static int list_rows_step(void) {
    return (int)list_row_step() * PAUSE_OPTIONS_ROWS / (PAUSE_OPTIONS_ROWS + extra_rows());
}

/* The rows closer, so that the extra rows fit in the panel made for PAUSE_OPTIONS_ROWS: by the
 * text's step, so that the art, icons and cursor stay on its rows. */
static float list_tighter(void) {
    return (float)list_rows_step() / list_row_step();
}

/* The pause list's place in the front end's block, which list it shows, and its cursors, one word
 * a list (seen in game code: func_0029C4C0, func_00341610). */
#define PAUSE_LIST_OFFSET RAC2_K(PAUSE_LIST_OFFSET, 0x3BE08u, func_0029C4C0)
#define PAUSE_LIST_WHICH RAC2_K(PAUSE_LIST_WHICH, 0x2FCu, func_00341610)
#define PAUSE_LIST_CURSORS RAC2_K(PAUSE_LIST_CURSORS, 0x1B8u, func_00341610)
/* The description's text id of the row the game's cursor is on, its eight rows and the row past
 * them. */
static const int options_help[9] = /* PAUSE_OPTIONS_ROWS + 1 of them read */
    {RAC2_K(HELP_0, 0x2DA6, D_002652B0),
     RAC2_K(HELP_1, 0x2DA7, D_002652B0),
     RAC2_K(HELP_2, 0x2DA8, D_002652B0),
     RAC2_K(HELP_3, 0x2D6C, D_002652B0),
     RAC2_K(HELP_4, 0x2DAA, D_002652B0),
     RAC2_K(HELP_5, 0x2DAB, D_002652B0),
     RAC2_K(HELP_6, 0x2DAC, D_002652B0),
     RAC2_K(HELP_7, 0x2DAE, D_002652B0),
     RAC2_K(HELP_8, 0x2E1C, D_002652B0)};
/* That table, for the rows past it (the game reads its next words for them). */
#define HELP_TABLE OPENRAC_DATA(RAC2_ADDR(0x002652B0u))

/* Returns the game's description id for row `row` of its list. */
static int help_id(int row) {
    /* Rows past the table's copy are read from the game's data. */
    return row < 9 ? options_help[row] : GREF(int32_t, HELP_TABLE + 4u * (unsigned)row);
}

/* Returns whether the Video row's page is shown or coming in. */
static int video_shown(void) {
    return video_page != 0
           && (GREF(gaddr, MENU_SCREEN + 0x14u) == video_page
               || GREF(gaddr, MENU_SCREEN + 0x18u) == video_page);
}

static int video_text(int id) {
    const gaddr gui = GREF(gaddr, GUI);

    /* No front end, or no port rows in the list: the game's id stands. */
    if (gui == 0 || video_items == 0) {
        return id;
    }

    const gaddr list = gui + PAUSE_LIST_OFFSET;
    const int extra = extra_rows();

    /* Another list, or the Options list without the port's rows: the game's id stands. */
    if (GREF(int, list + PAUSE_LIST_WHICH) != PAUSE_OPTIONS_LIST
        || GREF(int, list + PAUSE_LIST_COUNT) != PAUSE_OPTIONS_ROWS + extra) {
        return id;
    }

    const int row = GREF(int, list + PAUSE_LIST_CURSORS + 4u * PAUSE_OPTIONS_LIST);

    /* Only the description the game asks for the cursor's row is moved. */
    if (row < 0 || row >= PAUSE_OPTIONS_ROWS + extra || id != help_id(row)) {
        return id;
    }

    int index = 0;

    /* The description of the row truly under the cursor in the longer list. */
    switch (row_kind(row, &index)) {
        case ROW_VIDEO: /* Video */
            return TEXT_VIDEO_HELP;
        case ROW_MOD: /* A mod's row */
            return rac2_mod_pause_help_text(index);
        default: /* A game row, at its place in the game's list */
            return help_id(index);
    }
}

/* The Specials list's mod row (below): its page, and the game's rows it follows (-1 none). */
static gaddr specials_page;
static int specials_rows = -1;

/* The mods' page the pause menu shows now (one of mod_pages[], or OPENRAC_UI_PAUSE_ITEMS_MAX for
 * the Specials item's), or -1. */
static int mod_page_shown(void) {
    /* Finds the mod page the menu shows or brings in. */
    for (int i = 0; i < mod_rows; ++i) {
        /* The shown page (+0x14) or the next one (+0x18) is this row's. */
        if (mod_pages[i] != 0
            && (GREF(gaddr, MENU_SCREEN + 0x14u) == mod_pages[i]
                || GREF(gaddr, MENU_SCREEN + 0x18u) == mod_pages[i])) {
            return i;
        }
    }

    /* The Specials item's page, shown or brought in. */
    if (specials_page != 0
        && (GREF(gaddr, MENU_SCREEN + 0x14u) == specials_page
            || GREF(gaddr, MENU_SCREEN + 0x18u) == specials_page)) {
        return OPENRAC_UI_PAUSE_ITEMS_MAX;
    }

    return -1;
}

/* The Options items with the port's rows (row_kind), or the game's where they are not what is
 * expected. */
static gaddr video_items_of(gaddr items) {
    /* A list whose Camera row is not where expected is left as the game's. */
    if (GREF(int32_t, items + ITEM_BYTES * VIDEO_ROW_AFTER + ITEM_TEXT) != TEXT_CAMERA_ROW
        || GREF(int32_t, items + ITEM_BYTES * VIDEO_ROW_AFTER + ITEM_ACTION) != ACTION_PAGE) {
        return items;
    }

    /* The guest copies are taken once; the mods' rows are counted then. */
    if (video_items == 0) {
        mod_rows = rac2_mod_pause_items();
        video_page = openrac_guest_static(PAGE_BYTES);
        video_items = openrac_guest_static(ITEM_BYTES * (PAUSE_OPTIONS_ROWS + 1 + extra_rows()));

        /* One page copy for each mod row, handed to mod_pages.c. */
        for (int i = 0; i < mod_rows; ++i) {
            mod_pages[i] = openrac_guest_static(PAGE_BYTES);
            rac2_mod_pause_page(i, mod_pages[i]);
        }
    }

    controls_text = GREF(int32_t, items + ITEM_BYTES * CONTROLS_ROW + ITEM_TEXT);
    const gaddr camera = items + ITEM_BYTES * VIDEO_ROW_AFTER;
    const gaddr camera_page = GREF(gaddr, camera + ITEM_ARGUMENT);

    memcpy(G(video_page), G(camera_page), PAGE_BYTES);
    /* Every row, and the zero item that ends the table. */
    const int rows = PAUSE_OPTIONS_ROWS + extra_rows();

    /* Fills each row of the copy from the game's row it stands for, or as a port row. */
    for (int r = 0; r <= rows; ++r) {
        const gaddr row = video_items + ITEM_BYTES * (gaddr)r;
        int index = 0;
        /* The end item is the game's own end item. */
        const int kind = r == rows ? ROW_GAME : row_kind(r, &index);

        /* The end item comes from past the game's last row. */
        if (r == rows) {
            index = PAUSE_OPTIONS_ROWS;
        }

        /* A game row is copied as it is. */
        if (kind == ROW_GAME) {
            memcpy(G(row), G(items + ITEM_BYTES * (gaddr)index), ITEM_BYTES);
            continue;
        }

        memcpy(G(row), G(camera), ITEM_BYTES);

        /* Video is Camera's item with the port's text and page. */
        if (kind == ROW_VIDEO) {
            GREF(int32_t, row + ITEM_TEXT) = TEXT_VIDEO;
            GREF(gaddr, row + ITEM_ARGUMENT) = video_page;
            continue;
        }
        /* A mod's row: a copy of this level's Camera page. */
        memcpy(G(mod_pages[index]), G(camera_page), PAGE_BYTES);
        GREF(int32_t, row + ITEM_TEXT) = rac2_mod_pause_label_text(index);
        GREF(gaddr, row + ITEM_ARGUMENT) = mod_pages[index];
        /* A long label drawn smaller, as the game's own "16:9 (widescreen)" is, to stay clear of
         * its row's icon. */
        const gaddr label = (gaddr)rac2_mod_pages_text(rac2_mod_pause_label_text(index));
        /* A label with no text has no width. */
        const int width = label != 0 ? func_0027F178(label, -1) : 0;

        /* Only a label wider than its room is scaled down. */
        if (width > LIST_LABEL_WIDTH) {
            GREF(float, row) = GREF(float, camera) * (float)LIST_LABEL_WIDTH / (float)width;
        }
    }

    return video_items;
}

/*
 * The pause menu's Specials list (func_00341610's list 2, six rows) has a mod's item at its bottom
 * (openrac_api.ui_specials_item, mod_pages.c): a copy of the game's items with a seventh row,
 * opening a copy of the Camera page's description as the Options list's mod rows do. Seven rows
 * are the Help list's (list 0): the panel is drawn with its art (the frame func_00341610 sets each
 * list's three sprites to: 0 Help's, 1 Options', 2 Specials'), and the row has its Gadgets icon (its
 * sixth row's picture of its sheet, which the Specials list's icon draw, func_00341A88, cannot name:
 * drawn here). The description beside the list is the item's page's title.
 */
#define SPECIALS_LIST 2
#define SPECIALS_GAME_ROWS 6 /* the Help list's art has a row more */
#define GADGETS_ICON 5       /* the Help list's Gadgets row: its picture of the lists' sheet */
#define SPRITE_FRAME 0x38u   /* the value object_set_value_float (func_003363C0) sets: the frame */
#define HELP_FRAME 0.0f

static gaddr specials_items, specials_icons;

/* The Specials items with the mod's row, or the game's `items` where there is none to add or the
 * lists are not as expected; `options` is the Options list, whose Camera page the item's copies. */
static gaddr specials_items_of(gaddr items, gaddr options) {
    specials_rows = -1;

    /* No mod item, or an Options list whose Camera row is not where expected, keeps the game's list. */
    if (rac2_mod_specials_items() <= 0 || items == 0 || options == 0
        || GREF(int32_t, options + ITEM_BYTES * VIDEO_ROW_AFTER + ITEM_TEXT) != TEXT_CAMERA_ROW
        || GREF(int32_t, options + ITEM_BYTES * VIDEO_ROW_AFTER + ITEM_ACTION) != ACTION_PAGE) {
        return items;
    }

    int rows = 0;

    /* The game's Specials rows, up to the zero item that ends them. */
    while (rows <= SPECIALS_GAME_ROWS
           && GREF(int32_t, items + ITEM_BYTES * (gaddr)rows + ITEM_TEXT) != 0) {
        ++rows;
    }

    /* A Specials list that is not the game's six rows is left as it is. */
    if (rows != SPECIALS_GAME_ROWS) {
        return items;
    }

    /* The guest copies are taken once. */
    if (specials_items == 0) {
        specials_items = openrac_guest_static(ITEM_BYTES * (SPECIALS_GAME_ROWS + 2));
        specials_page = openrac_guest_static(PAGE_BYTES);
        rac2_mod_specials_page(specials_page);
    }

    const gaddr camera_page = GREF(gaddr, options + ITEM_BYTES * VIDEO_ROW_AFTER + ITEM_ARGUMENT);

    memcpy(G(specials_page), G(camera_page), PAGE_BYTES);
    memcpy(G(specials_items), G(items), ITEM_BYTES * (gaddr)rows);
    /* The mod's row: the first row's scale, opening the page. */
    const gaddr row = specials_items + ITEM_BYTES * (gaddr)rows;

    memcpy(G(row), G(items), ITEM_BYTES);
    GREF(int32_t, row + ITEM_TEXT) = rac2_mod_specials_label_text();
    GREF(int32_t, row + ITEM_ACTION) = ACTION_PAGE;
    GREF(gaddr, row + ITEM_ARGUMENT) = specials_page;
    const gaddr label = (gaddr)rac2_mod_pages_text(rac2_mod_specials_label_text());
    const int width = label != 0 ? func_0027F178(label, -1) : 0;

    /* Only a label wider than its room is scaled down. */
    if (width > LIST_LABEL_WIDTH) {
        GREF(float, row) = GREF(float, items) * (float)LIST_LABEL_WIDTH / (float)width;
    }

    memset(G(row + ITEM_BYTES), 0, ITEM_BYTES);
    specials_rows = rows;

    return specials_items;
}

/* The pause menu's lists set up: the Options list gets the copy with the port's rows. */
void func_00341540(gaddr list, int main_items, int options_items, int third_items) {
    const gaddr specials = specials_items_of((gaddr)third_items, (gaddr)options_items);

    func_00341540__game(list, main_items, (int)video_items_of((gaddr)options_items), (int)specials);
}

/* The description beside the Specials list for text `id`: the mod row's, with the cursor on it;
 * any other text is `id` itself. */
static int specials_text(int id) {
    const gaddr gui = GREF(gaddr, GUI);

    /* No pause menu, or no mod row, keeps the game's text. */
    if (gui == 0 || specials_rows < 0) {
        return id;
    }

    const gaddr list = gui + PAUSE_LIST_OFFSET;

    /* Only the mod row's description, with the cursor on it in the Specials list, is the mod's. */
    if (GREF(int, list + PAUSE_LIST_WHICH) != SPECIALS_LIST
        || GREF(int, list + PAUSE_LIST_COUNT) != specials_rows + 1
        || GREF(int, list + PAUSE_LIST_CURSORS + 4u * SPECIALS_LIST) != specials_rows
        || id != GREF(int32_t, HELP_TABLE + 0x20u + 4u * (gaddr)specials_rows)) {
        return id;
    }

    rac2_mod_specials_chosen();

    return rac2_mod_specials_help_text();
}

/* The Specials list shown with the mod's row: seven rows, the Help list's panel art. */
static void specials_list(gaddr list) {
    /* Only the Specials list the game has just set up with the mod's rows is changed. */
    if (specials_rows < 0 || GREF(int, list + PAUSE_LIST_COUNT) != specials_rows) {
        return;
    }

    /* The icons' copy is taken once. */
    if (specials_icons == 0) {
        specials_icons = openrac_guest_static(4u * (SPECIALS_GAME_ROWS + 1));
    }

    memcpy(G(specials_icons), G(GREF(gaddr, list + PAUSE_LIST_ICONS)), 4u * (gaddr)specials_rows);
    GREF(int32_t, specials_icons + 4u * (gaddr)specials_rows) = GADGETS_ICON;
    GREF(gaddr, list + PAUSE_LIST_ICONS) = specials_icons;
    GREF(int, list + PAUSE_LIST_COUNT) = specials_rows + 1;
    static const unsigned sprites[3] = {
        0u, RAC2_K(LIST_SPRITE_1, 0x4Cu, func_00341C20), RAC2_K(LIST_SPRITE_2, 0xE4u, func_00341C20)
    };

    /* Each of the list's three sprites gets the Help list's frame. */
    for (int i = 0; i < 3; ++i) {
        GREF(float, GREF(gaddr, list + sprites[i] + SPRITE_FRAME)) = HELP_FRAME;
    }
}

/* Shows pause list `which`: for Options with the port's rows, the steps closer and the icons and
 * count of the longer list. */
void func_00341610(gaddr list, int which) {
    const gaddr steps[3] = {LIST_CURSOR_STEP, LIST_ROW_STEP, LIST_ICON_STEP};
    const int video = which == PAUSE_OPTIONS_LIST && video_items != 0;

    /* Each step: the game's kept once, then closer for the longer list, the game's for others. */
    for (int i = 0; i < 3; ++i) {
        /* The game's step is read the first time only, before any change. */
        if (list_steps[i] == 0.0f) {
            list_steps[i] = GREF(float, steps[i]);
        }

        /* The longer list is squeezed; any other list gets the game's step back. */
        GREF(float, steps[i]) = video ? list_steps[i] * list_tighter() : list_steps[i];
    }

    /* The text's step is whole lines, as the game hands it on as an int. */
    if (video) {
        GREF(float, LIST_ROW_STEP) = (float)list_rows_step();
    }

    func_00341610__game(list, which);

    /* The Specials list gets the mod's row. */
    if (which == SPECIALS_LIST) {
        specials_list(list);
    }

    /* Other lists keep the game's icons and count. */
    if (!video) {
        return;
    }

    const unsigned extra = (unsigned)extra_rows();

    /* The icon table is taken once and kept for the rest of the run. */
    if (video_icons == 0) {
        video_icons = openrac_guest_static(4u * (PAUSE_OPTIONS_ROWS + extra));
    }

    const gaddr icons = GREF(gaddr, list + PAUSE_LIST_ICONS);

    /* The Video row's icon: the title list's first (list_icons draws it from that list's sheet);
     * the mods' rows' (settings pages): the Controls row's, or a keyboard (list_icons). */
    for (int r = 0; r < PAUSE_OPTIONS_ROWS + (int)extra; ++r) {
        int index = 0;
        const int kind = row_kind(r, &index);

        /* Video takes the title's first icon, a mod row Controls', a game row its own. */
        GREF(int32_t, video_icons + 4u * (gaddr)r) = kind == ROW_VIDEO ? GREF(int32_t, TITLE_ICONS)
                                                     : kind == ROW_MOD
                                                         ? GREF(int32_t, icons + 4u * CONTROLS_ROW)
                                                         : GREF(int32_t, icons + 4u * (gaddr)index);
    }

    GREF(gaddr, list + PAUSE_LIST_ICONS) = video_icons;
    GREF(int, list + PAUSE_LIST_COUNT) = PAUSE_OPTIONS_ROWS + (int)extra;
}

/*
 * The panel's art has its rows baked in, one frame for each list, and none for nine. With Video
 * shown it is squeezed to the rows' spacing and drawn in parts: down to the gap above the last two
 * rows, where its sides are straight, then a row lower for each extra row (Video and the mods'
 * rows), the last part from there to the bottom, which gives the panel's bottom edge.
 */
/* The panel art's three sprites, and the list object's fields the draw reads (seen in game code:
 * func_00341C20, func_00341A88, func_00342118). */
#define PANEL_SPRITE_ROWS 3
#define LIST_ON RAC2_K(LIST_ON, 0x220u, func_00341C20)
#define LIST_ORIGIN RAC2_K(LIST_ORIGIN, 0x218u, func_00341A88)
#define LIST_TITLE_BAR RAC2_K(LIST_TITLE_BAR, 0x98u, func_00341C20)
#define LIST_TITLE_TEXT RAC2_K(LIST_TITLE_TEXT, 0x1D0u, func_00341C20)
#define LIST_CURSOR RAC2_K(LIST_CURSOR, 0x130u, func_00342118)
/* A sprite element's pointers to its position and its scale (seen in game code: func_00336320). */
#define SPRITE_POSITION 0u
#define SPRITE_SCALE 4u
#define LIST_ICON RAC2_K(LIST_ICON, 0x17Cu, func_00341A88)
#define LIST_ICON_SHEET RAC2_K(LIST_ICON_SHEET, 0x1C4u, func_00341A88)
/* The icons' left edge and the first icon's top, from the list's origin. */
#define LIST_ICON_LEFT OPENRAC_DATA(RAC2_ADDR(0x001AE120u))
#define LIST_ICON_FIRST OPENRAC_DATA(RAC2_ADDR(0x001AE124u))
/* The GS's SCISSOR_1 register, and the last line the frame draws on (documented). */
#define GS_SCISSOR_1 0x40ull
#define GS_LAST_LINE 447
#define LIST_ICON_HALF                                                                             \
    16.0f /* LIST_ICON_FIRST is an icon's top, and the row's middle is below it */

/* Clips the drawing to the lines `top` to `bottom` across the whole 512-pixel width. */
static void panel_clip(int top, int bottom) {
    /* SCISSOR_1 holds x 0 to 511 in its low words and y top to bottom in its high ones. */
    func_002FC560(
        GS_SCISSOR_1,
        (511ull << 16) | ((unsigned long long)top << 32) | ((unsigned long long)bottom << 48)
    );
}

/* Draws the sprite squeezed about the first row's middle, moved down by BELOW: the rows' middles,
 * the text's and the icons' alike, stay where the squeezed steps put them. */
static void panel_sprite(gaddr sprite, float first_row, float below) {
    const gaddr position = GREF(gaddr, sprite + SPRITE_POSITION);
    const gaddr scale = GREF(gaddr, sprite + SPRITE_SCALE);
    const float y = GREF(float, position + 4u);
    const float height = GREF(float, scale + 4u);

    GREF(float, position + 4u) = y + (1.0f - list_tighter()) * (first_row - y) + below;
    GREF(float, scale + 4u) = height * list_tighter();
    func_00336320(sprite);
    GREF(float, position + 4u) = y;
    GREF(float, scale + 4u) = height;
}

/* A keyboard, drawn as the list's icons are (a pale outline and its keys) in the icon's box at
 * (x, y), `size` across: for the keyboard and mouse's row, which the game has no icon for. */
static void keyboard_icon(float x, float y, float size, int chosen) {
    /* The other icons' colours on screen, the cursor's and the rest's. */
    /* The cursor's row is brighter. */
    const uint32_t colour = chosen ? 0x80E6E3CFu : 0x80C2BE85u;
    const float w = 0.84f * size, h = 0.6f * size, t = 0.1f * size;
    const float x0 = x + 0.5f * (size - w), y0 = y + 0.5f * (size - h);
    const float x1 = x0 + w, y1 = y0 + h, r = 0.6f * t;

    /* The outline, its corners cut, no part over another. */
    rac2_ui_box(x0 + r, y0, x1 - r, y0 + t, colour);
    rac2_ui_box(x0 + r, y1 - t, x1 - r, y1, colour);
    rac2_ui_box(x0, y0 + r, x0 + t, y1 - r, colour);
    rac2_ui_box(x1 - t, y0 + r, x1, y1 - r, colour);
    rac2_ui_box(x0 + 0.5f * r, y0 + 0.5f * r, x0 + r, y0 + r, colour);
    rac2_ui_box(x1 - r, y0 + 0.5f * r, x1 - 0.5f * r, y0 + r, colour);
    rac2_ui_box(x0 + 0.5f * r, y1 - r, x0 + r, y1 - 0.5f * r, colour);
    rac2_ui_box(x1 - r, y1 - r, x1 - 0.5f * r, y1 - 0.5f * r, colour);
    /* Three rows of keys: two of five, then a key, the space bar and a key. */
    const float pad = 0.06f * size, gap = 0.06f * size;
    const float kx0 = x0 + t + pad, kx1 = x1 - t - pad, ky0 = y0 + t + pad, ky1 = y1 - t - pad;
    const float key_h = (ky1 - ky0 - 2.0f * gap) / 3.0f;
    const float key_w = (kx1 - kx0 - 4.0f * gap) / 5.0f;

    /* Draws the three rows of keys, top to bottom. */
    for (int row = 0; row < 3; ++row) {
        const float top = ky0 + (key_h + gap) * (float)row;

        /* The two top rows are five keys each. */
        if (row < 2) {
            /* Each key of the row. */
            for (int k = 0; k < 5; ++k) {
                const float left = kx0 + (key_w + gap) * (float)k;

                rac2_ui_box(left, top, left + key_w, top + key_h, colour);
            }

            continue;
        }

        rac2_ui_box(kx0, top, kx0 + key_w, top + key_h, colour);
        rac2_ui_box(kx0 + key_w + gap, top, kx1 - key_w - gap, top + key_h, colour);
        rac2_ui_box(kx1 - key_w, top, kx1, top + key_h, colour);
    }
}

/* func_00341A88 for this list: its icons, as much smaller as the rows are closer and in the middle
 * of their slots (full size, the tall ones met their frames), and on the Video row the icon the
 * title's Options list has there, from that list's sheet. */
static void list_icons(gaddr list) {
    const gaddr icon = list + LIST_ICON;
    const gaddr origin = GREF(gaddr, list + LIST_ORIGIN);
    const int chosen = GREF(int, list + PAUSE_LIST_CURSORS + 4u * PAUSE_OPTIONS_LIST);
    const int rows = GREF(int, list + PAUSE_LIST_COUNT);
    const gaddr icons = GREF(gaddr, list + PAUSE_LIST_ICONS);
    const float x = GREF(float, origin) + GREF(float, LIST_ICON_LEFT);
    const float y = GREF(float, origin + 4u) + GREF(float, LIST_ICON_FIRST);
    const gaddr size = GREF(gaddr, icon + SPRITE_SCALE);
    const float width = GREF(float, size);
    const float height = GREF(float, size + 4u);
    const float tighter = list_tighter();

    GREF(float, size) = width * tighter;
    GREF(float, size + 4u) = height * tighter;

    /* Each row's icon, centred in its slot at the squeezed size. */
    for (int i = 0; i < rows; ++i) {
        const float row_y = y + GREF(float, LIST_ICON_STEP) * (float)i;
        int index = 0;

        /* The keyboard and mouse's row has no icon in the game, so the port draws a keyboard. */
        if (row_kind(i, &index) == ROW_MOD && rac2_mod_pause_is_keyboard(index)) {
            keyboard_icon(
                x + 0.5f * width * (1.0f - tighter),
                row_y + 0.5f * height * (1.0f - tighter),
                width * tighter,
                i == chosen
            );
            continue;
        }

        func_00335E38(
            icon,
            x + 0.5f * width * (1.0f - tighter),
            row_y + 0.5f * height * (1.0f - tighter),
            0.0f,
            0.0f
        );
        /* The Video row's icon is on the title list's sheet. */
        func_00336920(
            icon,
            i == video_row() ? TITLE_ICON_SHEET : GREF(int, list + LIST_ICON_SHEET),
            GREF(int, icons + 4u * (gaddr)i)
        );
        /* The cursor's row's icon is brighter, as the game colours them. */
        GREF(unsigned int, func_00335E20(icon)) = i == chosen ? 0x70FFFEEDu : 0x60F0F0B0u;
        func_00336828(icon);
    }

    GREF(float, size) = width;
    GREF(float, size + 4u) = height;
}

/* The Specials list's mod row's icon: the Help list's Gadgets, where func_00341A88 would draw it. */
static void specials_icon(gaddr list) {
    const gaddr icon = list + LIST_ICON;
    const gaddr origin = GREF(gaddr, list + LIST_ORIGIN);
    const int row = specials_rows;

    func_00335E38(
        icon,
        GREF(float, origin) + GREF(float, LIST_ICON_LEFT),
        GREF(float, origin + 4u) + GREF(float, LIST_ICON_FIRST)
            + GREF(float, LIST_ICON_STEP) * (float)row,
        0.0f,
        0.0f
    );
    func_00336920(icon, GREF(int, list + LIST_ICON_SHEET), GADGETS_ICON);
    GREF(unsigned int, func_00335E20(icon)) =
        GREF(int, list + PAUSE_LIST_CURSORS + 4u * SPECIALS_LIST) == row ? 0x70FFFEEDu
                                                                         : 0x60F0F0B0u;
    func_00336828(icon);
}

/* The pause list's panel draw: for the longer Options list, the art squeezed and drawn in parts. */
void func_00341C20(gaddr list) {
    /* The Specials list with the mod's row: the game draws it but for that row's icon (its draw
     * would take the row's picture for a sheet), drawn after. */
    if (GREF(int, list + PAUSE_LIST_WHICH) == SPECIALS_LIST && specials_rows >= 0
        && GREF(int, list + PAUSE_LIST_COUNT) == specials_rows + 1) {
        GREF(int, list + PAUSE_LIST_COUNT) = specials_rows;
        func_00341C20__game(list);
        GREF(int, list + PAUSE_LIST_COUNT) = specials_rows + 1;

        /* The row's icon is drawn only while the list is shown. */
        if (GREF(int, list + LIST_ON) != 0) {
            specials_icon(list);
        }

        return;
    }

    /* Any other list, or Options without the port's rows, is drawn by the game. */
    if (GREF(int, list + PAUSE_LIST_WHICH) != PAUSE_OPTIONS_LIST
        || GREF(int, list + PAUSE_LIST_COUNT) != PAUSE_OPTIONS_ROWS + extra_rows()) {
        func_00341C20__game(list);
        return;
    }

    /* The list is hidden. */
    if (GREF(int, list + LIST_ON) == 0) {
        return;
    }

    static const unsigned sprites[PANEL_SPRITE_ROWS] = {
        0u, RAC2_K(LIST_SPRITE_1, 0x4Cu, func_00341C20), RAC2_K(LIST_SPRITE_2, 0xE4u, func_00341C20)
    };
    const gaddr origin = GREF(gaddr, list + LIST_ORIGIN);
    const float step = GREF(float, LIST_ICON_STEP);

    const float first_row =
        GREF(float, origin + 4u) + GREF(float, LIST_ICON_FIRST) + LIST_ICON_HALF;
    const int split = (int)(first_row + step * (PAUSE_OPTIONS_ROWS - 1.5f));

    func_00336320(list + LIST_TITLE_BAR);
    /* Above the first row the art is the page's header, which meets the title bar: it keeps its
     * size and place. The squeeze is about the first row, so both parts meet there. */
    const int header = (int)first_row;

    panel_clip(0, header - 1);

    /* The header part, at the art's own size. */
    for (int i = 0; i < PANEL_SPRITE_ROWS; ++i) {
        func_00336320(list + sprites[i]);
    }

    panel_clip(header, split - 1);

    /* The rows' part down to the split, squeezed. */
    for (int i = 0; i < PANEL_SPRITE_ROWS; ++i) {
        panel_sprite(list + sprites[i], first_row, 0.0f);
    }

    const int extra = extra_rows();

    /* One more part a row lower for each extra row; the last runs to the bottom edge. */
    for (int k = 1; k <= extra; ++k) {
        const int from = split + (int)(step * (float)(k - 1));

        /* The last part is clipped at the frame's last line, the others one row tall. */
        panel_clip(from, k == extra ? GS_LAST_LINE : split + (int)(step * (float)k) - 1);

        /* Each sprite of the art, moved down by k rows. */
        for (int i = 0; i < PANEL_SPRITE_ROWS; ++i) {
            panel_sprite(list + sprites[i], first_row, step * (float)k);
        }
    }

    panel_clip(0, GS_LAST_LINE);

    /* The page's name sits in the header, which is not squeezed. */
    func_00336A78(list + LIST_TITLE_TEXT);
    const gaddr cursor_scale = GREF(gaddr, list + LIST_CURSOR + SPRITE_SCALE);
    const float cursor_height = GREF(float, cursor_scale + 4u);

    GREF(float, cursor_scale + 4u) = cursor_height * list_tighter();
    func_00341A48(list);
    GREF(float, cursor_scale + 4u) = cursor_height;
    func_00341A68(list);
    list_icons(list);
}

#define CAMERA_HIDDEN_ROW 3 /* 16:9: the page's fourth row */
/* The page's data, each level's own copy (OPENRAC_DATA). */
#define CAMERA_LINES                                                                               \
    OPENRAC_DATA(RAC2_ADDR(0x001ADE00u)) /* each line's x and y words, 8 bytes a line */
#define CAMERA_ON_OFF                                                                              \
    OPENRAC_DATA(RAC2_ADDR(0x001ADE20u)) /* the text ids of "Normal" and "Inverted" */
#define CAMERA_SPEEDS                                                                              \
    OPENRAC_DATA(RAC2_ADDR(0x001ADE28u)) /* the text ids of the three rotation speeds */
/* The camera options' words: up and down, left and right (0 normal), and the speed (0 to 2). */
#define CAMERA_UP_DOWN RAC2_ADDR(0x001A7BA4u)
#define CAMERA_LEFT_RIGHT RAC2_ADDR(0x001A7BA8u)
#define CAMERA_SPEED RAC2_ADDR(0x001A7BACu)
#define CAMERA_SPEED_COUNT 3u
/* The camera rows' names (seen in game code: func_0033C738). */
#define TEXT_UP_DOWN RAC2_K(TEXT_UP_DOWN, 0x2DE2, func_0033C738)
#define TEXT_LEFT_RIGHT RAC2_K(TEXT_LEFT_RIGHT, 0x2DE1, func_0033C738)
#define TEXT_SPEED RAC2_K(TEXT_SPEED, 0x2F18, func_0033C738)

/* The Camera page's update: a mod's page or the Video rows take the pad; the hidden 16:9 row is
 * skipped. */
int func_0033C590(gaddr object, int buttons) {
    unsigned pressed = (unsigned)buttons;

    /* A mod's page (mod_pages.c): the panel's move only, the pad is the port's. */
    if (mod_page_shown() >= 0) {
        func_0033C590__game(object, 0);
        return 0;
    }

    /* The Video page takes the pad. */
    if (video_shown()) {
        video_rows_update(pressed, 1);
        /* The panel's move only: the camera's cursor and options stay. */
        pressed &= ~(MENU_UP | MENU_DOWN | MENU_CROSS);
    }

    const int row = GREF(int, object + CAMERA_CURSOR);

    func_0033C590__game(object, (int)pressed);

    /* Past the third row: round to the other end, as the game's cursor does at its fourth. */
    if (GREF(int, object + CAMERA_CURSOR) == CAMERA_HIDDEN_ROW) {
        /* Down from the third row goes to the first; up from the first goes to the third. */
        GREF(int, object + CAMERA_CURSOR) = row == 0 ? CAMERA_HIDDEN_ROW - 1 : 0;
    }

    return (int)(((unsigned)buttons >> 6) & 1u);
}

/* One of the camera's lines, as func_0033C738 prints it ("name: value", the menus' second font). */
static void camera_line(gaddr object, int row, gaddr name, gaddr value) {
    const gaddr line = page_buffers() + TEXT_BYTES;

    /* A row with no value shows its name alone. */
    if (value != 0) {
        snprintf((char*)G(line), TEXT_BYTES, "%s: %s", (const char*)G(name), (const char*)G(value));
    } else {
        snprintf((char*)G(line), TEXT_BYTES, "%s", (const char*)G(name));
    }

    func_0027FB40(
        GREF(int, CAMERA_LINES + 8u * (unsigned)row),
        GREF(int, CAMERA_LINES + 8u * (unsigned)row + 4u),
        GREF(int, object + CAMERA_CURSOR) == row ? RAC2_PAGE_ROW_CHOSEN : RAC2_PAGE_ROW_OTHER,
        line,
        -1
    );
}

/* The page's title, which the game sets once when it builds the page (func_0033C468), follows what
 * it shows: Camera, Video or a mod's page (its title drawn from mod_pages.c's text, which it puts
 * each frame). */
#define TEXT_CAMERA_TITLE RAC2_K(TEXT_CAMERA_TITLE, 0x2D98, func_0033C468)

/* The page object whose title the port changed, 0 for none. */
static gaddr titled_object;
static int titled_as; /* 1 Video, 2 a mod's page; the Camera page's own title otherwise */

/* Sets the Camera page object's title and hints for what it shows, when that changed. */
static void camera_title(gaddr object) {
    /* A mod's page first, then Video, else the Camera page itself. */
    const int as = mod_page_shown() >= 0 ? 2 : video_shown() ? 1 : 0;

    /* The title is set again only when what the page shows changes. */
    if (as == (titled_object == object ? titled_as : 0)) {
        return;
    }

    titled_object = as != 0 ? object : 0;
    titled_as = as;
    /* A mod's page gets its title and hints, Video and Camera their names and the game's hints. */
    func_0033B050(
        object + 8,
        as == 2 ? (int)rac2_mod_pause_title()
                : func_00288FB8(as == 1 ? TEXT_VIDEO : TEXT_CAMERA_TITLE),
        as == 2 ? (int)rac2_mod_pages_hint(0) : func_00288FB8(TEXT_PAGE_TOGGLE),
        as == 2 ? (int)rac2_mod_pages_hint(1) : func_00288FB8(TEXT_PAGE_EXIT)
    );
}

/* The Camera page's draw: a mod's page, the Video rows, or the camera's three rows without 16:9. */
void func_0033C738(gaddr object) {
    camera_title(object);

    /* A mod's page is drawn in the panel. */
    if (mod_page_shown() >= 0) {
        func_0033AF48(object + 8);
        rac2_mod_pages_draw((char*)G(rac2_mod_pause_title()), 48u);
        return;
    }

    /* The Video rows are drawn in the panel. */
    if (video_shown()) {
        func_0033AF48(object + 8);
        video_rows_draw();
        return;
    }

    func_0033AF48(object + 8);
    /* A set word reads the second text, "Inverted". */
    const int up_down = GREF(int, CAMERA_ON_OFF + (GREF(int, CAMERA_UP_DOWN) != 0 ? 4u : 0u));

    camera_line(object, 0, (gaddr)func_00288FB8(TEXT_UP_DOWN), (gaddr)func_00288FB8(up_down));
    /* A set word reads the second text, "Inverted". */
    const int left_right = GREF(int, CAMERA_ON_OFF + (GREF(int, CAMERA_LEFT_RIGHT) != 0 ? 4u : 0u));

    camera_line(object, 1, (gaddr)func_00288FB8(TEXT_LEFT_RIGHT), (gaddr)func_00288FB8(left_right));
    const unsigned mode = (unsigned)GREF(int, CAMERA_SPEED);
    /* A speed past the three known reads as the first. */
    const int speed = GREF(int, CAMERA_SPEEDS + 4u * (mode < CAMERA_SPEED_COUNT ? mode : 0u));

    camera_line(object, 2, (gaddr)func_00288FB8(TEXT_SPEED), (gaddr)func_00288FB8(speed));
}

/* A save's blocks into their places (func_0029B168: the memory card's load, func_00298F00, and
 * func_00298D28 both restore through it), the language and the Sound page kept. */
int func_0029B168(gaddr save, int slot, gaddr blocks) {
    const uint8_t language = GREF(uint8_t, LANGUAGE);
    int sound[SOUND_WORDS];

    /* Keeps the player's Sound page before the save overwrites it. */
    for (unsigned i = 0; i < SOUND_WORDS; ++i) {
        sound[i] = GREF(int, SOUND_WORD(i));
    }

    const int errors = func_0029B168__game(save, slot, blocks);

    GREF(uint8_t, LANGUAGE) = language;

    /* Puts the player's Sound page back over the save's. */
    for (unsigned i = 0; i < SOUND_WORDS; ++i) {
        GREF(int, SOUND_WORD(i)) = sound[i];
    }

    return errors;
}

/* Each frame (tools.c's on_frame): the game's 16:9 off, and the Sound page and the language as the
 * player left them, for the next run, once they have the remembered values. */
void rac2_options_frame(void) {
    GREF(uint8_t, WIDESCREEN) = 0;

    /* Before the first reset the words are the game's defaults, not the player's. */
    if (sound_put) {
        /* Each Sound page word to the settings file. */
        for (unsigned i = 0; i < SOUND_WORDS; ++i) {
            openrac_game_set_option(sound_keys[i], GREF(int, SOUND_WORD(i)));
        }

        openrac_game_set_option("game_language_index", GREF(uint8_t, LANGUAGE));
        rac2_remember_console_language(GREF(uint8_t, LANGUAGE));
    }
}
