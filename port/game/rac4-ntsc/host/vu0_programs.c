/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Deadlocked's NTSC-U VU0 register save and restore routines. The lower
 * instruction of each pair copies one quadword through vi0. Every upper
 * instruction is a NOP, including the pair that ends each program.
 */

#include <string.h>

#include "openrac/ee.h"
#include "openrac/ps2float.h"

/* 0xE90: SQ.xyzw vf1..vf14, slots 1..14. */
void rac4_vu0_save_vf1_vf14(void) {
    memcpy(G(openrac_vu0_addr(1)), OPENRAC_VU0->vf[1], 14 * sizeof OPENRAC_VU0->vf[0]);
}

/* 0xF00: LQ.xyzw vf16..vf23, slots 16..23 (saved by 0xE10). */
void rac4_vu0_restore_vf16_vf23(void) {
    memcpy(OPENRAC_VU0->vf[16], G(openrac_vu0_addr(16)), 8 * sizeof OPENRAC_VU0->vf[0]);
}

/* 0xF40: LQ.xyzw vf1..vf14, slots 1..14. */
void rac4_vu0_restore_vf1_vf14(void) {
    memcpy(OPENRAC_VU0->vf[1], G(openrac_vu0_addr(1)), 14 * sizeof OPENRAC_VU0->vf[0]);
}

/* Scalar operations retain the written lanes and ACC between upper instructions.
 * The mask uses the VU's x=8, y=4, z=2, w=1 bit order. */
enum {
    W = 1,
    Z = 2,
    Y = 4,
    X = 8,
    XYZ = 14,
    XYZW = 15,
    ACC = 32
};

enum vu_op {
    VU_ADD,
    VU_SUB,
    VU_MUL,
    VU_MADD,
    VU_MSUB
};

static const float vf0[4] = {0, 0, 0, 1};

static void vu_fmac(
    openrac_vu0_state* vu,
    unsigned dest,
    unsigned mask,
    unsigned source,
    const float right[4],
    enum vu_op op
) {
    const float* left = source ? vu->vf[source] : vf0;
    float result[4];
    uint32_t mac = 0;

    /* Each of the four lanes (x, y, z, w) is computed on its own, and its MAC flag bits are ORed
     * into mac. */
    for (int lane = 0; lane < 4; ++lane) {
        /* A lane the destination mask does not select computes nothing and adds no MAC bits. */
        if (!(mask & (X >> lane))) {
            continue;
        }

        const float a = left[lane];
        const float b = right[lane];

        /* Pick the lane arithmetic: ADD, SUB and MUL combine the two inputs, MADD and MSUB add
         * or subtract their product from ACC. */
        switch (op) {
            case VU_ADD:
                result[lane] = openrac_ps2_add(a, b);
                break;
            case VU_SUB:
                result[lane] = openrac_ps2_sub(a, b);
                break;
            case VU_MUL:
                result[lane] = openrac_ps2_mul(a, b);
                break;
            case VU_MADD:
                result[lane] = openrac_ps2_add(vu->acc[lane], openrac_ps2_mul(a, b));
                break;
            case VU_MSUB:
                result[lane] = openrac_ps2_sub(vu->acc[lane], openrac_ps2_mul(a, b));
                break;
        }

        mac |= openrac_vu0_mac(result[lane], lane);
    }

    /* A destination of 0 means no register is written, so only the MAC flags are updated. */
    if (dest) {
        float* out = dest == ACC ? vu->acc : vu->vf[dest];

        /* Write the result back one lane at a time. */
        for (int lane = 0; lane < 4; ++lane) {
            /* Only a lane the mask selects is overwritten; the other lanes of the destination
             * keep their value. */
            if (mask & (X >> lane)) {
                out[lane] = result[lane];
            }
        }
    }

    openrac_vu0_set_mac(vu, mac);
}

static void vu_broadcast(
    openrac_vu0_state* vu,
    unsigned dest,
    unsigned mask,
    unsigned source,
    float scalar,
    enum vu_op op
) {
    const float right[4] = {scalar, scalar, scalar, scalar};

    vu_fmac(vu, dest, mask, source, right, op);
}

static void vu_rotate_lanes(openrac_vu0_state* vu, unsigned dest, unsigned mask, unsigned source) {
    const float* in = source ? vu->vf[source] : vf0;

    /* Each of the four lanes in turn: lane n takes the value of lane n + 1, and w takes x. */
    for (unsigned lane = 0; lane < 4; ++lane) {
        /* Only a lane the mask selects is written; the others keep their value. */
        if (mask & (X >> lane)) {
            memcpy(&vu->vf[dest][lane], &in[(lane + 1) & 3], sizeof(float));
        }
    }
}

/* 0xC40 is the BAL entry. It returns cos in x and sin in y of vf15. The
 * two other lanes also run the polynomial, and the scratch registers matter
 * for the caller's subsequent partial writes. */
static void vu_b58_sincos(openrac_vu0_state* vu) {
    vu_broadcast(vu, 15, Y, 0, vu->vf[15][0], VU_ADD);
    vu->i = openrac_ee_f(0x3FC90FDBu);
    vu_broadcast(vu, 15, X, 15, vu->i, VU_ADD);
    vu->i = openrac_ee_f(0x40490FDBu);
    vu_broadcast(vu, ACC, XYZW, 0, vu->i, VU_ADD);
    vu->vi[1] = 0;
    vu_broadcast(vu, 16, XYZW, 15, 1.0f, VU_MSUB);
    vu_broadcast(vu, ACC, XYZW, 0, vu->i, VU_SUB);
    vu_broadcast(vu, 17, XYZW, 15, 1.0f, VU_MSUB);

    /* Each of the four lanes of vf15 is limited to the range between vf17 and vf16: the smaller
     * of the angle and vf16, then the larger of that and vf17. */
    for (int lane = 0; lane < 4; ++lane) {
        const float angle = vu->vf[15][lane];
        const float high = vu->vf[16][lane];
        const float low = vu->vf[17][lane];
        const float folded = openrac_ps2_lt(angle, high) ? angle : high;

        vu->vf[15][lane] = openrac_ps2_gt(folded, low) ? folded : low;
    }

    vu_fmac(vu, 16, XYZW, 15, vu->vf[15], VU_MUL);
    vu->i = openrac_ee_f(0xB94FB21Fu);
    vu_broadcast(vu, 19, XYZW, 15, vu->i, VU_MUL);
    vu->i = openrac_ee_f(0x362E9C14u);
    vu_broadcast(vu, 28, XYZW, 15, vu->i, VU_MUL);
    vu->i = openrac_ee_f(0xBE2AAAA4u);
    vu_broadcast(vu, 17, XYZW, 15, vu->i, VU_MUL);
    vu_fmac(vu, 18, XYZW, 16, vu->vf[16], VU_MUL);
    vu->i = openrac_ee_f(0x3C08873Eu);
    vu_broadcast(vu, ACC, XYZW, 15, vu->i, VU_MUL);
    vu_fmac(vu, ACC, XYZW, 19, vu->vf[16], VU_MADD);
    vu_fmac(vu, 28, XYZW, 28, vu->vf[18], VU_MADD);
    vu_broadcast(vu, ACC, XYZW, 15, 1.0f, VU_MUL);
    vu_fmac(vu, ACC, XYZW, 17, vu->vf[16], VU_MADD);
    vu_fmac(vu, 15, XYZW, 28, vu->vf[18], VU_MADD);
}

/* 0xB10, shared by the Y and Z paths: left-multiply the three columns. */
static void vu_b58_apply_columns(openrac_vu0_state* vu) {
    /* Each of the three columns vf20..vf22 becomes the sum of vf24, vf25 and vf26 weighted by
     * the column's own x, y and z. */
    for (unsigned column = 20; column <= 22; ++column) {
        vu_broadcast(vu, ACC, XYZW, 24, vu->vf[column][0], VU_MUL);
        vu_broadcast(vu, ACC, XYZW, 25, vu->vf[column][1], VU_MADD);
        vu_broadcast(vu, column, XYZW, 26, vu->vf[column][2], VU_MADD);
    }
}

/* 0xB58: Euler X, Y, Z in vf15.xyz; write the Rz * Ry * Rx basis to vf20..22. */
void rac4_vu0_object_vectors(void) {
    openrac_vu0_state* vu = OPENRAC_VU0;

    vu_fmac(vu, 29, XYZ, 15, vf0, VU_ADD);
    /* All three FMANDs read the MAC from the initial ADD, before the
     * identity-initialization results reach the flag pipeline. */
    const uint32_t angle_mac = vu->mac;

    vu->vi[11] = angle_mac & X;
    vu->vi[12] = angle_mac & Y;
    vu->vi[13] = angle_mac & Z;
    vu_rotate_lanes(vu, 22, XYZW, 0);
    vu_broadcast(vu, 20, Y | Z | W, 0, 0.0f, VU_MUL);
    vu_broadcast(vu, 21, X | Z | W, 0, 0.0f, VU_MUL);
    vu_broadcast(vu, 20, X, 0, 1.0f, VU_ADD);
    vu_broadcast(vu, 21, Y, 0, 1.0f, VU_ADD);

    /* The X rotation runs only when vi11, the zero flag of x from the first ADD, is clear:
     * x is neither 0 nor denormal. */
    if (!vu->vi[11]) {
        vu->vi[15] = 0xBA8 / 8;
        vu_b58_sincos(vu);
        vu_broadcast(vu, 21, Y, 0, vu->vf[15][0], VU_ADD);
        vu_broadcast(vu, 21, Z, 0, vu->vf[15][1], VU_ADD);
        vu_broadcast(vu, 22, Z, 0, vu->vf[15][0], VU_ADD);
        vu_broadcast(vu, 22, Y, 0, vu->vf[15][1], VU_SUB);
    }

    /* 0xBD0 (SUB.xyzw vf25, vf0, vf0 || MFIR.xyzw vf24, vi0) is the branch
     * delay slot of 0xBC8 (IBNE vi12, vi0, 0xC00), so both execute even when y == 0. */
    vu_broadcast(vu, 15, X, 0, vu->vf[29][1], VU_ADD);
    vu_fmac(vu, 25, XYZW, 0, vf0, VU_SUB);
    memset(vu->vf[24], 0, sizeof vu->vf[24]); /* MFIR.xyzw vf24, vi0 */

    /* The Y rotation runs only when vi12, the zero flag of y from the first ADD, is clear:
     * y is neither 0 nor denormal. */
    if (!vu->vi[12]) {
        vu_fmac(vu, 26, XYZW, 0, vf0, VU_SUB);
        /* 0xBD8 BAL vi15, 0xC40 links 0xBE8/8; 0xBE0 runs in its delay slot. */
        vu->vi[15] = 0xBE8 / 8;
        vu_broadcast(vu, 25, Y, 0, 1.0f, VU_ADD);
        vu_b58_sincos(vu);
        vu_broadcast(vu, 26, X, 0, vu->vf[15][1], VU_ADD);
        memcpy(vu->vf[24], vu->vf[15], sizeof(float));
        vu_broadcast(vu, 24, Z, 0, vu->vf[15][1], VU_SUB);
        vu_broadcast(vu, 26, Z, 0, vu->vf[15][0], VU_ADD);
        vu->vi[15] = 0xC00 / 8;
        vu_b58_apply_columns(vu);
    }

    vu_broadcast(vu, 15, X, 0, vu->vf[29][2], VU_ADD);
    vu_rotate_lanes(vu, 26, XYZW, 0);

    /* The Z rotation runs only when vi13, the zero flag of z from the first ADD, is clear:
     * z is neither 0 nor denormal. */
    if (!vu->vi[13]) {
        vu_broadcast(vu, 24, XYZW, 0, 0.0f, VU_MUL);
        vu_broadcast(vu, 25, XYZW, 0, 0.0f, VU_MUL);
        vu->vi[15] = 0xC20 / 8;
        vu_b58_sincos(vu);
        vu_broadcast(vu, 25, Y, 0, vu->vf[15][0], VU_ADD);
        vu_broadcast(vu, 25, X, 0, vu->vf[15][1], VU_SUB);
        memcpy(vu->vf[24], vu->vf[15], 2 * sizeof(float));
        vu->vi[15] = 0xC30 / 8;
        vu_b58_apply_columns(vu);
    }

    memcpy(vu->vf[23], vf0, sizeof vf0);
}

/* 0xE10: SQ.xyzw vf16..vf23 to the slots restored by 0xF00. */
void rac4_vu0_save_vf16_vf23(void) {
    memcpy(G(openrac_vu0_addr(16)), OPENRAC_VU0->vf[16], 8 * sizeof OPENRAC_VU0->vf[0]);
}

/* 0xD28: form a basis from vf15.xyzw. The lower MR32 instructions
 * assemble the output lanes while the upper instructions compute the diagonals. */
void rac4_vu0_quaternion_basis(void) {
    openrac_vu0_state* vu = OPENRAC_VU0;

    vu_fmac(vu, ACC, XYZW, 15, vu->vf[15], VU_MUL);
    vu->i = openrac_ee_f(0x3FB504F3u);
    vu_broadcast(vu, 23, XYZW, 15, vu->i, VU_MUL);
    vu_rotate_lanes(vu, 27, W, 0);
    vu_fmac(vu, 22, XYZW, 15, vu->vf[15], VU_MADD);
    vu_broadcast(vu, 24, XYZW, 0, 1.0f, VU_ADD);

    /* OPMULA.xyz vf23, vf23 at D48. ACC.w is untouched. */
    uint32_t mac = 0;

    /* Lane n of ACC is vf23 lane n + 1 times vf23 lane n + 2 (wrapping within x, y, z), and the
     * MAC bits of each product are collected. */
    for (int lane = 0; lane < 3; ++lane) {
        vu->acc[lane] = openrac_ps2_mul(vu->vf[23][(lane + 1) % 3], vu->vf[23][(lane + 2) % 3]);
        mac |= openrac_vu0_mac(vu->acc[lane], lane);
    }

    openrac_vu0_set_mac(vu, mac);
    vu_broadcast(vu, 25, XYZW, 23, vu->vf[23][3], VU_MSUB);
    vu_rotate_lanes(vu, 29, W, 0);
    vu_broadcast(vu, 26, XYZW, 23, vu->vf[23][3], VU_MADD);
    vu_rotate_lanes(vu, 28, W, 0);
    vu_broadcast(vu, ACC, XYZ, 0, 1.0f, VU_ADD);
    vu_broadcast(vu, ACC, Y | Z, 24, vu->vf[22][0], VU_MSUB);
    vu_broadcast(vu, 29, Z, 24, vu->vf[22][1], VU_MSUB);
    vu_rotate_lanes(vu, 23, XYZW, 25);
    vu_broadcast(vu, ACC, X | Z, 24, vu->vf[22][1], VU_MSUB);
    vu_rotate_lanes(vu, 17, XYZW, 26);
    vu_broadcast(vu, 28, Y, 24, vu->vf[22][2], VU_MSUB);
    vu_rotate_lanes(vu, 27, Y, 25);
    vu_broadcast(vu, 27, X, 24, vu->vf[22][2], VU_MSUB);
    vu_rotate_lanes(vu, 29, X, 25);
    vu_broadcast(vu, 27, Z, 0, vu->vf[26][1], VU_ADD);
    vu_rotate_lanes(vu, 28, Z, 23);
    vu_broadcast(vu, 29, Y, 0, vu->vf[26][0], VU_ADD);
    vu_rotate_lanes(vu, 28, X, 17);
}

/* 0xDA0: signed arcsine approximation on vf15.x. Keep the original
 * polynomial and sqrt even though the caller only consumes vf15.x. */
void rac4_vu0_arcsine(void) {
    openrac_vu0_state* vu = OPENRAC_VU0;

    vu->vf[18][0] = openrac_ee_f(openrac_ee_bits(vu->vf[15][0]) & 0x7FFFFFFFu);
    vu->i = openrac_ee_f(0x3FC90DA4u);
    vu_fmac(vu, 0, X, 15, vf0, VU_ADD);
    const uint32_t sign_mac = vu->mac; /* FMAND at DC0 reads the DA8 ADD. */
    vu_broadcast(vu, ACC, X, 0, vu->i, VU_ADD);
    vu->vi[1] = 0x80u;
    vu_broadcast(vu, 15, W, 0, vu->vf[18][0], VU_SUB);
    vu->i = openrac_ee_f(0xBC996E30u);
    vu_fmac(vu, 16, X, 15, vu->vf[15], VU_MUL);
    vu->vi[1] &= sign_mac;
    vu_broadcast(vu, 17, X, 18, vu->i, VU_MUL);
    vu->i = openrac_ee_f(0xBE593484u);
    const float radicand = vu->vf[15][3];
    const float q = openrac_ps2_sqrt(radicand);

    openrac_vu0_set_div(vu, 1, 0.0f, radicand);
    vu_broadcast(vu, ACC, X, 18, vu->i, VU_MADD);
    vu->i = openrac_ee_f(0x3D981627u);
    vu_broadcast(vu, ACC, X, 16, vu->i, VU_MADD);
    vu_fmac(vu, 15, X, 16, vu->vf[17], VU_MADD);
    vu->i = openrac_ee_f(0x3FC90DA4u);
    vu->q = q;

    /* vi1 is 0x80 for a negative input. A negative input gives -I plus the polynomial in vf15.x
     * times the square root in q, a positive one I minus it. I is 0x3FC90DA4, about pi/2. */
    if (vu->vi[1]) {
        vu_broadcast(vu, ACC, X, 0, vu->i, VU_SUB);
        vu_broadcast(vu, 15, X, 15, q, VU_MADD);
    } else {
        vu_broadcast(vu, ACC, X, 0, vu->i, VU_ADD);
        vu_broadcast(vu, 15, X, 15, q, VU_MSUB);
    }
}

#ifdef OPENRAC_RAC4_VU0_SELF_TEST
#include <windows.h>
#include <stdio.h>

uint8_t* openrac_guest_base;
openrac_vu0_state openrac_vu0;

static int b58_test(void) {
    static const float angles[][3] = {
        {0, 0, 0},
        {0.35f, 0, 0},
        {0, -0.6f, 0},
        {0, 0, 0.8f},
        {0.35f, -0.6f, 0.8f},
    };

    /* Each Euler angle triple is run through the VU0 routine and compared with the matrix built
     * from sinf and cosf. */
    for (unsigned test = 0; test < sizeof angles / sizeof angles[0]; ++test) {
        const float* a = angles[test];
        const float sx = sinf(a[0]), sy = sinf(a[1]), sz = sinf(a[2]);
        const float cx = cosf(a[0]), cy = cosf(a[1]), cz = cosf(a[2]);

        const float expected[3][4] = {
            {cz * cy, sz * cy, -sy, 0},
            {cz * sy * sx - sz * cx, sz * sy * sx + cz * cx, cy * sx, 0},
            {cz * sy * cx + sz * sx, sz * sy * cx - cz * sx, cy * cx, 0},
        };
        memset(&openrac_vu0, 0, sizeof openrac_vu0);
        memcpy(openrac_vu0.vf[15], a, sizeof angles[0]);
        openrac_vu0.vf[15][3] = 1.0f;
        openrac_vu0.vf[29][3] = 9.0f;
        rac4_vu0_object_vectors();

        /* Each column of the expected matrix in turn. */
        for (unsigned column = 0; column < 3; ++column) {
            /* Each lane of the column, including w, which must be 0. */
            for (unsigned lane = 0; lane < 4; ++lane) {
                /* The result must match to 0.00002; a NaN result fails too, because the
                 * comparison is written as a negation. */
                if (!(fabsf(openrac_vu0.vf[20 + column][lane] - expected[column][lane])
                      <= 0.00002f)) {
                    return 0;
                }
            }
        }

        /* vf23 must end as (0, 0, 0, 1), and vf29 must keep the input angles with w still 9. */
        if (memcmp(openrac_vu0.vf[23], vf0, sizeof vf0)
            || memcmp(openrac_vu0.vf[29], a, sizeof angles[0]) || openrac_vu0.vf[29][3] != 9.0f) {
            return 0;
        }
    }

    memset(&openrac_vu0, 0, sizeof openrac_vu0);

    return 1;
}

static int d28_test(void) {
    static const float quaternions[][4] = {
        {0, 0, 0, 1},
        {0, 0, 0.70710678f, 0.70710678f},
        {0.5f, -0.5f, 0.5f, 0.5f},
    };

    /* Each quaternion is run through the VU0 routine and compared with the standard rotation
     * matrix. */
    for (unsigned test = 0; test < sizeof quaternions / sizeof quaternions[0]; ++test) {
        const float* q = quaternions[test];
        const float x = q[0], y = q[1], z = q[2], w = q[3];

        const float expected[3][4] = {
            {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), 0},
            {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w), 0},
            {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y), 0},
        };
        memset(&openrac_vu0, 0, sizeof openrac_vu0);
        memcpy(openrac_vu0.vf[15], q, sizeof quaternions[0]);
        openrac_vu0.vi[6] = 99;
        rac4_vu0_quaternion_basis();

        /* Each row of the expected matrix in turn. */
        for (unsigned row = 0; row < 3; ++row) {
            /* Each lane of the row, including w, which must be 0. */
            for (unsigned lane = 0; lane < 4; ++lane) {
                /* The result must match to 0.000002; a NaN result fails too, because the
                 * comparison is written as a negation. */
                if (!(fabsf(openrac_vu0.vf[27 + row][lane] - expected[row][lane]) <= 0.000002f)) {
                    return 0;
                }
            }
        }

        /* The routine must leave the input quaternion in vf15 and vi6 untouched. */
        if (memcmp(openrac_vu0.vf[15], q, sizeof quaternions[0]) || openrac_vu0.vi[6] != 99) {
            return 0;
        }
    }

    return 1;
}

static int da0_test(void) {
    static const float inputs[] = {-1, -0.75f, -0.5f, -0.1f, -0.0f, 0, 0.1f, 0.5f, 0.75f, 1};

    /* Each input is run through the VU0 routine and compared with asinf, over both signs and the
     * full range from -1 to 1. */
    for (unsigned test = 0; test < sizeof inputs / sizeof inputs[0]; ++test) {
        const float x = inputs[test];

        memset(&openrac_vu0, 0, sizeof openrac_vu0);
        openrac_vu0.vf[15][0] = x;
        openrac_vu0.vf[15][1] = 4.0f;
        openrac_vu0.vf[15][2] = -6.0f;
        rac4_vu0_arcsine();

        /* The result must be within 0.00015 of asinf, the other lanes of vf15 must keep their
         * input values, w must hold 1 - |x|, and vi1 must be 0x80 for a negative input, else 0. */
        if (!(fabsf(openrac_vu0.vf[15][0] - asinf(x)) <= 0.00015f) || openrac_vu0.vf[15][1] != 4.0f
            || openrac_vu0.vf[15][2] != -6.0f
            || openrac_vu0.vf[15][3] != openrac_ps2_sub(1.0f, fabsf(x))
            || openrac_vu0.vi[1] != (x < 0.0f ? 0x80u : 0)) {
            fprintf(
                stderr,
                "0xDA0 input %.9g: result %.9g vs %.9g, radicand %.9g, vi1 %#x\n",
                x,
                openrac_vu0.vf[15][0],
                asinf(x),
                openrac_vu0.vf[15][3],
                openrac_vu0.vi[1]
            );
            return 0;
        }
    }

    return 1;
}

int main(void) {
    uint32_t saved[32][4];
    uint32_t expected_data[32][4];
    openrac_vu0_state expected_vu;
    const int b58_ok = b58_test();
    const int d28_ok = d28_test();
    const int da0_ok = da0_test();

    memset(&openrac_vu0, 0, sizeof openrac_vu0);

    openrac_guest_base = VirtualAlloc(NULL, OPENRAC_VU0_DATA + 0x1000u, MEM_RESERVE, PAGE_NOACCESS);

    /* Reserve the guest address range so G() addresses resolve, or stop the test. */
    if (!openrac_guest_base) {
        fputs("VU0 self-test could not reserve guest addresses\n", stderr);
        return 1;
    }

    void* data = VirtualAlloc(G(OPENRAC_VU0_DATA), 0x1000u, MEM_COMMIT, PAGE_READWRITE);

    /* Commit the page that holds the VU0 data area, or stop the test. */
    if (!data) {
        VirtualFree(openrac_guest_base, 0, MEM_RELEASE);
        fputs("VU0 self-test could not commit the data page\n", stderr);
        return 1;
    }

    /* Give each of the 32 registers four distinct bit patterns, including a NaN and a negative
     * zero, offset by the register number so a swapped register or lane shows up. */
    for (unsigned reg = 0; reg < 32; ++reg) {
        saved[reg][0] = 0x7FC00000u | reg; /* NaN payload */
        saved[reg][1] = 0x80000000u | reg; /* negative zero and subnormals */
        saved[reg][2] = 0x3F800000u + reg;
        saved[reg][3] = 0xF0123400u + reg;
    }

    saved[1][1] = 0x80000000u;
    memcpy(openrac_vu0.vf, saved, sizeof saved);
    openrac_vu0.vi[3] = 123;
    openrac_vu0.acc[1] = 5.0f;
    openrac_vu0.q = 2.0f;
    openrac_vu0.i = 1.0f;
    openrac_vu0.mac = 0x51u;
    openrac_vu0.status = 0x180u;
    openrac_vu0.clip = 0x123456u;
    memcpy(&expected_vu, &openrac_vu0, sizeof expected_vu);

    memset(data, 0xA5, 0x1000u);
    memset(expected_data, 0xA5, sizeof expected_data);
    memcpy(expected_data[1], saved[1], 14 * sizeof saved[0]);
    rac4_vu0_save_vf1_vf14();
    const int save_ok = memcmp(data, expected_data, sizeof expected_data) == 0
                        && memcmp(&openrac_vu0, &expected_vu, sizeof expected_vu) == 0;

    memcpy(expected_data[16], saved[16], 8 * sizeof saved[0]);
    rac4_vu0_save_vf16_vf23();
    const int save_high_ok = memcmp(data, expected_data, sizeof expected_data) == 0
                             && memcmp(&openrac_vu0, &expected_vu, sizeof expected_vu) == 0;
    memset(openrac_vu0.vf, 0x5A, sizeof saved);
    memset(expected_vu.vf, 0x5A, sizeof saved);
    memcpy(expected_vu.vf[16], saved[16], 8 * sizeof saved[0]);
    rac4_vu0_restore_vf16_vf23();
    const int restore_high_ok = memcmp(&openrac_vu0, &expected_vu, sizeof expected_vu) == 0
                                && memcmp(data, expected_data, sizeof expected_data) == 0;

    memcpy(expected_vu.vf[1], saved[1], 14 * sizeof saved[0]);
    rac4_vu0_restore_vf1_vf14();
    const int restore_low_ok = memcmp(&openrac_vu0, &expected_vu, sizeof expected_vu) == 0
                               && memcmp(data, expected_data, sizeof expected_data) == 0;

    VirtualFree(openrac_guest_base, 0, MEM_RELEASE);
    printf(
        "0xB58: %s\n0xE90: %s\n0xF00: %s\n0xF40: %s\n",
        b58_ok ? "PASS" : "FAIL",
        save_ok ? "PASS" : "FAIL",
        restore_high_ok ? "PASS" : "FAIL",
        restore_low_ok ? "PASS" : "FAIL"
    );
    printf(
        "0xE10: %s\n0xD28: %s\n0xDA0: %s\n",
        save_high_ok ? "PASS" : "FAIL",
        d28_ok ? "PASS" : "FAIL",
        da0_ok ? "PASS" : "FAIL"
    );
    return !(
        b58_ok && save_ok && restore_high_ok && restore_low_ok && save_high_ok && d28_ok && da0_ok
    );
}
#endif
