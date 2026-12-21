/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors */
#undef NDEBUG
#include <assert.h>
#include <string.h>

#include "mp_text.h"

int main(void) {
    char text[129], game[64];
    const uint8_t invalid[][4] =
        {{0xc0, 0x80},
         {0xe0, 0x9f, 0xbf},
         {0xed, 0xa0, 0x80},
         {0xf4, 0x90, 0x80, 0x80},
         {0xf0, 0x80, 0x80, 0x80},
         {0x80},
         {0xff}};
    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; i++) {
        assert(!mp_text_clean(text, invalid[i], 4, 0));
    }
    const uint8_t line[] = " \n\001\b\f\xC2\x80X\u200B\u202eZażółć gęślą jaźń 😀 é ";
    assert(mp_text_clean(text, line, sizeof line - 1, 0));
    assert(!strcmp(text, "Zażółć gęślą jaźń 😀 é"));
    mp_text_game(game, sizeof game, text);
    assert(!strcmp(game, "Zazolc gesla jazn ? e"));
    const uint8_t marks[] = "a\u0300\u0301\u0302";
    assert(mp_text_clean(text, marks, sizeof marks - 1, 1) == 3);
    assert(!mp_text_clean(text, marks, sizeof marks - 2, 0));
    const uint8_t stacked[] = "x\u093c\u093c\u093c\u0601\U00013438";
    assert(mp_text_clean(text, stacked, sizeof stacked - 1, 1) == 3);
    assert(!strcmp(text, "x\u093c\u093c"));
    const uint8_t words[] = "ShIt class";
    assert(mp_text_clean(text, words, sizeof words - 1, 1) && !strcmp(text, "**** class"));
    assert(mp_text_clean(text, words, sizeof words - 1, 0) && !strcmp(text, "ShIt class"));
    uint8_t full[129];
    memset(full, 'x', sizeof full);
    assert(!mp_text_clean(text, full, 129, 0));
    assert(mp_text_clean(text, full, 128, 0) == 128);
    mp_text_game(game, sizeof game, text);
    assert(strlen(game) == 62);
    for (int lang = 1; lang <= 5; lang++) {
        for (int id = 0; id < 8; id++) {
            const char* quick = mp_text_quick(lang, id);
            assert(mp_text_clean(text, (const uint8_t*)quick, strlen(quick), 0));
            assert(!strcmp(text, quick));
        }
    }
    assert(!*mp_text_quick(1, 8) && !strcmp(mp_text_quick(2, 4), "Merci"));
    return 0;
}
