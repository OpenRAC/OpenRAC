/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's triangle list builder of the boot program, in C: hand-written vector-unit
 * assembly in the decompilation (ASM_FUNC in src/boot_elf/text/3D1AC0.c). Written from what the
 * routine's instructions do, with their memory accesses and float operations in order;
 * handdiff.py checks it against hostgen's translation of the retail routine. */
#include "common.h"

typedef struct {
    u32 w[4];
} Quad;

typedef struct {
    f32 x;
    f32 y;
    f32 z;
    f32 w;
} Vec;

typedef struct {
    u8 *object;
    u16 alpha; /* fixed point, 12 bits of fraction */
    u16 value;
} Entry;

extern s32 D_001DA4E0;   /* the number of entries */
extern Entry D_002FC020[];
extern Quad D_001DA4F0[];
extern void func_003C9BA8(u8 *object, s32 joints, s32 mask); /* joint matrices, to scratchpad */

#define QUAD(at) ((Quad *)((u32)(at) & ~15))
#define MATRICES 0x70000000

typedef union {
    Quad q;
    Vec v;
} Register;

static Vec load(void *at) {
    Register r;

    r.q = *QUAD(at);
    return r.v;
}

static void store(void *at, Vec v) {
    Register r;

    r.v = v;
    *QUAD(at) = r.q;
}

/* `in` moved by the matrix of rows m0 to m3; w is kept. */
static Vec transform(Vec m0, Vec m1, Vec m2, Vec m3, Vec in) {
    Vec acc;
    Vec out;

    acc.x = m0.x * in.x;
    acc.y = m0.y * in.x;
    acc.z = m0.z * in.x;
    acc.x = acc.x + m1.x * in.y;
    acc.y = acc.y + m1.y * in.y;
    acc.z = acc.z + m1.z * in.y;
    acc.x = acc.x + m2.x * in.z;
    acc.y = acc.y + m2.y * in.z;
    acc.z = acc.z + m2.z * in.z;
    out.x = acc.x + m3.x * 1.0f;
    out.y = acc.y + m3.y * 1.0f;
    out.z = acc.z + m3.z * 1.0f;
    out.w = in.w;
    return out;
}

static Vec joint(u32 at, Vec in) {
    Vec m0 = load((void *)at);
    Vec m1 = load((void *)(at + 16));
    Vec m2 = load((void *)(at + 32));
    Vec m3 = load((void *)(at + 48));

    return transform(m0, m1, m2, m3, in);
}

static Vec scale(Vec v, f32 s) {
    v.x = v.x * s;
    v.y = v.y * s;
    v.z = v.z * s;
    v.w = v.w * s;
    return v;
}

/* Moves `from` away from `to` by -`factor` times their difference; `factor` is negative fixed
 * point. */
static Vec cut(Vec from, Vec to, u32 factor) {
    f32 t = (f32)(s32)((0 - factor) << 4) * (1.0f / 4096.0f);
    Vec d;

    d.x = from.x - to.x;
    d.y = from.y - to.y;
    d.z = from.z - to.z;
    d.x = d.x * t;
    d.y = d.y * t;
    d.z = d.z * t;
    from.x = from.x + d.x;
    from.y = from.y + d.y;
    from.z = from.z + d.z;
    return from;
}

/* Writes, for each entry, a header and its mesh's points and lines, posed and in world space,
 * until the `size` bytes at `out` are nearly full. */
void func_003D1AC0(u8 *out, s32 size) {
    s32 left = D_001DA4E0;
    Entry *entry = D_002FC020;
    Quad *planes = D_001DA4F0;
    u8 *limit = out + size - 0x1000;
    Quad zero = {{0, 0, 0, 0}};

    do {
        u8 *object = entry->object;
        u8 *mesh;
        u8 *record;
        u8 *header;
        u32 count;
        u32 word;
        u32 value;
        f32 s;
        Vec m0;
        Vec m1;
        Vec m2;
        Vec m3;
        Vec offset;
        Vec point;
        Vec plane;
        union {
            f32 f;
            u32 u;
        } bits;
        s32 mirror;
        u32 flags;
        u32 mask;
        u32 last;

        left--;
        mesh = *(u8 **)(object + 36);
        func_003C9BA8(object, mesh[8], -1);

        bits.u = *(u32 *)(object + 44);
        value = entry->value;
        s = bits.f * (1.0f / 1024.0f);
        s = s * ((f32)(s32)entry->alpha * (1.0f / 4096.0f));
        entry++;
        record = *(u8 **)(mesh + 20) - (mesh[15] << 4);
        m0 = load(object + 192);
        m1 = load(object + 208);
        m2 = load(object + 224);
        m3 = load(object + 16);
        if ((s32)(out - limit) > 0) {
            break;
        }

        mirror = *(s8 *)(object + 189);
        header = out;
        flags = object[191];

        /* The distance of the object from its plane. */
        offset.x = m2.x * m3.x;
        offset.y = m2.y * m3.y;
        offset.z = m2.z * m3.z;
        bits.u = *(u32 *)(object + 112);
        point.x = offset.x + offset.y;
        point.x = point.x + 1.0f * offset.z;
        offset.x = point.x + 1.0f * bits.f;
        word = *(u32 *)(object + 116);
        count = 0;
        store(out + 16, m2);
        if (mirror >= 0) {
            plane = load(planes + mirror);
        } else {
            plane.x = 0.0f - m2.x;
            plane.y = 0.0f - m2.y;
            plane.z = 0.0f - m2.z;
            plane.w = 1.0f - m2.w;
        }
        *(u32 *)(out + 4) = value;
        bits.f = offset.x;
        *(u32 *)(out + 8) = bits.u;
        *(u32 *)(out + 12) = word;
        store(out + 32, plane);
        out += 48;

        mask = 1;
        last = 0;
        for (;;) {
            u32 kind = record[0];
            u32 skip;

            if (last != 0) {
                break;
            }
            last = record[1];
            skip = mask & flags;
            mask <<= 1;
            if (kind == 0) {
                /* A point: one joint. */
                u32 index = *(u32 *)(record + 4);
                u32 colour = *(u32 *)(record + 8);

                if (skip == 0) {
                    point = load(record + 16);
                    index = (index << 6) + MATRICES;
                    count++;
                    point = joint(index, point);
                    point = scale(point, s);
                    point = transform(m0, m1, m2, m3, point);
                    *(u32 *)out = kind;
                    *(u32 *)(out + 4) = colour;
                    *(u64 *)(out + 8) = 0;
                    store(out + 16, point);
                    out += 32;
                }
                record += 32;
            } else {
                /* A line: two joints, each end cut back when its word is negative. */
                u32 a = *(u16 *)(record + 4);
                u32 b = *(u16 *)(record + 6);

                if (skip == 0) {
                    Vec p = load(record + 16);
                    Vec q = load(record + 32);
                    u32 first;
                    u32 second;

                    a = (a << 6) + MATRICES;
                    b = (b << 6) + MATRICES;
                    p = joint(a, p);
                    q = joint(b, q);
                    p = scale(p, s);
                    q = scale(q, s);
                    first = *(u32 *)(record + 8);
                    second = *(u32 *)(record + 12);
                    p = transform(m0, m1, m2, m3, p);
                    q = transform(m0, m1, m2, m3, q);
                    if ((s32)first < 0) {
                        p = cut(p, q, first);
                        first = 0;
                    }
                    if ((s32)second < 0) {
                        q = cut(q, p, second);
                        second = 0;
                    }
                    *(u32 *)out = kind;
                    *(u32 *)(out + 12) = 0;
                    *(u32 *)(out + 4) = first;
                    *(u32 *)(out + 8) = second;
                    store(out + 16, p);
                    store(out + 32, q);
                    out += 48;
                    count++;
                }
                record += 48;
            }
        }
        *(u32 *)header = count;
    } while (left > 0);
    *QUAD(out) = zero;
}
