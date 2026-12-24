/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's world-space shape list of frontbin (the front end's program), in C: hand-written
 * assembly in the decompilation (ASM_FUNC in src/frontbin/3D1708.c). For each listed object it
 * poses the joints, then moves the points and segments of its class through their joint matrix and
 * the object's matrix into a list. Written from what the routine's instructions do, operation for
 * operation; handdiff.py checks it against hostgen's translation of the retail routine. */
#include "common.h"
#include "vu0.h"

typedef struct {
    u32 object;
    u16 scale; /* 12 fraction bits */
    u16 id;
} Listed;

extern u32 D_001DA4E0;         /* number of listed objects */
extern vu0_v4 D_001DA4F0[];    /* by the object's signed index */
extern Listed D_002FC020[];    /* the listed objects */

extern void func_003C97F0(u32 object, s32 joints, s32 which); /* joint matrices, at 0x70000000 */

#define SPR_JOINTS 0x70000000u

static u32 word(u32 at) {
    return *(u32*)(at & ~3u);
}

static u32 half(u32 at) {
    return *(u16*)(at & ~1u);
}

static void put_word(u32 at, u32 value) {
    *(u32*)(at & ~3u) = value;
}

static vu0_v4 load(u32 at) {
    return *(vu0_v4*)(at & ~15u);
}

static void store(u32 at, vu0_v4 v) {
    *(vu0_v4*)(at & ~15u) = v;
}

static u32 bits_of(f32 v) {
    union {
        f32 f;
        u32 u;
    } b;

    b.f = v;
    return b.u;
}

/* The four rows of the matrix at `at`. */
static void load_matrix(vu0_v4* m, u32 at) {
    m[0] = load(at);
    m[1] = load(at + 16);
    m[2] = load(at + 32);
    m[3] = load(at + 48);
}

/* `p` through the matrix `m`, in x, y and z; w is kept. */
static vu0_v4 transform(const vu0_v4* m, vu0_v4 p) {
    vu0_v4 r = p;

    r.x = m[0].x * p.x + m[1].x * p.y + m[2].x * p.z + m[3].x * 1.0f;
    r.y = m[0].y * p.x + m[1].y * p.y + m[2].y * p.z + m[3].y * 1.0f;
    r.z = m[0].z * p.x + m[1].z * p.y + m[2].z * p.z + m[3].z * 1.0f;
    return r;
}

static vu0_v4 scaled(vu0_v4 p, f32 s) {
    p.x = p.x * s;
    p.y = p.y * s;
    p.z = p.z * s;
    p.w = p.w * s;
    return p;
}

/* Moves `p` away from `from` by their difference times `fraction` (12 fraction bits, negated and
 * in sixteenths, as the segment holds it). */
static vu0_v4 extend(vu0_v4 p, vu0_v4 from, s32 fraction) {
    f32 t = (f32)(s32)((u32)(0 - (u32)fraction) << 4) / 4096.0f;
    f32 x = p.x - from.x;
    f32 y = p.y - from.y;
    f32 z = p.z - from.z;

    x = x * t;
    y = y * t;
    z = z * t;
    p.x = p.x + x;
    p.y = p.y + y;
    p.z = p.z + z;
    return p;
}

/* Writes the list into the `size` bytes at `out`, ended by a zero quadword. It stops taking
 * objects when less than 0x1000 bytes are left. Returns what the routine leaves in $v0. */
s32 func_003D1708(u32 out, s32 size) {
    s32 left = D_001DA4E0;
    Listed* listed = D_002FC020;
    u32 limit = out + size - 0x1000;
    s32 result;

    do {
        u32 object = listed->object;
        u32 type, at, header;
        f32 scale, part;
        vu0_v4 frame[4];
        vu0_v4 axis;
        f32 height;
        s32 index, count, last;
        u32 mask, bit, id;

        left--;
        type = word(object + 36);
        func_003C97F0(object, *(u8*)(type + 8), -1);

        scale = *(f32*)((object + 44) & ~3u) * (1.0f / 1024.0f);
        part = (f32)(s32)half((u32)&listed->scale) / 4096.0f;
        id = half((u32)&listed->id);
        listed++;
        result = *(u8*)(type + 15) << 4;
        at = word(type + 20) - result;
        scale = scale * part;
        frame[0] = load(object + 0xC0);
        frame[1] = load(object + 0xD0);
        frame[2] = load(object + 0xE0);
        frame[3] = load(object + 0x10);
        if ((s32)(out - limit) > 0) {
            break;
        }

        index = *(s8*)(object + 189);
        header = out;
        mask = *(u8*)(object + 191);
        /* The object's height along its up axis, plus its offset. */
        {
            f32 x = frame[2].x * frame[3].x;
            f32 y = frame[2].y * frame[3].y;
            f32 z = frame[2].z * frame[3].z;

            height = x + y + 1.0f * z + 1.0f * *(f32*)((object + 112) & ~3u);
        }
        {
            u32 extra = word(object + 116);
            vu0_v4 other;

            axis = frame[2];
            store(out + 16, axis);
            if (index < 0) {
                other.x = 0.0f - axis.x;
                other.y = 0.0f - axis.y;
                other.z = 0.0f - axis.z;
                other.w = 1.0f - axis.w;
            } else {
                other = load((u32)D_001DA4F0 + (index << 4));
            }
            put_word(out + 4, id);
            put_word(out + 8, bits_of(height));
            put_word(out + 12, extra);
            store(out + 32, other);
        }
        out += 48;

        count = 0;
        bit = 1;
        last = 0;
        while (last == 0) {
            u32 kind = *(u8*)at;
            u32 skip;

            last = *(u8*)(at + 1);
            skip = bit & mask;
            bit <<= 1;
            if (kind == 0) {
                /* A point, 32 bytes. */
                u32 joint = word(at + 4);
                u32 tag = word(at + 8);

                result = tag;
                if (skip == 0) {
                    vu0_v4 m[4];
                    vu0_v4 p = load(at + 16);

                    load_matrix(m, SPR_JOINTS + (joint << 6));
                    count++;
                    p = scaled(transform(m, p), scale);
                    p = transform(frame, p);
                    put_word(out, kind);
                    put_word(out + 4, tag);
                    *(u64*)((out + 8) & ~7u) = 0;
                    store(out + 16, p);
                    out += 32;
                }
                at += 32;
            } else {
                /* A segment, 48 bytes. */
                u32 joint_a = half(at + 4);
                u32 joint_b = half(at + 6);

                result = joint_b;
                if (skip == 0) {
                    vu0_v4 ma[4], mb[4];
                    vu0_v4 a = load(at + 16);
                    vu0_v4 b = load(at + 32);
                    s32 grow_a, grow_b;

                    result = SPR_JOINTS + (joint_b << 6);
                    load_matrix(ma, SPR_JOINTS + (joint_a << 6));
                    a = transform(ma, a);
                    load_matrix(mb, result);
                    b = transform(mb, b);
                    a = scaled(a, scale);
                    b = scaled(b, scale);
                    grow_a = word(at + 8);
                    grow_b = word(at + 12);
                    a = transform(frame, a);
                    b = transform(frame, b);
                    if (grow_a < 0) {
                        a = extend(a, b, grow_a);
                        grow_a = 0;
                    }
                    if (grow_b < 0) {
                        b = extend(b, a, grow_b);
                        grow_b = 0;
                    }
                    put_word(out, kind);
                    put_word(out + 12, 0);
                    put_word(out + 4, grow_a);
                    put_word(out + 8, grow_b);
                    store(out + 16, a);
                    store(out + 32, b);
                    out += 48;
                    count++;
                }
                at += 48;
            }
        }
        put_word(header, count);
    } while (left > 0);

    {
        u64* end = (u64*)(out & ~15u);

        end[0] = 0;
        end[1] = 0;
    }

    return result;
}
