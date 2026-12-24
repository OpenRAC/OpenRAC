/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The port's include/vu0.h (hostgen.json "headers": found before the decompilation's own). The
 * decompilation's header writes the game's vector-library helpers as inline assembly for the
 * console's compiler (VU0 macro-mode instructions on its "j" register class, abs.s, sqrt.s,
 * max.s, min.s, plzcw, cvt.w.s, pextlh, psraw), which Clang does not read; here each helper has
 * the same name and parameters and does in C what its instructions do, so hostgen translates the
 * C that calls them like any other, with the helpers inlined where they are called.
 *
 * The add and subtract helpers keep the first source's w: retail's results go to the register the
 * first source was loaded into (vsub.xyz $vf1, $vf1, $vf2), and sqc2 stores the whole quadword. */
#ifndef VU0_H
#define VU0_H

/* A 128-bit quadword, as the console's general registers and VU0's hold one. */
typedef int vu0_q __attribute__((mode(TI)));

/* A VU0 vector: x, y, z and w, aligned as a quadword. */
typedef struct {
    float x, y, z, w;
} __attribute__((aligned(16))) vu0_v4;

/* Writes a - b to `d` in x, y and z, with a's w (vsub.xyz). */
static __inline__ void vec_sub_ab(void* d, void* a, void* b) {
    vu0_v4 *pa = (vu0_v4*)a, *pb = (vu0_v4*)b, r;

    r.x = pa->x - pb->x;
    r.y = pa->y - pb->y;
    r.z = pa->z - pb->z;
    r.w = pa->w;
    *(vu0_v4*)d = r;
}

/* Writes a - b as vec_sub_ab does; retail loads b first, which changes only the order of its
 * loads. */
static __inline__ void vec_sub_ba(void* d, void* a, void* b) {
    vec_sub_ab(d, a, b);
}

/* Writes a + b to `d` in x, y and z, with a's w (vadd.xyz). */
static __inline__ void vec_add_ab(void* d, void* a, void* b) {
    vu0_v4 *pa = (vu0_v4*)a, *pb = (vu0_v4*)b, r;

    r.x = pa->x + pb->x;
    r.y = pa->y + pb->y;
    r.z = pa->z + pb->z;
    r.w = pa->w;
    *(vu0_v4*)d = r;
}

/* Writes a + b as vec_add_ab does; retail loads b first, which changes only the order of its
 * loads. */
static __inline__ void vec_add_ba(void* d, void* a, void* b) {
    vec_add_ab(d, a, b);
}

/* a + b and a - b where retail's result went to b's register (vadd.xyz $vf1, $vf2, $vf1): b's w. The sums that do
 * so are listed in hostgen.json "second_w". */
static __inline__ void vec_add_w_of_b(void* d, void* a, void* b) {
    const float w = ((vu0_v4*)b)->w;

    vec_add_ab(d, a, b);
    ((vu0_v4*)d)->w = w;
}

static __inline__ void vec_sub_w_of_b(void* d, void* a, void* b) {
    const float w = ((vu0_v4*)b)->w;

    vec_sub_ab(d, a, b);
    ((vu0_v4*)d)->w = w;
}

/* vsub.xyz from $vf0 (zero): the result in a's register, so its w is a's. */
static __inline__ void vec_neg(void* d, void* a) {
    vu0_v4 *pa = (vu0_v4*)a, r;

    r.x = 0.0f - pa->x;
    r.y = 0.0f - pa->y;
    r.z = 0.0f - pa->z;
    r.w = pa->w;
    *(vu0_v4*)d = r;
}

/* Copies the 16-byte vector at `s` to `d` (lqc2, sqc2). */
static __inline__ void vec_copy(void* d, void* s) {
    *(vu0_v4*)d = *(vu0_v4*)s;
}

/* Stores a zero quadword at `d` (sq $0). */
#define qzero(d) (*(vu0_q*)(d) = 0)

/* abs.s: x with its sign bit clear, as the translated assembly's abs.s (openrac_ee_fabs): -0 is +0,
 * and a value the host reads as a NaN keeps its exponent and loses its sign. */
static __inline__ float fabs_asm(float x) {
    return __builtin_fabsf(x);
}

/* sqrt.s: the root of |x|. The console's FPU has no NaN; a negative operand gives the root of its
 * magnitude (the turn helper func_L01_00448890 takes the root of a negative distance when it turns
 * the other way, and the host's NaN reached Veldin's collision rays). */
static __inline__ float sqrt_asm(float x) {
    return __builtin_sqrtf(__builtin_fabsf(x));
}

/* Returns the larger of `a` and `b` (max.s). */
static __inline__ float fmax_asm(float a, float b) {
    return a > b ? a : b;
}

/* Returns the smaller of `a` and `b` (min.s). */
static __inline__ float fmin_asm(float a, float b) {
    return a < b ? a : b;
}

/* blezl x, 1f; neg x, x: negated when not above zero. */
static __inline__ int abs_asm(int x) {
    return x <= 0 ? -x : x;
}

/* plzcw: the leading bits equal to the sign bit, less one. */
static __inline__ int plzcw_asm(int x) {
    unsigned int v = x < 0 ? ~(unsigned int)x : (unsigned int)x;
    int n = 0;

    /* The count stops at the first bit that differs from the sign, or at 31. */
    while (n < 31 && !(v & (0x40000000u >> n))) {
        n++;
    }

    return n;
}

/* cvt.w.s and cvt.s.w on a value that stays in the FPU: the integer is carried in a float's bits.
 * cvt.w.s truncates and saturates by the sign, as the translated assembly's (openrac_ee_cvtws): the
 * EE has no NaN, so a float with exponent 255 (a NaN or an infinity to the host) is a number past
 * 2^31, 0x7FFFFFFF when positive and 0x80000000 when negative. The cast saturates the finite
 * values out of range. */
static __inline__ float cvtws_asm(float x) {
    union {
        float f;
        int i;
    } u;

    u.f = x;

    /* Exponent 255, a number past 2^31 to the EE: saturated by its sign. */
    if ((u.i & 0x7F800000) == 0x7F800000) {
        u.i = u.i < 0 ? -2147483647 - 1 : 2147483647;
        return u.f;
    }

    u.i = (int)x;

    return u.f;
}

/* Reads the integer carried in `x`'s bits back as a float (cvt.s.w). */
static __inline__ float cvtsw_asm(float x) {
    union {
        float f;
        int i;
    } u;

    u.f = x;

    return (float)u.i;
}

/* The squared distance between two 2D points (mula.s, madd.s), the voice codec's. */
static __inline__ float dist2_asm(const float* a, const float* b) {
    const float x = a[0] - b[0];
    const float y = a[1] - b[1];

    return x * x + y * y;
}

/* pextlh rd, a, b: the low four halfwords of b and a, interleaved (b's first). */
static __inline__ vu0_q vu0_pextlh(vu0_q a, vu0_q b) {
    vu0_q r = 0;
    int k;

    /* Each of the four low halfwords of b and a goes into one word, b's in its low half. */
    for (k = 0; k < 4; k++) {
        r |= ((b >> (16 * k)) & 0xFFFF) << (32 * k);
        r |= ((a >> (16 * k)) & 0xFFFF) << (32 * k + 16);
    }

    return r;
}

/* psraw rd, a, sa: each word shifted right by sa, its sign kept. */
static __inline__ vu0_q vu0_psraw(vu0_q a, int sa) {
    vu0_q r = 0;
    int k;

    /* Each of the four words is shifted on its own. */
    for (k = 0; k < 4; k++) {
        int w = (int)(a >> (32 * k));

        r |= ((vu0_q)(unsigned int)(w >> sa)) << (32 * k);
    }

    return r;
}

/* The decompilation's names for the two quadword helpers. */
#define pextlh_asm(a, b) vu0_pextlh((vu0_q)(a), (vu0_q)(b))
#define psraw_asm(a, sa) vu0_psraw((vu0_q)(a), (sa))

/* One product of VU0's multiplier: a factor with exponent 0 is zero and makes the product a zero
 * (the sign of the two) whatever the other factor is, since an exponent of 255 is an ordinary number
 * to the unit; the host's 0 times infinity or NaN is a NaN (Ratchet & Clank's vu_times, the
 * Oltanis camera, rac1-pal/hand/game_fastfunc.c). */
static __inline__ float vu0_times(float a, float b) {
    union {
        float f;
        unsigned int u;
    } x, y, p;

    x.f = a;
    y.f = b;

    /* A factor with exponent 0: a zero with the sign of the two. */
    if ((x.u & 0x7F800000u) == 0 || (y.u & 0x7F800000u) == 0) {
        p.u = (x.u ^ y.u) & 0x80000000u;
        return p.f;
    }

    return a * b;
}

/* The four rows of a 4x4 matrix, each scaled by `scale` (vmulx.xyzw). */
static __inline__ void mat_scale(void* dst, void* src, float scale) {
    float *d = (float*)dst, *s = (float*)src;
    int k;

    /* All 16 floats of the matrix are scaled. */
    for (k = 0; k < 16; k++) {
        d[k] = vu0_times(s[k], scale);
    }
}

#endif /* VU0_H */
