/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's VU0 microprograms as native functions, and the routines that started them.
 *
 * At start-up the game sends VU0 a program (the VIF0 chain at 0x0010F1A0, its MPG at 0x0010F1AC: 96
 * instruction pairs at 0xC80, sent by func_003983C8 through KickVif0Chain), and hand-written
 * routines start it with vcallms: entry 0xC80 turns Euler angles into rotation rows, 0xDA0 and 0xDB0
 * are the cosine and the sine, 0xE98 turns a quaternion into rotation rows, and 0xF10 is an arc sine
 * (the outline about two circles, func_003D1F20, takes 1.57 less it). The port has no VU0: what each entry computes is a
 * function here with its arguments and results (trig.h), and every routine that started one is
 * host C that calls it (libraries.tsv, mp/libraries.tsv and mp/maps.py bind every copy: the boot
 * program's, frontbin's, the levels', the multiplayer executable's and its maps'), so no VU0
 * register is left for them to pass anything through.
 *
 * The program's constants are its LOI immediates, written here as numbers: they are data, the
 * console's words. Its sine folds the angle into [-pi/2, pi/2] and sums its series in two halves,
 * every product and sum the console's (common/lib/vu0_sine.h, OPENRAC_VU0_SINE_HALVES_EE); the
 * matrices are the program's sums in the program's order, in the host's floats. */
#include "trig.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "game/common/lib/vu0_sine.h"
#include "game_protos.h"
#include "mp/game_protos.h"
#include "openrac/guest.h"
#include "openrac/ps2float.h"
#include "rac3_version.h"
#include "scene60.h"

/* The program's sine constants: pi/2 at 0xDA0 (0x3FC90FDB), pi at 0xDB0 (0x40490FDB), negated for
 * the lower fold, and c3, c5, c7, c9 at 0xDF8, 0xE08, 0xDE8, 0xDF0 (0xBE2AAAA4, 0x3C08873E,
 * 0xB94FB21F, 0x362E9C14). */
static const openrac_vu0_sine_program kSine = {
    .half_pi = 0x1.921fb6p+0f,
    .pi = 0x1.921fb6p+1f,
    .minus_pi = -0x1.921fb6p+1f,
    .series = {-0x1.555548p-3f, 0x1.110e7cp-7f, -0x1.9f643ep-13f, 0x1.5d3828p-19f},
    .order = OPENRAC_VU0_SINE_HALVES_EE,
};

/* The quaternion program's sqrt(2), at 0xE98 (0x3FB504F3). */
static const float kSqrt2 = 0x1.6a09e6p+0f;

float rac3_cos(float angle) {
    return openrac_vu0_cosine(&kSine, angle);
}

float rac3_sin(float angle) {
    return openrac_vu0_sine(&kSine, angle);
}

/* The biased exponent of a float: VU0 reads one of 0 as zero. */
static unsigned exponent_of(float value) {
    uint32_t bits;

    memcpy(&bits, &value, sizeof bits);
    return bits >> 23 & 0xFFu;
}

/* rows = rows . m, row by row: each row r becomes r.x m0 + r.y m1 + r.z m2, w included (the
 * program's subroutine at 0xE50). */
static void times_rows(float rows[3][4], const float m[3][4]) {
    /* Each output row is one input row times m. */
    for (int i = 0; i < 3; ++i) {
        float out[4];

        /* All four lanes, w included, as the subroutine at 0xE50 does. */
        for (int j = 0; j < 4; ++j) {
            out[j] = m[0][j] * rows[i][0] + m[1][j] * rows[i][1] + m[2][j] * rows[i][2];
        }

        memcpy(rows[i], out, sizeof out);
    }
}

/* From the identity the program turns about x (its rows written directly), then multiplies by the
 * turns about y and z, each step left out when its angle's exponent is 0. */
void rac3_euler_rows(float rows[3][4], const float angles[3]) {
    static const float kIdentity[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    memcpy(rows, kIdentity, sizeof kIdentity);

    /* The turn about x is written straight into the identity, skipped when its angle reads as zero.
     */
    if (exponent_of(angles[0]) != 0) {
        const float c = rac3_cos(angles[0]), s = rac3_sin(angles[0]);

        rows[1][1] = c;
        rows[1][2] = s;
        rows[2][1] = 0.0f - s;
        rows[2][2] = c;
    }

    /* The turn about y is skipped when its angle reads as zero on VU0. */
    if (exponent_of(angles[1]) != 0) {
        const float c = rac3_cos(angles[1]), s = rac3_sin(angles[1]);

        const float turn[3][4] = {{c, 0, 0.0f - s, 0}, {0, 1, 0, 0}, {s, 0, c, 0}};
        times_rows(rows, turn);
    }

    /* The turn about z is skipped when its angle reads as zero on VU0. */
    if (exponent_of(angles[2]) != 0) {
        const float c = rac3_cos(angles[2]), s = rac3_sin(angles[2]);

        const float turn[3][4] = {{c, s, 0, 0}, {0.0f - s, c, 0, 0}, {0, 0, 1, 0}};
        times_rows(rows, turn);
    }
}

/* With q' = sqrt(2) q, the cross terms are q'y q'z, q'z q'x, q'x q'y less and plus q'x..z q'w, and
 * the diagonal is 1 less two of the squares 2 x^2, 2 y^2, 2 z^2, in the program's order. */
void rac3_quaternion_rows(float rows[3][4], const float q[4]) {
    const float x = q[0] * kSqrt2, y = q[1] * kSqrt2, z = q[2] * kSqrt2, w = q[3] * kSqrt2;
    const float xx = 2.0f * (q[0] * q[0]), yy = 2.0f * (q[1] * q[1]), zz = 2.0f * (q[2] * q[2]);
    const float yz = y * z, zx = z * x, xy = x * y;

    rows[0][0] = (1.0f - yy) - zz;
    rows[0][1] = xy - z * w;
    rows[0][2] = zx + y * w;
    rows[1][0] = xy + z * w;
    rows[1][1] = (1.0f - xx) - zz;
    rows[1][2] = yz - x * w;
    rows[2][0] = zx - y * w;
    rows[2][1] = yz + x * w;
    rows[2][2] = (1.0f - xx) - yy;
    rows[0][3] = rows[1][3] = rows[2][3] = 0.0f;
}

/* The quaternion (axis sin(a/2) / |axis|, cos(a/2)) as rows, applied to v, as func_0038DC70 does it
 * with VU0's macro instructions around the program's sine and cosine. */
void rac3_turn_about_axis(float out[4], const float v[4], const float axis[3], float angle) {
    /* An angle below 2^-14 (exponent 0x71 or less) leaves v as it is. */
    if ((int)exponent_of(angle) - 0x71 <= 0) {
        memcpy(out, v, 4 * sizeof *out);
        return;
    }

    const float length2 = (axis[0] * axis[0] + axis[1] * axis[1]) + axis[2] * axis[2];
    const float half = angle * 0.5f;
    /* VU0's rsqrt: the sine over the axis's length (an axis of length 0 gives a zero vector). */
    const float scale = exponent_of(length2) != 0 ? rac3_sin(half) / sqrtf(length2) : 0.0f;
    const float q[4] = {axis[0] * scale, axis[1] * scale, axis[2] * scale, rac3_cos(half)};
    const float d[3] = {q[0] + q[0], q[1] + q[1], q[2] + q[2]};
    const float dw[3] = {d[0] * q[3], d[1] * q[3], d[2] * q[3]};
    const float dx[3] = {d[0] * q[0], d[1] * q[0], d[2] * q[0]};
    const float dy1 = d[1] * q[1], dy2 = d[2] * q[1], dz2 = d[2] * q[2];
    const float r0[3] = {(1.0f - dy1) - dz2, dw[2] + dx[1], (0.0f - dw[1]) + dx[2]};
    const float r1[3] = {dx[1] - dw[2], (1.0f - dx[0]) - dz2, dw[0] + dy2};
    const float r2[3] = {dx[2] + dw[1], dy2 - dw[0], (1.0f - dx[0]) - dy1};
    float turned[4];

    /* Each lane of v is the sum of the three rows' lanes, as the console sums them. */
    for (int j = 0; j < 3; ++j) {
        turned[j] = (r0[j] * v[0] + r1[j] * v[1]) + r2[j] * v[2];
    }

    turned[3] = v[3];
    memcpy(out, turned, sizeof turned);
}

/* The rows of the turn about axis a by angle t: a a^T (1 - cos t) + cos t I + sin t [a]x, each
 * element as func_003D1DD8 sums it. */
void rac3_axis_angle_rows(float rows[3][3], const float axis[3], float angle) {
    const float s = rac3_sin(angle), c = rac3_cos(angle);
    const float t = 1.0f - c;
    const float as[3] = {axis[0] * s, axis[1] * s, axis[2] * s};

    /* Every element starts as its part of a a^T (1 - cos t). */
    for (int i = 0; i < 3; ++i) {
        /* One row, one column at a time. */
        for (int j = 0; j < 3; ++j) {
            rows[i][j] = axis[j] * axis[i] * t;
        }
    }

    rows[0][0] += c;
    rows[0][1] -= as[2];
    rows[0][2] += as[1];
    rows[1][0] += as[2];
    rows[1][1] += c;
    rows[1][2] -= as[0];
    rows[2][0] -= as[1];
    rows[2][1] += as[0];
    rows[2][2] += c;
}

/* ---- Game memory: VU0's quadword loads and stores (lqc2, sqc2) ignore the low four bits. ---- */

/* Reads the quadword at `address` into `v`, its low four bits dropped as lqc2 does. */
static void load_quad(float v[4], gaddr address) {
    memcpy(v, G(address & ~15u), 4 * sizeof *v);
}

/* Writes `v` to the quadword at `address`, its low four bits dropped as sqc2 does. */
static void store_quad(gaddr address, const float v[4]) {
    memcpy(G(address & ~15u), v, 4 * sizeof *v);
}

/* Writes three rows to the three quadwords from `address`. */
static void store_rows(gaddr address, const float rows[3][4]) {
    /* One quadword per row. */
    for (int i = 0; i < 3; ++i) {
        store_quad(address + 16u * (unsigned)i, rows[i]);
    }
}

/* ---- The routines that start the program ---- */

/* func_0038D478, func_0038D490: the angle in, its cosine or sine out. */
static float cos_routine(float angle) {
    return rac3_cos(angle);
}

/* Returns the sine of `angle` (func_0038D490). */
static float sin_routine(float angle) {
    return rac3_sin(angle);
}

/* func_0038D6E8 and func_0038D708: the Euler angles at `angles`, three rows to `out`. */
static void euler_routine(gaddr out, gaddr angles) {
    float a[4];

    float rows[3][4];
    load_quad(a, angles);
    rac3_euler_rows(rows, a);
    store_rows(out, rows);
}

/* func_0038DBF0: the quaternion at `q`, three rows to `out`; func_0038DC10 adds (0, 0, 0, 1). */
static void quaternion_routine(gaddr q, gaddr out, int fourth_row) {
    static const float kW[4] = {0, 0, 0, 1};
    float in[4];

    float rows[3][4];
    load_quad(in, q);
    rac3_quaternion_rows(rows, in);
    store_rows(out, rows);

    /* func_0038DC10 ends the matrix with the row (0, 0, 0, 1). */
    if (fourth_row) {
        store_quad(out + 0x30u, kW);
    }
}

/* func_0038DC70: `v` turned about `axis` by `angle`, to `out`. */
static void turn_routine(gaddr out, gaddr v, gaddr axis, float angle) {
    float in[4], about[4], turned[4];
    load_quad(in, v);
    load_quad(about, axis);
    rac3_turn_about_axis(turned, in, about, angle);
    store_quad(out, turned);
}

/* func_003D1DD8: a ring of `count` points (a0 + 4) about the centre at a0 + 0x10 (its w the radius)
 * into the scratchpad, two quadwords each: the point, and the point plus the offset `offset_at`
 * holds. The first point is `start_at`'s vector times the radius, each next one turned by
 * 6.28 / count about the axis `axis_at` holds negated; the first two quadwords go again at the
 * end, and the count of pairs (count + 1) to `count_out`. The points' w is 0 (the console's is
 * whatever VU0's vf5.w held). A count below 1 (the console would go round 2^32 times) is 1. */
static void ring_routine(
    gaddr ring, gaddr offset_at, gaddr axis_at, gaddr start_at, gaddr count_out
) {
    const int32_t count = GREF(int32_t, ring + 4u);

    float centre[4], offset[4], axis[4], point[4];
    float rows[3][3];
    load_quad(centre, ring + 0x10u);
    load_quad(offset, offset_at);
    load_quad(axis, axis_at);
    load_quad(point, start_at);

    /* The routine turns about the axis negated and starts from the radius along the vector. */
    for (int j = 0; j < 3; ++j) {
        axis[j] = 0.0f - axis[j];
        point[j] *= centre[3];
    }

    const int32_t steps = count < 1 ? 1 : count;

    /* 6.28 (0x40C8F5C3) over the count, as the EE's div.s. */
    rac3_axis_angle_rows(rows, axis, openrac_ps2_div(0x1.91eb86p+2f, openrac_ps2_itof(steps)));
    gaddr to = 0x70000000u;

    /* One pair per point, each point turned one step from the last. */
    for (int32_t k = 0; k < steps; ++k, to += 0x20u) {
        float turned[3];

        /* The next point: the last one times the turn's rows. */
        for (int j = 0; j < 3; ++j) {
            turned[j] = (rows[0][j] * point[0] + rows[1][j] * point[1]) + rows[2][j] * point[2];
        }

        memcpy(point, turned, sizeof turned);
        float pair[2][4] = {{0}, {0}};

        /* The pair is the point moved to the centre, then that plus the offset. */
        for (int j = 0; j < 3; ++j) {
            pair[0][j] = point[j] + centre[j];
            pair[1][j] = pair[0][j] + offset[j];
        }

        memcpy(G(to), pair, sizeof pair);
    }

    memmove(G(to), G(0x70000000u), 0x20u);
    GREF(int32_t, count_out) = steps + 1;
}

/* The program's entry 0xF10 (14 pairs): sqrt(1 - |x|) times the polynomial 1.5707288 - 0.2121144 |x|
 * + 0.0742610 x^2 - 0.0187293 |x|^3, taken from 1.57 (0x3FC8F5C3), with x's sign. That is an arc
 * sine, with 1.57 for pi/2. Its LOI immediates: 0x3FC90DA4, 0xBE593484, 0x3D981627, 0xBC996E30;
 * VU0's SQRT takes the root of the value's magnitude. The sums and products are the unit's
 * (openrac/ps2float.h): a square past the largest float stays the largest float there, where the
 * host's infinity less infinity made a NaN of an |x| near it (a divide by a zero length). */
static float arc_sine(float x) {
    const float ax = fabsf(x);
    const float root = openrac_ps2_sqrt(openrac_ps2_sub(1.0f, ax));
    const float x2 = openrac_ps2_mul(x, x);
    const float cube = openrac_ps2_mul(ax, -0x1.32dc6p-6f);

    const float p = openrac_ps2_add(
        openrac_ps2_add(0x1.921b48p+0f, openrac_ps2_mul(ax, -0x1.b26908p-3f)),
        openrac_ps2_mul(x2, 0x1.302c4ep-4f)
    );
    const float poly = openrac_ps2_add(p, openrac_ps2_mul(x2, cube));
    const float turn = openrac_ps2_mul(poly, root);

    return x < 0.0f ? openrac_ps2_add(-0x1.91eb86p+0f, turn)
                    : openrac_ps2_sub(0x1.91eb86p+0f, turn);
}

/* func_003D2160: the rows of the turn by `angle` about `a`, as the routine sums them. Where a turn
 * has a (1 - cos), the routine has 1 - a cos (its accumulator starts at vf0 + vf0.w, one in every
 * lane, not at a): the rows carry an extra (1 - a cos)(a . v) for a vector v, which is nothing for
 * the points it turns, all at right angles to the axis. */
static void arc_rows(float rows[3][3], const float a[3], float angle) {
    const float c = rac3_cos(angle), s = rac3_sin(angle);
    const float as[3] = {a[0] * s, a[1] * s, a[2] * s};
    const float f[3] = {1.0f - a[0] * c, 1.0f - a[1] * c, 1.0f - a[2] * c};

    /* cos on the diagonal and the sine's cross terms off it; each then gains f[j] a[i]. */
    const float turn[3][3] = {
        {c, 0.0f - as[2], as[1]},
        {as[2], c, 0.0f - as[0]},
        {0.0f - as[1], as[0], c},
    };

    /* Every element gains its share of the axis term. */
    for (int i = 0; i < 3; ++i) {
        /* One row, one column at a time. */
        for (int j = 0; j < 3; ++j) {
            rows[i][j] = turn[i][j] + f[j] * a[i];
        }
    }
}

/* func_003D21AC: `count` pairs from `to`, each the point v plus the centre and that plus the offset,
 * v turned by the rows after each; returns where the next pair goes. The points' w is 0, as the
 * ring's. */
static gaddr arc_points(
    gaddr to,
    int32_t count,
    float v[3],
    const float rows[3][3],
    const float centre[4],
    const float offset[4]
) {
    /* One pair per point, each point turned one step from the last. */
    for (int32_t k = 0; k < count; ++k, to += 0x20u) {
        float pair[2][4] = {{0}, {0}};
        float turned[3];

        /* Lane by lane: the pair for this point, and the point turned for the next. */
        for (int j = 0; j < 3; ++j) {
            pair[0][j] = v[j] + centre[j];
            pair[1][j] = pair[0][j] + offset[j];
            turned[j] = (rows[0][j] * v[0] + rows[1][j] * v[1]) + rows[2][j] * v[2];
        }

        memcpy(v, turned, 3 * sizeof *v);
        memcpy(G(to), pair, sizeof pair);
    }

    return to;
}

/* The two ends of a side with no points (a count of 0): the centre less and plus the radius along
 * the side's normal, each with the offset added. */
static gaddr arc_ends(
    gaddr to, const float centre[4], const float r[3], const float offset[4], int sign
) {
    float quads[4][4] = {{0}, {0}, {0}, {0}};

    /* The ends sit on either side of the centre, in the order `sign` gives. */
    for (int j = 0; j < 3; ++j) {
        quads[0][j] = sign < 0 ? centre[j] - r[j] : centre[j] + r[j];
        quads[1][j] = quads[0][j] + offset[j];
        quads[2][j] = sign < 0 ? centre[j] + r[j] : centre[j] - r[j];
        quads[3][j] = quads[2][j] + offset[j];
    }

    memcpy(G(to), quads, sizeof quads);

    return to + 0x40u;
}

/* func_003D1F20: the outline about two circles, A at a0 + 0x10 and B at a0 + 0x20 (each w its radius),
 * into the scratchpad as the ring's pairs, A's side with the count at a0 + 4 and B's with a0 + 8.
 * n is the axis (`axis_at`) across B to A, normalised. When B's circle lies within A's ((rA - rB) is
 * no less than that length), it is A's ring of a0 + 4 points from `start_at`'s vector, as
 * func_003D1DD8. Otherwise phi = 1.57 - arc_sine((rA - rB) / |axis x (A - B)|) (an arc cosine), and
 * the outline is A's arc from 1.57 + phi over 2 (3.14 - phi), then B's over 2 phi, from n rA and n rB
 * turned about the axis negated; a side of 0 points is its two ends instead. The routine tests
 * the zero flag of lane w after an add to lane x, which is clear, so its skip of the arc sine
 * never happens. The first pair goes again at the end, and the count of pairs to `count_out`. A
 * count below 0 (the console would go round 2^32 times) is 1. */
static void arc_routine(
    gaddr arc, gaddr offset_at, gaddr axis_at, gaddr start_at, gaddr count_out
) {
    int32_t n_a = GREF(int32_t, arc + 4u), n_b = GREF(int32_t, arc + 8u);

    n_a = n_a < 0 ? 1 : n_a;
    n_b = n_b < 0 ? 1 : n_b;
    float a[4], b[4], offset[4], axis[4];
    load_quad(a, arc + 0x10u);
    load_quad(b, arc + 0x20u);
    load_quad(offset, offset_at);
    load_quad(axis, axis_at);
    const float d[4] = {a[0] - b[0], a[1] - b[1], a[2] - b[2], a[3] - b[3]};

    /* vopmula and vopmsub: axis x d. */
    float n[3] =
        {axis[1] * d[2] - d[1] * axis[2],
         axis[2] * d[0] - d[2] * axis[0],
         axis[0] * d[1] - d[0] * axis[1]};

    /* The arcs turn about the axis negated, as the ring does. */
    for (int j = 0; j < 3; ++j) {
        axis[j] = 0.0f - axis[j];
    }

    const float length = sqrtf((n[0] * n[0] + n[1] * n[1]) + n[2] * n[2]);
    const float inverse = openrac_ps2_div(1.0f, length);

    float rows[3][3];
    float v[3];
    gaddr to = 0x70000000u;
    int32_t pairs = 0;

    /* B's circle lies within A's, so the outline is A's ring alone. */
    if (!(d[3] - length < 0.0f)) {
        /* A ring of no points writes nothing. */
        if (n_a != 0) {
            /* 6.28 (0x40C8F5C3) over the count, as the EE's div.s. */
            arc_rows(rows, axis, openrac_ps2_div(0x1.91eb86p+2f, openrac_ps2_itof(n_a)));
            float start[4];

            load_quad(start, start_at);

            /* The first point is the start vector at A's radius. */
            for (int j = 0; j < 3; ++j) {
                v[j] = start[j] * a[3];
            }

            to = arc_points(to, n_a, v, rows, a, offset);
            pairs += n_a;
        }
    } else {
        /* The circles stand apart: two arcs joined at the tangents; first n is made unit length. */
        for (int j = 0; j < 3; ++j) {
            n[j] *= inverse;
        }

        const float phi = 0x1.91eb86p+0f - arc_sine(d[3] * inverse);
        const float rest = 0x1.91eb86p+1f - phi;
        const float sweep_a = rest + rest;
        const float end_a = phi + sweep_a;
        const float sweep_b = phi + phi;
        const float ra[3] = {n[0] * a[3], n[1] * a[3], n[2] * a[3]};
        const float rb[3] = {n[0] * b[3], n[1] * b[3], n[2] * b[3]};

        const struct {
            int32_t count;
            float start, sweep;
            const float *centre, *r;
            int sign;
        } sides[2] = {
            {n_a, 0x1.91eb86p+0f + phi, sweep_a, a, ra, -1},
            {n_b, end_a - 0x1.2d97c6p+2f, sweep_b, b, rb, 1},
        };

        /* A's arc first, then B's. */
        for (int i = 0; i < 2; ++i) {
            /* A side with no points gives only its two ends. */
            if (sides[i].count == 0) {
                to = arc_ends(to, sides[i].centre, sides[i].r, offset, sides[i].sign);
                pairs += 2;
                continue;
            }

            const float step = openrac_ps2_div(sides[i].sweep, openrac_ps2_itof(sides[i].count));

            arc_rows(rows, axis, sides[i].start);

            /* The side's first point: its radius along n, turned to the arc's start. */
            for (int j = 0; j < 3; ++j) {
                v[j] = (rows[2][j] * sides[i].r[2] + rows[1][j] * sides[i].r[1])
                       + rows[0][j] * sides[i].r[0];
            }

            arc_rows(rows, axis, step);
            to = arc_points(to, sides[i].count, v, rows, sides[i].centre, offset);
            pairs += sides[i].count;
        }
    }

    memmove(G(to), G(0x70000000u), 0x20u);
    GREF(int32_t, count_out) = pairs + 1;
}

/* A copy of the moby routines below: the default pose's offsets (indexed by the moby's +0x40) and
 * the copy's cell relink, func_003C7D10, which it ends in. */
typedef struct MobyCopy {
    gaddr poses;
    void (*relink)(gaddr moby, int cells);
} MobyCopy;

/* func_003C7FF0 (kept 0: the rows from the moby's Euler angles at +0xF0, or those at +0xC0 when
 * +0x34 has 0x100) and func_003C8190 (kept 1: the rows at +0xC0 always): a moby's rows to +0xC0,
 * mirrored in y when +0x34 has 0x8000, its bounding sphere (the pose's offset, scaled by +0x2C and
 * turned, plus the position at +0x10 times 1024; w the radius) to +0x00, +0xAC counted up, and when
 * +0x98 says it lives in the grid, the grid cells it covers (+0xA4) changed by the copy's relink. The
 * pose's offset is the class's frame +0x42 (+0x48 of the class at +0x24, by index), blended towards
 * frame +0x43 by +0x44 while they differ, the default pose +0x40 in place of frame 0xFF. */
static void moby_routine(gaddr moby, int kept, const MobyCopy* copy) {
    /* A moby whose byte at +0x20 is negative is skipped (assumed). */
    if (GREF(int8_t, moby + 0x20u) < 0) {
        return;
    }

    const uint16_t flags = GREF(uint16_t, moby + 0x34u);
    const gaddr frames = GREF(uint32_t, moby + 0x24u) + 0x48u;
    const unsigned from = GREF(uint8_t, moby + 0x42u), to = GREF(uint8_t, moby + 0x43u);
    const float scale = GREF(float, moby + 0x2Cu);
    int mirror = flags & 0x8000u;

    float rows[3][4];

    /* Flag 0x100 asks for the kept rows, and then no mirror. */
    if (!kept && (flags & 0x100u) != 0) {
        kept = 1;
        mirror = 0;
    }

    /* Kept rows are read back from the moby; else they come from its Euler angles. */
    if (kept) {
        /* One quadword per row. */
        for (int i = 0; i < 3; ++i) {
            load_quad(rows[i], moby + 0xC0u + 16u * (unsigned)i);
        }
    } else {
        float angles[4];

        load_quad(angles, moby + 0xF0u);
        rac3_euler_rows(rows, angles);
    }

    float pose[4];

    /* Between two frames, the pose's offset is blended from one to the next by +0x44. */
    if (from != to) {
        float next[4];

        load_quad(
            pose,
            from == 0xFFu ? copy->poses + 16u * GREF(uint8_t, moby + 0x40u)
                          : GREF(uint32_t, frames + 4u * from)
        );
        load_quad(next, GREF(uint32_t, frames + 4u * to));
        const float t = GREF(float, moby + 0x44u);

        /* Blend each lane as the console does: next t + pose - pose t. */
        for (int j = 0; j < 4; ++j) {
            pose[j] = (next[j] * t + pose[j]) - pose[j] * t;
        }
    } else if (from != GREF(uint8_t, moby + 0x61u)) {
        /* A new frame's offset is read once and cached at +0x80, with the frame at +0x61. */
        GREF(uint8_t, moby + 0x61u) = (uint8_t)from;
        load_quad(pose, GREF(uint32_t, frames + 4u * from));
        store_quad(moby + 0x80u, pose);
    } else {
        /* The same frame as last time: its cached offset. */
        load_quad(pose, moby + 0x80u);
    }

    /* A mirrored moby has its y row negated. */
    if (mirror) {
        /* Lanes x, y and z; w stays 0. */
        for (int j = 0; j < 3; ++j) {
            rows[1][j] = 0.0f - rows[1][j];
        }
    }

    store_rows(moby + 0xC0u, rows);
    float sphere[4], position[4];

    /* The sphere is the pose's offset at the moby's scale, the radius in w. */
    for (int j = 0; j < 4; ++j) {
        sphere[j] = pose[j] * scale;
    }

    load_quad(position, moby + 0x10u);

    /* The position at +0x10 is in units 1024 times larger than the sphere's. */
    for (int j = 0; j < 3; ++j) {
        position[j] *= 1024.0f;
    }

    const float offset[3] = {sphere[0], sphere[1], sphere[2]};

    /* The sphere's centre is the offset turned by the rows, plus the position. */
    for (int j = 0; j < 3; ++j) {
        sphere[j] = ((rows[0][j] * offset[0] + rows[1][j] * offset[1]) + rows[2][j] * offset[2])
                    + position[j];
    }

    store_quad(moby, sphere);
    GREF(uint16_t, moby + 0xACu) = (uint16_t)(GREF(uint16_t, moby + 0xACu) + 1u);

    /* A moby with nothing at +0x98 is not in the grid, so it has no cells to relink. */
    if (GREF(uint32_t, moby + 0x98u) == 0) {
        return;
    }
    /* The cells the sphere covers, 16384 units each: the bytes of the low x, low y, high x, high y. */
    const int32_t radius = openrac_ps2_ftoi(sphere[3]);
    const int32_t x = openrac_ps2_ftoi(sphere[0]), y = openrac_ps2_ftoi(sphere[1]);

    const int32_t ends[4] =
        {(int32_t)((uint32_t)x - (uint32_t)radius) >> 14,
         (int32_t)((uint32_t)y - (uint32_t)radius) >> 14,
         (int32_t)((uint32_t)x + (uint32_t)radius) >> 14,
         (int32_t)((uint32_t)y + (uint32_t)radius) >> 14};
    uint32_t cells = 0;

    /* Each end's low byte goes into its own byte of the packed word. */
    for (int k = 0; k < 4; ++k) {
        cells |= ((uint32_t)ends[k] & 0xFFu) << (8 * k);
    }
    /* The console compares the packed word with the old one sign-extended: one with its top bit set
     * never equals it. */
    const uint32_t old = GREF(uint32_t, moby + 0xA4u);

    /* No relink when the cells are unchanged, or when a low end is off the grid (assumed). */
    if ((cells == old && (cells & 0x80000000u) == 0) || (cells & 0xC0C0u) != 0) {
        return;
    }

    copy->relink(moby, (int)cells);
}

/* ---- Every copy of the routines: the boot program's, frontbin's and the levels' ---- */

/* Returns the cosine of `angle`: the boot program's copy. */
float func_0038D478(float angle) {
    return cos_routine(angle);
}

/* Returns the sine of `angle`: the boot program's copy. */
float func_0038D490(float angle) {
    return sin_routine(angle);
}

/* Returns the cosine of `angle`: frontbin's copy. */
float func_0038D098__frontbin(float angle) {
    return cos_routine(angle);
}

/* Returns the sine of `angle`: frontbin's copy. */
float func_0038D0B0__frontbin(float angle) {
    return sin_routine(angle);
}

/* Returns the cosine of `angle`: the levels' copy. */
float func_L01_0040E8F8(float angle) {
    return cos_routine(angle);
}

/* Returns the sine of `angle`: the levels' copy. */
float func_L01_0040E910(float angle) {
    return sin_routine(angle);
}

/* Writes the rows of the Euler angles at `angles` to `out`: the boot program's first copy. */
void func_0038D6E8(gaddr out, gaddr angles) {
    euler_routine(out, angles);
}

/* Writes the rows of the Euler angles at `angles` to `out`: the boot program's second copy. */
void func_0038D708(gaddr out, gaddr angles) {
    euler_routine(out, angles);
}

/* Writes the rows of the Euler angles at `angles` to `out`: frontbin's first copy. */
void func_0038D308__frontbin(gaddr out, gaddr angles) {
    euler_routine(out, angles);
}

/* Writes the rows of the Euler angles at `angles` to `out`: frontbin's second copy. */
void func_0038D328__frontbin(gaddr out, gaddr angles) {
    euler_routine(out, angles);
}

/* Writes the rows of the Euler angles at `angles` to `out`: the levels' first copy. */
void func_L01_0040EB68(gaddr out, gaddr angles) {
    euler_routine(out, angles);
}

/* Writes the rows of the Euler angles at `angles` to `out`: the levels' second copy. */
void func_L01_0040EB88(gaddr out, gaddr angles) {
    euler_routine(out, angles);
}

/* Writes the rows of the quaternion at `q` to `out`: the boot program's copy. */
void func_0038DBF0(gaddr q, gaddr out) {
    quaternion_routine(q, out, 0);
}

/* Writes the quaternion at `q` to `out` as a 4x4 matrix: the boot program's copy. */
void func_0038DC10(gaddr q, gaddr out) {
    quaternion_routine(q, out, 1);
}

/* Writes the rows of the quaternion at `q` to `out`: frontbin's copy. */
void func_0038D810__frontbin(gaddr q, gaddr out) {
    quaternion_routine(q, out, 0);
}

/* Writes the quaternion at `q` to `out` as a 4x4 matrix: frontbin's copy. */
void func_0038D830__frontbin(gaddr q, gaddr out) {
    quaternion_routine(q, out, 1);
}

/* Writes the rows of the quaternion at `q` to `out`: the levels' copy. */
void func_L01_0040F0B0(gaddr q, gaddr out) {
    quaternion_routine(q, out, 0);
}

/* Writes the quaternion at `q` to `out` as a 4x4 matrix: the levels' copy. */
void func_L01_0040F0D0(gaddr q, gaddr out) {
    quaternion_routine(q, out, 1);
}

/* Writes `v` turned about `axis` by `angle` to `out`: the boot program's copy. */
void func_0038DC70(gaddr out, gaddr v, gaddr axis, float angle) {
    turn_routine(out, v, axis, angle);
}

/* Writes `v` turned about `axis` by `angle` to `out`: frontbin's copy. */
void func_0038D890__frontbin(gaddr out, gaddr v, gaddr axis, float angle) {
    turn_routine(out, v, axis, angle);
}

/* Writes `v` turned about `axis` by `angle` to `out`: the levels' copy. */
void func_L01_0040F1D0(gaddr out, gaddr v, gaddr axis, float angle) {
    turn_routine(out, v, axis, angle);
}

/* The ring's globals: the boot program's and frontbin's (D_001DA6D0, D_001DA6B0, D_001DA6C0, and
 * $gp - 0x21C0), Veldin's for every level's copy. */
void func_003D1DD8(gaddr ring) {
    ring_routine(
        ring,
        RAC3_ADDR(0x001DA6D0u),
        RAC3_ADDR(0x001DA6B0u),
        RAC3_ADDR(0x001DA6C0u),
        RAC3_ADDR(0x001DA6F0u)
    );
}

/* Writes the ring's points to the scratchpad: frontbin's copy, on the boot program's globals. */
void func_003D1A20__frontbin(gaddr ring) {
    ring_routine(
        ring,
        RAC3_ADDR(0x001DA6D0u),
        RAC3_ADDR(0x001DA6B0u),
        RAC3_ADDR(0x001DA6C0u),
        RAC3_ADDR(0x001DA6F0u)
    );
}

#define VELDIN(a) OPENRAC_LDATA(1, (gaddr)(a))

/* Writes the ring's points to the scratchpad: the levels' copy, on Veldin's globals. */
void func_L01_004A4700(gaddr ring) {
    ring_routine(
        ring,
        VELDIN(RAC3_LADDR(1, 0x001E0D90u)),
        VELDIN(RAC3_LADDR(1, 0x001E0D70u)),
        VELDIN(RAC3_LADDR(1, 0x001E0D80u)),
        VELDIN(RAC3_LADDR(1, 0x001E0DB0u))
    );
}

/* The outline about two circles, on the ring's globals: each copy's are its ring's. */
void func_003D1F20(gaddr arc) {
    arc_routine(
        arc,
        RAC3_ADDR(0x001DA6D0u),
        RAC3_ADDR(0x001DA6B0u),
        RAC3_ADDR(0x001DA6C0u),
        RAC3_ADDR(0x001DA6F0u)
    );
}

/* Writes the outline about two circles to the scratchpad: frontbin's copy. */
void func_003D1B68__frontbin(gaddr arc) {
    arc_routine(
        arc,
        RAC3_ADDR(0x001DA6D0u),
        RAC3_ADDR(0x001DA6B0u),
        RAC3_ADDR(0x001DA6C0u),
        RAC3_ADDR(0x001DA6F0u)
    );
}

/* Writes the outline about two circles to the scratchpad: the levels' copy. */
void func_L01_004A4848(gaddr arc) {
    arc_routine(
        arc,
        VELDIN(RAC3_LADDR(1, 0x001E0D90u)),
        VELDIN(RAC3_LADDR(1, 0x001E0D70u)),
        VELDIN(RAC3_LADDR(1, 0x001E0D80u)),
        VELDIN(RAC3_LADDR(1, 0x001E0DB0u))
    );
}

/* Moves a moby to the grid `cells` packs, with the boot program's func_003C7D10. */
static void relink_boot(gaddr moby, int cells) {
    func_003C7D10((int)moby, cells);
}

/* Moves a moby to the grid `cells` packs, with frontbin's copy of the relink. */
static void relink_frontbin(gaddr moby, int cells) {
    func_003C7958__frontbin((int)moby, cells);
}

/* Moves a moby to the grid `cells` packs, with the levels' copy of the relink. */
static void relink_levels(gaddr moby, int cells) {
    func_L01_0043C430((int)moby, cells);
}

/* Sets a moby's rows and bounding sphere from its Euler angles: the boot program's copy. */
void func_003C7FF0(gaddr moby) {
    const MobyCopy copy = {RAC3_ADDR(0x002DA100u), relink_boot};

    rac3_scene60_pose(moby, RAC3_SCENE60_BOOT);
    moby_routine(moby, 0, &copy);
}

/* Sets a moby's bounding sphere from its kept rows: the boot program's copy. */
void func_003C8190(gaddr moby) {
    const MobyCopy copy = {RAC3_ADDR(0x002DA100u), relink_boot};

    moby_routine(moby, 1, &copy);
}

/* Sets a moby's rows and bounding sphere from its Euler angles: frontbin's copy. */
void func_003C7C38__frontbin(gaddr moby) {
    const MobyCopy copy = {RAC3_ADDR(0x002DA100u), relink_frontbin};

    rac3_scene60_pose(moby, RAC3_SCENE60_FRONTBIN);
    moby_routine(moby, 0, &copy);
}

/* Sets a moby's bounding sphere from its kept rows: frontbin's copy. */
void func_003C7DD8__frontbin(gaddr moby) {
    const MobyCopy copy = {RAC3_ADDR(0x002DA100u), relink_frontbin};

    moby_routine(moby, 1, &copy);
}

/* Sets a moby's rows and bounding sphere from its Euler angles: the levels' copy. */
void func_L01_0043C710(gaddr moby) {
    const MobyCopy copy = {VELDIN(RAC3_LADDR(1, 0x001FCB40u)), relink_levels};

    rac3_scene60_pose(moby, RAC3_SCENE60_LEVEL);
    moby_routine(moby, 0, &copy);
}

/* Sets a moby's bounding sphere from its kept rows: the levels' copy. */
void func_L01_0043C8B0(gaddr moby) {
    const MobyCopy copy = {VELDIN(RAC3_LADDR(1, 0x001FCB40u)), relink_levels};

    moby_routine(moby, 1, &copy);
}

/* ---- The multiplayer executable's copies (its C names start with mp_): its own engine's Euler
 * rows, level 39's (the menus) and each map's, whose globals are level 39's relocated to the map
 * loaded (OPENRAC_LDATA(39, ...)). ---- */

/* Writes the rows of the Euler angles at `angles` to `out`: the multiplayer engine's copy. */
void mp_func_00280670(gaddr out, gaddr angles) {
    euler_routine(out, angles);
}

#define MENUS(a) OPENRAC_LDATA(39, (gaddr)(a))

/* Writes the ring's points to the scratchpad, on level 39's globals relocated to the map loaded. */
static void ring_multiplayer(gaddr ring) {
    ring_routine(
        ring,
        MENUS(RAC3_LADDR(39, 0x0024C8C0u)),
        MENUS(RAC3_LADDR(39, 0x0024C8A0u)),
        MENUS(RAC3_LADDR(39, 0x0024C8B0u)),
        MENUS(RAC3_LADDR(39, 0x0024C8E0u))
    );
}

/* The outline about two circles: level 39's copy forms the ring's globals, as the boot program's
 * does (0x0024C8C0, 0x0024C8A0, 0x0024C8B0; a map's, level 39's relocated). */
static void arc_multiplayer(gaddr arc) {
    arc_routine(
        arc,
        MENUS(RAC3_LADDR(39, 0x0024C8C0u)),
        MENUS(RAC3_LADDR(39, 0x0024C8A0u)),
        MENUS(RAC3_LADDR(39, 0x0024C8B0u)),
        MENUS(RAC3_LADDR(39, 0x0024C8E0u))
    );
}

/* One map's copies, by the names of its functions (mp_func_L<map>_<place>). The
 * arguments are the places of the cosine, the sine, the two Euler rows, the quaternion rows and
 * matrix, the turn about an axis, the moby matrix and its kept form, the ring, the outline about
 * two circles, and the grid's relink the moby matrix ends in. */
#define MP_VU0_COPIES(p, c_at, s_at, e_at, e2_at, q_at, q4_at, t_at, m_at, k_at, r_at, a_at, g_at) \
    float p##c_at(float angle) {                                                                   \
        return cos_routine(angle);                                                                 \
    }                                                                                              \
    float p##s_at(float angle) {                                                                   \
        return sin_routine(angle);                                                                 \
    }                                                                                              \
    void p##e_at(gaddr out, gaddr angles) {                                                        \
        euler_routine(out, angles);                                                                \
    }                                                                                              \
    void p##e2_at(gaddr out, gaddr angles) {                                                       \
        euler_routine(out, angles);                                                                \
    }                                                                                              \
    void p##q_at(gaddr q, gaddr out) {                                                             \
        quaternion_routine(q, out, 0);                                                             \
    }                                                                                              \
    void p##q4_at(gaddr q, gaddr out) {                                                            \
        quaternion_routine(q, out, 1);                                                             \
    }                                                                                              \
    void p##t_at(gaddr out, gaddr v, gaddr axis, float angle) {                                    \
        turn_routine(out, v, axis, angle);                                                         \
    }                                                                                              \
    static void relink_##p##g_at(gaddr mob, int cells) {                                           \
        p##g_at((int)mob, cells);                                                                  \
    }                                                                                              \
    void p##m_at(gaddr mob) {                                                                      \
        const MobyCopy copy = {MENUS(RAC3_LADDR(39, 0x00271500u)), relink_##p##g_at};              \
        moby_routine(mob, 0, &copy);                                                               \
    }                                                                                              \
    void p##k_at(gaddr mob) {                                                                      \
        const MobyCopy copy = {MENUS(RAC3_LADDR(39, 0x00271500u)), relink_##p##g_at};              \
        moby_routine(mob, 1, &copy);                                                               \
    }                                                                                              \
    void p##r_at(gaddr points) {                                                                   \
        ring_multiplayer(points);                                                                  \
    }                                                                                              \
    void p##a_at(gaddr arc) {                                                                      \
        arc_multiplayer(arc);                                                                      \
    }

/* Level 39's, by name (the release's names replace them: rac3-ntsc/host/rac3_names.tsv). */
float mp_func_L39_00590A68(float angle) {
    return cos_routine(angle);
}

/* Returns the sine of `angle`: level 39's copy. */
float mp_func_L39_00590A80(float angle) {
    return sin_routine(angle);
}

/* Writes the rows of the Euler angles at `angles` to `out`: level 39's first copy. */
void mp_func_L39_00590CD8(gaddr out, gaddr angles) {
    euler_routine(out, angles);
}

/* Writes the rows of the Euler angles at `angles` to `out`: level 39's second copy. */
void mp_func_L39_00590CF8(gaddr out, gaddr angles) {
    euler_routine(out, angles);
}

/* Writes the rows of the quaternion at `q` to `out`: level 39's copy. */
void mp_func_L39_00591220(gaddr q, gaddr out) {
    quaternion_routine(q, out, 0);
}

/* Writes the quaternion at `q` to `out` as a 4x4 matrix: level 39's copy. */
void mp_func_L39_00591240(gaddr q, gaddr out) {
    quaternion_routine(q, out, 1);
}

/* Writes `v` turned about `axis` by `angle` to `out`: level 39's copy. */
void mp_func_L39_005912A0(gaddr out, gaddr v, gaddr axis, float angle) {
    turn_routine(out, v, axis, angle);
}

/* Moves a moby to the grid `cells` packs, with level 39's copy of the relink. */
static void relink_menus(gaddr moby, int cells) {
    mp_func_L39_005ACFD0((int)moby, cells);
}

/* Sets a moby's rows and bounding sphere from its Euler angles: level 39's copy. */
void mp_func_L39_005AD2B0(gaddr moby) {
    const MobyCopy copy = {MENUS(RAC3_LADDR(39, 0x00271500u)), relink_menus};

    moby_routine(moby, 0, &copy);
}

/* Sets a moby's bounding sphere from its kept rows: level 39's copy. */
void mp_func_L39_005AD450(gaddr moby) {
    const MobyCopy copy = {MENUS(RAC3_LADDR(39, 0x00271500u)), relink_menus};

    moby_routine(moby, 1, &copy);
}

/* Writes the ring's points to the scratchpad: level 39's copy. */
void mp_func_L39_005ECB30(gaddr points) {
    ring_multiplayer(points);
}

/* Writes the outline about two circles to the scratchpad: level 39's copy. */
void mp_func_L39_005ECC78(gaddr arc) {
    arc_multiplayer(arc);
}

/* Each map's (mp_maps.h, written by mp/maps.py with each map's places). */
#define MP_MAP(...)
#define MP_MAP_UI(...)
#define MP_MAP_HUD(...)
#define MP_MAP_VU0(m, ...) MP_VU0_COPIES(mp_func_L##m##_, __VA_ARGS__)
#define MP_MAP_CLASSES(...)
#include "mp_maps.h"
#undef MP_MAP
#undef MP_MAP_UI
#undef MP_MAP_HUD
#undef MP_MAP_VU0
#undef MP_MAP_CLASSES
