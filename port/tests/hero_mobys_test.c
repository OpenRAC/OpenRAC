/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The hero's mobys for photo mode (openrac/hero_mobys.h), on a made-up record. */
#include <stdio.h>

#include "openrac/hero_mobys.h"

/* The record's address, and the mobys it names. */
enum {
    HERO = 0x100,
    BODY = 0x1000,
    WRENCH = 0x1100,
    PACK = 0x1200,
    PACK_PART = 0x1300,
    LAMP = 0x1400,
    REUSED = 0x1500
};

/* A record with two slots, the second with three parts, and two extras of class 7. */
static const openrac_hero_layout layout = {
    .body = 0x80,
    .slots = 0x10,
    .slot_bytes = 0x20,
    .slot_count = 2,
    .parts = {0, 4, 8},
    .paired_slots = 2,
    .oclass = 0xA6,
    .extras = {{0x60, 7}, {0x64, 7}},
};

/* Writes `value` at `at`. */
static void word(uint8_t* ram, size_t at, uint32_t value) {
    memcpy(ram + at, &value, sizeof(value));
}

int main(void) {
    static uint8_t ram[0x2000];
    uint32_t found[8] = {0};
    const int16_t lamp_class = 7;

    word(ram, HERO + 0x80, BODY);
    word(ram, HERO + 0x10, WRENCH);
    word(ram, HERO + 0x14, REUSED); /* the first slot has one part: not read */
    word(ram, HERO + 0x30, PACK);
    word(ram, HERO + 0x34, PACK_PART);
    word(ram, HERO + 0x38, PACK); /* named twice */
    word(ram, HERO + 0x60, LAMP);
    word(ram, HERO + 0x64, REUSED); /* another class: a slot used again */
    memcpy(ram + LAMP + 0xA6, &lamp_class, sizeof(lamp_class));

    /* The body, the items and the lamp, each once. */
    if (openrac_hero_mobys(ram, sizeof(ram), HERO, &layout, found, 8) != 5 || found[0] != BODY
        || found[1] != WRENCH || found[2] != PACK || found[3] != PACK_PART || found[4] != LAMP) {
        return 1;
    }

    /* No more than there is room for. */
    if (openrac_hero_mobys(ram, sizeof(ram), HERO, &layout, found, 2) != 2) {
        return 1;
    }

    ram[LAMP + 0x20] = 0xFF;

    /* A freed moby is left out. */
    if (openrac_hero_mobys(ram, sizeof(ram), HERO, &layout, found, 8) != 4) {
        return 1;
    }

    word(ram, HERO + 0x80, 0);

    /* Without a body, or with a record past the end of memory, there is no hero. */
    if (openrac_hero_mobys(ram, sizeof(ram), HERO, &layout, found, 8) != 0
        || openrac_hero_mobys(ram, HERO + 0x40, HERO, &layout, found, 8) != 0) {
        return 1;
    }

    puts("hero mobys: OK");

    return 0;
}
