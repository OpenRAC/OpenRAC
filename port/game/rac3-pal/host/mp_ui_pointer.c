/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The mouse, the touch and the keyboard on level 39's own screens: the offline ones, and the
 * online ones while the front end is not up. Each becomes one of the menu events the pad makes
 * (func_L39_00686138), after the game's own cursor has gone to what is under the pointer. The
 * screens take one event an update, and the window's input is good for one of them. */
#include <math.h>
#include <stdint.h>

#include "mp/game_protos.h"
#include "mp_log.h"
#include "mp_net_internal.h"
#include "mp_room.h"
#include "mp_ui_parts.h"
#include "mpui/pointer.h"

/* The ids of the screens only this file tells apart (mp_menus.h has the others). */
#define SCREEN_MESSAGE 11
#define SCREEN_OPTIONS 13
#define SCREEN_PICKER 34
#define SCREEN_CHOICES 37

/* The most widgets a screen's table holds. */
#define MAX_WIDGETS ((SCREEN_FOCUS - SCREEN_WIDGETS) / 4u)

/* A list widget: its rows, its cursor, the rows it shows at once and the first of them. The hub,
 * the city and Find Game have one of games or players, the city also one of chat. */
#define LIST_WIDGET 8
#define LIST_ROW_COUNT 0x64u
#define LIST_CURSOR 0x10168u
#define LIST_ROWS_SHOWN 0x1057Cu
#define LIST_FIRST_ROW 0x10580u

/* The titled list (screen 37) counts its choices apart from its widgets, six to a page. */
#define CHOICES_COUNT 0x6A8u
#define CHOICES_FIRST 0x6ACu
#define CHOICES_CURSOR 0x6B0u
#define CHOICES_PAGE 6

/* The pad record screen 34 reads by itself, 0 when it takes the menus' (func_L39_006CBC70). */
#define PICKER_PAD 0x2B0u

/* The eight rows of the results (screen 18), which have no widget to focus: the first row's
 * middle, the space between two, and the table's sides (L39_006A83B8). */
#define RESULTS_ROWS 8
#define RESULTS_TOP (230.0f / 448.0f * PICTURE_H)
#define RESULTS_PITCH (21.0f / 448.0f * PICTURE_H)
#define RESULTS_X 46.0f
#define RESULTS_W 420.0f

/* 1 once the manager has read the menus' pad in this update. */
static int g_pad_read;

void mp_ui_input_begin(void) {
    g_pad_read = 0;
}

/* The picker of the second player reads its own pad after the manager has read the menus': only
 * that read is the picker's. */
int mp_ui_owns_input(gaddr mgr, gaddr pad, int id, gaddr screen) {
    if (mgr != GREF(gaddr, SCREEN_MANAGER) || !screen) {
        return 0;
    }

    const int first = !g_pad_read;

    g_pad_read = 1;

    if (id == SCREEN_PICKER && GREF(gaddr, screen + PICKER_PAD)) {
        return !first && pad == GREF(gaddr, screen + PICKER_PAD);
    }

    return pad == GREF(gaddr, ACTIVE_PAD);
}

/* ---- The game's cursor ---- */

/* Returns whether screen `id` is a city or a clan's lobby. */
static int lobby_screen(int id) {
    return id == SCREEN_CITY || id == SCREEN_CLAN_LOBBY;
}

/* Returns whether widget `n` of screen `id` is a list, with a cursor of its own. */
static int list_control(int id, int n) {
    return (id == SCREEN_CITIES && n == 1) || ((lobby_screen(id) || id == SCREEN_HUB) && n == 10)
           || (lobby_screen(id) && n == 3)
           || ((id == SCREEN_FIND || lobby_screen(id)) && n == LIST_WIDGET);
}

/* Returns how many widgets `screen` has. */
static int widget_count(gaddr screen) {
    const int count = GREF(int32_t, screen + SCREEN_WIDGET_COUNT);

    return count >= 0 && count <= (int)MAX_WIDGETS ? count : 0;
}

/* Returns whether widget `n` of `screen` can have the cursor. */
static int can_focus(gaddr screen, int id, int n) {
    /* Texts these screens never act on: the hub's picture and labels, the keyboard's title and
     * line, and what is not one of a list's choices. */
    if ((id == SCREEN_HUB && n > 7 && n != 10) || (id == SCREEN_KEYBOARD && (n < 2 || n > 51))
        || (id == SCREEN_CHOICES && (n < 1 || n > CHOICES_PAGE))) {
        return 0;
    }

    const gaddr w = mp_ui_widget(screen, n);

    if (!w || GREF(int32_t, w + WIDGET_MODE) < MODE_PICKED) {
        return 0;
    }

    /* A city's list keeps the cursor until Triangle: only the game gives its headings back. */
    if (lobby_screen(id)) {
        const int focus = GREF(int32_t, screen + SCREEN_FOCUS);

        if ((focus == LIST_WIDGET || focus == 10) && focus != n) {
            return 0;
        }
    }

    return 1;
}

/* Moves the game's cursor to widget `n`. */
static void focus_widget(gaddr screen, int id, int n) {
    /* The titled list answers with its own cursor, not with the focused widget. */
    if (id == SCREEN_CHOICES) {
        const int row = GREF(int32_t, screen + CHOICES_FIRST) + n - 1;

        if (n < 1 || n > CHOICES_PAGE || row < 0 || row >= GREF(int32_t, screen + CHOICES_COUNT)) {
            return;
        }

        GREF(int32_t, screen + CHOICES_CURSOR) = row;
    }
    if (n != GREF(int32_t, screen + SCREEN_FOCUS)) {
        mp_func_L39_0068B2F8((int)screen, n, 0);
        mp_func_L39_00688340(SOUND_MOVE, 0, 0);
    }
}

/* Moves the cursor to the next widget that can have it, or the one before (`step` -1), and round at
 * the ends; with `edge` to the first or the last. */
static void tab_focus(gaddr screen, int id, int step, int edge) {
    const int count = widget_count(screen);
    const int focus = GREF(int32_t, screen + SCREEN_FOCUS);
    int order[MAX_WIDGETS];
    int total = 0, current = -1;

    for (int n = 0; n < count; ++n) {
        if (can_focus(screen, id, n)) {
            current = n == focus ? total : current;
            order[total++] = n;
        }
    }

    if (!total) {
        return;
    }

    const int next =
        edge || current < 0 ? (step > 0 ? 0 : total - 1) : (current + total + step) % total;

    focus_widget(screen, id, order[next]);
}

/* Moves the cursor of the list widget `w` to `row`, or to the end nearest to it. */
static void list_cursor(gaddr w, int row) {
    const int count = GREF(int32_t, w + LIST_ROW_COUNT);

    if (count <= 0 || count > 256) {
        return;
    }

    row = row < 0 ? 0 : row >= count ? count - 1 : row;

    if (row != GREF(int32_t, w + LIST_CURSOR)) {
        mp_func_L39_00682028((int)w, row);
        mp_func_L39_00688340(SOUND_MOVE, 0, 0);
    }
}

/* Goes to the first line of the list that has the cursor, or to its last; on a screen without one,
 * to the first widget or the last. */
static void go_to_end(gaddr screen, int id, int last) {
    const int focus = GREF(int32_t, screen + SCREEN_FOCUS);

    if (list_control(id, focus)) {
        list_cursor(mp_ui_widget(screen, focus), last ? 255 : 0);
    } else if (id == SCREEN_CHOICES) {
        const int row = last ? GREF(int32_t, screen + CHOICES_COUNT) - 1 : 0;

        if (row >= 0 && row < 256) {
#ifdef RAC3_PAL
            mp_func_L39_006CAAE8(screen, row);
#else
            ((int (*)(int, int))mp_func_L39_006C7FF8)((int)screen, row);
#endif
        }
    } else {
        tab_focus(screen, id, last ? -1 : 1, 1);
    }
}

/* Returns whether a key that moves the cursor by itself went down: Tab, Home or End. */
static int focus_key(const openrac_input* in) {
    return mp_ui_key_edge(in, 0x2B) || mp_ui_key_edge(in, 0x4A) || mp_ui_key_edge(in, 0x4D);
}

/* Returns the event of the key that went down, the pad's `event` when none did. */
static int key_event(gaddr screen, int id, const openrac_input* in, int event) {
    static const struct {
        int usage, event;
    } KEYS[] =
        {{0x29, GAME_TRIANGLE}, /* Escape */
         {0x28, GAME_CROSS},    /* Return */
         {0x58, GAME_CROSS},    /* the number pad's Enter */
         {0x52, GAME_UP},
         {0x51, GAME_DOWN},
         {0x50, GAME_LEFT},
         {0x4F, GAME_RIGHT},
         {0x4B, GAME_L1},  /* Page Up */
         {0x4E, GAME_L2}}; /* Page Down */

    if (mp_ui_key_edge(in, 0x2B)) {
        tab_focus(screen, id, mp_ui_shift_held(in) ? -1 : 1, 0);
        return 0;
    }
    /* While text is edited, the other keys are its own. */
    if (id == SCREEN_KEYBOARD) {
        return event;
    }
    if (mp_ui_key_edge(in, 0x4A) || mp_ui_key_edge(in, 0x4D)) {
        go_to_end(screen, id, !mp_ui_key_edge(in, 0x4A));
        return 0;
    }

    for (size_t n = 0; n < sizeof KEYS / sizeof KEYS[0]; n++) {
        if (mp_ui_key_edge(in, KEYS[n].usage)) {
            return KEYS[n].event;
        }
    }

    return event;
}

/* ---- The pointer ---- */

/* Sets `r` to where widget `n` can be clicked: left, top, width and height in the picture's units.
 * The place in the widget is its text's, which is smaller, larger or off to a side. */
static void control_area(gaddr screen, int id, int n, float r[4]) {
    const gaddr at = mp_ui_widget(screen, n) + WIDGET_RECT;
    const float width = GREF(float, at + 8u), height = GREF(float, at + 12u);

    r[0] = (GREF(float, at) - width * 0.5f) * PICTURE_W;
    r[1] = (GREF(float, at + 4u) - height * 0.5f) * PICTURE_H;
    r[2] = width * PICTURE_W;
    r[3] = height * PICTURE_H;

    /* These lay their fields out from the left edge (func_L39_0069A630). */
    if ((id == SCREEN_CREATE && n < 8) || id == SCREEN_OPTIONS || id == SCREEN_PICKER
        || (id == SCREEN_CHOICES && n >= 1)) {
        r[0] += r[2] * 0.5f;
    }
    if (lobby_screen(id) && (n == 7 || n == 9)) {
        r[0] += r[2] * 0.5f;
        r[2] = 0.33f * PICTURE_W;
    }
    if (list_control(id, n)) {
        return;
    }

    /* A message's buttons are a bar of this size (func_L39_006992D8). */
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

/* Returns whether widget `n` of screen `id` has values that Left and Right change. */
static int has_values(int id, int n) {
    return (id == SCREEN_CREATE && n >= 3 && n <= 7) || (id == SCREEN_PICKER && n <= 1)
           || (id == SCREEN_OPTIONS && (n == 7 || n >= 9));
}

/* What the pointer does in this update: where it is, whether it clicked, and how many rows, or
 * which way, it scrolls. */
typedef struct pointed {
    float x, y;
    int click;
    int rows;
    int sideways; /* GAME_LEFT or GAME_RIGHT, 0 none */
} pointed;

/* Points at the list `n`, whose area is `r`. Sets `done` when the event returned is all there is. */
static int point_list(gaddr screen, int id, int n, const float r[4], const pointed* p, int* done) {
    const gaddr w = mp_ui_widget(screen, n);

    *done = 1;

    /* The chat's lines scroll whatever has the cursor. */
    if (p->rows && lobby_screen(id) && n == 3) {
        list_cursor(w, GREF(int32_t, w + LIST_CURSOR) + p->rows);
        return 0;
    }

    const int row = mpui_list_hit(
        (p->y - r[1]) / r[3],
        GREF(int32_t, w + LIST_FIRST_ROW),
        GREF(int32_t, w + LIST_ROWS_SHOWN),
        GREF(int32_t, w + LIST_ROW_COUNT)
    );

    if (row < 0 && !p->rows) {
        return -1;
    }
    if (!can_focus(screen, id, n)) {
        /* A city's list opens by the heading before it. */
        if (lobby_screen(id) && (n == LIST_WIDGET || n == 10) && p->click
            && can_focus(screen, id, n - 1)) {
            focus_widget(screen, id, n - 1);
            return GAME_CROSS;
        }
        return -1;
    }

    list_cursor(w, p->rows ? GREF(int32_t, w + LIST_CURSOR) + p->rows : row);
    *done = 0;

    return 0;
}

/* Points at what lies under the pointer. Returns the event for the game, 0 none, -1 when nothing
 * there can be used. */
static int point_widget(gaddr screen, int id, const pointed* p) {
    const int count = widget_count(screen);

    for (int n = 0; n < count; ++n) {
        const gaddr w = mp_ui_widget(screen, n);

        if (!w || !GREF(int32_t, w + WIDGET_MODE)) {
            continue;
        }

        const int list = list_control(id, n);

        if (!list && !can_focus(screen, id, n)) {
            continue;
        }

        float r[4];

        control_area(screen, id, n, r);

        if (!(p->x >= r[0] && p->y >= r[1] && p->x < r[0] + r[2] && p->y < r[1] + r[3])) {
            continue;
        }
        if (id == SCREEN_CHOICES && p->rows) {
            return p->rows < 0 ? GAME_UP : GAME_DOWN;
        }
        if (p->sideways) {
            if (!can_focus(screen, id, n)) {
                return 0;
            }

            focus_widget(screen, id, n);
            return p->sideways;
        }
        if (list) {
            int done;
            const int event = point_list(screen, id, n, r, p, &done);

            if (done) {
                return event;
            }
        }

        focus_widget(screen, id, n);

        /* A value goes down on its left half and up on its right. */
        if (has_values(id, n) && (p->rows || p->click)) {
            const int down = p->rows ? p->rows < 0 : p->x < r[0] + r[2] * 0.5f;
            return down ? GAME_LEFT : GAME_RIGHT;
        }
        if (p->rows && !list) {
            return p->rows < 0 ? GAME_UP : GAME_DOWN;
        }

        return p->click ? GAME_CROSS : 0;
    }

    return -1;
}

/* Returns the event for what lies under the pointer, 0 none. */
static int point_at(gaddr screen, int id, const pointed* p) {
    const int event = point_widget(screen, id, p);

    if (event >= 0) {
        return event;
    }

    /* A click on the results' table goes on, as Cross does. */
    if (id == SCREEN_RESULTS && p->click && p->x >= RESULTS_X && p->x < RESULTS_X + RESULTS_W
        && p->y >= RESULTS_TOP - RESULTS_PITCH
        && p->y < RESULTS_TOP + RESULTS_ROWS * RESULTS_PITCH) {
        return GAME_CROSS;
    }
    if (p->click && mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: ui drop=outside client=%d screen=%d focus=%d\n",
            rac3_room_my_client(),
            id,
            GREF(int32_t, screen + SCREEN_FOCUS)
        );
    }

    return 0;
}

/* Returns the event of a mouse button other than the left one, 0 none. */
static int button_event(uint32_t buttons, int back) {
    if (back) {
        return GAME_TRIANGLE;
    }
    if (buttons & OPENRAC_MOUSE_MIDDLE) {
        return GAME_CIRCLE;
    }
    if (buttons & OPENRAC_MOUSE_BACK) {
        return GAME_SQUARE;
    }

    return buttons & OPENRAC_MOUSE_FORWARD ? GAME_START : 0;
}

/* Returns `turn`, how far the wheel turned, in whole rows. */
static int wheel_rows(float turn) {
    const float rows = turn > 0 ? ceilf(turn) : floorf(turn);

    return rows >= 256 ? 256 : rows <= -256 ? -256 : (int)rows;
}

int mp_ui_pointer_event(gaddr mgr, gaddr screen, int id, int event) {
    static uint32_t tick;
    static float last_x, last_y;
    const openrac_input* in = openrac_mp_ui_input();

    if (id < 0 || !in || tick == in->tick) {
        return event;
    }

    tick = in->tick;

    /* A popup takes the input; without one the current screen must be up. */
    if (!mp_ui_input_active(in)
        || (GREF(int32_t, mgr + MGR_POPUP) < 0 && !mp_ui_interactive(mgr))) {
        openrac_mp_ui_blur();
        mp_ui_keyboard_release();
        return event;
    }

    openrac_mp_ui_contact c = {0};
    const int touch = openrac_mp_ui_contact_read(mp_ui_context(), screen, &c);
    const int moved = in->pointer_x != last_x || in->pointer_y != last_y;

    last_x = in->pointer_x;
    last_y = in->pointer_y;

    const uint32_t buttons = touch || !in->pointer_inside ? 0 : in->mouse_pressed;
    const int click = touch ? c.tap : (buttons & OPENRAC_MOUSE_LEFT) != 0;
    const int press = touch ? c.pressed : click;
    const int held = touch ? c.held : (in->mouse_held & OPENRAC_MOUSE_LEFT) != 0;
    const float px = touch ? c.x : last_x, py = touch ? c.y : last_y;
    const int wheel = !touch && in->pointer_inside && (in->wheel_x != 0 || in->wheel_y != 0);
    const int button = button_event(
        buttons,
        mpui_back(id == SCREEN_KEYBOARD, mp_ui_key_edge(in, 0x2A), buttons & OPENRAC_MOUSE_RIGHT)
    );

    if (button) {
        return button;
    }
    /* The left button is Cross on the pad: beside the picture it does nothing. */
    if (!touch && !in->pointer_inside && (in->mouse_pressed & OPENRAC_MOUSE_LEFT)
        && event == GAME_CROSS) {
        return 0;
    }

    const int key = key_event(screen, id, in, event);

    if (focus_key(in) || (key && !wheel && !(click && key == GAME_CROSS))) {
        openrac_mp_ui_blur();
        mp_ui_keyboard_release();
        return key;
    }
    if (id == SCREEN_KEYBOARD
        && mp_ui_keyboard_point(
            screen, px, py, press, held, click, !touch && mp_ui_shift_held(in)
        )) {
        return 0;
    }
    if (touch && c.back) {
        return GAME_TRIANGLE;
    }
    /* A pointer that rests never pulls the cursor back from the pad. */
    if (touch ? (!press && !click && !c.rows)
              : (!in->pointer_inside || (!click && !wheel && !moved))) {
        return key;
    }

    const int alt = (in->keys[0xE2] | in->keys[0xE6]) & OPENRAC_KEY_HELD;
    const int sideways = wheel && (in->wheel_x != 0 || alt);
    const pointed p = {
        .x = (touch && c.rows ? c.start_x : px) * PICTURE_W,
        .y = (touch && c.rows ? c.start_y : py) * PICTURE_H,
        .click = click,
        .rows = touch                ? c.rows
                : wheel && !sideways ? wheel_rows(-in->wheel_y)
                                     : 0,
        .sideways = !sideways                            ? 0
                    : in->wheel_x > 0 || in->wheel_y < 0 ? GAME_RIGHT
                                                         : GAME_LEFT,
    };

    return point_at(screen, id, &p);
}
