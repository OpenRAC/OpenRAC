/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The front end's pad reader: its matching C, with the counts of past frames it looks at as the 60 Hz patch
 * has them (tables/pal60.tsv). */
#include "common.h"
#include "vu0.h"

void func_003A2DC8(PadInput *o, u8 *raw, s32 len) {
    f32 v2[2];
    s32 i, n, j, v, b;
    f32 m, a;
    u8 c, r;
    s32 q;
    s32 b2;

    o->btn[o->idx] = ((raw[2] << 8) | raw[3]) ^ 0xFFFF;
    o->btn2[o->idx] = o->btn[o->idx];
    for (i = 0; i < 16; i++) {
        o->an[o->idx][i] = 0.0f;
    }
    if (len >= 8) {
        for (i = 0; i < 4; i++) {
            v = raw[i + 4] - 0x7F;
            if (v < 0) {
                v = -v;
            }
            if (v >= 0x30) {
                o->an[o->idx][i] = (f32)(v - 0x30) / 76.0f;
                if (o->an[o->idx][i] > 1.0f) {
                    o->an[o->idx][i] = 1.0f;
                }
                if (raw[i + 4] < 0x7F) {
                    o->an[o->idx][i] = -o->an[o->idx][i];
                }
            }
        }
    }
    if (len >= 0x14) {
        for (i = 4; i < 16; i++) {
            o->an[o->idx][i] = raw[i + 4] * 0.003921569f;
        }
    }
    if ((&D_001D5470_003A2DC8)[7]) {
        o->an[o->idx][2] = -o->an[o->idx][2];
        o->an[o->idx][0] = -o->an[o->idx][0];
        if (o->btn[o->idx] & 0x8000) {
            o->btn[o->idx] &= ~0x8000;
            o->btn[o->idx] |= 0x2000;
        } else if (o->btn[o->idx] & 0x2000) {
            o->btn[o->idx] &= ~0x2000;
            o->btn[o->idx] |= 0x8000;
        }
        o->btn2[o->idx] = o->btn[o->idx];
    }
    if (D_001D5B94 == 7) {
        if (o->an[o->idx][2] < 0.0f) {
            o->btn[o->idx] |= 0x8000;
        }
        if (o->an[o->idx][2] > 0.0f) {
            o->btn[o->idx] |= 0x2000;
        }
        if (o->an[o->idx][3] < 0.0f) {
            o->btn[o->idx] |= 0x1000;
        }
        if (o->an[o->idx][3] > 0.0f) {
            o->btn[o->idx] |= 0x4000;
        }
    }
    if (o->count >= o->delay) {
        j = (o->idx - o->delay + 7) % 7;
        o->held = o->btn[j];
        o->raw_held = o->btn2[j];
        for (i = 0; i < 16; i++) {
            o->cur[i] = o->an[(o->idx - o->delay + 7) % 7][i];
        }
    } else {
        o->held = o->prev_held;
        o->raw_held = o->prev_raw_held;
    }
    o->idx = (o->idx + 1) % 7;
    if (++o->count > o->delay) {
        o->count = o->delay;
    }
    for (i = 0; i < 16; i++) {
        o->prev[i] = o->cur[i];
    }
    if (o->cur[2] != 0.0f || o->cur[3] != 0.0f) {
        o->x1D8 = 1;
    } else {
        o->x1D8 = 0;
    }
    if (o->cur[2] < 0.0f) {
        o->held |= 0x8000;
    }
    if (o->cur[2] > 0.0f) {
        o->held |= 0x2000;
    }
    if (o->cur[3] < 0.0f) {
        o->held |= 0x1000;
    }
    if (o->cur[3] > 0.0f) {
        o->held |= 0x4000;
    }
    b = o->held;
    o->pressed = ~o->prev_held & b;
    o->x1D4 = (b & 0xF000) == 0;
    o->x1D0 = b == 0;
    o->released = ~b & o->prev_held;
    o->raw_pressed = ~o->prev_held & o->raw_held;
    o->raw_released = ~b & o->prev_raw_held;
    o->x1C4 = ~o->prev_held & b;
    o->x1C8 = ~b & o->prev_held;
    o->x1C0 = b;
    o->x348 = b;
    if ((&D_001D5470_003A2DC8)[7]) {
        o->prev[2] = -o->prev[2];
        o->prev[0] = -o->prev[0];
        if ((o->x1C0) & 0x8000) {
            o->x1C0 = ((o->x1C0) & ~0x8000) | 0x2000;
        } else if ((o->x1C0) & 0x2000) {
            o->x1C0 = ((o->x1C0) & ~0x2000) | 0x8000;
        }
        if ((o->x1C4) & 0x8000) {
            o->x1C4 = ((o->x1C4) & ~0x8000) | 0x2000;
        } else if ((o->x1C4) & 0x2000) {
            o->x1C4 = ((o->x1C4) & ~0x2000) | 0x8000;
        }
        if ((o->x1C8) & 0x8000) {
            o->x1C8 = ((o->x1C8) & ~0x8000) | 0x2000;
        } else if ((o->x1C8) & 0x2000) {
            o->x1C8 = ((o->x1C8) & ~0x2000) | 0x8000;
        }
    }
    if (o->suppress_mode == 1) {
        o->held &= ~0x5030;
        o->pressed &= ~0x5030;
        o->released &= ~0x5030;
        o->cur[0] = 0.0f;
        o->cur[1] = 0.0f;
        o->suppress_mode = 0;
    }
    if (o->suppress_mode == 2) {
        o->held &= 0x900;
        o->pressed &= 0x900;
        o->released &= 0x900;
        o->raw_held &= 0x900;
        o->x1D4 = 1;
        o->cur[2] = 0.0f;
        o->cur[3] = 0.0f;
        o->suppress_mode = 0;
    }
    v2[0] = o->cur[2];
    v2[1] = o->cur[3];
    m = func_0038CED8(v2);
    a = func_0038D160(v2[0], v2[1]);
    o->mag[o->history_pos] = m;
    o->ang[o->history_pos] = a;
    if (m > 0.9f) {
        for (q = 1; q < 4; q++) {
            j = (o->history_pos - q + 30) % 30;
            if (o->mag[j] > 0.9f) {
                break;
            }
            if (o->mag[j] < 0.25f) {
                o->pressed |= 0x10000;
                break;
            }
        }
        if (!(o->pressed & 0x10000)) {
            for (n = 1; n < 5; n++) {
                if (func_0038DBA0(o->ang[(o->history_pos - n + 30) % 30], a) > 0.959931076f) {
                    o->pressed |= 0x10000;
                    break;
                }
            }
        }
    }
    if (D_001D5B94 != -1) {
        o->hist[o->history_pos] = o->pressed;
        o->history_pos = (o->history_pos + 1) % 30;
        if (++o->history_count > 30) {
            o->history_count = 30;
        }
    }
    r = o->repeat_interval;
    if (r) {
        b2 = o->held;
        if (b2 != 0 && b2 == o->prev_held) {
            c = --o->repeat_timer;
            if (c == 0 || c == 0xFF) {
                o->repeat_timer = r;
                o->pressed = b2;
            }
        } else {
            o->repeat_timer = o->repeat_delay;
        }
    }
}
