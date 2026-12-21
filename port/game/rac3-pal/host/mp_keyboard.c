/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The delete key of level 39's on-screen keyboard (L39_006AAA08): the first letter deleted alone.
 *
 * The game's delete (L39_006AB8A8) removes the text's last byte, then the byte before it too when
 * that one has its top bit, the first half of a two-byte letter. With one letter typed the byte
 * before it is not text: it is the top byte of the pointer to the caller's buffer. On the console
 * that buffer is on the stack, below 0x02000000, and the bit is clear. The port's game stack is at
 * 0xE0000000 (GUEST_PORT), so the bit is set: the count went to -1, the pointer lost its top byte,
 * and each letter typed later went in front of the text, over the keyboard's own fields. */
#include <stdint.h>

#include "mp/game_protos.h"
#include "openrac/guest.h"

/* The keyboard's text and its length in bytes (seen in L39_006AB8A8; the same on both discs). */
#define KEYBOARD_TEXT 0x2C8u
#define KEYBOARD_LENGTH 0x390u

/* L39_006AB8A8(keyboard): the last letter deleted. The game's own runs while a byte stays before
 * the last one; the only byte left is cleared here. */
void mp_func_L39_006AB8A8(gaddr keyboard) {
    const gaddr length = (gaddr)keyboard + KEYBOARD_LENGTH;

    /* Two bytes or more: what the game reads before the last one is text. */
    if (GREF(int32_t, length) > 1) {
        mp_func_L39_006AB8A8__game(keyboard);
        return;
    }

    GREF(uint8_t, (gaddr)keyboard + KEYBOARD_TEXT) = 0;
    GREF(int32_t, length) = 0;
}
