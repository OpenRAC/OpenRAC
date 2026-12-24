/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The multiplayer keyboard's search of its key map, and the reading of a key event with it, in C. The
 * decompilation has the first's instructions only, and hands it the modifiers as a record by value,
 * which hostgen does not translate: here they are a word. */
#include "common.h"

/* The modifiers. */
#define SHIFT_00191A78 1
#define CAPS_LOCK_00191A78 2
#define NUM_LOCK_00191A78 4
#define ALT_00191A78 8

typedef struct {
    u16 caps : 1; /* Caps Lock turns Shift round */
    u16 num : 1;  /* a character only with Num Lock */
    u16 unused : 6;
    u16 key : 8;
    u16 characters[4]; /* plain, Shift, Alt, Alt and Shift */
} KeyMapEntry_00191A78;

typedef struct {
    u8 pad0[4];
    u8 key;
    u8 pad5[3];
    u16 locks; /* 1: Num Lock, 2: Caps Lock */
    u16 held;  /* 0x22: a Shift, 4: the left Alt, 0x40: the right Alt */
    u16 action;
} KeyEvent_00191DB8;

/* The character of a key in a map of count entries, in the order of their keys. Without one: the key
 * itself with bit 31, and bit 30 when only Num Lock was missing. */
u32 func_00191A78(u8 key, u32 modifiers, void* map, s32 count) {
    KeyMapEntry_00191A78* entries = map;
    s32 low = 0;
    s32 high = count - 1;
    s32 shift = (modifiers & SHIFT_00191A78) != 0;

    while (low <= high) {
        s32 middle = (low + high) / 2;
        KeyMapEntry_00191A78* entry = &entries[middle];

        if (key < entry->key) {
            high = middle - 1;
        } else if (key > entry->key) {
            low = middle + 1;
        } else if (entry->num && !(modifiers & NUM_LOCK_00191A78)) {
            return key | 0xC0000000;
        } else if (modifiers & ALT_00191A78) {
            return entry->characters[2 + shift];
        } else {
            return entry
                ->characters[(modifiers & CAPS_LOCK_00191A78) && entry->caps ? !shift : shift];
        }
    }
    return key | 0x80000000;
}

/* The character of a key event, with bit 29 for a repeated key. The left Alt gives the key itself with
 * bit 31, and so does a key whose entry has no character for its modifiers. */
u32 func_00191DB8(KeyEvent_00191DB8* event, void* map, s32 count) {
    u32 key = event->key;
    u32 repeated = event->action == 3 ? 0x20000000 : 0;
    u32 modifiers = 0;
    u32 character;

    if (event->held & 4) {
        return key | repeated | 0x80000000;
    }
    if (event->held & 0x22) {
        modifiers |= SHIFT_00191A78;
    }
    if (event->locks & 2) {
        modifiers |= CAPS_LOCK_00191A78;
    }
    if (event->locks & 1) {
        modifiers |= NUM_LOCK_00191A78;
    }
    if (event->held & 0x40) {
        modifiers |= ALT_00191A78;
    }
    character = func_00191A78(key, modifiers, map, count);
    return (character != 0 ? character : key | 0x80000000) | repeated;
}
