/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's polygon clipper of the front end without the first side, in C: a second entry of
 * hand-written VU0 assembly (func_003D2278), for polygons already cut there. The helpers are those of
 * frontbin_3D1DF0_polygon.c. */
#include "common.h"

typedef struct {
    f32 x, y, z, w;
} Vec;

#define QUAD(at) ((Vec *)((u32)(at) & ~15u))

/* The CLIP instruction's flags of a point against its own w: one bit for each of x, y and z being
 * above (even bit) or below (odd bit) the range -|w| to |w|. */
static u32 clip_flags(Vec v) {
    union {
        f32 f;
        u32 u;
    } w;
    f32 limit;
    u32 flags = 0;

    w.f = v.w;
    w.u &= 0x7FFFFFFFu;
    limit = w.f;
    if (v.x > limit) {
        flags |= 0x01;
    }
    if (v.x < -limit) {
        flags |= 0x02;
    }
    if (v.y > limit) {
        flags |= 0x04;
    }
    if (v.y < -limit) {
        flags |= 0x08;
    }
    if (v.z > limit) {
        flags |= 0x10;
    }
    if (v.z < -limit) {
        flags |= 0x20;
    }
    return flags;
}

/* How far inside the nth side of the view volume (z, y, x, each its low then its high side) a point is. */
static f32 side_distance(s32 side, Vec v) {
    switch (side) {
    case 0:
        return v.w + v.z;
    case 1:
        return v.w - v.z;
    case 2:
        return v.w + v.y;
    case 3:
        return v.w - v.y;
    case 4:
        return v.w + v.x;
    default:
        return v.w - v.x;
    }
}

/* The point where the edge from `from` to `to` crosses a side: each end scaled by the other's distance. */
static Vec cross(Vec from, Vec to, f32 from_distance, f32 to_distance, s32 from_outside) {
    Vec r;

    if (from_outside) {
        r.x = from.x * to_distance;
        r.x = r.x - to.x * from_distance;
        r.y = from.y * to_distance;
        r.y = r.y - to.y * from_distance;
        r.z = from.z * to_distance;
        r.z = r.z - to.z * from_distance;
        r.w = from.w * to_distance;
        r.w = r.w - to.w * from_distance;
    } else {
        r.x = to.x * from_distance;
        r.x = r.x - from.x * to_distance;
        r.y = to.y * from_distance;
        r.y = r.y - from.y * to_distance;
        r.z = to.z * from_distance;
        r.z = r.z - from.z * to_distance;
        r.w = to.w * from_distance;
        r.w = r.w - from.w * to_distance;
    }
    return r;
}

/* Clips the polygon of `count` points at `points` (in place) against the last five sides of the view
 * volume in turn (not w + z, the first); returns how many points are left. */
s32 func_003D2268(Vec *points, s32 count) {
    Vec *end = points + count;
    u32 mask;
    s32 side = 1;

    for (mask = 0x10; mask != 0; mask >>= 1, side++) {
        Vec *in = points;
        Vec *out = points;
        Vec prev = *QUAD(end - 1);
        Vec cur = *QUAD(in);
        u32 prev_flag = clip_flags(prev) & mask;

        do {
            u32 cur_flag = clip_flags(cur) & mask;
            f32 prev_distance;
            f32 cur_distance;
            Vec edge;

            in++;
            {
                Vec next = *QUAD(in);

                prev_distance = side_distance(side, prev);
                cur_distance = side_distance(side, cur);
                edge = cross(prev, cur, prev_distance, cur_distance, prev_flag != 0);
                if (prev_flag == 0) {
                    *QUAD(out) = prev;
                    out++;
                }
                if (cur_flag != prev_flag) {
                    *QUAD(out) = edge;
                    out++;
                }
                prev_flag = cur_flag;
                prev = cur;
                cur = next;
            }
        } while (in != end);

        if (out == points) {
            return 0;
        }
        end = out;
    }
    return (s32)(end - points);
}
