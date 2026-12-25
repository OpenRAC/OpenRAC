/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The multiplayer's own texts in the game's language. The code writes them in English and asks here
 * for the player's language; the table is mpui/words_table.cpp.
 *
 * Only a text a player reads goes through here. What is sent, saved or logged stays English. */
#ifndef OPENRAC_MPUI_WORDS_H
#define OPENRAC_MPUI_WORDS_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Sets the language of every text from now on, by the console's numbers (openrac_game_language):
 * 1 English, 2 French, 3 Spanish, 4 German, 5 Italian. Any other number is English. Any thread may
 * call it. */
void openrac_say_in(int language);

/* Returns the text the table has for `english` in the language set, UTF-8 and never freed. A text
 * the table lacks comes back as it is.
 *
 * One English word can need two translations. Then the key says where it stands, before a bar:
 * "games|ALL" and "servers|ALL" are both "ALL" in English. Any thread may call it. */
const char* openrac_say(const char* english);

/* Writes openrac_say(english) to `out`, with values[0] in place of "{0}", values[1] in place of
 * "{1}" and so on. A null ends `values`. A text too long is cut between whole characters. */
void openrac_say_with(char* out, size_t size, const char* english, const char* const* values);

/* As openrac_say_with, from the text for one or for many: `count` is {0} and `values` follow from
 * {1}. In French 0 counts as one. `values` may be null. */
void openrac_say_count(
    char* out, size_t size, int count, const char* one, const char* many, const char* const* values
);

/* Writes `text`, UTF-8, in capitals in its place: the letters of the five languages. Two bytes stay
 * two bytes, also for the German sharp s, whose capitals are SS. */
void openrac_to_capitals(char* text);

#ifdef __cplusplus
}
#endif

#endif
