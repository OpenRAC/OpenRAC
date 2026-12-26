/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * The rows of the port's pages in Going Commando's option panels (rac2.h): the Video page and the
 * developer's Planets page (options.c), and the mods' pages (mod_pages.c). They are drawn as the
 * game draws its own Camera page (func_0033C738): one line a row, "name: value", in the menus'
 * medium font (func_0027FB40), centred on the panel, the cursor's row brighter. Up to four rows sit
 * where the Camera page puts its rows; more are spread over the panel, and past PAGE_SHOWN the
 * rows scroll with the cursor, a mark on the right saying more are above or below.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "game_protos.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "rac2.h"

/* The font's texture and its scaled print (font.c's prototypes). */
unsigned long long func_0027C878(int index);
void func_0027F640(
    float x,
    float y,
    unsigned long long colour,
    gaddr text,
    int limit,
    float scale,
    unsigned long long tex0,
    gaddr glyphs
);
/* The medium font's glyphs (font.c's FONT_SMALL). */
#define FONT_MEDIUM RAC2_ADDR(0x00263EF0u)

/* The panel, in the game's 512 by 416 screen: its middle, the room a line may take across, and the
 * rows' tops: the Camera page's first row and step (its lines' table, D_001ADE00), and the span
 * more rows share, inside the panel's frame. */
#define PAGE_MIDDLE 256
#define LINE_WIDTH 340
#define LINE_HEIGHT 16
#define CAMERA_TOP 120
#define CAMERA_STEP 35
#define CAMERA_ROWS 4
#define SPREAD_TOP 108
#define SPREAD_BOTTOM 242
#define MARK_X 440
/* A text in place of the rows (a question): its lines' step, and their middle line's top, the
 * middle of the panel. */
#define TEXT_STEP 22
#define TEXT_MIDDLE 165
/* The room for one line of text in guest memory, terminator included. */
#define LINE_BYTES 160u

/* The guest buffer every row's text is copied into before the game's print reads it. */
static gaddr line;

/* Returns the guest line buffer, made and cleared on first use. */
static gaddr line_buffer(void) {
    /* The guest buffer is taken once and kept for the rest of the run. */
    if (line == 0) {
        line = openrac_guest_static(LINE_BYTES);
        memset(G(line), 0, LINE_BYTES);
    }

    return line;
}

int rac2_page_rows_window(int rows, int cursor, int* top) {
    /* Few enough rows all fit, so nothing scrolls; a negative count shows none. */
    if (rows <= RAC2_PAGE_SHOWN) {
        *top = 0;
        return rows < 0 ? 0 : rows;
    }

    /* A cursor above the window pulls it up to the cursor's row. */
    if (cursor < *top) {
        *top = cursor;
    } else if (cursor >= *top + RAC2_PAGE_SHOWN) {
        /* A cursor below the window pulls it down until the cursor's row is the last shown. */
        *top = cursor - RAC2_PAGE_SHOWN + 1;
    }

    /* The window never runs past the last row, so it stays full. */
    if (*top > rows - RAC2_PAGE_SHOWN) {
        *top = rows - RAC2_PAGE_SHOWN;
    }

    /* A window from before the rows shrank may point above the first row. */
    if (*top < 0) {
        *top = 0;
    }

    return RAC2_PAGE_SHOWN;
}

/* The top of row `slot` of `shown` rows on the panel. */
static int row_y(int slot, int shown) {
    /* Up to four rows take the Camera page's places; more share the panel's height evenly. */
    if (shown <= CAMERA_ROWS) {
        /* About the middle of the Camera page's four rows, as its 16:9 row was the fourth. */
        return CAMERA_TOP + CAMERA_STEP * (CAMERA_ROWS - shown) / 2 + CAMERA_STEP * slot;
    }

    return SPREAD_TOP + (SPREAD_BOTTOM - SPREAD_TOP) * slot / (shown - 1);
}

void rac2_page_row_boxes(int shown, openrac_menu_row_box* boxes) {
    /* The game's screen is 416 lines high, the picture the boxes are in 448. */
    const float lines = 448.0f / 416.0f;

    /* Every row has the panel's whole room across and one line of the font. */
    for (int slot = 0; slot < shown; ++slot) {
        boxes[slot].x = (float)(PAGE_MIDDLE - LINE_WIDTH / 2);
        boxes[slot].y = (float)row_y(slot, shown) * lines;
        boxes[slot].width = (float)LINE_WIDTH;
        boxes[slot].height = (float)LINE_HEIGHT * lines;
    }
}

void rac2_page_row_draw(int slot, int shown, unsigned long long colour, const char* text) {
    const gaddr at = line_buffer();

    snprintf((char*)G(at), LINE_BYTES, "%s", text);
    rac2_print_fit(PAGE_MIDDLE, row_y(slot, shown), (uint32_t)colour, at, LINE_WIDTH);
}

/* `text` from `left`, `room` across at most (smaller when wider), at the row's top `y`. */
static void print_left(float left, int y, unsigned long long colour, const char* text, int room) {
    const gaddr at = line_buffer();

    snprintf((char*)G(at), LINE_BYTES, "%s", text);
    const int width = func_0027F198(at, -1);
    const float scale = width > room && width > 0 ? (float)room / (float)width : 1.0f;

    func_0027F640(
        left,
        (float)y + 8.0f * (1.0f - scale),
        colour,
        at,
        -1,
        scale,
        func_0027C878(2),
        OPENRAC_DATA(FONT_MEDIUM)
    );
}

/* The gap kept between a list row's two texts. */
#define PAIR_GAP 12

void rac2_page_pair_draw(
    int slot, int shown, unsigned long long colour, const char* left, const char* right
) {
    const gaddr at = line_buffer();
    const int y = row_y(slot, shown);
    const float from = (float)(PAGE_MIDDLE - LINE_WIDTH / 2);

    /* The value keeps its width (up to half the room); the label has the rest. */
    snprintf((char*)G(at), LINE_BYTES, "%s", right);
    int right_width = right[0] != 0 ? func_0027F198(at, -1) : 0;

    /* Reserve at least half of the line for the location label. */
    if (right_width > LINE_WIDTH / 2) {
        right_width = LINE_WIDTH / 2;
    }

    const int left_room = LINE_WIDTH - right_width - (right_width > 0 ? PAIR_GAP : 0);

    print_left(from, y, colour, left, left_room);

    /* An empty value leaves the entire row to its label. */
    if (right_width > 0) {
        print_left(from + (float)(LINE_WIDTH - right_width), y, colour, right, right_width);
    }
}

void rac2_page_marks_draw(int top, int shown, int rows) {
    const gaddr at = line_buffer();

    snprintf((char*)G(at), LINE_BYTES, "v");

    /* Rows hidden above the window get a mark beside the first row shown. */
    if (top > 0) {
        /* The font has no arrow up ("^" is Triangle's icon): the "v" upside down. */
        const float half = 0.5f * (float)func_0027F198(at, -1);

        func_0027F640(
            (float)MARK_X + half,
            (float)row_y(0, shown) + 16.0f,
            RAC2_PAGE_ROW_TEXT,
            at,
            -1,
            -1.0f,
            func_0027C878(2),
            OPENRAC_DATA(FONT_MEDIUM)
        );
    }

    /* Rows hidden below the window get a "v" beside the last row shown. */
    if (top + shown < rows) {
        func_0027FB40(MARK_X, row_y(shown - 1, shown), (int)RAC2_PAGE_ROW_TEXT, at, -1);
    }
}

void rac2_page_text_draw(const char* text, unsigned long long colour) {
    /* Broken at spaces into lines that fit, at most four, centred on the panel as rows are. */
    char lines[4][LINE_BYTES];
    int count = 0;
    const gaddr at = line_buffer();
    const char* from = text;

    /* Each pass takes one line from the text, until it runs out or four lines are full. */
    while (*from != 0 && count < 4) {
        /* Spaces between lines are dropped so no line starts with one. */
        while (*from == ' ') {
            ++from;
        }

        size_t take = strlen(from);

        /* A line can be no longer than the buffer it is measured in. */
        if (take >= LINE_BYTES) {
            take = LINE_BYTES - 1;
        }

        /* The longest run of whole words that fits, else as much as the buffer holds. */
        for (;;) {
            memcpy(G(at), from, take);
            ((char*)G(at))[take] = 0;

            /* The loop ends once the words taken fit the panel's width. */
            if (func_0027F198(at, -1) <= LINE_WIDTH) {
                break;
            }

            size_t space = take;

            /* Steps back to the last space before the end, dropping the word that overflows. */
            while (space > 0 && from[space] != ' ') {
                --space;
            }

            /* No space left means the line is one word; it is kept whole. */
            if (space == 0) {
                break; /* one word wider than the panel: rac2_print_fit draws it smaller */
            }

            take = space;
        }

        memcpy(lines[count], from, take);
        lines[count][take] = 0;
        ++count;
        from += take;
    }

    /* The lines are drawn centred around the panel's middle line, one step apart. */
    for (int i = 0; i < count; ++i) {
        snprintf((char*)G(at), LINE_BYTES, "%s", lines[i]);
        const int y = TEXT_MIDDLE - TEXT_STEP * (count - 1) / 2 + TEXT_STEP * i;

        rac2_print_fit(PAGE_MIDDLE, y, (uint32_t)colour, at, LINE_WIDTH);
    }
}
