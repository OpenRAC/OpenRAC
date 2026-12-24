/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The networked units, each frame: the messages come and the units act. The decompilation's C calls a unit's first
 * callback with nothing. On the console the unit's object is still in the argument register from the tests before the
 * call, and the callback reads it there: here it is the argument it is. The types are the decompilation's, from the
 * file this goes into. */
#include "common.h"

#define UNITS_0066BE40 50
#define SEND_FRAMES_0066BE40 15 /* between two sendings of what waits */
#define SEND_MOST_0066BE40 5
#define ANIMATED_0066BE40 0x109D /* the class of object whose animation goes on here */

typedef void (*UnitCallback_0066BE40)(NetUnitMoby*);

/* A unit past the edges of the map, on one axis. */
static __inline__ s32 outside_0066BE40(f32 at) {
    return at < 2.0f || at > 1021.0f;
}

static __inline__ void update_0066BE40(NetUnit* unit) {
    if (unit->b30 && unit->f2C) {
        ((UnitCallback_0066BE40)unit->f2C)(unit->obj); /* only on the console the unit is of */
    }
    if (unit->f28) {
        unit->f28(unit->obj);
    }
    if (unit->obj && unit->obj->hAA == ANIMATED_0066BE40) {
        func_003C6FE0(unit->obj);
        func_003C7C38(unit->obj);
    }
    if (outside_0066BE40(unit->obj->f10) || outside_0066BE40(unit->obj->f14)
        || outside_0066BE40(unit->obj->f18)) {
        func_L39_0066C470(unit->w0);
    }
}

void func_L39_0066BE40(void) {
    s32 i;

    func_L39_0066C420_0066BE40();
    D_L39_0024CF70 = 0;
    D_L39_0024CF38 = D_001A5DF8[0];
    func_L39_0066BBB8();
    if (D_L39_0024112C % SEND_FRAMES_0066BE40 == 0) {
        func_L39_0066BD80(SEND_MOST_0066BE40);
    }
    for (i = 0; i < UNITS_0066BE40; i++) {
        NetUnit* unit = &D_L39_0033ABA0[i];

        if (unit->b31 == 1 && unit->obj && unit->obj->w90 && unit->obj->w68) {
            update_0066BE40(unit);
        }
    }
    func_L39_0066C420_0066BE40();
}
