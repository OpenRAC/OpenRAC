/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * func_L39_005958A0 encodes the keyboard as UTF-8. func_L39_005958F8 decodes
 * notices into the game's byte alphabet. Never pass escape codes to either display. */
#include "mp_text.h"

#include <stdio.h>
#include <string.h>

/* Fold the narrow glyphs the hub treats alike. A printed m has the same outline as rn. */
static int name_shape(char shape[33], const char* name) {
    const size_t size = strlen(name);
    if (!size || size > 16 || name[0] == ' ' || name[size - 1] == ' ') {
        return 0;
    }
    size_t used = 0;
    for (size_t i = 0; i < size; ++i) {
        int ch = (unsigned char)name[i];
        if (ch < 32 || ch > 126) {
            return 0;
        }
        if (ch >= 'A' && ch <= 'Z') {
            ch += 'a' - 'A';
        }
        if (ch == 'm') {
            shape[used++] = 'r';
            ch = 'n';
        } else if (ch == '1' || ch == 'l' || ch == '|') {
            ch = 'i';
        } else if (ch == '0') {
            ch = 'o';
        }
        shape[used++] = (char)ch;
    }
    shape[used] = 0;
    return 1;
}

int mp_text_name_allowed(const char* name, const char* taken) {
    static const char* const reserved[] = {"admin", "system", "server", "OpenRAC"};
    char shape[33], other[33];
    if (!name_shape(shape, name) || !strncmp(shape, "guest ", 6) || !strncmp(shape, "key #", 5)
        || !strncmp(shape, "[server]", 8)) {
        return 0;
    }
    for (size_t i = 0; i < sizeof reserved / sizeof reserved[0]; ++i) {
        if (name_shape(other, reserved[i]) && !strcmp(shape, other)) {
            return 0;
        }
    }
    return !taken || !name_shape(other, taken) || strcmp(shape, other) != 0;
}

/* Whether a game byte string has only letters: 0x80 starts a two-byte letter whose second byte
 * may be any but zero. A last letter cut in half does not count (drop_half_letter). */
static int name_drawable(const char* name) {
    const uint8_t* p = (const uint8_t*)name;
    if (!*p || (*p == 0x80 && !p[1])) {
        return 0;
    }
    for (; *p; ++p) {
        if (*p < 32 || *p == 127) {
            return 0;
        }
        /* Step over the second byte. */
        if (*p == 0x80 && !*++p) {
            break;
        }
    }
    return 1;
}

/* A name cut to its field can end in the first byte of a two-byte letter. */
static void drop_half_letter(char* name) {
    for (uint8_t* p = (uint8_t*)name; *p; ++p) {
        if (*p != 0x80) {
            continue;
        }
        /* Only the last letter can miss its second byte. */
        if (!*++p) {
            p[-1] = 0;
            return;
        }
    }
}

void mp_text_label(char* out, size_t size, const char* label) {
    char player[17];
    if (!strncmp(label, "Key #", 5)) {
        snprintf(player, sizeof player, "Player #%s", label + 5);
        label = player;
    }
    if (size) {
        const size_t length = strlen(label);
        const size_t used = length < size ? length : size - 1;
        memmove(out, label, used);
        out[used] = 0;
    }
}

void mp_text_account(char* out, size_t size, const char* label) {
    mp_text_label(out, size, label);
    char* tag = size ? strrchr(out, '#') : NULL;
    /* Four letters after " #" are the tag. The name before it must not be the placeholder. */
    if (tag && tag > out + 1 && tag[-1] == ' ' && strlen(tag) == 5
        && strspn(tag + 1, "0123456789ABCDEFabcdef") == 4 && strncmp(out, "Player #", 8)) {
        tag[-1] = 0;
    }
}

void mp_text_name(char* out, size_t size, const char* name, const char* fallback) {
    if (!name_drawable(name)) {
        name = fallback && name_drawable(fallback) ? fallback : "Player";
    }
    mp_text_label(out, size, name);
    if (size) {
        drop_half_letter(out);
    }
}

/* Reject overlong forms, surrogates and incomplete scalars including a split final character. */
static int scalar(const uint8_t** cursor, const uint8_t* end) {
    const uint8_t* p = *cursor;
    int c = *p++;
    if (c >= 128) {
        if (c < 0xc2 || c > 0xf4) {
            return -1;
        }
        const int extra = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        c &= 63 >> extra;
        for (int i = 0; i < extra; i++) {
            if (p == end || (*p & 0xc0) != 0x80) {
                return -1;
            }
            c = c * 64 + (*p++ & 63);
        }
        if ((extra == 2 && c < 0x800) || (extra == 3 && c < 0x10000) || (c >= 0xd800 && c <= 0xdfff)
            || c > 0x10ffff) {
            return -1;
        }
    }
    *cursor = p;
    return c;
}

static int between(int c, int first, int last) {
    return c >= first && c <= last;
}

static int invisible(int c) {
    return between(c, 0x600, 0x605) || c == 0x6dd || c == 0x70f || between(c, 0x890, 0x891)
           || c == 0x8e2 || c == 0x110bd || c == 0x110cd || between(c, 0x13430, 0x1343f) || c < 32
           || between(c, 127, 159) || c == 0xad || c == 0x34f || c == 0x61c
           || between(c, 0x115f, 0x1160) || between(c, 0x17b4, 0x17b5) || between(c, 0x180b, 0x180f)
           || between(c, 0x200b, 0x200f) || between(c, 0x2028, 0x202e) || between(c, 0x2060, 0x206f)
           || c == 0x2800 || c == 0x3164 || between(c, 0xfe00, 0xfe0f) || c == 0xfeff || c == 0xffa0
           || between(c, 0xfff0, 0xfffb) || between(c, 0x1bca0, 0x1bca3)
           || between(c, 0x1d173, 0x1d17a) || between(c, 0xe0000, 0xe0fff);
}

/* Unicode 16.0.0, consecutive ranges with unicodedata.category(chr(c)).startswith("M").
 * Include spacing and enclosing marks as well as the familiar Latin accents.
 * Keep the result independent of the host locale, including on the game thread. */
static int combining(int c) {
    if (c < 0x300) {
        return 0;
    }
    /* clang-format off */
    static const uint32_t ranges[][2] = {
        {0x300,0x36F}, {0x483,0x489}, {0x591,0x5BD}, {0x5BF,0x5BF}, {0x5C1,0x5C2},
        {0x5C4,0x5C5}, {0x5C7,0x5C7}, {0x610,0x61A}, {0x64B,0x65F}, {0x670,0x670},
        {0x6D6,0x6DC}, {0x6DF,0x6E4}, {0x6E7,0x6E8}, {0x6EA,0x6ED}, {0x711,0x711},
        {0x730,0x74A}, {0x7A6,0x7B0}, {0x7EB,0x7F3}, {0x7FD,0x7FD}, {0x816,0x819},
        {0x81B,0x823}, {0x825,0x827}, {0x829,0x82D}, {0x859,0x85B}, {0x897,0x89F},
        {0x8CA,0x8E1}, {0x8E3,0x903}, {0x93A,0x93C}, {0x93E,0x94F}, {0x951,0x957},
        {0x962,0x963}, {0x981,0x983}, {0x9BC,0x9BC}, {0x9BE,0x9C4}, {0x9C7,0x9C8},
        {0x9CB,0x9CD}, {0x9D7,0x9D7}, {0x9E2,0x9E3}, {0x9FE,0x9FE}, {0xA01,0xA03},
        {0xA3C,0xA3C}, {0xA3E,0xA42}, {0xA47,0xA48}, {0xA4B,0xA4D}, {0xA51,0xA51},
        {0xA70,0xA71}, {0xA75,0xA75}, {0xA81,0xA83}, {0xABC,0xABC}, {0xABE,0xAC5},
        {0xAC7,0xAC9}, {0xACB,0xACD}, {0xAE2,0xAE3}, {0xAFA,0xAFF}, {0xB01,0xB03},
        {0xB3C,0xB3C}, {0xB3E,0xB44}, {0xB47,0xB48}, {0xB4B,0xB4D}, {0xB55,0xB57},
        {0xB62,0xB63}, {0xB82,0xB82}, {0xBBE,0xBC2}, {0xBC6,0xBC8}, {0xBCA,0xBCD},
        {0xBD7,0xBD7}, {0xC00,0xC04}, {0xC3C,0xC3C}, {0xC3E,0xC44}, {0xC46,0xC48},
        {0xC4A,0xC4D}, {0xC55,0xC56}, {0xC62,0xC63}, {0xC81,0xC83}, {0xCBC,0xCBC},
        {0xCBE,0xCC4}, {0xCC6,0xCC8}, {0xCCA,0xCCD}, {0xCD5,0xCD6}, {0xCE2,0xCE3},
        {0xCF3,0xCF3}, {0xD00,0xD03}, {0xD3B,0xD3C}, {0xD3E,0xD44}, {0xD46,0xD48},
        {0xD4A,0xD4D}, {0xD57,0xD57}, {0xD62,0xD63}, {0xD81,0xD83}, {0xDCA,0xDCA},
        {0xDCF,0xDD4}, {0xDD6,0xDD6}, {0xDD8,0xDDF}, {0xDF2,0xDF3}, {0xE31,0xE31},
        {0xE34,0xE3A}, {0xE47,0xE4E}, {0xEB1,0xEB1}, {0xEB4,0xEBC}, {0xEC8,0xECE},
        {0xF18,0xF19}, {0xF35,0xF35}, {0xF37,0xF37}, {0xF39,0xF39}, {0xF3E,0xF3F},
        {0xF71,0xF84}, {0xF86,0xF87}, {0xF8D,0xF97}, {0xF99,0xFBC}, {0xFC6,0xFC6},
        {0x102B,0x103E}, {0x1056,0x1059}, {0x105E,0x1060}, {0x1062,0x1064}, {0x1067,0x106D},
        {0x1071,0x1074}, {0x1082,0x108D}, {0x108F,0x108F}, {0x109A,0x109D}, {0x135D,0x135F},
        {0x1712,0x1715}, {0x1732,0x1734}, {0x1752,0x1753}, {0x1772,0x1773}, {0x17B4,0x17D3},
        {0x17DD,0x17DD}, {0x180B,0x180D}, {0x180F,0x180F}, {0x1885,0x1886}, {0x18A9,0x18A9},
        {0x1920,0x192B}, {0x1930,0x193B}, {0x1A17,0x1A1B}, {0x1A55,0x1A5E}, {0x1A60,0x1A7C},
        {0x1A7F,0x1A7F}, {0x1AB0,0x1ACE}, {0x1B00,0x1B04}, {0x1B34,0x1B44}, {0x1B6B,0x1B73},
        {0x1B80,0x1B82}, {0x1BA1,0x1BAD}, {0x1BE6,0x1BF3}, {0x1C24,0x1C37}, {0x1CD0,0x1CD2},
        {0x1CD4,0x1CE8}, {0x1CED,0x1CED}, {0x1CF4,0x1CF4}, {0x1CF7,0x1CF9}, {0x1DC0,0x1DFF},
        {0x20D0,0x20F0}, {0x2CEF,0x2CF1}, {0x2D7F,0x2D7F}, {0x2DE0,0x2DFF}, {0x302A,0x302F},
        {0x3099,0x309A}, {0xA66F,0xA672}, {0xA674,0xA67D}, {0xA69E,0xA69F}, {0xA6F0,0xA6F1},
        {0xA802,0xA802}, {0xA806,0xA806}, {0xA80B,0xA80B}, {0xA823,0xA827}, {0xA82C,0xA82C},
        {0xA880,0xA881}, {0xA8B4,0xA8C5}, {0xA8E0,0xA8F1}, {0xA8FF,0xA8FF}, {0xA926,0xA92D},
        {0xA947,0xA953}, {0xA980,0xA983}, {0xA9B3,0xA9C0}, {0xA9E5,0xA9E5}, {0xAA29,0xAA36},
        {0xAA43,0xAA43}, {0xAA4C,0xAA4D}, {0xAA7B,0xAA7D}, {0xAAB0,0xAAB0}, {0xAAB2,0xAAB4},
        {0xAAB7,0xAAB8}, {0xAABE,0xAABF}, {0xAAC1,0xAAC1}, {0xAAEB,0xAAEF}, {0xAAF5,0xAAF6},
        {0xABE3,0xABEA}, {0xABEC,0xABED}, {0xFB1E,0xFB1E}, {0xFE00,0xFE0F}, {0xFE20,0xFE2F},
        {0x101FD,0x101FD}, {0x102E0,0x102E0}, {0x10376,0x1037A}, {0x10A01,0x10A03}, {0x10A05,0x10A06},
        {0x10A0C,0x10A0F}, {0x10A38,0x10A3A}, {0x10A3F,0x10A3F}, {0x10AE5,0x10AE6}, {0x10D24,0x10D27},
        {0x10D69,0x10D6D}, {0x10EAB,0x10EAC}, {0x10EFC,0x10EFF}, {0x10F46,0x10F50}, {0x10F82,0x10F85},
        {0x11000,0x11002}, {0x11038,0x11046}, {0x11070,0x11070}, {0x11073,0x11074}, {0x1107F,0x11082},
        {0x110B0,0x110BA}, {0x110C2,0x110C2}, {0x11100,0x11102}, {0x11127,0x11134}, {0x11145,0x11146},
        {0x11173,0x11173}, {0x11180,0x11182}, {0x111B3,0x111C0}, {0x111C9,0x111CC}, {0x111CE,0x111CF},
        {0x1122C,0x11237}, {0x1123E,0x1123E}, {0x11241,0x11241}, {0x112DF,0x112EA}, {0x11300,0x11303},
        {0x1133B,0x1133C}, {0x1133E,0x11344}, {0x11347,0x11348}, {0x1134B,0x1134D}, {0x11357,0x11357},
        {0x11362,0x11363}, {0x11366,0x1136C}, {0x11370,0x11374}, {0x113B8,0x113C0}, {0x113C2,0x113C2},
        {0x113C5,0x113C5}, {0x113C7,0x113CA}, {0x113CC,0x113D0}, {0x113D2,0x113D2}, {0x113E1,0x113E2},
        {0x11435,0x11446}, {0x1145E,0x1145E}, {0x114B0,0x114C3}, {0x115AF,0x115B5}, {0x115B8,0x115C0},
        {0x115DC,0x115DD}, {0x11630,0x11640}, {0x116AB,0x116B7}, {0x1171D,0x1172B}, {0x1182C,0x1183A},
        {0x11930,0x11935}, {0x11937,0x11938}, {0x1193B,0x1193E}, {0x11940,0x11940}, {0x11942,0x11943},
        {0x119D1,0x119D7}, {0x119DA,0x119E0}, {0x119E4,0x119E4}, {0x11A01,0x11A0A}, {0x11A33,0x11A39},
        {0x11A3B,0x11A3E}, {0x11A47,0x11A47}, {0x11A51,0x11A5B}, {0x11A8A,0x11A99}, {0x11C2F,0x11C36},
        {0x11C38,0x11C3F}, {0x11C92,0x11CA7}, {0x11CA9,0x11CB6}, {0x11D31,0x11D36}, {0x11D3A,0x11D3A},
        {0x11D3C,0x11D3D}, {0x11D3F,0x11D45}, {0x11D47,0x11D47}, {0x11D8A,0x11D8E}, {0x11D90,0x11D91},
        {0x11D93,0x11D97}, {0x11EF3,0x11EF6}, {0x11F00,0x11F01}, {0x11F03,0x11F03}, {0x11F34,0x11F3A},
        {0x11F3E,0x11F42}, {0x11F5A,0x11F5A}, {0x13440,0x13440}, {0x13447,0x13455}, {0x1611E,0x1612F},
        {0x16AF0,0x16AF4}, {0x16B30,0x16B36}, {0x16F4F,0x16F4F}, {0x16F51,0x16F87}, {0x16F8F,0x16F92},
        {0x16FE4,0x16FE4}, {0x16FF0,0x16FF1}, {0x1BC9D,0x1BC9E}, {0x1CF00,0x1CF2D}, {0x1CF30,0x1CF46},
        {0x1D165,0x1D169}, {0x1D16D,0x1D172}, {0x1D17B,0x1D182}, {0x1D185,0x1D18B}, {0x1D1AA,0x1D1AD},
        {0x1D242,0x1D244}, {0x1DA00,0x1DA36}, {0x1DA3B,0x1DA6C}, {0x1DA75,0x1DA75}, {0x1DA84,0x1DA84},
        {0x1DA9B,0x1DA9F}, {0x1DAA1,0x1DAAF}, {0x1E000,0x1E006}, {0x1E008,0x1E018}, {0x1E01B,0x1E021},
        {0x1E023,0x1E024}, {0x1E026,0x1E02A}, {0x1E08F,0x1E08F}, {0x1E130,0x1E136}, {0x1E2AE,0x1E2AE},
        {0x1E2EC,0x1E2EF}, {0x1E4EC,0x1E4EF}, {0x1E5EE,0x1E5EF}, {0x1E8D0,0x1E8D6}, {0x1E944,0x1E94A},
        {0xE0100,0xE01EF},
    };
    /* clang-format on */
    size_t lo = 0, hi = sizeof ranges / sizeof ranges[0];
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if ((uint32_t)c < ranges[mid][0]) {
            hi = mid;
        } else if ((uint32_t)c > ranges[mid][1]) {
            lo = mid + 1;
        } else {
            return 1;
        }
    }
    return 0;
}

static int space(int c) {
    return c == 32 || c == 0xa0 || c == 0x1680 || between(c, 0x2000, 0x200a) || c == 0x202f
           || c == 0x205f || c == 0x3000;
}

int mp_text_prints(const char* text) {
    const uint8_t* at = (const uint8_t*)text;
    const uint8_t* end = at + strlen(text);
    int visible = 0;

    while (at < end) {
        const int c = scalar(&at, end);

        if (c < 0x20 || between(c, 0x7F, 0x9F)) {
            return 0;
        }

        visible |= !space(c);
    }

    return visible;
}

/* Whole words only. A name like Scunthorpe must survive. This is a local display preference. */
static void mask_words(char* text) {
    static const char* const words[] = {"fuck",    "fucking",  "fucker",    "shit", "bullshit",
                                        "bitch",   "asshole",  "cunt",      "dick", "bastard",
                                        "merde",   "putain",   "connard",   "puta", "mierda",
                                        "joder",   "scheisse", "arschloch", "fick", "cazzo",
                                        "stronzo", "merda",    "kurwa"};
    char word[129];
    int n = 0;
    for (char* at = text;; at++) {
        const int c = (unsigned char)*at;
        if (between(c, 'a', 'z') || between(c, 'A', 'Z')) {
            word[n++] = (char)(c | 32);
            continue;
        }
        if (n) {
            word[n] = 0;
            for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) {
                if (!strcmp(words[i], word)) {
                    memset(at - n, '*', n);
                    break;
                }
            }
            n = 0;
        }
        if (!c) {
            return;
        }
    }
}

int mp_text_clean(char out[129], const uint8_t* bytes, size_t length, int filter) {
    out[0] = 0;
    if (!length || length > 128) {
        return 0;
    }
    const uint8_t* end = bytes + length;
    int n = 0, marks = 0, count = 0, trimmed = 0, used = 0;
    while (bytes < end) {
        const uint8_t* start = bytes;
        const int c = scalar(&bytes, end);
        if (c < 0) {
            out[0] = 0;
            return 0;
        }
        if (c == 0x80 && bytes < end) {
            if (scalar(&bytes, end) < 0) {
                out[0] = 0;
                return 0;
            }
            continue;
        }
        if (invisible(c)) {
            continue;
        }
        if (space(c)) {
            if (n) {
                out[n++] = ' ';
                count++;
            }
            marks = 0;
            continue;
        }
        if (combining(c)) {
            if (!n || out[n - 1] == ' ' || ++marks > 2) {
                continue;
            }
        } else {
            marks = 0;
        }
        memcpy(out + n, start, (size_t)(bytes - start));
        n += (int)(bytes - start);
        used = n;
        trimmed = ++count;
    }
    out[used] = 0;
    if (filter) {
        mask_words(out);
    }
    return trimmed;
}

/* Fold common Latin letters before reducing unsupported glyphs to a single question mark. */
static char glyph(int c) {
    static const char latin[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
    static const char extended[] =
        "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiJjJjKkkLlLlLlL"
        "lLlNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
    if (between(c, 32, 126)) {
        return (char)c;
    }
    if (between(c, 192, 255)) {
        return latin[c - 192];
    }
    if (between(c, 256, 383)) {
        return extended[c - 256];
    }
    return '?';
}

/* Returns the Latin-1 character of the two-byte letter 0x80 `second`, 0 when there is none. */
static int letter_of(int second, const uint16_t* glyphs) {
    for (int c = 0xA1; c < 256; ++c) {
        if (glyphs[c] == (0x8000 | second)) {
            return c;
        }
    }
    return 0;
}

void mp_text_utf8(char* out, size_t size, const char* name, size_t length, const uint16_t* glyphs) {
    const uint8_t* p = (const uint8_t*)name;
    const uint8_t* end = p + strnlen(name, length);
    size_t used = 0;
    while (p < end && used + 1 < size) {
        const uint8_t* start = p;
        int c;
        if (*p == 0x80) {
            c = end - p > 1 ? letter_of(p[1], glyphs) : 0;
            p += end - p > 1 ? 2 : 1;
            /* A letter the table does not have is left out. */
            if (!c) {
                continue;
            }
            if (used + 2 >= size) {
                break;
            }
            out[used++] = (char)(0xC0 | c >> 6);
            out[used++] = (char)(0x80 | (c & 63));
            continue;
        }
        c = scalar(&p, end);
        if (c < 0 || invisible(c)) {
            p = c < 0 ? start + 1 : p;
            continue;
        }
        if (used + (size_t)(p - start) >= size) {
            break;
        }
        memcpy(out + used, start, (size_t)(p - start));
        used += (size_t)(p - start);
    }
    if (size) {
        out[used] = 0;
    }
}

void mp_text_plain(
    char* out, size_t size, const char* name, size_t length, const uint16_t* glyphs
) {
    char text[129];
    mp_text_utf8(text, sizeof text, name, length, glyphs);
    const uint8_t* p = (const uint8_t*)text;
    const uint8_t* end = p + strlen(text);
    size_t used = 0;
    while (p < end && used + 1 < size) {
        const int c = scalar(&p, end);
        const char plain = glyph(c);
        /* A question mark stands for a letter with no plain form. */
        if (plain != '?' || c == '?') {
            out[used++] = plain;
        }
    }
    if (size) {
        out[used] = 0;
    }
}

/* Polish uses ogoneks, a stroke, acute accents and dots. Accept the decomposed forms too. */
static int accent(int c) {
    switch (c) {
        case 0x104:
        case 0x105:
        case 0x118:
        case 0x119:
        case 0x328:
            return MP_OGONEK;
        case 0x141:
        case 0x142:
        case 0x335:
        case 0x338:
            return MP_STROKE;
        case 0x17B:
        case 0x17C:
        case 0x307:
            return MP_DOT;
        case 0x106:
        case 0x107:
        case 0x143:
        case 0x144:
        case 0x15A:
        case 0x15B:
        case 0x179:
        case 0x17A:
        case 0x301:
        case 0xDD:
        case 0xFD:
            return MP_ACUTE;
        case 0x300:
            return MP_GRAVE;
        case 0x302:
            return MP_HAT;
        case 0x303:
            return MP_TILDE;
        case 0x308:
        case 0xFF:
            return MP_DOTS;
    }
    /* The two Latin-1 alphabets have the same accents in the same order. */
    if (c >= 192 && c <= 255) {
        static const uint8_t latin[32] = {MP_GRAVE, MP_ACUTE, MP_HAT,   MP_TILDE, MP_DOTS, 0,
                                          0,        0,        MP_GRAVE, MP_ACUTE, MP_HAT,  MP_DOTS,
                                          MP_GRAVE, MP_ACUTE, MP_HAT,   MP_DOTS,  0,       MP_TILDE,
                                          MP_GRAVE, MP_ACUTE, MP_HAT,   MP_TILDE, MP_DOTS, 0,
                                          0,        MP_GRAVE, MP_ACUTE, MP_HAT,   MP_DOTS, MP_ACUTE,
                                          0,        0};
        return latin[c - (c >= 224 ? 224 : 192)];
    }
    return 0;
}

void mp_text_marked(
    char* out, uint8_t* marks, size_t size, const char* text, const uint16_t* glyphs
) {
    const uint8_t* p = (const uint8_t*)text;
    const uint8_t* end = p + strlen(text);
    size_t n = 0;
    if (marks) {
        memset(marks, 0, size);
    }
    while (p < end && n + 1 < size) {
        const int c = scalar(&p, end);
        if (c < 0) {
            break;
        }
        if (combining(c)) {
            /* Never attach a mark to the tail byte of a two-byte disc glyph. */
            if (marks && n && (n < 2 || (uint8_t)out[n - 2] < 128) && !marks[n - 1]) {
                marks[n - 1] = (uint8_t)accent(c);
            }
        } else if (!invisible(c)) {
            const int code = glyphs && c < 256 ? glyphs[c] : 0;
            if (marks && !code) {
                marks[n] = (uint8_t)accent(c);
            }
            if (code > 255) {
                if (n + 2 >= size) {
                    break;
                }
                out[n++] = (char)(code >> 8);
            }
            out[n++] = code ? (char)code : glyph(c);
        }
    }
    if (size) {
        out[n] = 0;
    }
}

void mp_text_hud(char* out, size_t size, const char* text, const uint16_t* glyphs) {
    mp_text_marked(out, NULL, size, text, glyphs);
}

void mp_text_game(char* out, size_t size, const char* text) {
    mp_text_hud(out, size < 63 ? size : 63, text, NULL);
}

/* Quick chat is English in every language. Ids 0 to 7 travel as quick ids, which every port
 * shows; the others travel as their exact English text. */
static const char* const quick_phrases[MP_QUICK_PHRASES] =
    {"Good game",
     "Help!",
     "Attacking the base",
     "Defend the base",
     "Thanks",
     "Sorry",
     "Follow me",
     "On my way",
     "Good luck, have fun",
     "Ready",
     "One more?",
     "I have the flag!",
     "They have our flag!",
     "Take the nodes",
     "Nice shot!",
     "Get in!"};

const char* mp_text_quick(int language, int id) {
    (void)language;
    return (unsigned)id < MP_QUICK_PHRASES ? quick_phrases[id] : "";
}

/* Per mode, the phrase id in each of the eight wire slots. Thanks and Sorry keep slots 2 and 3
 * in every set. */
int mp_text_quick_slot(int mode, int slot) {
    static const uint8_t sets[MP_QUICK_MODES][8] = {
        [MP_QUICK_LOBBY] = {8, 9, 4, 5, 0, 10, 7, 6},
        [MP_QUICK_SIEGE] = {1, 2, 4, 5, 3, 13, 15, 0},
        [MP_QUICK_CTF] = {1, 11, 4, 5, 12, 3, 6, 0},
        [MP_QUICK_DEATHMATCH] = {14, 15, 4, 5, 1, 10, 7, 0},
    };
    return (unsigned)mode < MP_QUICK_MODES && (unsigned)slot < 8 ? sets[mode][slot] : slot & 7;
}

int mp_text_quick_find(const char* text) {
    for (int id = 0; id < MP_QUICK_PHRASES; id++) {
        if (!strcmp(text, quick_phrases[id])) {
            return id;
        }
    }
    return -1;
}
