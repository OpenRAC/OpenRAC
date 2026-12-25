/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The wire keeps UTF-8. Convert to the game alphabet at display time. */
#ifndef OPENRAC_RAC3_MP_TEXT_H
#define OPENRAC_RAC3_MP_TEXT_H

#include <stddef.h>
#include <stdint.h>

/* Check an untagged local name against the printable alphabet, reserved labels and an optional
 * existing name. The hub owns the full directory and Unicode comparison. */
int mp_text_name_allowed(const char* name, const char* taken);

/* Copies a server's label for the screen. "Key #ABCD", an account without a name, reads
 * "Player #ABCD". `out` may be `label`. */
void mp_text_label(char* out, size_t size, const char* label);
/* Copies a server's label as the name a match shows: "Nick #7F3A" reads "Nick". An account without a
 * name keeps its tag ("Player #7F3A"). `out` may be `label`. */
void mp_text_account(char* out, size_t size, const char* label);
/* Copies a player's name in the game's bytes. A code below 32 draws a button icon or worse, so
 * `fallback` replaces a name that has one. Half a two-byte letter at the end is left out. `out` may
 * be `name`. */
void mp_text_name(char* out, size_t size, const char* name, const char* fallback);
/* Copies a name in the game's bytes, at most `length` of them, as UTF-8. `glyphs` is the game's code
 * of each Latin-1 character. A name that is UTF-8 already stays as it is. */
void mp_text_utf8(char* out, size_t size, const char* name, size_t length, const uint16_t* glyphs);
/* The same in plain ASCII: a letter with an accent loses it, one with no plain form is left out. */
void mp_text_plain(char* out, size_t size, const char* name, size_t length, const uint16_t* glyphs);

/* A strict bounded decoder. Returns the cleaned scalar count or zero for an invalid/empty line. */
int mp_text_clean(char out[129], const uint8_t* bytes, size_t length, int filter);
/* Whether `text` is valid UTF-8 without control characters and says something. */
int mp_text_prints(const char* text);
/* Convert cleaned UTF-8 to at most 62 printable glyphs plus a terminator. */
void mp_text_game(char* out, size_t size, const char* text);
/* The match HUD can use the full message and the lobby font's two-byte letters. */
void mp_text_hud(char* out, size_t size, const char* text, const uint16_t* glyphs);

/* Letters missing from the disc use the base glyph and a separately positioned mark. */
enum mp_text_accent {
    MP_ACUTE = 1,
    MP_GRAVE,
    MP_DOT,
    MP_OGONEK,
    MP_STROKE,
    MP_DOTS,
    MP_TILDE,
    MP_HAT
};

/* Each nonzero entry in marks belongs to the first encoded byte of a base glyph. */
void mp_text_marked(
    char* out, uint8_t* marks, size_t size, const char* text, const uint16_t* glyphs
);

/* How many quick chat phrases there are: mp_text_quick's ids are 0 to 15. */
#define MP_QUICK_PHRASES 16

/* The sets of eight quick phrases: the lobby's, and one for each match mode. */
enum mp_quick_mode {
    MP_QUICK_LOBBY,
    MP_QUICK_SIEGE,
    MP_QUICK_CTF,
    MP_QUICK_DEATHMATCH,
    MP_QUICK_MODES /* how many sets there are */
};

/* A quick phrase by id, in English whatever the language; "" for an unknown id. */
const char* mp_text_quick(int language, int id);
/* The phrase id `mode` puts in `slot`, the wire slot: 0 to 7 in the wheel's order, not a
 * direction. An unknown mode or slot gives `slot & 7`. */
int mp_text_quick_slot(int mode, int slot);
/* The id of a phrase typed exactly as written, -1 for other text. */
int mp_text_quick_find(const char* text);

#endif
