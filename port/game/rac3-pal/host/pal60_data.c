/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Up Your Arsenal (PAL) at NTSC-U's 60 Hz (pal60.c): the numbers the game reads as data. PAL's
 * programs hold speeds, rates and tick counts for 50 Hz beside their code, and so do the settings
 * of a level's mobys (its vehicles and troops, in the gameplay file). Each is set to NTSC-U's as
 * the program or the file comes into game memory, before the game reads it: the same numbers as
 * NTSC-U's game, which multiplayer between the two needs (measured: the two discs' data compared).
 *
 * A word is set only where game memory holds PAL's. The words are pal60_words.h's, which
 * rac3_pal60.py writes. NTSC-U's build has nothing to set.
 */
#include "pal60_data.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "openrac/game_host.h"
#include "rac3_version.h"

#ifdef RAC3_NTSC

/* NTSC-U's programs hold its own numbers. */
void rac3_pal60_program(int program) {
    (void)program;
}

/* NTSC-U's gameplay files hold its own numbers. */
void rac3_pal60_settings(gaddr source, gaddr file, gaddr buffer_word) {
    (void)source;
    (void)file;
    (void)buffer_word;
}

#else

#include "pal60_words.h"

/* The end of main memory. */
#define MEMORY_END 0x02000000u
/* The gameplay file's header: the offsets of its parts (seen in game code: func_L01_00428098). */
#define HEADER_WORDS 40u
/* The header's word for the mobys' settings (seen in game code: func_L01_00428098). */
#define SETTINGS_WORD 0x60u
/* The numbers in a row of handling. */
#define HANDLING_WORDS 7u

/* The settings most vehicles and troops have, seven floats in a row: two turn accelerations and
 * the turn speed, two accelerations, the speed and the braking (assumed, from their sizes; the
 * values measured, in 3,997 places of PAL's disc and nowhere that NTSC-U's keeps them). */
static const uint32_t kHandlingPal[HANDLING_WORDS] = {
    0x3B24B5BEu, /* 0.0025133 */
    0x3B24B5BEu,
    0x3E00ADFDu, /* 0.12566 */
    0x3A9D4952u, /* 0.0012 */
    0x3A9D4952u,
    0x3D75C28Fu, /* 0.06 */
    0x3C03126Fu, /* 0.008 */
};
/* The same seven on NTSC-U (measured). */
static const uint32_t kHandlingNtsc[HANDLING_WORDS] = {
    0x3AE4C388u, /* 0.0017453 */
    0x3AE4C388u,
    0x3DD67750u, /* 0.10472 */
    0x3A5A740Eu, /* 0.00083333 */
    0x3A5A740Eu,
    0x3D4CCCCDu, /* 0.05 */
    0x3BB60B61u, /* 0.0055556 */
};

/* Sets the `count` words of `table` that are `program`'s, each `base` after its address, where game
 * memory up to `end` holds PAL's. */
static void set_words(const Pal60Word* table, size_t count, int program, gaddr base, gaddr end) {
    /* Every program's words are in the one table. */
    for (size_t k = 0; k < count; ++k) {
        /* Another program's, or past the end of this one's. */
        if (table[k].program != program || base + table[k].at + 4u > end) {
            continue;
        }

        uint32_t* word = &GREF(uint32_t, base + table[k].at);

        /* Only PAL's own number gives way. */
        if (*word == table[k].pal) {
            *word = table[k].ntsc;
        }
    }
}

/* A program's words are at their own addresses. */
void rac3_pal60_program(int program) {
    set_words(
        kProgramWords, sizeof kProgramWords / sizeof kProgramWords[0], program, 0, MEMORY_END
    );
}

/* A file's words are from the start of its settings. */
void rac3_pal60_settings(gaddr source, gaddr file, gaddr buffer_word) {
    /* Another stream (a picture, a menu's pack). */
    if (source == 0 || source != GREF(uint32_t, buffer_word)) {
        return;
    }

    const uint32_t start = GREF(uint32_t, file + SETTINGS_WORD);
    uint32_t end = 0;

    /* The settings end where the file's next part starts. */
    for (gaddr k = 0; k < HEADER_WORDS; ++k) {
        const uint32_t part = GREF(uint32_t, file + 4u * k);

        /* The nearest part after the settings. */
        if (part > start && (end == 0 || part < end)) {
            end = part;
        }
    }

    /* Not a gameplay file's header. */
    if (start < 4u * HEADER_WORDS || end == 0 || end > MEMORY_END - file) {
        return;
    }

    const gaddr first = file + start;
    const gaddr last = file + end;

    /* The rows of handling numbers, at any word. */
    for (gaddr at = first; at + sizeof kHandlingPal <= last; at += 4u) {
        /* The whole row is PAL's. */
        if (memcmp(G(at), kHandlingPal, sizeof kHandlingPal) == 0) {
            memcpy(G(at), kHandlingNtsc, sizeof kHandlingNtsc);
        }
    }

    set_words(
        kSettingsWords,
        sizeof kSettingsWords / sizeof kSettingsWords[0],
        openrac_game_loaded_overlay(),
        first,
        last
    );
}

#endif /* RAC3_NTSC */
