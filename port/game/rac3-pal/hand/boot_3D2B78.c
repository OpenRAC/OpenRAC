/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's near-plane cut of a ribbon, the boot program, in C: hand-written VU0 assembly in the
 * decompilation. The ribbon is a strip of quads between pairs of points. Where it goes through the
 * near plane, the crossing points make one polygon: it is clipped to the view volume, projected and
 * added to the draw packet in one colour. */
#include "common.h"

typedef struct {
    f32 x, y, z, w;
} Vec;

#define QUAD(at) ((Vec *)((u32)(at) & ~15u))
#define POINTS ((Vec *)0x70000000)

extern s32 D_001DA6F0; /* how many pairs of points */
extern u8 *D_001DA050; /* where the next packet goes */
extern u8 D_00225900[];
extern Vec D_001DA6E0;

extern s32 func_003D2620(Vec *points, s32 count);

static void quadword(u8 *at, u32 a, u32 b, u32 c) {
    u32 *out = (u32 *)((u32)at & ~15u);

    out[0] = a;
    out[1] = b;
    out[2] = c;
    out[3] = 0;
}

static u32 fixed(f32 value) {
    union {
        f32 f;
        u32 u;
    } bits;

    bits.f = value;
    return bits.u & 0xFFFFu;
}

/* Makes `count` clip-space points vertices in place: screen position (xyz by 1/w, the viewport's
 * scale and origin, then the offset), with its GS coordinates packed in the third word and the
 * depth as an integer in the fourth. Returns the end. */
static u8 *project(u8 *out, s32 count) {
    Vec scale = *(Vec *)(D_00225900 + 0x190);
    Vec origin = *(Vec *)(D_00225900 + 0x1A0);
    Vec offset = *(Vec *)&D_001DA6E0;

    do {
        Vec v = *QUAD(out);
        u32 *words = (u32 *)QUAD(out);
        f32 q = 1.0f / v.w;
        f32 x, y, z, t;
        s32 depth;
        u32 packed;

        t = scale.x * v.x;
        x = origin.x * 1.0f + t * q;
        t = scale.y * v.y;
        y = origin.y * 1.0f + t * q;
        t = scale.z * v.z;
        z = origin.z * 1.0f + t * q;
        packed = fixed(x + 786431.5f * 1.0f) | (fixed(y + 786431.5f * 1.0f) << 16);
        v.x = x + offset.x * 1.0f;
        v.y = y + offset.y * 1.0f;
        v.z = z + offset.z * 1.0f;
        depth = (s32)v.z;
        out += 16;
        count--;
        *(Vec *)words = v;
        words[2] = packed;
        words[3] = depth;
    } while (count != 0);
    return out;
}

typedef union {
    f32 f;
    u32 u;
} Bits;

/* A VU0 result: a value with exponent 0 becomes a zero of the same sign. */
static f32 vu(f32 x) {
    Bits v;

    v.f = x;
    if ((v.u & 0x7F800000) == 0) {
        v.u &= 0x80000000;
    }
    return v.f;
}

/* The CLIP instruction's flag for the near side: z below -|w|. */
static s32 behind(Vec v) {
    Bits w;

    w.f = v.w;
    w.u &= 0x7FFFFFFFu;
    return v.z < -w.f;
}

/* Where the line through a and b meets the near plane (w + z = 0): each scaled by the other's
 * distance from it. The order of a and b matters to the last bit. */
static u8 *cross(u8 *out, Vec a, Vec b) {
    f32 da = vu(a.w + a.z);
    f32 db = vu(b.w + b.z);
    Vec r;

    r.x = vu(vu(a.x * db) - vu(b.x * da));
    r.y = vu(vu(a.y * db) - vu(b.y * da));
    r.z = vu(vu(a.z * db) - vu(b.z * da));
    r.w = vu(vu(a.w * db) - vu(b.w * da));
    *QUAD(out) = r;
    return out + 16;
}

/* Which ends of the last pair of points are behind the near plane, and so which edges the cut
 * runs along. a is the pair's first point, b its second. */
typedef enum {
    NEITHER,         /* reached with the first point's w below the second's */
    NEITHER_SWAPPED, /* and otherwise */
    A_BEHIND,
    B_BEHIND,
    BOTH,         /* reached with the first point's w below the second's */
    BOTH_SWAPPED, /* and otherwise */
} Cut;

/* `colour` is the polygon's. */
void func_003D2B78(u32 colour) {
    u8 *out = D_001DA050;
    u8 *end;
    Vec *point = POINTS;
    s32 left = D_001DA6F0 - 1;
    Vec a, b;
    Bits order;
    s32 w_below;
    s32 count;
    Cut cut;

    if (left <= 0) {
        return;
    }
    a = *QUAD(point);
    b = *QUAD(point + 1);
    end = out + 0x30;
    order.f = vu(a.w - b.w);
    w_below = order.u >> 31;
    if (behind(a)) {
        if (behind(b)) {
            cut = w_below ? BOTH : BOTH_SWAPPED;
        } else {
            cut = A_BEHIND;
        }
    } else if (behind(b)) {
        cut = B_BEHIND;
    } else {
        cut = w_below ? NEITHER : NEITHER_SWAPPED;
    }

    do {
        Vec c, d; /* the next pair: a and b of the quad's other end */
        s32 c_behind, d_behind;

        point += 2;
        c = *QUAD(point);
        d = *QUAD(point + 1);
        c_behind = behind(c);
        d_behind = behind(d);
        left--;

        switch (cut) {
        case NEITHER:
            if (c_behind) {
                end = cross(end, c, a);
                if (d_behind) {
                    end = cross(end, d, b);
                    cut = BOTH;
                } else {
                    end = cross(end, c, d);
                    cut = A_BEHIND;
                }
            }
            break;
        case BOTH:
            if (!d_behind) {
                end = cross(end, b, d);
                if (c_behind) {
                    end = cross(end, c, d);
                    cut = A_BEHIND;
                } else {
                    end = cross(end, a, c);
                    cut = NEITHER;
                }
            }
            break;
        case A_BEHIND:
            if (!c_behind) {
                end = cross(end, a, c);
                cut = NEITHER;
            } else if (d_behind) {
                end = cross(end, d, b);
                cut = BOTH;
            } else {
                end = cross(end, c, d);
            }
            break;
        case BOTH_SWAPPED:
            if (!c_behind) {
                end = cross(end, a, c);
                if (d_behind) {
                    end = cross(end, d, c);
                    cut = B_BEHIND;
                } else {
                    end = cross(end, b, d);
                    cut = NEITHER_SWAPPED;
                }
            }
            break;
        case NEITHER_SWAPPED:
            if (d_behind) {
                end = cross(end, d, b);
                if (c_behind) {
                    end = cross(end, c, a);
                    cut = BOTH_SWAPPED;
                } else {
                    end = cross(end, d, c);
                    cut = B_BEHIND;
                }
            }
            break;
        case B_BEHIND:
            if (c_behind) {
                end = cross(end, c, a);
                cut = BOTH_SWAPPED;
            } else if (!d_behind) {
                end = cross(end, b, d);
                cut = NEITHER_SWAPPED;
            } else {
                end = cross(end, d, c);
            }
            break;
        }
        a = c;
        b = d;
    } while (left != 0);

    count = (s32)((u32)end - (u32)(out + 0x30)) >> 4;
    if (count < 3) {
        return;
    }
    count = func_003D2620((Vec *)(out + 0x30), count);
    if (count < 3) {
        return;
    }
    quadword(out, 1, 0x24000000, 1);
    quadword(out + 0x10, colour, 0x44000000, 0x55);
    quadword(out + 0x20, count, 0x24000000, 0x52);
    D_001DA050 = project(out + 0x30, count);
}
