/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The online front end on Up Your Arsenal: the disc's fonts and pictures it draws with, its place
 * in level 39's 2D pass, and the pad, keyboard, mouse and touch it reads.
 *
 * The game's font tables (seen in game code: func_0038E150 to func_0038E7E8, FontSelect, the text's
 * width and its print): a glyph is two words, its page and kerning, then its cell's place, size and
 * bearings in quarter pixels. */
#include "mp_front.h"

#include <rac3_version.h>
#include <stdint.h>
#include <string.h>

#include "exec.h"
#include "mp/game_protos.h"
#include "mp_backdrop.h"
#include "mp_bot.h"
#include "mp_front_live.h"
#include "mp_front_local.h"
#include "mp_front_parts.h"
#include "mp_menus.h"
#include "mpui/edit.h"
#include "openrac/frame.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/mp_front.h"
#include "openrac/mp_ui.h"
#include "openrac/openrac_mod.h"
#include "ui2d.h"
#include "ui_adapter.h"

/* ---- The game's fonts ---- */

/* Level 39's copies of the font tables: per font its glyphs and its kerning pairs. */
#define FONT_GLYPHS RAC3_MADDR(0x00241460u)
#define FONT_KERNING RAC3_MADDR(0x00241468u)

/* The first glyph of the characters the game writes in two bytes. */
#define TWO_BYTE_GLYPHS 0x7Fu
/* The French joined oe, which the lobby's keyboard does not type: Unicode's codes and the game's. */
#define UNICODE_CAPITAL_OE 0x152u
#define UNICODE_OE 0x153u
#define GAME_CAPITAL_OE 0x8037u
#define GAME_OE 0x8038u
/* A font's kerning list ends well before this many pairs. */
#define KERNING_MOST 64

const uint16_t* rac3_front_letters(void) {
    static uint16_t latin[256];

    /* The alphabet the lobby's own keyboard types with (func_L39_006DA090), read once. */
    if (latin[0] == 0) {
        latin[0] = 1;
        mp_func_L39_00595020();

        for (int c = 0xA1; c < 256; c++) {
            const int found = mp_func_L39_00595430(c);

            latin[c] = found > 32 && (found < 127 || (found & 0x8000)) ? (uint16_t)found : 0;
        }
    }

    return latin;
}

/* Returns the game's code of the Unicode character `code`, 0 when its fonts do not have it. */
static unsigned game_code(uint32_t code) {
    if (code > 32 && code < 127) {
        return code;
    }

    if (code == UNICODE_CAPITAL_OE || code == UNICODE_OE) {
        return code == UNICODE_OE ? GAME_OE : GAME_CAPITAL_OE;
    }

    if (code < 0xA1 || code > 0xFF) {
        return 0;
    }

    return rac3_front_letters()[code];
}

/* Returns the place of `code` in `font`'s glyph table, 0 for none. */
static gaddr glyph_record(int font, uint32_t code) {
    const gaddr table = GREF(gaddr, FONT_GLYPHS + 4u * (gaddr)font);
    const unsigned game = code == ' ' ? ' ' : game_code(code);

    if (table == 0 || table >= GUEST_RAM_SIZE || game == 0) {
        return 0;
    }

    const unsigned index =
        game < 0x80 ? game : (((game >> 8 & 0x7Fu) << 8) | (game & 0xFFu)) + TWO_BYTE_GLYPHS;
    const gaddr record = table + 8u * index;

    return record <= GUEST_RAM_SIZE - 8u ? record : 0;
}

static int front_glyph(int font, uint32_t code, openrac_front_glyph* out) {
    const gaddr record = glyph_record(font, code);

    if (record == 0) {
        return 0;
    }

    const uint32_t place = GREF(uint32_t, record);
    const uint32_t shape = GREF(uint32_t, record + 4u);

    memset(out, 0, sizeof *out);
    out->page = (int)(place & 0xFu);
    out->u = (float)(place >> 16 & 0x1FFu);
    out->v = (float)(shape & 0x1FFu);
    out->w = (float)(shape >> 23 & 0x3Fu);
    out->h = (float)(shape >> 17 & 0x3Fu);
    out->bearing = (float)(((place >> 25) + 2u) & 0xFCu) / 4.0f;
    out->rise = (float)(int8_t)(shape >> 9 & 0xFFu) / 4.0f;
    out->advance = (float)(((shape >> 29) + 2u) & 0xFCu) / 4.0f;

    /* An empty record is a character the font leaves out; a space has a width only. */
    return out->w > 0.0f;
}

static float front_kerning(int font, uint32_t code, uint32_t next) {
    const gaddr record = glyph_record(font, code);
    const gaddr after = glyph_record(font, next);
    const gaddr table = GREF(gaddr, FONT_KERNING + 4u * (gaddr)font);

    if (record == 0 || after == 0 || table == 0 || table >= GUEST_RAM_SIZE) {
        return 0.0f;
    }

    const uint32_t place = GREF(uint32_t, record);

    if ((place & 0xFFF0u) == 0) {
        return 0.0f;
    }

    const int wanted = (int)((after - GREF(gaddr, FONT_GLYPHS + 4u * (gaddr)font)) / 8u);
    gaddr pair = table + (place >> 2 & 0x3FFCu);

    for (int n = 0; n < KERNING_MOST && pair <= GUEST_RAM_SIZE - 4u; n++, pair += 4u) {
        if (GREF(int16_t, pair) == wanted) {
            return (float)GREF(int8_t, pair + 2u) / 4.0f;
        }

        if (GREF(uint8_t, pair + 3u) != 0) {
            break;
        }
    }

    return 0.0f;
}

/* ---- Its place in the frame ---- */

void rac3_front_spread(int on) {
    openrac_frame_anchor_at(rac3_ui2d_mp_level().cursor);
    openrac_frame_unclipped(on);
}

static const openrac_front_host FRONT_HOST = {
    front_glyph,
    front_kerning,
    rac3_ui_font_page,
    rac3_front_picture,
    rac3_front_shape,
    rac3_front_spread,
};

/* ---- The input ---- */

/* The lobby's menu events, 1 to 16 (func_L39_00686138), as the front end's presses. */
enum {
    PRESS_UP = 1 << 0,
    PRESS_DOWN = 1 << 1,
    PRESS_LEFT = 1 << 2,
    PRESS_RIGHT = 1 << 3,
    PRESS_ACCEPT = 1 << 4,
    PRESS_BACK = 1 << 5,
    PRESS_SQUARE = 1 << 6,
    PRESS_CIRCLE = 1 << 7,
    PRESS_L1 = 1 << 8,
    PRESS_R1 = 1 << 9,
    PRESS_L2 = 1 << 10,
    PRESS_R2 = 1 << 11,
    PRESS_START = 1 << 12,
    PRESS_SELECT = 1 << 13,
    PRESS_PAGE_UP = 1 << 14,
    PRESS_PAGE_DOWN = 1 << 15,
    PRESS_HOME = 1 << 16,
    PRESS_END = 1 << 17,
    PRESS_NEXT = 1 << 18,
    PRESS_PREVIOUS = 1 << 19,
    PRESS_CHAT = 1 << 20,
};

enum {
    EDIT_LEFT = 1 << 0,
    EDIT_RIGHT = 1 << 1,
    EDIT_HOME = 1 << 2,
    EDIT_END = 1 << 3,
    EDIT_BACKSPACE = 1 << 4,
    EDIT_DELETE = 1 << 5,
    EDIT_ENTER = 1 << 6,
    EDIT_ESCAPE = 1 << 7,
    EDIT_ALL = 1 << 8,
};

static const uint32_t EVENT_PRESSES[17] = {
    0,
    PRESS_UP,
    PRESS_DOWN,
    PRESS_LEFT,
    PRESS_RIGHT,
    PRESS_BACK,
    PRESS_CIRCLE,
    PRESS_ACCEPT,
    PRESS_SQUARE,
    PRESS_SELECT,
    PRESS_START,
    PRESS_L1,
    PRESS_L2,
    0,
    PRESS_R1,
    PRESS_R2,
    0,
};

/* The keyboard's keys that are not in the menus' own table (mpui/front/keys.h), by HID usage. */
enum {
    KEY_A = 0x04,
    KEY_BACKSPACE = 0x2A, /* the letters, the digits, Enter and Escape come before it */
    KEY_SPACE = 0x2C,
    KEY_DELETE = 0x4C,
    KEY_CONTROL = 0xE0,
    KEY_SHIFT = 0xE1,
    KEY_COMMAND = 0xE3,
    KEY_RIGHT_CONTROL = 0xE4,
    KEY_RIGHT_SHIFT = 0xE5,
    KEY_RIGHT_COMMAND = 0xE7,
};

/* A held arrow repeats after the first count of frames, then each time the second runs out: the
 * lobby's own pace (func_L39_00686138). */
#define REPEAT_FIRST 24
#define REPEAT_NEXT 6
/* The window's touch and clipboard belong to one owner; the front end's is no game address. */
#define FRONT_OWNER 0x46524E54u
#define LOBBY_OVERLAY 39
#define TYPED_BYTES 1024
/* A pad record's held buttons (host/pad.c), and L2 among them. */
#define PAD_HELD 0x1A0u
#define PAD_L2 1u
/* What the menus read of it: the buttons and the stick's directions held, and those that went down. */
#define PAD_MENU_HELD 0x1C0u
#define PAD_MENU_PRESSED 0x1C4u
/* The port also turns keys and clicks into the pad's buttons, for the game's own menus. For this
 * many ticks after a key or a click the pad's presses are those, not a pad's. */
#define KEYS_LAST 3

static struct {
    uint32_t pad;      /* presses since the last frame drawn */
    uint32_t held;     /* the pad's button to talk, while it is down */
    int by_keys;       /* ticks left in which the pad's presses are the keyboard's or the mouse's */
    int events;        /* the lobby read its events since then */
    int repeat[4];     /* frames until each arrow key presses again */
    int pad_repeat[4]; /* the same for the pad's directions, while the lobby does not read it */
    uint32_t tick;     /* the last input taken */
    uint32_t pad_tick; /* the last one the pad was looked at */
    float x, y;        /* where the pointer was */
    int touched;       /* a finger was down */
    int pressed;       /* the mouse's button was down */
    int device;        /* used last */
    char typed[TYPED_BYTES];
} g_input;

static openrac_mp_ui* g_contacts; /* owns the touch and the clipboard while the front end shows */
static int g_shown;
static int g_loading; /* LOADING is up */
static openrac_front_state g_state;

static int key_down(const openrac_input* in, int usage) {
    return (in->keys[usage] & OPENRAC_KEY_HELD) != 0;
}

static int key_went_down(const openrac_input* in, int usage) {
    return (in->keys[usage] & OPENRAC_KEY_PRESSED) != 0;
}

/* Returns the presses in `pressed` and those of the four directions in `held` that repeat now. */
static uint32_t repeat_directions(uint32_t pressed, uint32_t held, int left[4]) {
    /* The four directions are the first four bits. */
    for (int n = 0; n < 4; n++) {
        const uint32_t press = 1u << n;

        if (pressed & press) {
            left[n] = REPEAT_FIRST;
        } else if ((held & press) != 0 && --left[n] <= 0) {
            pressed |= press;
            left[n] = REPEAT_NEXT;
        }
    }

    return pressed;
}

/* Reads the pad the menus follow. The lobby does it with its events, but not before its first
 * screen: a server's rules may show then. */
static void read_pad(void) {
    static const struct {
        uint32_t button;
        uint32_t press;
    } BUTTONS[] = {
        {0x1000, PRESS_UP},
        {0x4000, PRESS_DOWN},
        {0x8000, PRESS_LEFT},
        {0x2000, PRESS_RIGHT},
        {0x40, PRESS_ACCEPT},
        {0x10, PRESS_BACK},
        {0x80, PRESS_SQUARE},
        {0x20, PRESS_CIRCLE},
        {0x4, PRESS_L1},
        {0x8, PRESS_R1},
        {0x1, PRESS_L2},
        {0x2, PRESS_R2},
        {0x800, PRESS_START},
        {0x100, PRESS_SELECT},
    };

    const gaddr pad = GREF(gaddr, ACTIVE_PAD);

    if (pad == 0 || pad > GUEST_RAM_SIZE - PAD_MENU_PRESSED - 4u) {
        return;
    }

    uint32_t pressed = 0;
    uint32_t held = 0;

    for (unsigned n = 0; n < sizeof BUTTONS / sizeof BUTTONS[0]; n++) {
        const uint32_t button = BUTTONS[n].button;

        pressed |= GREF(uint32_t, pad + PAD_MENU_PRESSED) & button ? BUTTONS[n].press : 0;
        held |= GREF(uint32_t, pad + PAD_MENU_HELD) & button ? BUTTONS[n].press : 0;
    }

    g_input.pad = repeat_directions(pressed, held, g_input.pad_repeat);
    g_input.held = held & PRESS_L2;
}

/* Returns the menu presses the keyboard made this tick, the directions repeated while held, and in
 * `held` those whose key is down. While the player types, the keys that write are left out. */
static uint32_t key_presses(const openrac_input* in, int editing, uint32_t* held) {
    uint32_t out = 0;

    *held = 0;

    for (int usage = KEY_A; usage < KEY_CONTROL; usage++) {
        const uint32_t press = openrac_front_key_press(usage);

        if (press == 0 || (editing && (usage <= KEY_BACKSPACE || usage == KEY_SPACE))) {
            continue;
        }

        out |= key_went_down(in, usage) ? press : 0;
        *held |= key_down(in, usage) ? press : 0;
    }

    out = repeat_directions(out, *held, g_input.repeat);

    if ((out & PRESS_NEXT) != 0 && (key_down(in, KEY_SHIFT) || key_down(in, KEY_RIGHT_SHIFT))) {
        out = (out & ~(uint32_t)PRESS_NEXT) | PRESS_PREVIOUS;
    }

    return out;
}

/* Returns whether a key or the mouse is in use this tick. */
static int uses_keys(const openrac_input* in) {
    for (int usage = 0; usage < OPENRAC_KEY_COUNT; usage++) {
        if (in->keys[usage] != 0) {
            return 1;
        }
    }

    return in->mouse_held != 0 || in->mouse_pressed != 0 || in->wheel_y != 0.0f;
}

/* Reads the keyboard: menu presses, or a text field's keys while the player types. */
static void read_keys(const openrac_input* in, int editing, openrac_front_input* out) {
    uint32_t held;
    const uint32_t presses = key_presses(in, editing, &held);

    out->extend = key_down(in, KEY_SHIFT) || key_down(in, KEY_RIGHT_SHIFT);

    if (editing) {
        const int command = key_down(in, KEY_CONTROL) || key_down(in, KEY_RIGHT_CONTROL)
                            || key_down(in, KEY_COMMAND) || key_down(in, KEY_RIGHT_COMMAND);

        out->edits |= presses & PRESS_LEFT ? EDIT_LEFT : 0;
        out->edits |= presses & PRESS_RIGHT ? EDIT_RIGHT : 0;
        out->edits |= presses & PRESS_HOME ? EDIT_HOME : 0;
        out->edits |= presses & PRESS_END ? EDIT_END : 0;
        out->edits |= key_went_down(in, KEY_DELETE) ? EDIT_DELETE : 0;
        out->edits |= command && key_went_down(in, KEY_A) ? EDIT_ALL : 0;
        out->presses |= presses & (PRESS_UP | PRESS_DOWN | PRESS_NEXT | PRESS_PREVIOUS);
        return;
    }

    out->presses |= presses;
    out->held |= held;
}

/* Reads the text typed since the last frame, with the editing keys that come as characters, and
 * what was pasted. */
static void read_text(openrac_front_input* out) {
    size_t length = 0;

    if (g_contacts != NULL) {
        const int pasted =
            openrac_mp_ui_take_paste(g_contacts, FRONT_OWNER, g_input.typed, TYPED_BYTES);
        length = pasted > 0 ? (size_t)pasted : 0;
    }

    for (uint32_t code; length + 5 < TYPED_BYTES && openrac_game_text_take(&code, 1) == 1;) {
        if (code == 8) {
            out->edits |= EDIT_BACKSPACE;
        } else if (code == 10 || code == 13) {
            out->edits |= EDIT_ENTER;
        } else if (code == 27) {
            out->edits |= EDIT_ESCAPE;
        } else if (code >= 32 && code < 0x80) {
            g_input.typed[length++] = (char)code;
        } else if (code >= 0xA0 && code < 0x800) {
            g_input.typed[length++] = (char)(0xC0u | code >> 6);
            g_input.typed[length++] = (char)(0x80u | (code & 0x3Fu));
        } else if (code >= 0x800 && code < 0x10000) {
            g_input.typed[length++] = (char)(0xE0u | code >> 12);
            g_input.typed[length++] = (char)(0x80u | (code >> 6 & 0x3Fu));
            g_input.typed[length++] = (char)(0x80u | (code & 0x3Fu));
        }
    }

    g_input.typed[length] = 0;
    out->typed = g_input.typed;
}

/* Reads the mouse, or the finger that is on the picture. */
static void read_pointer(const openrac_input* in, openrac_front_input* out) {
    openrac_mp_ui_contact contact = {0};

    if (g_contacts != NULL && openrac_mp_ui_contact_read(g_contacts, FRONT_OWNER, &contact)) {
        out->touch = out->has_pointer = 1;
        out->x = contact.x;
        out->y = contact.y;
        out->pointer_pressed = contact.pressed;
        out->pointer_down = contact.held;
        out->pointer_released = g_input.touched && !contact.held;
        out->pointer_moved = 1;
        g_input.touched = contact.held;
        return;
    }

    g_input.touched = 0;
    out->x = in->pointer_x;
    out->y = in->pointer_y;
    out->has_pointer = 1;
    out->pointer_moved = in->pointer_x != g_input.x || in->pointer_y != g_input.y;
    out->pointer_pressed = (in->mouse_pressed & OPENRAC_MOUSE_LEFT) != 0;
    /* A click quicker than a frame was down for this one: it is let go in the next. */
    out->pointer_down = out->pointer_pressed || (in->mouse_held & OPENRAC_MOUSE_LEFT) != 0;
    out->pointer_released = g_input.pressed && !out->pointer_down;
    out->wheel = in->wheel_y;
    out->presses |= in->mouse_pressed & (OPENRAC_MOUSE_RIGHT | OPENRAC_MOUSE_BACK) ? PRESS_BACK : 0;
    g_input.pressed = out->pointer_down;
    g_input.x = in->pointer_x;
    g_input.y = in->pointer_y;
}

/* Returns the device whose buttons the screens name: the one used last. */
static int prompt_device(void) {
    /* A player card's input numbers: pads, then the keyboard and touch. */
    switch (openrac_online.input) {
        case 1:
            return OPENRAC_FRONT_DEVICE_PLAYSTATION;
        case 4:
            return OPENRAC_FRONT_DEVICE_KEYBOARD;
        case 5:
            return OPENRAC_FRONT_DEVICE_TOUCH;
        default:
            return OPENRAC_FRONT_DEVICE_XBOX;
    }
}

/* Collects a frame's input. */
static openrac_front_input read_input(void) {
    openrac_front_input out = {0};
    const openrac_input* in = openrac_mp_ui_input();
    const int editing = openrac_front_editing();

    out.seconds = 1.0f / 60.0f;
    out.device = prompt_device();
    out.has_keyboard = out.device == OPENRAC_FRONT_DEVICE_KEYBOARD;
    openrac_game_text_input(editing);

    if (g_contacts == NULL) {
        g_contacts = openrac_mp_ui_create();
    }

    /* Once a tick, as the lobby would. */
    if (in != NULL && in->tick != g_input.pad_tick) {
        g_input.pad_tick = in->tick;

        if (!g_input.events) {
            read_pad();
        }

        g_input.events = 0;
    }

    /* The port's own menu, or another window, has the input. */
    if (in == NULL || !in->focused || in->captured || in->overlay) {
        openrac_mp_ui_blur();

        if (in == NULL || !in->overlay) {
            out.presses = g_input.pad;
            out.held = g_input.held;
        }

        g_input.pad = 0;
        return out;
    }

    openrac_mp_ui_bind(g_contacts, LOBBY_OVERLAY, FRONT_OWNER, editing);

    /* A tick's keys and buttons count once, however often it is drawn. */
    if (in->tick != g_input.tick) {
        g_input.tick = in->tick;
        g_input.by_keys = uses_keys(in) ? KEYS_LAST : g_input.by_keys - (g_input.by_keys > 0);

        if (!rac3_front_local_keys_taken()) {
            read_keys(in, editing, &out);
        }

        read_pointer(in, &out);
    }

    if (editing) {
        read_text(&out);
    }

    if (g_input.by_keys == 0) {
        out.presses |= g_input.pad;
        out.held |= g_input.held;
    }

    g_input.pad = 0;

    return out;
}

/* ---- The frame ---- */

/* Plays the menu sounds the front end asks for (level_sound_play_now, func_L39_00688340). */
static void play_sounds(uint32_t sounds) {
    static const struct {
        uint32_t bit;
        int sound;
    } SOUNDS[] = {
        {OPENRAC_FRONT_SOUND_DENIED, 5},
        {OPENRAC_FRONT_SOUND_BACK, 0x17},
        {OPENRAC_FRONT_SOUND_SELECT, 4},
        {OPENRAC_FRONT_SOUND_MOVE, 3},
    };

    /* One a frame, the one that says most. */
    for (unsigned n = 0; n < sizeof SOUNDS / sizeof SOUNDS[0]; n++) {
        if (sounds & SOUNDS[n].bit) {
            mp_func_L39_00688340(SOUNDS[n].sound, 0, 0);
            return;
        }
    }
}

int rac3_front_shown(void) {
    return g_shown;
}

int rac3_front_event(gaddr pad, int event) {
    if (!g_shown) {
        return 0;
    }

    /* The menus follow the first player's pad alone. */
    if (pad != GREF(gaddr, ACTIVE_PAD)) {
        return 1;
    }

    g_input.events = 1;
    g_input.held = (GREF(uint32_t, pad + PAD_HELD) & PAD_L2) != 0 ? PRESS_L2 : 0;

    if (event > 0 && event < (int)(sizeof EVENT_PRESSES / sizeof EVENT_PRESSES[0])) {
        g_input.pad |= EVENT_PRESSES[event];
    }

    return 1;
}

int rac3_front_loads(void) {
    return g_loading || g_shown;
}

void rac3_front_draw_loading(void) {
    static const openrac_front_input NOTHING = {.seconds = 1.0f / 60.0f};

    /* The room's last frame says who plays and where; the game's record says the rest. */
    if (!g_loading) {
        openrac_game_text_input(0);
    }

    g_loading = 1;
    g_shown = 0;

    /* Nobody waits in front of a bot's loading screen. */
    if (mp_bot()) {
        return;
    }

    g_state.stage = OPENRAC_FRONT_STAGE_LOADING;
    rac3_front_fill_loading(&g_state);
    rac3_front_shapes_kept(1);
    openrac_front_frame(&g_state, &NOTHING);
    rac3_front_shapes_kept(0);
    openrac_frame_anchor(0);

    /* Nothing is chosen here, so nothing is carried out. */
    for (openrac_front_command command; openrac_front_take(&command);) {
    }
}

int rac3_front_draw(void) {
    const int demo = rac3_front_demo(&g_state);

    g_loading = 0;

    if (!demo && !rac3_front_live(&g_state)) {
        if (g_shown) {
            openrac_front_reset();
            openrac_game_text_input(0);
        }

        g_shown = 0;
        rac3_front_opened(0);
        return 0;
    }

    /* A bot has the menus' state and no picture of them. */
    if (mp_bot()) {
        g_shown = 1;
        rac3_front_opened(1);
        return 1;
    }

    if (!g_shown) {
        rac3_ui_adapter_install();
        openrac_front_install(&FRONT_HOST);
        openrac_front_program_changed();
        rac3_front_pictures_reset();
        rac3_front_shapes_reset();
    }

    /* The map a screen shows, over the menus' own picture and under every panel. */
    const int own_map = g_state.map_picture == RAC3_FRONT_CUSTOM_PHOTO;
    const int shown_map = own_map ? g_state.match.map : g_state.map_picture - RAC3_FRONT_MAP_PHOTO;

    rac3_backdrop_draw(g_state.map_picture ? RAC3_BACKDROP_FIRST + shown_map : -1);

    const openrac_front_input input = read_input();
    const uint32_t sounds = openrac_front_frame(&g_state, &input);

    openrac_frame_anchor(0);
    play_sounds(sounds);

    for (openrac_front_command command; openrac_front_take(&command);) {
        if (demo) {
            rac3_front_demo_command(&command);
        } else {
            rac3_front_command(&command);
        }
    }

    /* A server's rules may come before the menus: nothing of theirs is open yet. */
    const int open = openrac_front_screen() != OPENRAC_FRONT_CLOSED;

    g_shown = open || g_state.rules.id != 0;
    rac3_front_opened(open && !demo);

    return g_shown;
}
