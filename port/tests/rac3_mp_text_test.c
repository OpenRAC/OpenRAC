/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors */
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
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

static uint32_t next_random(uint32_t* state) {
    *state ^= *state << 13;
    *state ^= *state >> 17;
    *state ^= *state << 5;
    return *state;
}

/* Strict UTF-8 reader for checking the cleaner's output: no overlong form, no surrogate and
 * nothing past U+10FFFF. -1 means broken. */
static int read_scalar(const uint8_t** p, const uint8_t* end) {
    /* The smallest scalar each count of extra bytes may carry; a smaller one is overlong. */
    static const int least[4] = {0, 0x80, 0x800, 0x10000};
    int c = *(*p)++;
    const int extra = c < 0x80                 ? 0
                      : c >= 0xc2 && c < 0xe0  ? 1
                      : c >= 0xe0 && c < 0xf0  ? 2
                      : c >= 0xf0 && c <= 0xf4 ? 3
                                               : -1;
    if (extra < 0) {
        return -1;
    }
    c &= extra ? 63 >> extra : 0x7f;
    for (int i = 0; i < extra; i++) {
        if (*p == end || (**p & 0xc0) != 0x80) {
            return -1;
        }
        c = c * 64 + (*(*p)++ & 63);
    }
    /* An overlong form, a surrogate (U+D800 to U+DFFF) or a value past U+10FFFF is broken. */
    if (c < least[extra] || (c >= 0xd800 && c <= 0xdfff) || c > 0x10ffff) {
        return -1;
    }
    return c;
}

static size_t put_scalar(uint8_t* out, uint32_t c) {
    if (c < 0x80) {
        out[0] = (uint8_t)c;
        return 1;
    }
    if (c < 0x800) {
        out[0] = (uint8_t)(0xc0 | c >> 6);
        out[1] = (uint8_t)(0x80 | (c & 63));
        return 2;
    }
    if (c < 0x10000) {
        out[0] = (uint8_t)(0xe0 | c >> 12);
        out[1] = (uint8_t)(0x80 | (c >> 6 & 63));
        out[2] = (uint8_t)(0x80 | (c & 63));
        return 3;
    }
    out[0] = (uint8_t)(0xf0 | c >> 18);
    out[1] = (uint8_t)(0x80 | (c >> 12 & 63));
    out[2] = (uint8_t)(0x80 | (c >> 6 & 63));
    out[3] = (uint8_t)(0x80 | (c & 63));
    return 4;
}

/* The checker refuses overlong forms, surrogates and values past U+10FFFF, and reads U+10FFFF. */
static void test_reader_is_strict(void) {
    /* Overlong U+0000, overlong U+FFFF, U+D800 and U+110000. */
    static const uint8_t broken[][4] = {
        {0xe0, 0x80, 0x80}, {0xf0, 0x8f, 0xbf, 0xbf}, {0xed, 0xa0, 0x80}, {0xf4, 0x90, 0x80, 0x80}
    };
    for (size_t i = 0; i < sizeof broken / sizeof broken[0]; i++) {
        const uint8_t* p = broken[i];
        assert(read_scalar(&p, broken[i] + 4) == -1);
    }
    const uint8_t last[] = {0xf4, 0x8f, 0xbf, 0xbf};
    const uint8_t* p = last;
    assert(read_scalar(&p, last + sizeof last) == 0x10ffff && p == last + sizeof last);
}

/* Hostile lines: broken bytes, controls, bidi and blank characters, piled accents and long runs.
 * Whatever comes in, what goes out is short, valid, visible text the game's font can print. */
static void test_hostile_lines(void) {
    static const uint32_t nasty[] = {0,      9,      10,     13,     27,      0x7f,    0x85,
                                     0xa0,   0xad,   0x300,  0x301,  0x34f,   0x61c,   0x115f,
                                     0x200b, 0x200d, 0x200e, 0x2028, 0x202e,  0x2066,  0x2800,
                                     0x3164, 0xfe0f, 0xfeff, 0xfffd, 0x1f600, 0xe0041, 0x10ffff};
    uint32_t seed = 0x5eed1234u;
    for (int round = 0; round < 200000; round++) {
        uint8_t in[160];
        size_t n = 0;
        const size_t want = next_random(&seed) % 140;
        while (n + 4 <= sizeof in && n < want) {
            const uint32_t r = next_random(&seed);
            switch (r % 16) {
                case 0:
                    in[n++] = (uint8_t)(r >> 8); /* any byte, often broken */
                    break;
                case 1:
                case 2:
                case 3:
                case 4:
                case 5:
                    in[n++] = (uint8_t)(32 + (r >> 8) % 95);
                    break;
                case 6:
                case 7:
                case 8:
                case 9:
                    n += put_scalar(in + n, nasty[(r >> 8) % (sizeof nasty / sizeof nasty[0])]);
                    break;
                default: {
                    uint32_t c = (r >> 8) % 0x110000;
                    n += put_scalar(in + n, c >= 0xd800 && c <= 0xdfff ? 'x' : c);
                }
            }
        }
        char out[129];
        const int count = mp_text_clean(out, in, n, round & 1);
        if (!count) {
            continue;
        }
        const size_t length = strlen(out);
        assert(length && length <= 128 && length <= n);
        assert(out[0] != ' ' && out[length - 1] != ' ');
        const uint8_t* p = (const uint8_t*)out;
        while (p < (const uint8_t*)out + length) {
            const int c = read_scalar(&p, (const uint8_t*)out + length);
            assert(c >= 32 && !(c >= 0x7f && c <= 0x9f) && !(c >= 0x200b && c <= 0x200f));
            assert(!(c >= 0x2028 && c <= 0x202e) && !(c >= 0x2060 && c <= 0x206f) && c != 0xfeff);
        }
        char again[129];
        assert(mp_text_clean(again, (const uint8_t*)out, length, round & 1) == count);
        assert(!strcmp(again, out));
        char game[64 + 8];
        memset(game, 0x5a, sizeof game);
        /* The game's field takes 62 glyphs and a terminator, so game[63] stays as it was. */
        mp_text_game(game, 64, out);
        assert(strlen(game) < 63 && (uint8_t)game[63] == 0x5a);
        for (const char* g = game; *g; g++) {
            assert(*g >= 32 && *g <= 126);
        }
        char tiny[6 + 4];
        uint8_t marks[6 + 4];
        memset(tiny, 0x5a, sizeof tiny);
        memset(marks, 0x5a, sizeof marks);
        mp_text_marked(tiny, marks, 6, out, NULL);
        assert(strlen(tiny) < 6 && (uint8_t)tiny[6] == 0x5a && marks[6] == 0x5a);
    }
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
    test_reader_is_strict();
    test_hostile_lines();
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
    /* Every preset survives cleaning, reads the same in every language and is found again. */
    for (int lang = 1; lang <= 5; lang++) {
        for (int id = 0; id < MP_QUICK_PHRASES; id++) {
            const char* quick = mp_text_quick(lang, id);
            assert(mp_text_clean(text, (const uint8_t*)quick, strlen(quick), 0));
            assert(!strcmp(text, quick) && !strcmp(quick, mp_text_quick(1, id)));
            assert(mp_text_quick_find(quick) == id);
        }
    }
    assert(!*mp_text_quick(1, MP_QUICK_PHRASES) && !strcmp(mp_text_quick(2, 4), "Thanks"));
    assert(mp_text_quick_find("thanks") < 0);
    /* Each mode puts eight different phrases on the eight directions. */
    for (int mode = 0; mode < MP_QUICK_MODES; mode++) {
        unsigned seen = 0;
        for (int slot = 0; slot < 8; slot++) {
            const int id = mp_text_quick_slot(mode, slot);
            assert(id >= 0 && id < MP_QUICK_PHRASES && !(seen & 1u << id));
            seen |= 1u << id;
        }
        assert(mp_text_quick_slot(mode, 2) == 4 && mp_text_quick_slot(mode, 3) == 5);
    }
    return 0;
}
