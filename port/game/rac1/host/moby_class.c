/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Bind a moby class to its level's update and callback records. The executable's lvl.vtbl is an
 * empty sentinel, while every loaded level has its own table at a different address. Relocating
 * the executable address (0x1E8F00) into level data does not find that section: the loaded level
 * has unrelated bytes there. Use the vtbl location from that disc's program manifest instead.
 */
#include <stdint.h>

#include "openrac/guest.h"
#include "rac1.h"

/* One row of a level's lvl.vtbl: a class and its two pointers; -1 as the class ends the table
 * (assumed). */
typedef struct {
    int32_t oclass;     /* The moby class the row is for. */
    uint32_t update;    /* The class's update function. */
    uint32_t callbacks; /* The class's callback records, stored at its resource's +0x2C. */
} MobyVtableEntry;

/* The class slots the game keeps update pointers and resources for (assumed). */
#define MOBY_SLOT_COUNT 256u
/* The most rows read from a level's lvl.vtbl before giving up on its -1 end (assumed). */
#define MOBY_VTBL_MAX_ENTRIES 196u

/* Binds moby class `oclass` to its update and callback records for the class slot the game has
 * in hand (at 0x160000), from the running level's table, or the executable's outside a level. */
void func_00213BB8(int oclass) {
    const int level = openrac_guest_overlay();
    const gaddr vtbl = level >= 0 ? RAC1_MOBY_VTBL(level) : 0;
    const gaddr resources = OPENRAC_DATA(RAC1_ADDR(0x001B3580u));
    const gaddr updates = OPENRAC_DATA(RAC1_ADDR(0x001B3900u));
    const gaddr slot_count = OPENRAC_DATA(RAC1_ADDR(0x00160000u));
    const uint32_t slot = GREF(uint32_t, slot_count);
    uint32_t update = 0;
    uint32_t callbacks = 0;

    /* In a level the level's own table holds the classes; outside one only the empty sentinel. */
    if (vtbl != 0) {
        /* The table ends at a -1 class or after its most rows. */
        for (uint32_t i = 0; i < MOBY_VTBL_MAX_ENTRIES; ++i) {
            const gaddr record = vtbl + i * sizeof(MobyVtableEntry);
            const int32_t key = GREF(int32_t, record);

            /* -1 marks the end of the level's table: the class is not in it. */
            if (key == -1) {
                break;
            }

            /* The first row for the class gives both of its pointers. */
            if (key == oclass) {
                update = GREF(uint32_t, record + 4u);
                callbacks = GREF(uint32_t, record + 8u);
                break;
            }
        }
    } else {
        /* Preserve the executable's retail empty-table behavior outside a level. */
        const gaddr empty = OPENRAC_DATA(RAC1_ADDR(0x001E8F00u));

        /* Only a class the sentinel row names takes its pointers. */
        if (GREF(int32_t, empty) == oclass) {
            update = GREF(uint32_t, empty + 4u);
            callbacks = GREF(uint32_t, empty + 8u);
        }
    }

    /* No row for the class in this level's table. */
    if (update == 0 && callbacks == 0) {
        /* A class another level's program runs (foreign_class.c), or none. */
        update = rac1_foreign_class_update(oclass);
    }

    /* A slot past the tables would write outside them, so nothing is stored. */
    if (slot >= MOBY_SLOT_COUNT) {
        return;
    }

    GREF(uint32_t, updates + slot * 4u) = update;
    const gaddr class_resource = GREF(gaddr, resources + slot * 4u);

    /* A slot with no resource loaded has nowhere to keep the callbacks. */
    if (class_resource != 0) {
        GREF(uint32_t, class_resource + 0x2Cu) = callbacks;
    }
}
