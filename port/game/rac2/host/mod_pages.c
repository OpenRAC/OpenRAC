/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * The mods' pages in Going Commando's menus (openrac_api.ui_main_item, ui_page; game_host.h,
 * openrac_mod_pages_host): the port keeps what they show (game/common/mod_ui.cpp), this puts their
 * items in the title's main menu and draws them.
 *
 * The main menu's enter (func_002D5748) gives its list (the front end's block + 0x3E430, the big
 * list func_00341F38 draws, a row per item at a fixed step) the items at D_00261540, 20 bytes each
 * ({scale, text id, action, argument, 0}, ended by one without a text, as the Options items):
 * New Game (action 4), Load (5) and Options (3, the Options page). The main menu's tick
 * (func_002D55E0) hands the item under the cursor to MenuDoAction (func_002D5B58), whose action 3
 * makes its argument the page shown next (g_menuScreenBlock + 0x18). Here the list gets a copy of
 * the game's items with each mod's after the one it names, of action 3, its text an id no text of
 * the disc has (rac2_mod_pages_text below, through the text lookup's wrap in options.c), opening a
 * page of its own: a copy of the 16:9 page's description (the first Options item's, as the
 * developer mode's Planets page is, options.c), its parent (+0xE0) the main menu's page. While that
 * copy is the page shown, the 16:9 page's object draws the mod's page in its panel (options.c's
 * wraps of its update and draw call rac2_mod_pages_tick and rac2_mod_pages_draw): the title, a
 * window of its rows with the cursor's brighter, the footer, or a question. The port has the pad
 * then (mod_ui.cpp's filter_pad): the game sees no button, so its Triangle never takes the page
 * back; going back is the port's, the parent made the page shown next.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "game_protos.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/openrac_mod.h"
#include "rac2.h"

/* g_menuScreenBlock: + 0x14 the page shown, + 0x18 the next. */
#define MENU_SCREEN OPENRAC_DATA(RAC2_ADDR(0x001F2840u))
#define GUI OPENRAC_DATA(RAC2_ADDR(0x001A8CFCu)) /* g_guiInstance: the front end's block */
/* The main menu's items and the Options page's items (D_00261540, D_00261590), and the offset of
 * the main menu's list in the front end's block (seen in game code: func_002D5748). */
#define MAIN_ITEMS OPENRAC_DATA(RAC2_ADDR(0x00261540u))
#define OPTIONS_ITEMS OPENRAC_DATA(RAC2_ADDR(0x00261590u))
#define MAIN_LIST_OFFSET RAC2_K(MAIN_LIST_OFFSET, 0x3E430u, func_002D5748)
/* An item's size and its fields: text id, action, argument (seen in game code: func_002D5748). */
#define ITEM_BYTES 20u
#define ITEM_TEXT 4u
#define ITEM_ACTION 8u
#define ITEM_ARGUMENT 12u
/* The action that opens the page its argument names (seen in game code: func_002D5B58). */
#define ACTION_PAGE 3
#define PAGE_BYTES 0x130u /* a page's description: 14 boxes, then parent, kind and objects */
/* The offset of a page's parent, the page going back shows (assumed). */
#define PAGE_PARENT 0xE0u
/* The main menu's own items: New Game, Load and Options. */
#define GAME_ITEMS 3u
/* The most items the main menu's list gets, the mods' included. */
#define MAX_ITEMS (GAME_ITEMS + OPENRAC_UI_MAIN_ITEMS_MAX)
/* The texts' ids: past the disc's and below options.c's (0x7F01 on): the main menu's labels, the
 * pause menu's labels and their descriptions, a pause page's title. */
#define TEXT_FIRST 0x7E80
#define TEXT_PAUSE (TEXT_FIRST + OPENRAC_UI_MAIN_ITEMS_MAX)
#define TEXT_PAUSE_HELP (TEXT_PAUSE + OPENRAC_UI_PAUSE_ITEMS_MAX)
#define TEXT_PAUSE_TITLE (TEXT_PAUSE_HELP + OPENRAC_UI_PAUSE_ITEMS_MAX)
/* The Specials item's label and description. */
#define TEXT_SPECIALS (TEXT_PAUSE_TITLE + 1)
#define TEXT_SPECIALS_HELP (TEXT_SPECIALS + 1)
#define TEXT_LAST TEXT_SPECIALS_HELP
/* The room for one label or description in guest memory, terminator included. */
#define LABEL_BYTES 48u

/* func_002E5E58's sounds, as the menus' pages play them: the cursor, a choice, a refusal. */
#define SOUND_MOVE 3
#define SOUND_CHOOSE 4
#define SOUND_DENIED 5

/* The page's own footer in the hint box under the panel (the screen's 512 by 416, x the middle):
 * its lines about the box's middle, which the game's two hint lines share. */
#define PAGE_MIDDLE 0x100
#define FOOTER_MIDDLE 321
#define FOOTER_STEP 18
/* The room for one hint line and one printed line in guest memory, terminator included. */
#define HINT_BYTES 48u
#define LINE_BYTES 160u

static gaddr main_items; /* the game's items and the mods', ended by a zero item */
static gaddr pages[OPENRAC_UI_MAIN_ITEMS_MAX];        /* Each mod item's page copy, 0 for none. */
static gaddr pause_pages[OPENRAC_UI_PAUSE_ITEMS_MAX]; /* Each pause item's page, 0 for none. */
static gaddr specials_page;                           /* The Specials item's page, 0 for none. */
/* The pause menu's Specials page, which the item's page goes back to: the item's page is a copy of
 * the Camera page, whose back is the Options page (the pause menu's three lists are three pages). */
static gaddr specials_back;
static gaddr labels;      /* each mod item's label, LABEL_BYTES apiece */
static gaddr pause_texts; /* the pause items' labels, their descriptions, a page's title */
static gaddr line;        /* a line being printed */
static int mod_items;     /* The mods' main menu items in the list, 0 when none were added. */

/* Returns whether the title is up: the main program loaded, its front end's block there. */
static int title_up(void) {
    return openrac_game_loaded_overlay() == OPENRAC_OVERLAY_EXE && GREF(gaddr, GUI) != 0;
}

/* A level's pause menu: its program loaded, its front end's block there. */
static int pause_up(void) {
    const int overlay = openrac_game_loaded_overlay();

    return overlay != OPENRAC_OVERLAY_EXE && overlay >= 0 && GREF(gaddr, GUI) != 0;
}

/* Returns the guest buffer for pause text `id` (TEXT_PAUSE on), made on first use. */
static gaddr pause_text(int id) {
    /* The buffers are taken once and kept for the rest of the run. */
    if (pause_texts == 0) {
        pause_texts = openrac_guest_static(LABEL_BYTES * (gaddr)(TEXT_LAST - TEXT_PAUSE + 1));
        memset(G(pause_texts), 0, LABEL_BYTES * (gaddr)(TEXT_LAST - TEXT_PAUSE + 1));
    }

    return pause_texts + LABEL_BYTES * (gaddr)(id - TEXT_PAUSE);
}

int rac2_mod_pause_items(void) {
    const int n = openrac_mod_pages_items(1);

    return n < OPENRAC_UI_PAUSE_ITEMS_MAX ? n : OPENRAC_UI_PAUSE_ITEMS_MAX;
}

int rac2_mod_pause_label_text(int index) {
    return TEXT_PAUSE + index;
}

int rac2_mod_pause_help_text(int index) {
    return TEXT_PAUSE_HELP + index;
}

int rac2_mod_pause_is_keyboard(int index) {
    char label[32];

    return openrac_mod_pages_label(1, index, label, (int)sizeof(label))
           && strcmp(label, "Keyb. and Mouse") == 0;
}

void rac2_mod_pause_page(int index, gaddr page) {
    /* An index past the pause items has no slot to keep its page in. */
    if (index >= 0 && index < OPENRAC_UI_PAUSE_ITEMS_MAX) {
        pause_pages[index] = page;
    }
}

uint32_t rac2_mod_pause_title(void) {
    return pause_text(TEXT_PAUSE_TITLE);
}

int rac2_mod_specials_items(void) {
    const int n = openrac_mod_pages_items(3);

    return n < OPENRAC_UI_SPECIALS_ITEMS_MAX ? n : OPENRAC_UI_SPECIALS_ITEMS_MAX;
}

int rac2_mod_specials_label_text(void) {
    return TEXT_SPECIALS;
}

int rac2_mod_specials_help_text(void) {
    return TEXT_SPECIALS_HELP;
}

void rac2_mod_specials_page(gaddr page) {
    specials_page = page;
}

/* The page shown while the item's row is chosen, or as the item's page comes in, is the Specials
 * page: none other is moving in, or the item's is. */
static void specials_from_shown(void) {
    const gaddr now = GREF(gaddr, MENU_SCREEN + 0x14u);
    const gaddr next = GREF(gaddr, MENU_SCREEN + 0x18u);

    /* The page shown is the item's back when it is not the item's own and no other is coming in. */
    if (specials_page != 0 && now != 0 && now != specials_page
        && (next == 0 || next == now || next == specials_page)) {
        specials_back = now;
    }
}

void rac2_mod_specials_chosen(void) {
    specials_from_shown();
}

/* The game's items with the mods' after the ones they name, once (the mods' items are made at
 * their load, before the title). */
static void build(void) {
    /* The list is built once; later entries reuse it. */
    if (main_items != 0) {
        return;
    }

    mod_items = openrac_mod_pages_items(0);

    /* Items past the room the port keeps are left out. */
    if (mod_items > OPENRAC_UI_MAIN_ITEMS_MAX) {
        mod_items = OPENRAC_UI_MAIN_ITEMS_MAX;
    }

    /* With no mod items the game's own list stays. */
    if (mod_items <= 0) {
        return;
    }

    unsigned count = 0;

    /* Counts the game's items up to the first with no text, which ends the list. */
    while (count < GAME_ITEMS && GREF(int32_t, MAIN_ITEMS + ITEM_BYTES * count + ITEM_TEXT) != 0) {
        ++count;
    }

    const gaddr options = GREF(gaddr, OPTIONS_ITEMS + ITEM_ARGUMENT); /* the 16:9 page */
    const gaddr options_page = GREF(gaddr, MAIN_ITEMS + ITEM_BYTES * (count - 1) + ITEM_ARGUMENT);

    /* Items other than the three expected, or no 16:9 page to copy, add no mod items. */
    if (count != GAME_ITEMS || GREF(int32_t, OPTIONS_ITEMS + ITEM_ACTION) != ACTION_PAGE
        || GREF(int32_t, MAIN_ITEMS + ITEM_BYTES * 2 + ITEM_ACTION) != ACTION_PAGE || options == 0
        || options_page == 0) {
        openrac_game_warn("rac2 mod pages: the main menu's items are not the ones expected");
        mod_items = 0;
        return;
    }

    labels = openrac_guest_static(LABEL_BYTES * OPENRAC_UI_MAIN_ITEMS_MAX);
    line = openrac_guest_static(LINE_BYTES);
    main_items = openrac_guest_static(ITEM_BYTES * (MAX_ITEMS + 1));
    memset(G(main_items), 0, ITEM_BYTES * (MAX_ITEMS + 1));
    unsigned at = 0;

    /* Each game item goes in, then the mods' items that name it. */
    for (unsigned game = 0; game < GAME_ITEMS; ++game) {
        memcpy(G(main_items + ITEM_BYTES * at), G(MAIN_ITEMS + ITEM_BYTES * game), ITEM_BYTES);
        ++at;

        /* Mod items go after the game item they name, in their own order. */
        for (int i = 0; i < mod_items; ++i) {
            /* An item that names another game item is added after that one. */
            if (openrac_mod_pages_after(i) != (int)game) {
                continue;
            }

            pages[i] = openrac_guest_static(PAGE_BYTES);
            memcpy(G(pages[i]), G(options), PAGE_BYTES);
            /* Back from it is to the main menu, the Options page's parent. */
            GREF(gaddr, pages[i] + PAGE_PARENT) = GREF(gaddr, options_page + PAGE_PARENT);
            const gaddr item = main_items + ITEM_BYTES * at;

            memcpy(G(item), G(MAIN_ITEMS + ITEM_BYTES * game), ITEM_BYTES); /* its scale */
            GREF(int32_t, item + ITEM_TEXT) = TEXT_FIRST + i;
            GREF(int32_t, item + ITEM_ACTION) = ACTION_PAGE;
            GREF(gaddr, item + ITEM_ARGUMENT) = pages[i];
            ++at;
        }
    }
}

/* The main menu's enter: its list gets the items with the mods'. */
int func_002D5748(void) {
    const int result = func_002D5748__game();

    /* The pause menu has a list of its own; only the title's gets the mods' items. */
    if (title_up()) {
        build();

        /* A failed build leaves the game's own list. */
        if (main_items != 0) {
            func_00341EB0(GREF(gaddr, GUI) + MAIN_LIST_OFFSET, main_items);
        }
    }

    return result;
}

uint32_t rac2_mod_pages_text(int id) {
    /* The Specials item's label, and as its description its page's title (its label without). */
    if ((id == TEXT_SPECIALS || id == TEXT_SPECIALS_HELP) && rac2_mod_specials_items() > 0) {
        const gaddr text = pause_text(id);

        return openrac_mod_pages_label(
                   id == TEXT_SPECIALS ? 3 : 4, 0, (char*)G(text), (int)LABEL_BYTES
               )
                   ? text
                   : 0;
    }

    /* A pause item's label or description, made from the mod's label. */
    if (id >= TEXT_PAUSE && id < TEXT_PAUSE_HELP + rac2_mod_pause_items()) {
        /* Labels and descriptions are two runs of ids; each gives the same item index. */
        const int index = id < TEXT_PAUSE_HELP ? id - TEXT_PAUSE : id - TEXT_PAUSE_HELP;
        const gaddr text = pause_text(id);
        const int help = id >= TEXT_PAUSE_HELP;

        /* A label the mod no longer has gives no text, and the game shows its own. */
        if (!openrac_mod_pages_label(help ? 2 : 1, index, (char*)G(text), (int)LABEL_BYTES)) {
            return 0;
        }

        /* The description beside the list, from the page's title, a line as the game's own rows
         * have: "... settings." */
        if (help) {
            char* line = (char*)G(text);
            const size_t length = strlen(line);

            snprintf(line + length, LABEL_BYTES - length, " settings.");
        }

        return text;
    }

    /* Ids outside the mods' main menu labels are not this file's texts. */
    if (labels == 0 || id < TEXT_FIRST || id >= TEXT_FIRST + mod_items) {
        return 0;
    }

    const gaddr label = labels + LABEL_BYTES * (gaddr)(id - TEXT_FIRST);

    /* A label the mod no longer has gives no text. */
    if (!openrac_mod_pages_label(0, id - TEXT_FIRST, (char*)G(label), (int)LABEL_BYTES)) {
        return 0;
    }

    return label;
}

/* The page of item `index` is the page shown, or the next one (its switch). */
static int page_is(gaddr page, unsigned at) {
    return page != 0 && GREF(gaddr, MENU_SCREEN + at) == page;
}

/* Returns which mod page is shown (game_host.h's numbering), -1 for none. */
static int shown(void) {
    /* In a level only the pause pages can be shown. */
    if (pause_up()) {
        /* Finds the pause page the menu shows. */
        for (int i = 0; i < OPENRAC_UI_PAUSE_ITEMS_MAX; ++i) {
            /* The menu's shown page (+0x14) is this item's. */
            if (page_is(pause_pages[i], 0x14u)) {
                return OPENRAC_MOD_PAGES_PAUSE + i;
            }
        }

        /* The Specials item's page, shown as the pause menu's page 0x14. */
        if (page_is(specials_page, 0x14u)) {
            return OPENRAC_MOD_PAGES_SPECIALS;
        }

        return -1;
    }

    /* Outside the title and the pause menu no mod page can be shown. */
    if (!title_up()) {
        return -1;
    }

    /* Finds the main menu page the menu shows. */
    for (int i = 0; i < mod_items; ++i) {
        /* The menu's shown page (+0x14) is this item's. */
        if (page_is(pages[i], 0x14u)) {
            return i;
        }
    }

    return -1;
}

/* A mod's page drawn now: shown, or the next (as it flies in). */
static int drawn(void) {
    /* In a level only the pause pages can be drawn. */
    if (pause_up()) {
        /* Finds the pause page shown or coming in. */
        for (int i = 0; i < OPENRAC_UI_PAUSE_ITEMS_MAX; ++i) {
            /* The shown page (+0x14) or the next one (+0x18) is this item's. */
            if (page_is(pause_pages[i], 0x14u) || page_is(pause_pages[i], 0x18u)) {
                return OPENRAC_MOD_PAGES_PAUSE + i;
            }
        }

        /* The Specials item's page, shown or drawn as page 0x14 or 0x18. */
        if (page_is(specials_page, 0x14u) || page_is(specials_page, 0x18u)) {
            return OPENRAC_MOD_PAGES_SPECIALS;
        }

        return -1;
    }

    /* Outside the title and the pause menu no mod page can be drawn. */
    if (!title_up()) {
        return -1;
    }

    /* Finds the main menu page shown or coming in. */
    for (int i = 0; i < mod_items; ++i) {
        /* The shown page (+0x14) or the next one (+0x18) is this item's. */
        if (page_is(pages[i], 0x14u) || page_is(pages[i], 0x18u)) {
            return i;
        }
    }

    return -1;
}

/* Returns whether the title's main menu is shown and staying, with mod items in it. */
static int main_menu(void) {
    /* Without the title or mod items there is no main menu of the port's to report. */
    if (!title_up() || mod_items <= 0) {
        return 0;
    }

    const gaddr options_page = GREF(gaddr, MAIN_ITEMS + ITEM_BYTES * 2 + ITEM_ARGUMENT);
    /* The main menu is the Options page's parent; no Options page gives none. */
    const gaddr main = options_page != 0 ? GREF(gaddr, options_page + PAGE_PARENT) : 0;
    const gaddr next = GREF(gaddr, MENU_SCREEN + 0x18u);

    return main != 0 && page_is(main, 0x14u) && (next == 0 || next == main);
}

/* Makes mod item `index`'s page the one shown next. */
static void open_main(int index) {
    /* An index with no page opens nothing. */
    if (index >= 0 && index < mod_items && pages[index] != 0) {
        GREF(gaddr, MENU_SCREEN + 0x18u) = pages[index];
    }
}

/* Makes the shown mod page's parent the page shown next. */
static void go_back(void) {
    const int item = shown();

    /* The Specials item's page, else a pause item's, else a main menu item's, else none. */
    const gaddr page = item >= OPENRAC_MOD_PAGES_SPECIALS ? specials_page
                       : item >= OPENRAC_MOD_PAGES_PAUSE
                           ? pause_pages[item - OPENRAC_MOD_PAGES_PAUSE]
                       : item >= 0 ? pages[item]
                                   : 0;

    /* The Specials item's page goes back to Specials; with no mod page shown there is nothing to
     * go back from. */
    if (page == specials_page && specials_back != 0) {
        GREF(gaddr, MENU_SCREEN + 0x18u) = specials_back;
    } else if (page != 0) {
        GREF(gaddr, MENU_SCREEN + 0x18u) = GREF(gaddr, page + PAGE_PARENT);
    }
}

/* Plays the menus' sound for the port's cue: a move, a refusal, or a choice for any other. */
static void sound(int cue) {
    /* A cursor or page move sounds as a move, a refusal as one, the rest as a choice. */
    func_002E5E58(
        cue == OPENRAC_UI_SOUND_CURSOR || cue == OPENRAC_UI_SOUND_PAGE ? SOUND_MOVE
        : cue == OPENRAC_UI_SOUND_DENIED                               ? SOUND_DENIED
                                                                       : SOUND_CHOOSE,
        0,
        0
    );
}

/* The game's side of the mod pages, handed to the port. */
static const openrac_mod_pages_host host = {
    .shown = shown,
    .main_menu = main_menu,
    .open_main = open_main,
    .go_back = go_back,
    .sound = sound,
};

void rac2_install_mod_pages(void) {
    openrac_game_mod_pages = &host;
}

/* The 16:9 page object's (the title's) or the Camera page object's (a level's pause menu) update
 * while a mod's page is drawn: 1 when it is (the panel's move only, the buttons are the port's). */
int rac2_mod_pages_tick(void) {
    /* While the item's page comes in, the page it came from is kept for its back. */
    if (page_is(specials_page, 0x18u)) {
        specials_from_shown();
    }

    return drawn() >= 0;
}

/* The page's two hint lines in the hint box under the panel (the panel's own, the prompt bar:
 * options.c hands it these), what Cross and Triangle do now. */
static gaddr hints;

uint32_t rac2_mod_pages_hint(int which) {
    /* The buffers are taken once and kept for the rest of the run. */
    if (hints == 0) {
        hints = openrac_guest_static(2u * HINT_BYTES);
        memset(G(hints), 0, 2u * HINT_BYTES);
    }

    return hints + (gaddr)(which != 0) * HINT_BYTES;
}

/* Sets hint line `which` (0 the first, else the second) to `text`, cut to fit. */
static void hint(int which, const char* text) {
    snprintf((char*)G(rac2_mod_pages_hint(which)), HINT_BYTES, "%s", text);
}

/* Prints `text` centred on `x` at `y` in the menus' medium font, cut to the line buffer. */
static void print(int x, int y, unsigned long long colour, const char* text) {
    snprintf((char*)G(line), LINE_BYTES, "%s", text);
    func_0027FB40(x, y, (int)colour, line, -1);
}

/* The page's draw while a mod's page is drawn: its title into `title` (the panel's), its rows as
 * the game's Camera page draws its own (page_rows.c), the hints or the page's footer, or the
 * question. 1 when it is. */
int rac2_mod_pages_draw(char* title, unsigned title_bytes) {
    /* With no mod page drawn the game draws its own page. */
    if (drawn() < 0) {
        return 0;
    }

    static openrac_mod_pages_view view;
    static int top;
    static int last = -1;

    /* Another page opens at its top. */
    if (drawn() != last) {
        last = drawn();
        top = 0;
    }

    /* The port has no view of the page yet. */
    if (!openrac_mod_pages_view_of(&view)) {
        /* Flying in before the port has made it the page shown: the title only. */
        hint(0, "");
        hint(1, "");
        return 1;
    }

    snprintf(title, title_bytes, "%s", view.title);

    /* A question takes the place of the rows, answered with Cross or Triangle. */
    if (view.asking) {
        rac2_page_text_draw(view.question, RAC2_PAGE_ROW_CHOSEN);
        hint(0, "\x10 Yes");
        hint(1, "\x12 No");
        return 1;
    }

    const int shown = rac2_page_rows_window(view.rows, view.cursor, &top);
    char text[LINE_BYTES];

    /* Draws the rows in the window, each in the colour of its state. */
    for (int slot = 0; slot < shown; ++slot) {
        const int at = top + slot;
        const openrac_mod_pages_row* row = &view.row[at];

        /* A list: the label on the left and the value on the right, the cursor's brighter. */
        if (view.list) {
            rac2_page_pair_draw(
                slot,
                shown,
                at == view.cursor ? RAC2_PAGE_ROW_CHOSEN : RAC2_PAGE_ROW_OTHER,
                row->label,
                row->value
            );
            continue;
        }

        /* A row with a value shows it after its label; a row without shows the label alone. */
        if (row->value[0] != 0) {
            snprintf(text, sizeof text, "%s: %s", row->label, row->value);
        } else {
            snprintf(text, sizeof text, "%s", row->label);
        }

        /* Disabled rows are dim and text rows plain, before the cursor's row is lit. */
        const unsigned long long colour =
            (row->flags & OPENRAC_MOD_PAGES_ROW_DISABLED) ? RAC2_PAGE_ROW_DIM
            : (row->flags & OPENRAC_MOD_PAGES_ROW_TEXT)   ? RAC2_PAGE_ROW_TEXT
            : at == view.cursor                           ? RAC2_PAGE_ROW_CHOSEN
                                                          : RAC2_PAGE_ROW_OTHER;
        rac2_page_row_draw(slot, shown, colour, text);
    }

    rac2_page_marks_draw(top, shown, view.rows);

    /* The page's own footer in the hint box, its lines about the box's middle; else the hints, as
     * the Camera page's: Cross toggles a choice and selects anything else, Triangle goes back. */
    if (view.footer_lines > 0) {
        hint(0, "");
        hint(1, "");

        /* The footer's lines, centred on the hint box's middle line. */
        for (int i = 0; i < view.footer_lines; ++i) {
            print(
                PAGE_MIDDLE,
                FOOTER_MIDDLE - FOOTER_STEP * (view.footer_lines - 1) / 2 + FOOTER_STEP * i,
                RAC2_PAGE_ROW_TEXT,
                view.footer[i]
            );
        }

        return 1;
    }

    /* A list reads: Left and Right a screen of rows, Triangle back. */
    if (view.list) {
        hint(0, view.rows > RAC2_PAGE_SHOWN ? "Left/Right Scroll" : "");
        hint(1, "\x12 Back");
        return 1;
    }

    /* A cursor off the rows reads the first row for the hint. */
    const int cursor = view.cursor >= 0 && view.cursor < view.rows ? view.cursor : 0;
    const int choice = view.rows > 0 && (view.row[cursor].flags & OPENRAC_MOD_PAGES_ROW_CHOICE);

    /* Cross toggles a choice row and selects any other. */
    hint(0, choice ? "\x10 Toggle" : "\x10 Select");
    hint(1, "\x12 Back");

    return 1;
}
