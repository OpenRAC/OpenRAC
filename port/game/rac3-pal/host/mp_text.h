/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The wire keeps UTF-8. Convert to the game alphabet at display time. */
#ifndef OPENRAC_RAC3_MP_TEXT_H
#define OPENRAC_RAC3_MP_TEXT_H

#include <stddef.h>
#include <stdint.h>

/* A strict bounded decoder. Returns the cleaned scalar count or zero for an invalid/empty line. */
int mp_text_clean(char out[129], const uint8_t* bytes, size_t length, int filter);
/* Convert cleaned UTF-8 to at most 62 printable glyphs plus a terminator. */
void mp_text_game(char* out, size_t size, const char* text);
/* The match HUD can use the full message and the lobby font's two-byte letters. */
void mp_text_hud(char* out, size_t size, const char* text, const uint16_t* glyphs);
/* Localize the eight fixed quick ids in the console language. */
const char* mp_text_quick(int language, int id);

#endif
