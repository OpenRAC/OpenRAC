/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 * An opt-in named ship destination. Menu rows belong to the host; guest code receives only
 * actual program IDs. The template and the original planet use different resource mounts. */
#include <stdio.h>
#include <string.h>

#include "rac1.h"

#define DATA(a) OPENRAC_DATA(a)
#define MENU_INDICES DATA(RAC1_ADDR(0x001602E0u)) /* menu_level_indices */
/* The first text id of the port's own: a destination's name, then 0x80 + level for a template
 * planet's area row and 0x100 + level for its planet row (assumed free in the game's ids). */
#define CUSTOM_TEXT 0x7B00

/* The ship menu's rows in guest memory, made once: items (12 bytes a row), level indices, the
 * destination of each row (-1 for a planet), the menu widget they were built for, the game's own
 * index array to put back, and the destinations' names (128 bytes each, then an empty one). Only
 * the game's thread touches them. */
static gaddr items, indices, choices, widget, previous_indices, labels;
/* The rows built, the destination picked and whether a pick waits for the level load. */
static int rows, pending_destination = -1, pending;

/* How a version declares the menu's builder (rac1_version.h can say otherwise): PAL's C takes the
 * menu and returns an int. */
#ifndef RAC1_SHIP_MENU_PARAMS
#define RAC1_SHIP_MENU_RESULT int
#define RAC1_SHIP_MENU_PARAMS gaddr menu
#define RAC1_SHIP_MENU_CALL(menu) func_00222848__game(menu)
#define RAC1_SHIP_MENU_RETURN(result) return result
#endif

/* The ship's list is rebuilt on each opening; no retail array is extended in place. */
RAC1_SHIP_MENU_RESULT func_00222848(RAC1_SHIP_MENU_PARAMS) {
    const int result = RAC1_SHIP_MENU_CALL(menu);

    /* With no added destinations the game's own list is shown as it is. */
    if (openrac_game_destination_count == 0) {
        RAC1_SHIP_MENU_RETURN(result);
    }

    const int count = openrac_game_front_end->levels;

    /* The arrays are sized for every planet and destination once and kept for the session. */
    if (items == 0) {
        items = openrac_guest_static((count + (int)openrac_game_destination_count + 1) * 12);
        indices = openrac_guest_static((count + (int)openrac_game_destination_count + 1) * 4);
        choices = openrac_guest_static((count + (int)openrac_game_destination_count + 1) * 4);
    }

    memset(G(items), 0, (count + (int)openrac_game_destination_count + 1) * 12);
    memset(G(indices), 0, (count + (int)openrac_game_destination_count + 1) * 4);
    rows = 0;
    memset(G(choices), 0xFF, (count + (int)openrac_game_destination_count + 1) * 4);

    /* The game's own planets first, in gGalaxyList's order. */
    for (int i = 0; i < count; ++i) {
        const int level = GREF(int, RAC1_ADDR(0x0013D618u) + 4u * i); /* gGalaxyList */

        /* Level 0 ends the galaxy list (assumed). */
        if (level == 0) {
            break;
        }

        /* A level the front end does not have has no row to show. */
        if (level < 0 || level >= count) {
            continue;
        }

        GREF(short, items + rows * 12) = GREF(short, DATA(RAC1_ADDR(0x001DE0C0u)) + level * 12);
        GREF(short, items + rows * 12 + 2) = 1;
        GREF(short, items + rows * 12 + 8) =
            GREF(short, DATA(RAC1_ADDR(0x001DE0C0u)) + level * 12 + 4);
        GREF(int, indices + rows * 4) = level;
        ++rows;
    }

    /* Keep each donor planet accessible, without adding duplicate rows for shared templates. */
    for (unsigned d = 0; d < openrac_game_destination_count; ++d) {
        const int level = openrac_game_destinations[d].level;
        int found = 0;

        /* A planet already listed is not listed twice. */
        for (int i = 0; i < rows; ++i) {
            found |= GREF(int, indices + i * 4) == level;
        }

        /* A donor planet the galaxy list left out gets a row of its own. */
        if (!found) {
            GREF(short, items + rows * 12) = GREF(short, DATA(RAC1_ADDR(0x001DE0C0u)) + level * 12);
            GREF(short, items + rows * 12 + 2) = 1;
            GREF(short, items + rows * 12 + 8) =
                GREF(short, DATA(RAC1_ADDR(0x001DE0C0u)) + level * 12 + 4);
            GREF(int, indices + rows * 4) = level;
            ++rows;
        }
    }

    /* A template planet's own row names it by a text of its own, so it keeps its name while the
     * planet texts name a destination (rac1_ship_destination_text). */
    for (int i = 0; i < rows; ++i) {
        const int level = GREF(int, indices + i * 4);

        /* A planet that is some destination's template takes the port's text ids. */
        for (unsigned d = 0; d < openrac_game_destination_count; ++d) {
            /* Only a template planet's texts are taken over by its destinations. */
            if (openrac_game_destinations[d].level == level) {
                GREF(short, items + i * 12) = (short)(CUSTOM_TEXT + 0x80 + level);
                GREF(short, items + i * 12 + 8) = (short)(CUSTOM_TEXT + 0x100 + level);
            }
        }
    }

    const int first_custom = rows;

    /* Then one row a destination, named by its own text id and loading its template. */
    for (unsigned d = 0; d < openrac_game_destination_count; ++d) {
        GREF(short, items + rows * 12) = CUSTOM_TEXT + d;
        GREF(short, items + rows * 12 + 2) = 1;
        GREF(int, indices + rows * 4) = openrac_game_destinations[d].level;
        GREF(int, choices + rows * 4) = d;
        ++rows;
    }

    /* The game's own index array is kept once, so a second opening does not keep ours instead. */
    if (GREF(gaddr, MENU_INDICES) != indices) {
        previous_indices = GREF(gaddr, MENU_INDICES);
    }

    GREF(gaddr, MENU_INDICES) = indices;
    GREF(gaddr, menu + 0x34) = items;
    /* The cursor starts on the destination Ratchet is at, else on the first row. */
    GREF(int, menu + 0x40) =
        openrac_game_active_destination >= 0 ? first_custom + openrac_game_active_destination : 0;
    widget = menu;
    pending = 0;
    fprintf(
        stderr,
        "[info] ship catalog: %u added destinations after %d original programs, %d available "
        "rows\n",
        openrac_game_destination_count,
        count,
        rows
    );
    RAC1_SHIP_MENU_RETURN(result);
}

/* Remember the logical selection before the ordinary menu converts it to a template ID. */
int func_0021BB90(gaddr menu) {
    const int ours =
        openrac_game_destination_count != 0 && menu == widget && GREF(gaddr, menu + 0x34) == items;
    const gaddr page = GREF(gaddr, DATA(RAC1_ADDR(0x001D5F70u)) + 4);

    /* The confirm button (pad bit 0x40, assumed) on the port's list on the shown page picks its
     * row. */
    if (ours && page != 0 && GREF(gaddr, page + 0x40) == menu
        && (GREF(int, RAC1_ADDR(0x0013CC04u)) & 0x40) != 0) {
        const int row = GREF(int, menu + 0x40);

        /* A cursor outside the rows built picks nothing. */
        if (row >= 0 && row < rows) {
            pending_destination = GREF(int, choices + row * 4);
            pending = 1;
        }
    }

    const int result = func_0021BB90__game(menu);

    /* A negative result closes the menu without a pick (assumed): forget it, put the array back. */
    if (ours && result < 0) {
        pending = 0;
        GREF(gaddr, MENU_INDICES) = previous_indices;
    }

    return result;
}

/* The game has already closed the ship computer. Request a real level load even when two
 * destinations share a template; retail's same-planet branch would only land in the old world. */
void func_L00_00290030(int target) {
    /* With no added destinations the game travels by its own rules. */
    if (openrac_game_destination_count == 0) {
        func_L00_00290030__game(target);
        return;
    }

    /* Only a pick made on the port's list names a destination. */
    const int destination = pending ? pending_destination : -1;

    const int custom = destination >= 0 && (unsigned)destination < openrac_game_destination_count
                       && target == openrac_game_destinations[destination].level;
    const int leaving_map = openrac_game_map != NULL;
    const int program = custom ? openrac_game_destinations[destination].level : target;

    /* A destination's template must be a program this build has, or the load cannot happen. */
    if (!openrac_game_has_level(program)) {
        openrac_game_crash("The ship selected an unavailable template program");
    }

    pending = 0;
    GREF(gaddr, MENU_INDICES) = previous_indices;

    /* An original planet from an original planet travels the game's way. */
    if (!custom && !leaving_map) {
        func_L00_00290030__game(target);
        return;
    }

    openrac_game_select_destination(custom ? destination : -1);
    fprintf(
        stderr,
        "[info] ship travel: destination %d, template %d, map mount %s\n",
        custom ? openrac_game_front_end->levels + destination : target,
        program,
        custom ? "on" : "off"
    );
    func_0022F4A0(program);
}

/* The destination the planet texts are about now: on the ship's planet list the row under the
 * cursor (-1 for an original planet), then the one picked until Ratchet lands there, elsewhere
 * the planet Ratchet is on. */
static int text_destination(void) {
    const gaddr page = GREF(gaddr, DATA(RAC1_ADDR(0x001D5F70u)) + 4);

    /* The port's list is the page shown: the row under the cursor decides. */
    if (widget != 0 && page != 0 && GREF(gaddr, page + 0x40) == widget
        && GREF(gaddr, widget + 0x34) == items) {
        const int row = GREF(int, widget + 0x40);

        /* A cursor outside the rows built names no destination. */
        return row >= 0 && row < rows ? GREF(int, choices + row * 4) : -1;
    }

    /* A pick waits for its level: its texts name it until Ratchet lands. */
    if (pending) {
        return pending_destination;
    }

    return openrac_game_active_destination;
}

/* Returns the destination the planet texts are about now, or -1 (text_destination). */
int rac1_ship_destination_shown(void) {
    return text_destination();
}

/* A separate text ID keeps the original planet's label intact; the template planet's own area
 * and name (level_select_texts, D_001DE0C0: the area's text, then the planet's) read as nothing
 * and the destination's name while it is the planet in question, so its galaxy label and map
 * page name it (the flight's caption is a picture: flight_pictures.c). */
gaddr rac1_ship_destination_text(int id) {
    /* With no added destinations every text is the game's. */
    if (openrac_game_destination_count == 0) {
        return 0;
    }

    /* The names are copied into guest memory once, with an empty text after them. */
    if (labels == 0) {
        labels = openrac_guest_static(openrac_game_destination_count * 128 + 4);

        /* 128 bytes a name, cut to fit. */
        for (unsigned i = 0; i < openrac_game_destination_count; ++i) {
            snprintf((char*)G(labels + i * 128), 128, "%s", openrac_game_destinations[i].name);
        }

        GREF(char, labels + openrac_game_destination_count * 128) = 0;
    }

    const int index = id - CUSTOM_TEXT;

    /* A destination's own text id is its name. */
    if (index >= 0 && (unsigned)index < openrac_game_destination_count) {
        return labels + index * 128;
    }

    const int d = text_destination();

    /* On an original planet the game's texts stand. */
    if (d < 0 || (unsigned)d >= openrac_game_destination_count) {
        return 0;
    }

    const gaddr row = DATA(RAC1_ADDR(0x001DE0C0u)) + openrac_game_destinations[d].level * 12;

    /* The template's planet name reads as the destination's name. */
    if (id == GREF(int, row + 4)) {
        return labels + d * 128;
    }

    /* The template's area name reads as nothing. */
    if (id == GREF(int, row)) {
        return labels + openrac_game_destination_count * 128;
    }

    return 0;
}

/* The game's own text id behind a template planet's list row (above); any other id as it is. */
int rac1_ship_text_id(int id) {
    const int levels = openrac_game_front_end->levels;

    /* Only ids in the template rows' range stand for a game text. */
    if (openrac_game_destination_count != 0 && id >= CUSTOM_TEXT + 0x80
        && id < CUSTOM_TEXT + 0x100 + levels) {
        const int area = id < CUSTOM_TEXT + 0x100;
        const int level = id - CUSTOM_TEXT - (area ? 0x80 : 0x100);

        /* An area id past the last level is not one the list made. */
        if (level < levels) {
            return GREF(int, DATA(RAC1_ADDR(0x001DE0C0u)) + level * 12 + (area ? 0 : 4));
        }
    }

    return id;
}
