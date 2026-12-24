/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's hand-written routines of the front end's unit src/frontbin/38DBD8.c,
 * in C: a colour blend with VU0, a sphere-in-view test and a run-length coder of a bit mask. Written from what the
 * instructions do and in their order; handdiff.py checks each against hostgen's translation of the
 * retail routine. */
#include "common.h"
#include "vu0.h"

#define MASK_BITS 0x40000
#define VIEW 0x00225B80

/* The view the sphere test uses: the rotation's rows, the camera position (w: a scale) and the
 * frustum's slopes and planes. */
typedef struct {
    f32 row0[4];
    f32 row1[4];
    f32 row2[4];
    f32 camera[4];
    f32 slope[4];
    f32 outer[4];
    f32 side[4];
    f32 planes[4];
} View;

/* A float's sign bit. */
static int negative(f32 f) {
    return *(u32 *)&f >> 31;
}

/* Blends two packed RGBA colours: a * (1 - t) + b * t, each byte truncated. VU0 keeps leftovers,
 * which its C callers do not read. */
u32 func_0038DBD8(s32 a, s32 b, f32 t) {
    f32 rest = 1.0f - t;
    u32 out = 0;
    s32 k;

    for (k = 0; k < 4; k++) {
        f32 from = (f32)((a >> (8 * k)) & 0xFF);
        f32 to = (f32)((b >> (8 * k)) & 0xFF);
        f32 acc = from * rest;
        f32 sum = acc + to * t;
        union {
            f32 f;
            u32 u;
        } word;

        word.f = cvtws_asm(sum);
        out |= (word.u & 0xFF) << (8 * k);
    }

    return out;
}

/* The sphere (centre p, w its depth extent; radius) against the view at 0x225B80: -1 outside,
 * 0 across an edge, 1 inside. VU0 keeps leftovers, which no caller reads. */
s32 func_0038DC20(f32 *p, f32 radius) {
    const View *view = (const View *)VIEW;
    const f32 *source = (const f32 *)((u32)p & ~15);
    f32 scale = view->camera[3];
    f32 v[4], rel[3], rot[3];
    f32 w, minus_w, depth_radius;
    f32 near_x, near_y, t3_x, t3_y;
    f32 ax, ay, e8x, e8y, e5x, e5y, e7x, e7y, e9x, e9y;
    f32 e6x, e6y, o8x, o8y, e4x, e4y, o7x, o7y, f8x, f8y;
    s32 k;

    for (k = 0; k < 4; k++) {
        v[k] = source[k] * scale;
    }

    for (k = 0; k < 3; k++) {
        rel[k] = v[k] - view->camera[k];
    }

    w = 0.0f + v[3];
    minus_w = 0.0f - v[3];

    for (k = 0; k < 3; k++) {
        f32 acc = view->row0[k] * rel[0];

        acc = acc + view->row1[k] * rel[1];
        rot[k] = acc + view->row2[k] * rel[2];
    }

    depth_radius = radius * scale;
    e8x = view->side[0] * v[3];
    e8y = view->side[1] * v[3];
    near_x = w + rot[2];
    near_y = minus_w + rot[2];
    e5x = view->slope[0] * rot[2];
    e5y = view->slope[1] * rot[2];
    ax = fabs_asm(rot[0]);
    ay = fabs_asm(rot[1]);
    e7x = e8x * view->side[2];
    e7y = e8y * view->side[2];
    t3_x = 0.0f - near_x;
    t3_y = depth_radius - near_y;
    e9x = e5x * view->outer[0];
    e9y = e5y * view->outer[1];
    e6x = ax - e8x;
    e6y = ay - e8y;
    o8x = ax + e7x;
    o8y = ay + e7y;
    e4x = near_x - view->planes[0];
    e4y = near_y - view->planes[1];
    o7x = e5x - e6x;
    o7y = e5y - e6y;
    f8x = e9x - o8x;
    f8y = e9y - o8y;

    /* The signs decide, -0 counting as negative. */
    if (negative(t3_y) || !negative(t3_x)) {
        return -1;
    }

    if (negative(o7y) || negative(o7x)) {
        return -1;
    }

    if (negative(f8y) || negative(e4y) || negative(f8x) || !negative(e4x)) {
        return 0;
    }

    return 1;
}

/* Writes the runs of equal bits of the mask to dst as bytes, starting with the run of ones. spans
 * is pairs of bytes (bits to skip, bits to take) and ends at bit MASK_BITS. A run stops at 127
 * until the first byte is written, then at 255 with a zero run after it. The first byte ends as
 * twice itself plus one. Returns the number of bytes, or -1 when they do not fit in size. */
s32 func_0038DD20(u8 *dst, s32 size, u8 *spans, u8 *bits) {
    u8 *start = dst;
    u8 *end = dst + size;
    u32 index = 0;
    u32 left = 0;
    u32 previous = 1;
    u32 run = 0;
    u32 limit = 0x7F;

    for (;;) {
        u8 skip = spans[0];
        u32 bit;

        if (left == 0) {
            left = spans[1];
            index += skip;

            if (index == MASK_BITS) {
                break;
            }

            spans += 2;
            continue;
        }

        bit = (bits[index >> 3] >> (index & 7)) & 1;
        index++;
        left--;

        if (bit == previous) {
            if (run != limit) {
                run++;
            } else {
                *dst = run;
                dst += 2;
                run = 1;
                limit = 0xFF;

                if (dst == end) {
                    return -1;
                }

                dst[-1] = 0;
            }
        } else {
            previous = bit;
            *dst = run;
            dst++;
            limit = 0xFF;

            if (dst == end) {
                return -1;
            }

            run = 1;
        }
    }

    if (run != 0) {
        *dst = run;
        dst++;
    }

    *start = *(s8 *)start * 2 + 1;
    return dst - start;
}
