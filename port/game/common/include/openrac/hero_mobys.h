/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The mobys that make up the hero, for hiding all of him (openrac_front_end's hero_mobys). The
 * walk over his record is shared; where each game keeps the pointers is that game's table. */
#ifndef OPENRAC_HERO_MOBYS_H
#define OPENRAC_HERO_MOBYS_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The most extra moby pointers a layout names. */
#define OPENRAC_HERO_EXTRAS 4

/* A moby pointer of the hero's record outside his item slots, and the class it must have. */
typedef struct openrac_hero_extra {
    uint32_t offset; /* Its place in the hero's record; 0 ends the list. */
    int16_t oclass;  /* The class made there; 0: any. A reused moby of another class is left out. */
} openrac_hero_extra;

/* Where a game's hero record keeps his mobys. */
typedef struct openrac_hero_layout {
    uint32_t body;         /* The pointer at his body's moby. */
    uint32_t slots;        /* The first item slot's first moby pointer. */
    uint32_t slot_bytes;   /* From one slot to the next. */
    uint32_t slot_count;   /* How many slots there are. */
    uint32_t parts[3];     /* Each slot's moby pointers, from its first. */
    uint32_t paired_slots; /* A bit for each slot that uses all three pointers, not just one. */
    uint32_t oclass;       /* A moby's class, an int16 this far into its record. */
    openrac_hero_extra extras[OPENRAC_HERO_EXTRAS]; /* His mobys outside the slots. */
} openrac_hero_layout;

/* The addresses collected so far, with room for `capacity`. */
typedef struct openrac_hero_list {
    uint32_t* addresses;
    unsigned count;
    unsigned capacity;
} openrac_hero_list;

/* Adds the live moby that the pointer at `field` names, once; one with another class than `oclass`
 * (when that is not 0) is left out. The caller has checked that `field` is inside `ram`. */
static inline void openrac_hero_list_add(
    openrac_hero_list* list,
    const uint8_t* ram,
    size_t size,
    size_t field,
    uint32_t class_offset,
    int16_t oclass
) {
    uint32_t address;

    memcpy(&address, ram + field, sizeof(address));

    /* A moby's record is 0x100 bytes; a state (+0x20) of 0x80 or more marks a freed one. */
    if (address == 0 || address > size || size - address < 0x100u || ram[address + 0x20u] >= 0x80u
        || list->count >= list->capacity) {
        return;
    }

    int16_t found;

    memcpy(&found, ram + address + class_offset, sizeof(found));

    /* The moby was freed and its slot is another moby's now. */
    if (oclass != 0 && found != oclass) {
        return;
    }

    /* Two pointers can name the same moby. */
    for (unsigned i = 0; i < list->count; ++i) {
        /* Listed already. */
        if (list->addresses[i] == address) {
            return;
        }
    }

    list->addresses[list->count++] = address;
}

/* Writes the hero's body, then his items (a thrown one too) and his extra mobys, up to `capacity`,
 * and returns the count. 0 without a live body: the record is not a hero's then. */
static inline unsigned openrac_hero_mobys(
    const uint8_t* ram,
    size_t size,
    uint32_t hero,
    const openrac_hero_layout* layout,
    uint32_t* addresses,
    unsigned capacity
) {
    /* The body's pointer comes after every other one in each game's record. */
    if (ram == NULL || hero == 0 || hero > size
        || size - hero < (size_t)layout->body + sizeof(uint32_t)) {
        return 0;
    }

    openrac_hero_list list = {addresses, 0, capacity};

    openrac_hero_list_add(&list, ram, size, hero + layout->body, layout->oclass, 0);

    /* Without a body the other pointers are stale. */
    if (list.count == 0) {
        return 0;
    }

    /* Each item slot. */
    for (uint32_t slot = 0; slot < layout->slot_count; ++slot) {
        const size_t at = hero + layout->slots + (size_t)slot * layout->slot_bytes;
        const unsigned parts = (layout->paired_slots >> slot & 1u) != 0 ? 3u : 1u;

        /* Each moby of the slot. */
        for (unsigned part = 0; part < parts; ++part) {
            openrac_hero_list_add(&list, ram, size, at + layout->parts[part], layout->oclass, 0);
        }
    }

    /* Each moby outside the slots. */
    for (unsigned i = 0; i < OPENRAC_HERO_EXTRAS && layout->extras[i].offset != 0; ++i) {
        openrac_hero_list_add(
            &list,
            ram,
            size,
            hero + layout->extras[i].offset,
            layout->oclass,
            layout->extras[i].oclass
        );
    }

    return list.count;
}

#endif
