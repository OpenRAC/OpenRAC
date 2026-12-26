/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's options: the port's Video page in the title's Options, the game's own 16:9
 * kept off, and the options a console forgets at power off remembered between runs, as Going
 * Commando's port has them (rac2/host/options.c).
 *
 * The title's Options page (the boot program's screen at D_001DA168: build func_003B55D8, update
 * func_003B5890) is a list widget (D_00280CF0, list 0: +4 the first row shown, +8 the cursor's row
 * among those shown, +0xC the rows, +0x10 how many are shown, +0x14 the columns, +0xB0 the cells,
 * 0x44 bytes each: the text, then +0x40 its state, 4 one the cursor skips) of two columns, a name
 * and a value, with the items at D_0037F830 (16 bytes each: the name's text id, enabled, the
 * action, the preview's animation; ended by a zero name): 16:9 (0x508, the byte +0xAD of the
 * options at D_00143950, NTSC-U's option_widescreen), Subtitles (0x148, the byte +6), the sound's
 * Stereo or Mono (0x146, the word +8) and the language (0x14F, the byte +0xB7, 1 to 5). Each
 * frame func_003B63D0 writes every row's name and value into its cells (the values at
 * D_0037F790, 0x20 bytes each), func_003B6090 follows the cursor (D_001D89B8) with the preview
 * (widget 0x1C0003, an animation a row) and func_003B5F78 acts on the menus' buttons: Cross the
 * row's action, Triangle back to the main menu.
 *
 * The window's picture has the player's shape (the Video page's Picture), so the game's 16:9,
 * which narrows the view for a television that stretches it back, is kept off, and its row gives
 * its place to the port's Video page, as Going Commando's 16:9 page does: Cross on it shows the
 * port's rows (game_host.h, openrac_game_option_*) in the same list, its four shown rows moving
 * with the cursor as the game's own lists scroll; Cross or Right steps the row under the cursor to
 * its next value, Left to the one before, Triangle goes back to the game's rows.
 *
 * Each row's picture is the preview widget's animation for it (the items' fourth word: 16:9's 5,
 * Subtitles' 2, the sound's 4, the language's 9), a Widget3D sprite drawn as the 2D layer's records
 * (ui2d.c, func_003AA780). The Video row keeps the 16:9 row's picture, the one the game shows for
 * its screen setting, and the Video page shows it as long as it is open.
 *
 * The mods' main-menu items (openrac_api.ui_main_item) are the Video page's last rows, after the
 * port's own: Cross on one shows that mod's page in the same list (game_host.h,
 * openrac_mod_pages_host, as Going Commando's mod_pages.c has them in its menus): its title, its
 * rows with the cursor's, its footer, or its question, written into the list's cells each frame
 * from openrac_mod_pages_view_of. The port has the pad while it shows (mod_ui.cpp): the cursor, a
 * choice, Cross and Triangle are the port's, and going back is to the Video page.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "game_protos.h"
#include "mpui/words.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "rac3_version.h"

/* The options block and the fields of it this file reads and keeps, as the file comment lays
 * them out. */
#define OPTIONS RAC3_ADDR(0x00143950u)
#define OPTION_SUBTITLES (OPTIONS + 0x06u) /* a byte */
#define OPTION_SOUND (OPTIONS + 0x08u)     /* a word: 0 mono, else stereo */
#define OPTION_WIDESCREEN (OPTIONS + 0xADu)
/* A byte: 1 English, 2 French, 3 German, 4 Spanish, 5 Italian. */
#define OPTION_LANGUAGE (OPTIONS + 0xB7u)

#define LIST RAC3_ADDR(0x00280CF0u) /* the Options page's list (func_003B9F88(0)) */
/* The list widget's fields and its cells' layout, as the file comment gives them. */
#define LIST_TOP 0x04u
#define LIST_CURSOR 0x08u
#define LIST_ROWS 0x0Cu
#define LIST_COLUMNS 0x14u
#define LIST_SCROLL 0x1Cu
#define LIST_CELLS 0xB0u
#define CELL_BYTES 0x44u
#define CELL_TEXT 0x40u
#define LIST_CAPACITY 0x9000u /* the cells' room (func_003B6128 gives the list 0x9000 bytes) */

#define CURSOR_ROW RAC3_ADDR(0x001D89B8u)  /* the Options row under the cursor (func_003B6090) */
#define PREVIEW_ROW RAC3_ADDR(0x001D89BCu) /* the row whose preview shows, -1 none yet */
#define PREVIEW 0x001C0003                 /* the preview's widget */
#define ROW_VIDEO 0                        /* the 16:9 row, the port's Video page in its place */
#define ITEMS RAC3_ADDR(0x0037F830u)       /* the Options items, 16 bytes each */
#define ITEM_PREVIEW 0x0Cu                 /* an item's preview animation */

#define MENU_TRIANGLE 0x10u /* the menus' buttons (the pad record's word at +0x1C4) */
#define MENU_CROSS 0x40u
#define MENU_RIGHT 0x2000u
#define MENU_LEFT 0x8000u
#define SOUND_CHOOSE 4 /* func_003A5748's sounds, as the menus play them */

#define LIST_SHOWN 0x10u /* how many rows the list shows at once */

/* True while the port's Video page shows in the Options list. */
static int video_open;
static int video_count;       /* the Video page's rows */
static int game_rows;         /* the list's rows while the Video page shows its own */
static int option_count;      /* the port's option rows of the Video page, the mods' items after */
static int mod_item = -1;     /* the mod's main-menu item whose page shows, -1 none */
static unsigned rows_written; /* frames on_frame counted since the Options rows were last written */

/* Returns the address of the list's cell at `column` and `row`. */
static gaddr list_cell(gaddr list, int column, int row) {
    const gaddr cells = GREF(gaddr, list + LIST_CELLS);
    const int columns = GREF(int32_t, list + LIST_COLUMNS);

    return cells + (gaddr)((columns * row + column) * (int)CELL_BYTES);
}

static gaddr cell(int column, int row) {
    return list_cell(LIST, column, row);
}

/* Returns the row under the cursor, counted from the list's first row. */
static int list_row(void) {
    return GREF(int32_t, LIST + LIST_TOP) + GREF(int32_t, LIST + LIST_CURSOR);
}

/* Empty the cells and reset scrolling, keeping the specified row selected. */
static void list_reset(gaddr list, int rows, int cursor) {
    const int columns = GREF(int32_t, list + LIST_COLUMNS);

    memset(G(list_cell(list, 0, 0)), 0, (size_t)(rows * columns) * CELL_BYTES);
    GREF(int32_t, list + LIST_ROWS) = rows;
    GREF(int32_t, list + LIST_TOP) = 0;
    GREF(int32_t, list + LIST_CURSOR) = cursor;
    GREF(int32_t, list + LIST_SCROLL) = 0;
}

/* The port's texts come in Ratchet & Clank's and Going Commando's code (options_menu.cpp
 * game_text: one byte from 0x80 for an accented letter, a vowel's four accents in turn from 0x80
 * for A, 0x88 E, 0x90 I, 0x98 O and 0xA0 U, capitals then small letters, then Ñ 0xA8, ñ, Ç 0xAA,
 * ç, ß 0xAC). This game's font has its own: 0x80 and then the letter's number, the capitals only
 * as its menus print them (read from its own French, German and Spanish options texts: Á 0x0C, Ä
 * 0x0E, Ç 0x0F, É 0x11, Í 0x14, Ñ 0x17, Ü 0x1E). A letter of which this game's number is not
 * known is printed without its accent. 0 for none. */
static int accented(unsigned code, char* plain) {
    static const char vowels[] = "AEIOU";

    /* Codes 0x80 to 0xA7 are the five vowels, eight each: four accents in capitals, then in
     * small letters. */
    if (code >= 0x80 && code < 0xA8) {
        const unsigned vowel = (code - 0x80) / 8;

        const unsigned accent = (code - 0x80) % 4; /* acute, grave, circumflex, diaeresis */
        *plain = vowels[vowel];
        static const unsigned char numbers[5][4] =
            {{0x0C, 0, 0, 0x0E}, {0x11, 0, 0, 0}, {0x14, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0x1E}};
        return numbers[vowel][accent];
    }

    /* The letters after the vowels: Ñ, Ç and ß, capital and small. */
    switch (code) {
        case 0xA8:
        case 0xA9:
            *plain = 'N';
            return 0x17;
        case 0xAA:
        case 0xAB:
            *plain = 'C';
            return 0x0F;
        case 0xAC:
            *plain = 'S';
            return 0;
        default:
            *plain = '?';
            return 0;
    }
}

/* The game's menus are in capitals: so are the port's texts in them, with their accented letters
 * in this game's font's code (above). The text is rewritten in place, within `room` bytes. */
static void capitals(gaddr text, int room) {
    char in[CELL_TEXT];

    snprintf(in, sizeof in, "%s", (const char*)G(text));
    char* out = (char*)G(text);
    int at = 0;

    /* Each byte of the text, while the cell has room for it and the closing zero. */
    for (const char* c = in; *c != 0 && at < room - 1; ++c) {
        const unsigned code = (unsigned char)*c;

        /* A plain ASCII byte only needs its small letter made a capital. */
        if (code < 0x80) {
            out[at++] = code >= 'a' && code <= 'z' ? (char)(code - 'a' + 'A') : (char)code;
            continue;
        }

        char plain = '?';
        const int number = accented(code, &plain);

        /* A known accent takes two bytes (0x80, then the letter's number); otherwise the plain
         * letter stands. */
        if (number != 0 && at < room - 2) {
            out[at++] = (char)0x80;
            out[at++] = (char)number;
        } else {
            out[at++] = plain;
        }
    }

    out[at] = 0;
}

/* Returns how many rows the list's cell buffer holds at its column count, 0 when it has no
 * columns. */
static int list_room(void) {
    const int columns = GREF(int32_t, LIST + LIST_COLUMNS);

    return columns > 0 ? (int)(LIST_CAPACITY / CELL_BYTES) / columns : 0;
}

/* Returns the Video page's row count: the port's options, then the mods' items, cut to the
 * list's room. Sets option_count. */
static int video_rows(void) {
    option_count = openrac_game_option_rows();
    const int rows = option_count + openrac_mod_pages_items(0);
    const int room = list_room();

    /* The port's own rows come first, so they alone may fill the list. */
    if (option_count > room) {
        option_count = room;
    }

    return rows < room ? rows : room;
}

/* Shows the port's Video page in the list when `open` is true, or puts the game's rows back. */
static void video_show(int open) {
    /* Opening fills the list with the port's rows; closing restores the game's row count. */
    if (open) {
        const int rows = video_rows();

        /* With no rows to show, the game's page stays as it is. */
        if (rows <= 0) {
            return;
        }

        /* The game's row count is kept only on the first open, not when a mod's page returns
         * here. */
        if (!video_open) {
            game_rows = GREF(int32_t, LIST + LIST_ROWS);
        }

        video_count = rows;
        list_reset(LIST, rows, 0);
        /* The 16:9 row's picture, shown at once (the game waits a few frames after the cursor
         * moves) and kept while the page is open. */
        func_003E8200(PREVIEW, GREF(int32_t, ITEMS + 16u * ROW_VIDEO + ITEM_PREVIEW));
        func_003E7DD0(PREVIEW, 1);
    } else {
        list_reset(LIST, game_rows, 0);
        GREF(int32_t, PREVIEW_ROW) = -1; /* the preview again, the row's */
    }

    video_open = open;
}

/* ---- The mods' pages in the list ---- */

/* Writes `text` into the list's cell, cut to the cell's text room. */
static void put_text(int column, int row, const char* text) {
    char* out = (char*)G(cell(column, row));

    strncpy(out, text, CELL_TEXT - 1u);
    out[CELL_TEXT - 1u] = 0;
}

/* Returns how many rows the list shows at once, 4 before the game has set it. */
static int list_window(void) {
    const int shown = GREF(int32_t, LIST + LIST_SHOWN);

    return shown > 0 ? shown : 4;
}

/* Tells the mods which of the `rows` rows of the Video page `list` shows now; 1 when one of them
 * draws them in its place. */
static int video_rows_shown(gaddr list, int rows) {
    const int top = GREF(int32_t, list + LIST_TOP);
    const int shown = GREF(int32_t, list + LIST_SHOWN);

    return openrac_menu_rows_options(
        top, shown > 0 ? shown : rows, rows, top + GREF(int32_t, list + LIST_CURSOR), NULL
    );
}

/* The mod's page in the list's cells: its title, its rows, its footer (or its question), the list's
 * window kept on the page's cursor. */
static void mod_page_text(void) {
    static openrac_mod_pages_view v;

    /* With no mod page to show, the cells keep what they have. */
    if (!openrac_mod_pages_view_of(&v)) {
        return;
    }

    const int room = list_room();
    int row = 0;
    int cursor = 0;
    const int columns = GREF(int32_t, LIST + LIST_COLUMNS);

    memset(G(cell(0, 0)), 0, (size_t)(room * columns) * CELL_BYTES);
    put_text(0, row++, v.title);

    /* A question shows alone with the answer buttons; otherwise the page's rows and its footer
     * show. */
    if (v.asking) {
        put_text(0, row, v.question);
        put_text(1, row++, "X / ^");
        cursor = 1;
        openrac_menu_rows_mod_page(0, 0, NULL);
    } else {
        /* The list's window, as it is set below: the title is its first row. */
        const int window = list_window();
        const int at = v.cursor + 1;
        const int from = at < window ? 0 : at - window + 1;
        const int first = from > 0 ? from - 1 : 0;
        /* A mod may draw the rows in this page's place. */
        const int drawn_by_mod = openrac_menu_rows_mod_page(first, from + window - 1 - first, NULL);

        /* Each of the page's rows that fits, with the cursor's row noted. */
        for (int i = 0; i < v.rows && row < room; ++i, ++row) {
            /* Rows a mod draws keep their places, empty. */
            if (!drawn_by_mod) {
                put_text(0, row, v.row[i].label);
                put_text(1, row, v.row[i].value);
            }

            /* The page's cursor becomes the list's cursor row. */
            if (i == v.cursor) {
                cursor = row;
            }
        }

        /* The footer lines go under the rows, as far as the list has room. */
        for (int i = 0; i < v.footer_lines && row < room; ++i) {
            put_text(0, row++, v.footer[i]);
        }
    }

    /* The game's font prints only capitals, so every written cell is turned into them. */
    for (int r = 0; r < row; ++r) {
        capitals(cell(0, r), (int)CELL_TEXT);
        capitals(cell(1, r), (int)CELL_TEXT);
    }

    GREF(int32_t, LIST + LIST_ROWS) = row;
    const int shown = list_window();
    const int top = cursor < shown ? 0 : cursor - shown + 1;

    GREF(int32_t, LIST + LIST_TOP) = top;
    GREF(int32_t, LIST + LIST_CURSOR) = cursor - top;
}

/* The page is the port's from the next tick on (mod_ui.cpp reads shown() then): until then the
 * list keeps the Video page's rows. */
static void mod_page_open(int item) {
    mod_item = item;
}

/* Returns the mod item whose page shows, -1 for none. */
static int mod_shown(void) {
    return mod_item;
}

/* Returns 0: no mod item opens from this game's main menu. */
static int mod_main_menu(void) {
    return 0; /* the items open from the Options page only */
}

/* Does nothing: mod items open from the Options page only. */
static void mod_open_main(int index) {
    (void)index;
}

/* Back to the Video page's rows. */
static void mod_go_back(void) {
    /* With no mod page open there is nothing to go back from. */
    if (mod_item < 0) {
        return;
    }

    mod_item = -1;
    video_show(1);
}

/* Plays the menus' choose sound for every cue of a mod page. */
static void mod_sound(int cue) {
    (void)cue;
    func_003A5748(SOUND_CHOOSE, 0, 0);
}

/* The mod pages' hooks for this game, handed to the port in func_003983C8. */
static const openrac_mod_pages_host mod_pages = {
    .shown = mod_shown,
    .main_menu = mod_main_menu,
    .open_main = mod_open_main,
    .go_back = mod_go_back,
    .sound = mod_sound,
};

/* The Options rows' texts, each frame: the port's while its page shows, else the game's with the
 * 16:9 row named Video, its value none. */
void func_003B63D0(void) {
    rows_written = 0;

    /* The page built again (the screen left another way than Triangle): the game's rows. */
    /* (A mod's page sets the rows itself; the frame hook lets it go when the page is gone.) */
    if (video_open && mod_item < 0 && GREF(int32_t, LIST + LIST_ROWS) != video_count) {
        video_open = 0;
    }

    /* Without the Video page the game writes its own rows, with the 16:9 row renamed Video. */
    if (!video_open) {
        func_003B63D0__game();
        openrac_game_option_word("Video", (char*)G(cell(0, ROW_VIDEO)), (int)CELL_TEXT);
        capitals(cell(0, ROW_VIDEO), (int)CELL_TEXT);
        GREF(char, cell(1, ROW_VIDEO)) = 0;
        return;
    }

    /* A mod's page writes its own cells. */
    if (mod_item >= 0) {
        mod_page_text();
        return;
    }

    const int rows = GREF(int32_t, LIST + LIST_ROWS);
    const int drawn_by_mod = video_rows_shown(LIST, rows);

    /* Each of the Video page's rows. */
    for (int row = 0; row < rows; ++row) {
        /* A mod draws them in this page's place: their cells stay, empty. */
        if (drawn_by_mod) {
            GREF(char, cell(0, row)) = 0;
            GREF(char, cell(1, row)) = 0;
            continue;
        }

        /* Rows past the port's options are the mods' items, with no value; the rest are the
         * port's options. */
        if (row >= option_count) {
            openrac_mod_pages_label(0, row - option_count, (char*)G(cell(0, row)), (int)CELL_TEXT);
            GREF(char, cell(1, row)) = 0;
        } else {
            openrac_game_option_row_text(
                row, (char*)G(cell(0, row)), (char*)G(cell(1, row)), (int)CELL_TEXT
            );
        }

        capitals(cell(0, row), (int)CELL_TEXT);
        capitals(cell(1, row), (int)CELL_TEXT);
    }
}

/* The preview follows the cursor among the game's rows, the Video row's the 16:9 row's own; the
 * Video page keeps it (its rows are the port's, which the game's items do not describe). */
void func_003B6090(void) {
    /* The Video page keeps the 16:9 row's preview, so the game's cursor follow is skipped. */
    if (video_open) {
        return;
    }

    func_003B6090__game();
}

/* The menus' buttons on the Options page: Cross on the Video row opens the port's page; on it,
 * Cross, Right and Left step the row under the cursor and Triangle goes back. */
void func_003B5F78(int screen, int buttons) {
    /* On the game's rows only Cross on the Video row is the port's; the game handles the rest. */
    if (!video_open) {
        /* Cross on the Video row opens the port's page in the list. */
        if ((buttons & MENU_CROSS) != 0 && GREF(int32_t, CURSOR_ROW) == ROW_VIDEO) {
            func_003A5748(SOUND_CHOOSE, 0, 0);
            video_show(1);
            return;
        }

        func_003B5F78__game(screen, buttons);
        return;
    }

    /* While a mod's page shows, the port reads the pad itself. */
    if (mod_item >= 0) {
        return; /* the port has the pad (mod_ui.cpp) */
    }

    /* Triangle leaves the Video page for the game's rows. */
    if ((buttons & MENU_TRIANGLE) != 0) {
        func_003A5748(SOUND_CHOOSE, 0, 0);
        video_show(0);
        return;
    }

    /* Cross on a mod's item opens that mod's page. */
    if ((buttons & MENU_CROSS) != 0 && list_row() >= option_count) {
        func_003A5748(SOUND_CHOOSE, 0, 0);
        mod_page_open(list_row() - option_count);
        return;
    }

    const int by = (buttons & (MENU_CROSS | MENU_RIGHT)) != 0 ? 1
                   : (buttons & MENU_LEFT) != 0               ? -1
                                                              : 0;

    /* A step on one of the port's rows changes that option, with the menus' sound. */
    if (by != 0 && list_row() < option_count) {
        openrac_game_option_step(list_row(), by);
        func_003A5748(SOUND_CHOOSE, 0, 0);
    }
}

/* Pause > Options > Audio / Visual uses a different instance of the same list.
 * Look up the console widescreen toggle by its text id, as the game's
 * func_L01_00490A50 does. on_frame keeps the console flag off. */
#define PAUSE_AV_ITEMS OPENRAC_LDATA(1, RAC3_LADDR(1, 0x002EB038u))
#define PAUSE_AV_CURSOR OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001D8D64u))
#define PAUSE_SLIDERS 0x1E0006 /* parent of both volume sliders in func_L01_0048FBF0 */
static int pause_video_rows;
static int pause_game_rows;
static int pause_video_row = -1;

/* The level's list has a smaller allocation than the title's. Its initializer
 * requires the cells to occupy strictly less than func_L01_0047DAE0() bytes. */
static int pause_option_count(void) {
    const int rows = openrac_game_option_rows();
    const int room = (func_L01_0047DAE0() - 1) / (2 * (int)CELL_BYTES);

    return rows < room ? rows : room;
}

/* The game updates the list cursor before calling this handler. While Video
 * is open, never index the seven console actions with a Video row number. */
void func_L01_00490970(gaddr screen, unsigned int buttons) {
    const gaddr list = (gaddr)func_L01_00498610(0);
    const int row = GREF(int32_t, list + LIST_TOP) + GREF(int32_t, list + LIST_CURSOR);

    if (pause_video_rows == 0) {
        if (row < 0 || row != pause_video_row
            || !(buttons & (MENU_CROSS | MENU_RIGHT | MENU_LEFT))) {
            func_L01_00490970__game(screen, buttons);
            return;
        }

        const int count = pause_option_count();

        if ((buttons & MENU_CROSS) && count > 0) {
            pause_video_rows = count;
            list_reset(list, count, 0);
            func_L01_00516D60(PAUSE_SLIDERS, 0);
            func_L01_004AAD58(SOUND_CHOOSE, 0, 0);
        }

        return;
    }

    if (buttons & MENU_TRIANGLE) {
        list_reset(list, pause_game_rows, pause_video_row);
        /* The original text routine also reads the cursor cached by func_L01_00490050. */
        GREF(int32_t, PAUSE_AV_CURSOR) = pause_video_row;
        func_L01_00516D60(PAUSE_SLIDERS, 1);
        pause_video_rows = 0;
        func_L01_004AAD58(SOUND_CHOOSE, 0, 0);
        return;
    }

    const int by = (buttons & (MENU_CROSS | MENU_RIGHT)) ? 1 : (buttons & MENU_LEFT) ? -1 : 0;

    if (by && row >= 0 && row < pause_video_rows) {
        openrac_game_option_step(row, by);
        func_L01_004AAD58(SOUND_CHOOSE, 0, 0);

        /* Changing Picture can add or remove the HUD row. Keep the selection
         * visible and clear any stale disabled cells before the next input. */
        const int count = pause_option_count();

        if (count > 0 && count != pause_video_rows) {
            const int selected = row < count ? row : count - 1;
            const int shown = GREF(int32_t, list + LIST_SHOWN);
            const int top = GREF(int32_t, list + LIST_TOP);
            const int last = count > shown ? count - shown : 0;
            const int first = top < last ? top : last;

            pause_video_rows = count;
            list_reset(list, count, selected - first);
            GREF(int32_t, list + LIST_TOP) = first;
        }
    }
}

/* The game's list draws the text and scrolls. A new Audio / Visual page
 * resets the row count even after leaving the pause menu with Start. */
void func_L01_00490A50(void) {
    const gaddr list = (gaddr)func_L01_00498610(0);

    if (!pause_video_rows || GREF(int32_t, list + LIST_ROWS) != pause_video_rows) {
        pause_video_rows = 0;
        func_L01_00490A50__game();
        pause_video_row = -1;
        pause_game_rows = GREF(int32_t, list + LIST_ROWS);

        for (int row = 0; row < pause_game_rows; ++row) {
            if (GREF(int32_t, PAUSE_AV_ITEMS + 12u * (gaddr)row) == 0x508) {
                pause_video_row = row;
                const gaddr name = list_cell(list, 0, row);

                openrac_game_option_word("Video", (char*)G(name), (int)CELL_TEXT);
                capitals(name, (int)CELL_TEXT);
                GREF(char, list_cell(list, 1, row)) = 0;
                break;
            }
        }

        return;
    }

    const int drawn_by_mod = video_rows_shown(list, pause_video_rows);

    for (int row = 0; row < pause_video_rows; ++row) {
        const gaddr name = list_cell(list, 0, row);
        const gaddr value = list_cell(list, 1, row);

        /* A mod draws them in this page's place: their cells stay, empty. */
        if (drawn_by_mod) {
            GREF(char, name) = 0;
            GREF(char, value) = 0;
            continue;
        }

        openrac_game_option_row_text(row, (char*)G(name), (char*)G(value), (int)CELL_TEXT);
        capitals(name, (int)CELL_TEXT);
        capitals(value, (int)CELL_TEXT);
    }
}

/* The 16:9 row's action: the port's page has its place (above); the byte stays off. */
void func_003B6588(void) {
    GREF(uint8_t, OPTION_WIDESCREEN) = 0;
}

/* The console's language code for the game's index and back (func_003983C8's table: the game's
 * 3 is German, the console's 4; its 4 Spanish, the console's 3), 0 for none. */
static int console_language(int game) {
    static const int codes[6] = {0, 1, 2, 4, 3, 5};

    return game >= 0 && game < 6 ? codes[game] : 0;
}

/* The frame hook below, and the one another part set before it, which this one calls first. */
static void on_frame(unsigned frame);
static void (*g_previous_on_frame)(unsigned frame);

/* The language as a word, for the port's own texts in the game's menus (the front end's language,
 * options_menu.cpp: 1 English, 2 French, 3 German, 4 Spanish, 5 Italian, the game's own indexes):
 * the game keeps it in a byte between others, so the port keeps a copy of it, each frame. */
static gaddr language_word;

/* Returns the address of the port's copy of the language as a word, made on first use with
 * English. */
gaddr rac3_language_word(void);

gaddr rac3_language_word(void) {
    /* The word is made on first use, starting at English until the first frame copies the game's
     * byte. */
    if (language_word == 0) {
        language_word = openrac_guest_static(4);
        GREF(int32_t, language_word) = 1;
    }

    return language_word;
}

/* The front end's start-up: it sets the language from the console's (openrac_game_language, the
 * one the port remembered); the options it leaves at their defaults get the remembered ones. */
void func_003983C8(void) {
    func_003983C8__game();
    const int subtitles = openrac_game_option("game_subtitles", -1);

    /* Only a remembered on or off is put back; -1 means none was kept. */
    if (subtitles == 0 || subtitles == 1) {
        GREF(uint8_t, OPTION_SUBTITLES) = (uint8_t)subtitles;
    }

    const int sound = openrac_game_option("game_playback", -1);

    /* Only a remembered sound mode is put back; -1 means none was kept. */
    if (sound >= 0) {
        GREF(int32_t, OPTION_SOUND) = sound;
    }

    /* The hook another part set (menu_log.c's) runs first, then this one. */
    if (openrac_game_on_frame != on_frame) {
        g_previous_on_frame = openrac_game_on_frame;
    }

    openrac_game_on_frame = on_frame;
    openrac_game_mod_pages = &mod_pages;
}

/* Each frame: the 16:9 off, and the options as the player left them, for the next run. */
static void on_frame(unsigned frame) {
    /* The hook another part set runs before this one. */
    if (g_previous_on_frame != NULL) {
        g_previous_on_frame(frame);
    }

    GREF(uint8_t, OPTION_WIDESCREEN) = 0;

    /* The Options page gone while a mod's page showed (the screen left another way): the port lets
     * the pad go. */
    if (++rows_written > 2 && mod_item >= 0) {
        mod_item = -1;
        video_open = 0;
    }

    const int index = GREF(uint8_t, OPTION_LANGUAGE);

    GREF(int32_t, rac3_language_word()) = index >= 1 && index <= 5 ? index : 1;
    const int language = console_language(index);

    /* A language the console knows is remembered for the next run and the front end's texts. */
    if (language > 0) {
        openrac_game_set_option("game_language", language);
        openrac_game_language = language;
        openrac_say_in(language);
    }

    openrac_game_set_option("game_subtitles", GREF(uint8_t, OPTION_SUBTITLES) != 0);
    openrac_game_set_option("game_playback", GREF(int32_t, OPTION_SOUND));
}
