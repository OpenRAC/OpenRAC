/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/* A moby class's texture scroll (class_scroll.h): the class's first ST pair noted around the
 * game's scroll, so the picture can move the class's model as far. */
#include "class_scroll.h"

#include "openrac/guest.h"

#define SCROLLS 32u

/* One class that scrolled: the first ST pair it had before its first scroll, and after its last. */
typedef struct {
    gaddr moby_class;
    uint16_t start[2];
    uint16_t last[2];
} class_scroll;

static class_scroll s_scrolls[SCROLLS];
static unsigned s_next; /* the slot a new class takes once all are used */

/* The class's first ST pair, as the scroll walks them: the first high or low LOD packet that has
 * any. 0 when it has none. */
static gaddr first_st(gaddr moby_class) {
    const unsigned packets = GREF(uint8_t, moby_class + 4u) + GREF(uint8_t, moby_class + 5u);
    const gaddr table = GREF(gaddr, moby_class);

    /* Each packet table entry (0x10 bytes) starts with its VIF list: the ST unpack, its count at
     * byte 2 and the pairs from byte 4. */
    for (unsigned i = 0; i < packets; ++i) {
        const gaddr list = GREF(gaddr, table + i * 0x10u);

        if (GREF(uint8_t, list + 2u) != 0) {
            return list + 4u;
        }
    }

    return 0;
}

/* The slot of `moby_class`, or 0 when it has none. */
static class_scroll* find(gaddr moby_class) {
    for (unsigned i = 0; i < SCROLLS; ++i) {
        if (s_scrolls[i].moby_class == moby_class) {
            return &s_scrolls[i];
        }
    }

    return 0;
}

void openrac_class_scroll(uint32_t moby_class, int dx, int dy, openrac_class_scroll_fn game) {
    const gaddr st = moby_class ? first_st(moby_class) : 0;
    class_scroll* scroll = st ? find(moby_class) : 0;

    /* A new class, or one whose data changed since its last scroll (a level loaded it again): its
     * ST now is where it starts. */
    if (st
        && (scroll == 0 || scroll->last[0] != GREF(uint16_t, st)
            || scroll->last[1] != GREF(uint16_t, st + 2u))) {
        if (scroll == 0) {
            scroll = &s_scrolls[s_next];
            s_next = (s_next + 1u) % SCROLLS;
        }

        scroll->moby_class = moby_class;
        scroll->start[0] = GREF(uint16_t, st);
        scroll->start[1] = GREF(uint16_t, st + 2u);
    }

    game(moby_class, dx, dy);

    if (scroll) {
        scroll->last[0] = GREF(uint16_t, st);
        scroll->last[1] = GREF(uint16_t, st + 2u);
    }
}

int openrac_class_scroll_of_moby(uint32_t moby, int16_t st[2]) {
    const gaddr moby_class = moby ? GREF(gaddr, moby + 0x24u) : 0;
    const class_scroll* scroll = moby_class ? find(moby_class) : 0;
    const gaddr first = scroll ? first_st(moby_class) : 0;

    /* No scroll noted, or the class's data is not what the last scroll left (loaded again). */
    if (first == 0 || scroll->last[0] != GREF(uint16_t, first)
        || scroll->last[1] != GREF(uint16_t, first + 2u)) {
        return 0;
    }

    st[0] = (int16_t)(uint16_t)(scroll->last[0] - scroll->start[0]);
    st[1] = (int16_t)(uint16_t)(scroll->last[1] - scroll->start[1]);
    return st[0] != 0 || st[1] != 0;
}
