/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's pose snapshot of the boot executable, the twin of frontbin_3C8B18.c, in C: hand-written assembly in
 * the decompilation (ASM_FUNC). It works out a moby's current pose (one animation frame, or two blended
 * by obj+0x44, then changed by the joint modifiers at obj+0x50 and obj+0x54) and writes it in the form
 * of an animation frame to the slot (flags & 0xFF) of the snapshot buffers at 0x2D2100. Flag 0x200
 * leaves the first list of modifiers out, 0x100 the second. Returns the bytes of rotations and scales. */
#include "common.h"
#include "vu0.h"

#define SPR 0x70000000u
#define BIND (SPR + 0x2000)      /* a quadword per joint: its rest translation */
#define SCALES (SPR + 0x2800)    /* also the entries of a modifier of the first list */
#define TRANSLATIONS (SPR + 0x2C00)
#define FRAME_A (SPR + 0x3000)
#define FRAME_B (SPR + 0x3600)
#define LIST_A (SPR + 0x3C00)    /* the joints whose scales are to blend */
#define LIST_B (SPR + 0x3D00)    /* the joints whose translations are to blend */
#define NO_JOINT (SPR + 0x1E00)
#define SNAPSHOTS 0x2D2100u

#define AT_U8(a) (*(u8 *)(a))
#define AT_S16(a) (*(s16 *)(a))
#define AT_U16(a) (*(u16 *)(a))
#define AT_U32(a) (*(u32 *)(a))
#define AT_F32(a) (*(f32 *)(a))
#define AT_U64(a) (*(u64 *)((a) & ~7u))
#define QUAD(a) (*(vu0_v4 *)((a) & ~15u))

typedef union {
    f32 f;
    s32 i;
} Word;

static void copy_quads(u32 to, u32 from, u32 count) {
    u32 i;

    for (i = 0; i < count; i++) {
        *(vu0_q *)((to + i * 16) & ~15u) = *(vu0_q *)((from + i * 16) & ~15u);
    }
}

static f32 fraction(s32 v) {
    return (f32)v * (1.0f / 32768.0f);
}

static s32 to_int(f32 v) {
    Word w;

    w.f = cvtws_asm(v);
    return w.i;
}

/* Four signed halfwords as a quaternion in 1.15. */
static vu0_v4 quat_at(u32 at) {
    vu0_v4 q;

    q.x = fraction(AT_S16(at));
    q.y = fraction(AT_S16(at + 2));
    q.z = fraction(AT_S16(at + 4));
    q.w = fraction(AT_S16(at + 6));
    return q;
}

static vu0_v4 scaled(vu0_v4 v, f32 by) {
    v.x = v.x * by;
    v.y = v.y * by;
    v.z = v.z * by;
    v.w = v.w * by;
    return v;
}

/* a (1 - t) + b t in x, y and z; w is a's. */
static vu0_v4 mix3(vu0_v4 a, vu0_v4 b, f32 rest, f32 t) {
    a.x = a.x * rest + b.x * t;
    a.y = a.y * rest + b.y * t;
    a.z = a.z * rest + b.z * t;
    return a;
}

/* The sum of two weighted quaternions taken the shorter way round, at unit length. */
static vu0_v4 nlerp(vu0_v4 a, vu0_v4 b) {
    f32 dot = a.y * b.y + a.x * b.x + a.z * b.z + a.w * b.w;
    vu0_v4 s;
    Word d;
    f32 q;

    s.x = a.x + b.x;
    s.y = a.y + b.y;
    s.z = a.z + b.z;
    s.w = a.w + b.w;
    d.f = dot;
    if (d.i < 0) {
        s.x = a.x - b.x;
        s.y = a.y - b.y;
        s.z = a.z - b.z;
        s.w = a.w - b.w;
    }
    q = 1.0f / sqrt_asm(s.x * s.x + s.y * s.y + s.z * s.z + s.w * s.w);
    return scaled(s, q);
}

/* A scale override: three unsigned 4.12 numbers, the joint at byte 6, two bits of flags at the top. */
static u32 read_scale(u32 at, vu0_v4 *v, s32 *flags) {
    v->x = fraction(AT_U16(at) << 3);
    v->y = fraction(AT_U16(at + 2) << 3);
    v->z = fraction(AT_U16(at + 4) << 3);
    v->w = 0.0f;
    *flags = (s32)(AT_U8(at + 7) >> 6) - 1;
    return SPR + (AT_U8(at + 6) << 6);
}

/* A translation override: three signed numbers and the joint at byte 6. */
static u32 read_translation(u32 at, vu0_v4 *v) {
    v->x = (f32)AT_S16(at);
    v->y = (f32)AT_S16(at + 2);
    v->z = (f32)AT_S16(at + 4);
    v->w = 1.0f;
    return SPR + (AT_U8(at + 6) << 6);
}

/* Each joint in the list: the quadword at `from` + 16 (scale) or + 0 (translation) becomes the mix. */
static void blend_list(u32 list, u32 end, u32 first, u32 to, f32 rest, f32 t) {
    u32 joint = AT_U32(list);
    vu0_v4 a, b;

    AT_U32(end) = NO_JOINT;
    if (list == end) {
        return;
    }
    a = QUAD(joint + first);
    b = QUAD(joint + first + 16);
    do {
        u32 now = joint;
        u32 w = AT_U32(now + to + 12);
        vu0_v4 r = mix3(a, b, rest, t);

        list += 4;
        joint = AT_U32(list);
        a = QUAD(joint + first);
        b = QUAD(joint + first + 16);
        QUAD(now + to) = r;
        AT_U32(now + to + 12) = w;
    } while (list != end);
}

/* The first list of modifiers: each node mixes its joints' poses towards its own by its weight. */
static void apply_weighted(u32 node) {
    while (node != 0) {
        u32 count = AT_U16(node + 2);
        f32 t = AT_F32(node + 8);
        f32 rest = 1.0f - t;
        u32 entry = SCALES;
        u32 end = SCALES + count * 0x30;
        u32 joint;
        vu0_v4 r, s, m, a, b, c;

        copy_quads(SCALES, AT_U32(node + 16), (count * 3) & 0xFFFF);
        node = AT_U32(node + 28);
        AT_U32(end + 0x2C) = NO_JOINT;

        joint = AT_U32(entry + 0x2C);
        a = QUAD(entry);
        b = QUAD(entry + 16);
        c = QUAD(entry + 32);
        r = QUAD(joint);
        s = QUAD(joint + 16);
        m = QUAD(joint + 32);
        do {
            vu0_v4 q = nlerp(scaled(r, rest), scaled(a, t));
            u32 flags = AT_U32(entry + 0x1C);
            u32 next = AT_U32(entry + 0x5C);
            u32 now = joint;

            s = mix3(s, b, rest, t);
            m = mix3(m, c, rest, t);
            a = QUAD(entry + 0x30);
            b = QUAD(entry + 0x40);
            c = QUAD(entry + 0x50);
            QUAD(now + 16) = s;
            QUAD(now + 32) = m;
            r = QUAD(next);
            s = QUAD(next + 16);
            m = QUAD(next + 32);
            if (AT_U32(now + 0x1C) == 0) {
                AT_U32(now + 0x1C) = flags;
            }
            QUAD(now) = q;
            entry += 0x30;
            joint = next;
        } while (entry != end);
    }
}

/* The second list: each node turns one joint (mode 0: quaternion product, scales multiplied,
 * translations added) or mixes it towards its own pose by its weight. */
static void apply_joint(u32 node) {
    while (node != 0) {
        u32 joint = AT_U32(node + 4);
        u8 mode = AT_U8(node + 3);
        vu0_v4 a = QUAD(joint);
        vu0_v4 s = QUAD(joint + 16);
        vu0_v4 m = QUAD(joint + 32);
        vu0_v4 b = QUAD(node + 16);
        vu0_v4 bs = QUAD(node + 32);
        vu0_v4 bm = QUAD(node + 48);
        u32 next = AT_U32(node + 8);
        vu0_v4 q;

        if (mode == 0) {
            f32 ww = b.w * a.w;
            f32 dot = b.x * a.x + b.y * a.y + b.z * a.z;

            q.x = b.x * a.w + a.x * b.w + (a.y * b.z - b.y * a.z);
            q.y = b.y * a.w + a.y * b.w + (a.z * b.x - b.z * a.x);
            q.z = b.z * a.w + a.z * b.w + (a.x * b.y - b.x * a.y);
            q.w = ww - dot;
            s.x = s.x * bs.x;
            s.y = s.y * bs.y;
            s.z = s.z * bs.z;
            m.x = m.x + bm.x;
            m.y = m.y + bm.y;
            m.z = m.z + bm.z;
        } else {
            f32 t = AT_F32(node + 12);
            f32 rest = 1.0f - t;

            q = nlerp(scaled(a, rest), scaled(b, t));
            s = mix3(s, bs, rest, t);
            m = mix3(m, bm, rest, t);
        }
        QUAD(joint) = q;
        QUAD(joint + 16) = s;
        QUAD(joint + 32) = m;
        node = next;
    }
}

static s32 clamp(s32 v, s32 low, s32 high) {
    v = v < low ? low : v;
    return v > high ? high : v;
}

/* Four halfwords, x lowest. */
static u64 pack(s32 x, s32 y, s32 z, s32 w) {
    return (u64)(x & 0xFFFF) | (u64)(y & 0xFFFF) << 16 | (u64)(z & 0xFFFF) << 32 | (u64)(w & 0xFFFF) << 48;
}

void func_003C8ED0(u32 obj, u32 flags) {
    u32 model = AT_U32(obj + 0x24);
    u32 bind = AT_U32(model + 0x18);
    u32 joints = AT_U8(model + 8);
    u32 frame_a = AT_U32(obj + 0x58) + 16;
    u32 frame_b = AT_U32(obj + 0x5C) + 16;
    s32 quads_a, scales_a, moves_a;
    u32 weight, out, scale_end, move_end;
    u32 size_s, size_t_, size, total, i, at;
    s32 left;
    vu0_v4 one, v;

    copy_quads(BIND, bind, joints);
    quads_a = AT_S16(frame_a - 10);
    weight = AT_U32(obj + 0x44);
    scales_a = AT_S16(frame_a - 6);
    moves_a = AT_S16(frame_a - 2);

    /* Every joint starts at a scale of one and its rest translation. */
    one.x = one.y = one.z = 1.0f;
    one.w = 0.0f;
    at = SPR;
    left = joints;
    do {
        QUAD(at) = one;
        QUAD(at + 16) = one;
        QUAD(at + 0x40) = one;
        QUAD(at + 0x50) = one;
        at += 0x80;
        left -= 2;
    } while (left > 0);

    copy_quads(FRAME_A, frame_a, quads_a & 0xFFFF);
    at = 0;
    left = joints;
    do {
        vu0_v4 rest[4], cut;

        for (i = 0; i < 4; i++) {
            rest[i] = QUAD(BIND + (at + i) * 16);
        }
        for (i = 0; i < 4; i++) {
            /* a product on the console, which makes a denormal a zero */
            cut.x = vu0_times(rest[i].x, 1.0f);
            cut.y = vu0_times(rest[i].y, 1.0f);
            cut.z = vu0_times(rest[i].z, 1.0f);
            cut.w = 0.0f;
            QUAD(SPR + (at + i) * 0x40 + 32) = rest[i];
            QUAD(SPR + (at + i) * 0x40 + 48) = cut;
        }
        at += 4;
        left -= 4;
    } while (left > 0);

    if (weight != 0) {
        u32 apart = (AT_U8(obj + 0x42) - AT_U8(obj + 0x43)) | (AT_U8(obj + 0x40) + 1 - AT_U8(obj + 0x41));
        s32 quads_b = AT_S16(frame_b - 10);
        s32 scales_b = AT_S16(frame_b - 6);
        s32 moves_b = AT_S16(frame_b - 2);
        Word w;
        f32 t, rest;
        u32 list_a = LIST_A;
        u32 list_b = LIST_B;

        w.i = weight;
        t = w.f;
        rest = 1.0f - t;
        copy_quads(FRAME_B, frame_b, quads_b & 0xFFFF);

        at = FRAME_A + joints * 8;
        for (left = scales_a; left != 0; left--) {
            s32 f;
            u32 joint = read_scale(at, &v, &f);

            at += 8;
            AT_U32(list_a) = joint;
            list_a += 4;
            AT_U32(joint + 0x1C) = f;
            QUAD(joint) = v;
            AT_U32(joint + 0xC) = -4;
        }
        for (left = moves_a; left != 0; left--) {
            u32 joint = read_translation(at, &v);
            u32 keep;

            at += 8;
            AT_U32(list_b) = joint;
            list_b += 4;
            keep = AT_U32(joint + 0x2C);
            QUAD(joint + 32) = v;
            AT_U32(joint + 0x2C) = keep;
            AT_U32(joint + 0x3C) = -4;
        }

        at = FRAME_B + joints * 8;
        for (left = scales_b; left != 0; left--) {
            s32 f;
            u32 joint = read_scale(at, &v, &f);
            u32 listed;

            at += 8;
            AT_U32(list_a) = joint;
            listed = AT_U32(joint + 0xC);
            QUAD(joint + 16) = v;
            AT_U32(joint + 0x1C) = f;
            list_a += 4;
            list_a += listed;
        }
        for (left = moves_b; left != 0; left--) {
            u32 joint = read_translation(at, &v);
            u32 listed;

            at += 8;
            AT_U32(list_b) = joint;
            listed = AT_U32(joint + 0x3C);
            list_b += 4;
            QUAD(joint + 48) = v;
            list_b += listed;
        }

        blend_list(LIST_A, list_a, 0, 16, rest, t);
        blend_list(LIST_B, list_b, 32, 32, rest, t);

        at = 0;
        left = joints;
        do {
            for (i = 0; i < 2; i++) {
                vu0_v4 a = quat_at(FRAME_A + (at + i) * 8);
                vu0_v4 b = quat_at(FRAME_B + (at + i) * 8);

                if (apart != 0) {
                    v = nlerp(scaled(a, rest), scaled(b, t));
                } else {
                    v.x = a.x * rest + b.x * t;
                    v.y = a.y * rest + b.y * t;
                    v.z = a.z * rest + b.z * t;
                    v.w = a.w * rest + b.w * t;
                }
                QUAD(SPR + (at + i) * 0x40) = v;
            }
            at += 2;
            left -= 2;
        } while (left > 0);
    } else {
        at = FRAME_A + joints * 8;
        for (left = scales_a; left != 0; left--) {
            s32 f;
            u32 joint = read_scale(at, &v, &f);

            at += 8;
            QUAD(joint + 16) = v;
            AT_U32(joint + 0x1C) = f;
        }
        for (left = moves_a; left != 0; left--) {
            u32 joint = read_translation(at, &v);
            u32 keep;

            at += 8;
            keep = AT_U32(joint + 0x2C);
            QUAD(joint + 32) = v;
            AT_U32(joint + 0x2C) = keep;
        }

        at = 0;
        left = joints;
        do {
            vu0_v4 q[4];

            for (i = 0; i < 4; i++) {
                q[i] = quat_at(FRAME_A + (at + i) * 8);
            }
            for (i = 0; i < 4; i++) {
                QUAD(SPR + (at + i) * 0x40) = q[i];
            }
            at += 4;
            left -= 4;
        } while (left > 0);
    }

    if ((flags & 0x200) == 0) {
        apply_weighted(AT_U32(obj + 0x50));
    }
    if ((flags & 0x100) == 0) {
        apply_joint(AT_U32(obj + 0x54));
    }

    /* The pose as a frame: a header, the rotations, then the scales that are not one and the
     * translations that are not the rest ones. */
    out = SPR + 16;
    scale_end = SCALES;
    move_end = TRANSLATIONS;
    i = 0;
    do {
        u32 joint = SPR + i * 0x40;
        vu0_v4 r = QUAD(joint);
        vu0_v4 s = QUAD(joint + 16);
        vu0_v4 m = QUAD(joint + 32);
        vu0_v4 b = QUAD(BIND + i * 16);
        u64 scale, move, rest_move;

        AT_U64(out) = pack(clamp(to_int(r.x * 32768.0f), -0x8000, 0x7FFF),
                           clamp(to_int(r.y * 32768.0f), -0x8000, 0x7FFF),
                           clamp(to_int(r.z * 32768.0f), -0x8000, 0x7FFF),
                           clamp(to_int(r.w * 32768.0f), -0x8000, 0x7FFF));
        out += 8;
        scale = pack(clamp((u32)to_int(s.x * 32768.0f) >> 3, 0, 0xFFFF),
                     clamp((u32)to_int(s.y * 32768.0f) >> 3, 0, 0xFFFF),
                     clamp((u32)to_int(s.z * 32768.0f) >> 3, 0, 0xFFFF),
                     clamp((u32)to_int(s.w * 32768.0f) >> 3, 0, 0xFFFF));
        if (scale << 16 != 0x1000100010000000ull) {
            u32 f = AT_U32(joint + 0x1C);

            AT_U64(scale_end) = scale;
            AT_U8(scale_end + 6) = i;
            AT_U8(scale_end + 7) = (f & 0x80) ^ 0x80;
            scale_end += 8;
        }
        move = pack(to_int(m.x), to_int(m.y), to_int(m.z), to_int(m.w));
        rest_move = pack(to_int(b.x), to_int(b.y), to_int(b.z), to_int(b.w));
        if (move << 16 != rest_move << 16) {
            AT_U64(move_end) = move;
            AT_U16(move_end + 6) = i;
            move_end += 8;
        }
        i++;
    } while (i != joints);

    size_s = scale_end - SCALES;
    size_t_ = move_end - TRANSLATIONS;
    size = joints * 8 + size_s;
    total = (size + size_t_ + 8) >> 4;
    AT_U16(SPR + 8) = joints * 8;
    AT_U16(SPR + 12) = size;
    AT_U64(SPR) = 0;
    AT_U16(SPR + 6) = total;
    total++;
    AT_U16(SPR + 10) = size_s >> 3;
    AT_U16(SPR + 14) = size_t_ >> 3;

    if ((size_s >> 3) != 0) {
        at = SCALES;
        do {
            AT_U64(out) = AT_U64(at);
            at += 8;
            out += 8;
        } while (at != scale_end);
    }
    if ((size_t_ >> 3) != 0) {
        at = TRANSLATIONS;
        do {
            u64 e = AT_U64(at);

            at += 8;
            AT_U64(out) = e != 0 ? e : 1;
            out += 8;
        } while (at != move_end);
    }
    AT_U64(out) = 1;

    *(volatile u32 *)0x1000E010 = 0x100;
    copy_quads(SNAPSHOTS + ((flags & 0xFF) << 11), SPR, total & 0xFFFF);
}
