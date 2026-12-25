/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors */
#undef NDEBUG
#include <assert.h>
#include <string.h>

#include "mp_text.h"

/* Proposed names are one to sixteen printable glyphs with no outer spaces. */
static void test_name_cleaning(void) {
    char word[] = "a b";
    for (int ch = 1; ch <= 255; ++ch) {
        word[1] = (char)ch;
        assert(mp_text_name_allowed(word, NULL) == (ch >= 32 && ch <= 126));
    }
    assert(mp_text_name_allowed("X", NULL));
    assert(mp_text_name_allowed("1234567890abcdef", NULL));
    const char* invalid[] =
        {"",
         " ",
         " A",
         "B ",
         "1234567890abcdefg",
         "Łukasz",
         "A😀",
         "Admin",
         "adm1n",
         "adrnln",
         "SERVER",
         "system",
         "0penRAC",
         "Key #ABCD",
         "Guest Nick",
         "[Server] Hi"};
    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; ++i) {
        assert(!mp_text_name_allowed(invalid[i], NULL));
    }
    assert(!mp_text_name_allowed("N1ck", "Nick"));
    assert(!mp_text_name_allowed("NICK", "Nick"));
    assert(!mp_text_name_allowed("Bo1t", "Bolt"));
    assert(mp_text_name_allowed("Nick2", "Nick"));
    assert(mp_text_name_allowed("AdminFan", NULL));
}

/* Names a player sees: no button icons, and no "Key" for an account without a name. */
static void test_shown_names(void) {
    char name[33];
    mp_text_name(name, sizeof name, "\x10\x11\x12\x13\x14\x15\x16\x17\x18\x19\x1a", "Nick");
    assert(!strcmp(name, "Nick"));
    mp_text_name(name, sizeof name, "Ni\nck", "Key #7A3F");
    assert(!strcmp(name, "Player #7A3F"));
    mp_text_name(name, sizeof name, "", "\x10");
    assert(!strcmp(name, "Player"));
    /* A two-byte letter stays, one cut in half goes and the rest of the name stays. */
    mp_text_name(name, sizeof name, "J\x80\x11r\x80\x15me", "Nick");
    assert(!strcmp(name, "J\x80\x11r\x80\x15me"));
    mp_text_name(name, sizeof name, "Jer\x80", "Nick");
    assert(!strcmp(name, "Jer"));
    mp_text_name(name, sizeof name, "\x80", "Nick");
    assert(!strcmp(name, "Nick"));
    mp_text_name(name, sizeof name, "J\x80\x80", "Nick");
    assert(!strcmp(name, "J\x80\x80"));
    mp_text_name(name, 5, "Jer\x80\x11me", "Nick");
    assert(!strcmp(name, "Jer"));
    strcpy(name, "Key #7A3F");
    mp_text_label(name, sizeof name, name);
    assert(!strcmp(name, "Player #7A3F"));
    mp_text_label(name, 16, "Keymaster");
    assert(!strcmp(name, "Keymaster"));
    mp_text_label(name, 5, "Keymaster");
    assert(!strcmp(name, "Keym"));
}

/* A match shows the account's name without the tag, and an account without a name keeps its tag. */
static void test_account_names(void) {
    static const char* const labels[][2] =
        {{"Nick #7F3A", "Nick"},
         {"SixteenCharsName #7F3A", "SixteenCharsName"},
         {"Player #7F3A", "Player #7F3A"},
         {"Key #7F3A", "Player #7F3A"},
         {"Guest Nick", "Guest Nick"},
         {"Nick", "Nick"},
         {"Nick #7F3", "Nick #7F3"},
         {"Nick #team", "Nick #team"},
         {"", ""}};
    for (size_t i = 0; i < sizeof labels / sizeof labels[0]; ++i) {
        char name[33];
        mp_text_account(name, sizeof name, labels[i][0]);
        assert(!strcmp(name, labels[i][1]));
    }
}

/* A name in the game's bytes as UTF-8 for the menus, and in plain letters for the server. */
static void test_converted_names(void) {
    static const uint16_t glyphs[256] = {[0xE9] = 0x8011, [0xD1] = 0x8015, [0xBF] = 0x8020};
    char name[33];
    mp_text_utf8(name, sizeof name, "J\x80\x11r\x80\x15me", 16, glyphs);
    assert(!strcmp(name, "J\xC3\xA9r\xC3\x91me"));
    mp_text_plain(name, sizeof name, "J\x80\x11r\x80\x15me", 16, glyphs);
    assert(!strcmp(name, "JerNme"));
    /* An unknown letter, half of one, a button icon and a broken byte are left out. */
    mp_text_utf8(name, sizeof name, "a\x80\x77\x10z\xFF\x80", 16, glyphs);
    assert(!strcmp(name, "az"));
    /* An upside-down question mark has no plain letter, a question mark is one. */
    mp_text_plain(name, sizeof name, "\x80\x20who?", 16, glyphs);
    assert(!strcmp(name, "who?"));
    /* UTF-8 stays, the field need not end in a zero, and no letter is cut in half. */
    mp_text_utf8(name, sizeof name, "Zo\xC3\xAB", 16, glyphs);
    assert(!strcmp(name, "Zo\xC3\xAB"));
    mp_text_utf8(name, sizeof name, "Nickname", 4, glyphs);
    assert(!strcmp(name, "Nick"));
    mp_text_utf8(name, 3, "J\x80\x11", 3, glyphs);
    assert(!strcmp(name, "J"));
}

int main(void) {
    test_name_cleaning();
    test_shown_names();
    test_account_names();
    test_converted_names();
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
    uint8_t accents[129];
    mp_text_marked(text, accents, sizeof text, "ĄĆĘŁŃÓŚŹŻ ąćęłńóśźż", NULL);
    assert(!strcmp(text, "ACELNOSZZ acelnoszz"));
    const uint8_t polish[] =
        {MP_OGONEK, MP_ACUTE, MP_OGONEK, MP_STROKE, MP_ACUTE, MP_ACUTE, MP_ACUTE, MP_ACUTE, MP_DOT};
    assert(!memcmp(accents, polish, sizeof polish) && !memcmp(accents + 10, polish, sizeof polish));
    mp_text_marked(text, accents, sizeof text, "a\u0328z\u0307c\u0301", NULL);
    assert(
        !strcmp(text, "azc") && accents[0] == MP_OGONEK && accents[1] == MP_DOT
        && accents[2] == MP_ACUTE
    );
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
