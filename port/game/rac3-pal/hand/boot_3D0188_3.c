/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's texture visibility pass of the boot program, in C: hand-written VU0 assembly in the
 * decompilation. Goes over lists of bounding spheres and marks, for each texture one of them uses,
 * how it is wanted: 0 not in view, 1 in view (the small level is enough), -1 near (the full-size
 * level too). func_003D02F0 then uploads by these marks. */
#include "common.h"
#include "vu0.h"

typedef struct {
    u64 lo;
    u64 hi;
} Quad;

/* A sphere is 16 bytes: centre x, y, z, a 16-bit radius, its range and its texture.
 *
 * What the disc keeps in VU0's registers for this routine, set before it is called. */
typedef struct {
    vu0_v4 slope;   /* how fast the view widens with depth, x and y (vf24) */
    vu0_v4 spread;  /* how much a sphere's radius counts sideways (vf26) */
    vu0_v4 eye;     /* camera position (vf28) */
    vu0_v4 axis[3]; /* the rotation's columns (vf29-31) */
} ViewRegs;

static ViewRegs *view_regs(void) {
    static ViewRegs regs;

    return &regs;
}

#define LISTS ((u32 *)0x70003400) /* pairs of address and sphere count, ended by address 0 */
#define MARKS ((s8 *)0x70003C00)  /* one per texture */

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

static u32 bits(f32 x) {
    Bits v;

    v.f = x;
    return v.u;
}

static f32 magnitude(f32 x) {
    Bits v;

    v.f = x;
    v.u &= 0x7FFFFFFF;
    return v.f;
}

void func_003D0188(void) {
    ViewRegs *regs = view_regs();
    u32 *list = LISTS;
    u32 at;
    Quad zero;

    zero.lo = 0;
    zero.hi = 0;
    for (at = 0x70003C00; at != 0x70003CC0; at += 32) {
        *(Quad *)at = zero;
        *(Quad *)(at + 16) = zero;
    }

    while (list[0] != 0) {
        u32 sphere = list[0];
        u32 end = (list[1] << 4) + sphere;

        list += 2;
        for (; sphere != end; sphere += 16) {
            vu0_v4 centre = *(vu0_v4 *)(sphere & ~15);
            f32 radius = (f32)(s32)*(u16 *)(sphere + 12);
            u8 range = *(u8 *)(sphere + 14);
            s8 *mark = MARKS + *(u8 *)(sphere + 15);
            f32 dx, dy, dz, x, y, z;
            f32 nearest, furthest, beyond_far, beyond_near, side_x, side_y, ahead;

            if (*mark < 0) {
                continue; /* already wanted in full */
            }

            dx = vu(centre.x - regs->eye.x);
            dy = vu(centre.y - regs->eye.y);
            dz = vu(centre.z - regs->eye.z);
            x = vu(vu(vu(regs->axis[0].x * dx) + vu(regs->axis[1].x * dy)) + vu(regs->axis[2].x * dz));
            y = vu(vu(vu(regs->axis[0].y * dx) + vu(regs->axis[1].y * dy)) + vu(regs->axis[2].y * dz));
            z = vu(vu(vu(regs->axis[0].z * dx) + vu(regs->axis[1].z * dy)) + vu(regs->axis[2].z * dz));

            /* Depth of the sphere's far and near sides. */
            furthest = vu(radius + z);
            nearest = vu(vu(0.0f - radius) + z);

            /* Past the range (128 units a step), or wholly behind the camera. */
            beyond_far = vu(nearest - (f32)(range << 7));
            if (!(bits(beyond_far) >> 31)) {
                continue;
            }
            ahead = vu(furthest - 0.0f);
            if (bits(ahead) >> 31) {
                continue;
            }

            /* Outside the view's sides: width at this depth less the sphere's overhang. */
            side_x = vu(vu(regs->slope.x * z) - vu(magnitude(x) - vu(regs->spread.x * radius)));
            side_y = vu(vu(regs->slope.y * z) - vu(magnitude(y) - vu(regs->spread.y * radius)));
            if ((bits(side_y) >> 31) || (bits(side_x) >> 31)) {
                continue;
            }

            /* In view. Near when its near side is within half the range. */
            *mark = 1;
            beyond_near = vu(nearest - vu((f32)(range << 7) * 0.5f));
            /* The console compares the two depths as one 64-bit number, greater than zero. */
            if (!(bits(beyond_near) >> 31) && (bits(beyond_near) | bits(furthest)) != 0) {
                continue;
            }
            *mark = -1;
        }
    }
}
