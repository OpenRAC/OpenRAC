/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's joint matrices of frontbin (the front end's program), in C: hand-written EE and VU0 assembly in the
 * decompilation (ASM_FUNC). Written from what the routine's instructions do; discdiff.py checks it
 * against the disc's own instructions.
 *
 * Builds a moby's pose in the scratchpad, one 64-byte entry per joint: decodes it between the two
 * keyframes, mixes in the overlay poses (list at 0x50), applies the joint adjustments (list at 0x54),
 * then turns every entry into the joint's matrix, under its parent's (the address in the rest
 * translation's w). With `which` >= 0 the joints' positions are then packed to the start of the
 * scratchpad, a quadword each, and with `which` > 0 also written to the buffer at that address.
 * Only the first `joints` joints are built. The console's scratchpad DMA copies are plain loops. */
#include "common.h"

/* The scratchpad, as this routine shares it out. */
#define SPR 0x70000000u
#define SPR_FROM (SPR + 0x2000)    /* the keyframe blended from; later an overlay's records */
#define SPR_TO (SPR + 0x2600)      /* the keyframe blended to */
#define SPR_SCALED (SPR + 0x2C00)  /* the entries whose scale is to blend */
#define SPR_MOVED (SPR + 0x2D00)   /* the entries whose translation is to blend */
#define SPR_REST (SPR + 0x3000)    /* each joint's rest translation */
#define SPR_SINK (SPR + 0x1E00)    /* where a walk down a list of entries ends */
#define SPR_WHICH (SPR + 0x3720)   /* the routine's own variables */
#define SPR_ADJACENT (SPR + 0x3724) /* zero for keyframes that follow each other */
#define SPR_DATA (SPR + 0x3728)    /* bytes of a keyframe's quaternions */

typedef struct {
    u32 w[4];
} Quad;

typedef union {
    f32 f[4];
    u32 u[4];
    Quad q;
} Vec;

/* A joint's entry. While the keyframes are decoded it holds both keyframes' scales and
 * translations; the w of scaleFrom is -4 when the first keyframe scales the joint, and that of
 * transTo tells whether the joint is already listed for the translation blend. Afterwards the
 * first three vectors are the quaternion, the scale and the translation. */
typedef struct {
    Vec scaleFrom;
    Vec scaleTo;
    Vec transFrom;
    Vec transTo;
} Slot;

/* A keyframe: this header, a quaternion of four s16 for each joint of the class, then the scale
 * entries and the translation entries. */
typedef struct {
    u8 pad0[6];
    s16 size; /* quadwords after the header */
    u8 pad8[2];
    s16 scales;
    u8 padC[2];
    s16 moves;
} Frame;

typedef struct {
    u16 v[3];
    u8 joint;
    u8 flags; /* the top two bits are kept with the scale */
} Entry;

typedef struct {
    u8 pad0[8];
    u8 joints;
    u8 pad9[0x18 - 9];
    Quad *rest;
} Class;

/* A pose laid over the keyframes' by `weight`: records of 48 bytes (quaternion, scale,
 * translation), the translation's w being the address of the joint's entry. */
typedef struct Overlay {
    u8 pad0[2];
    u16 count;
    u8 pad4[4];
    u32 weight; /* a float */
    u8 padC[4];
    u32 records;
    u8 pad14[8];
    struct Overlay *next;
} Overlay;

/* A change to one joint's entry: with `blends` 0 the quaternion is turned by `quat`, the scale
 * multiplied by `scale` and `move` added; otherwise all three are blended in by `amount`. */
typedef struct Adjust {
    u8 pad0[3];
    u8 blends;
    u32 target;
    struct Adjust *next;
    u32 amount; /* a float */
    Vec quat;
    Vec scale;
    Vec move;
} Adjust;

typedef struct {
    u8 pad0[0x24];
    Class *cls;
    u8 pad28[0x18];
    u8 fromKeyframe;
    u8 toKeyframe;
    u8 fromSequence;
    u8 toSequence;
    u32 time; /* a float: 0 takes the first keyframe as it is */
    u8 pad48[8];
    Overlay *overlays;
    Adjust *adjusts;
    Frame *from;
    Frame *to;
} Moby;

static Vec *vec(u32 at) {
    return (Vec *)(at & ~15u);
}

static f32 as_float(u32 bits) {
    union {
        u32 u;
        f32 f;
    } x;

    x.u = bits;
    return x.f;
}

/* The scratchpad's DMA: whole quadwords. */
static void copy_quads(u32 to, u32 from, u32 count) {
    Quad *d = (Quad *)(to & ~15u);
    Quad *s = (Quad *)(from & ~15u);
    u32 i;

    for (i = 0; i < count; i++) {
        d[i] = s[i];
    }
}

/* A quaternion's four s16 as 1.15 fixed point. */
static Vec quat(u32 frame, u32 joint) {
    s16 *s = (s16 *)(frame + joint * 8);
    Vec q;
    int i;

    for (i = 0; i < 4; i++) {
        q.f[i] = (f32)s[i] * (1.0f / 32768.0f);
    }
    return q;
}

/* A scale entry: unsigned, 4.12 fixed point; w is zero. */
static Vec scale_of(Entry *e) {
    Vec v;
    int i;

    for (i = 0; i < 3; i++) {
        v.f[i] = (f32)(s32)((u32)e->v[i] << 3) * (1.0f / 32768.0f);
    }
    v.u[3] = 0;
    return v;
}

/* A translation entry: signed whole numbers; w is one. */
static Vec move_of(Entry *e) {
    Vec v;
    int i;

    for (i = 0; i < 3; i++) {
        v.f[i] = (f32)(s16)e->v[i];
    }
    v.f[3] = 1.0f;
    return v;
}

/* Blends x, y and z of the two vectors at `pair` of each listed slot into the one at `to`. The
 * next slot's vectors are read before this one's result is written, as the console does. */
static void blend_list(u32 *list, u32 *end, int pair, int to, f32 rest, f32 t) {
    Slot *slot = (Slot *)list[0];
    Vec a, b;

    *end = SPR_SINK;
    if (list == end) {
        return;
    }
    a = ((Vec *)slot)[pair];
    b = ((Vec *)slot)[pair + 1];
    do {
        Slot *done = slot;
        Vec r;
        int i;

        for (i = 0; i < 3; i++) {
            r.f[i] = a.f[i] * rest + b.f[i] * t;
        }
        slot = (Slot *)*++list;
        a = ((Vec *)slot)[pair];
        b = ((Vec *)slot)[pair + 1];
        for (i = 0; i < 3; i++) {
            ((Vec *)done)[to].u[i] = r.u[i];
        }
    } while (list != end);
}

static Slot *entry_of(u32 joint) {
    return (Slot *)(SPR + (joint << 6));
}

/* Whether an entry's address is below the end of the joints being built. */
static int built(u32 entry, u32 joints) {
    return (s32)(SPR + (joints << 6) - entry) > 0;
}

/* Blends the keyframes' scales and translations by `t`. A scale entry with no flag is left out; a
 * run of entries ends at the first joint that is not being built. The scales' w
 * is left as it comes: every built entry is overwritten by its matrix. */
static void blend_extras(Moby *moby, u32 joints, u32 data, f32 rest, f32 t) {
    u32 *scaled = (u32 *)SPR_SCALED;
    u32 *moved = (u32 *)SPR_MOVED;
    s32 toScales = moby->to->scales;
    s32 toMoves = moby->to->moves;
    s32 fromScales = moby->from->scales;
    s32 n;
    Entry *e;

    e = (Entry *)(SPR_FROM + data);
    for (n = fromScales; n > 0 && e->joint < joints; n--, e++) {
        Slot *slot = entry_of(e->joint);

        if ((e->flags >> 6) != 0) {
            *scaled++ = (u32)slot;
            slot->scaleFrom = scale_of(e);
            slot->scaleFrom.u[3] = (u32)-4;
        }
    }
    e = (Entry *)(SPR_FROM + data + fromScales * 8);
    n = moby->from->moves;
    if (n != 0) {
        do {
            Slot *slot;
            Vec v;

            if (e->joint >= joints) {
                break;
            }
            slot = entry_of(e->joint);
            v = move_of(e);
            *moved++ = (u32)slot;
            v.u[3] = slot->transFrom.u[3];
            slot->transFrom = v;
            slot->transTo.u[3] = (u32)-4;
            e++;
        } while (--n > 0);
    }

    /* An entry the first keyframe has not listed is listed now. */
    e = (Entry *)(SPR_TO + data);
    for (n = toScales; n > 0 && e->joint < joints; n--, e++) {
        Slot *slot = entry_of(e->joint);
        u32 listed = slot->scaleFrom.u[3];

        *scaled = (u32)slot;
        if ((e->flags >> 6) != 0) {
            slot->scaleTo = scale_of(e);
            scaled = (u32 *)((u32)scaled + 4 + listed);
        }
    }
    e = (Entry *)(SPR_TO + data + toScales * 8);
    for (n = toMoves; n > 0 && e->joint < joints; n--, e++) {
        Slot *slot = entry_of(e->joint);
        u32 listed = slot->transTo.u[3];

        slot->transTo = move_of(e); /* its w stays one */
        *moved = (u32)slot;
        moved = (u32 *)((u32)moved + 4 + listed);
    }

    blend_list((u32 *)SPR_SCALED, scaled, 0, 1, rest, t);
    blend_list((u32 *)SPR_MOVED, moved, 2, 2, rest, t);
}

/* The first keyframe alone. */
static void take_extras(Moby *moby, u32 joints, u32 data) {
    Entry *e = (Entry *)(SPR_FROM + data);
    s32 scales = moby->from->scales;
    s32 moves = moby->from->moves;
    s32 n;

    for (n = scales; n > 0 && e->joint < joints; n--, e++) {
        if ((e->flags >> 6) != 0) {
            entry_of(e->joint)->scaleTo = scale_of(e);
        }
    }
    e = (Entry *)(SPR_FROM + data + scales * 8);
    if (moves != 0) {
        do {
            Slot *slot;
            Vec v;

            if (e->joint >= joints) {
                break;
            }
            slot = entry_of(e->joint);
            v = move_of(e);
            v.u[3] = slot->transFrom.u[3];
            slot->transFrom = v;
            e++;
        } while (--moves > 0);
    }
}

/* Two quaternions, already weighted, added the short way round and normalised. */
static Vec short_mix(Vec a, Vec b) {
    Vec sum, product, square;
    union {
        f32 f;
        u32 u;
    } dot;
    f32 length, scale;
    int k;

    for (k = 0; k < 4; k++) {
        sum.f[k] = a.f[k] + b.f[k];
        product.f[k] = a.f[k] * b.f[k];
        square.f[k] = sum.f[k] * sum.f[k];
    }
    dot.f = product.f[1] + product.f[0];
    dot.f = dot.f + 1.0f * product.f[2];
    dot.f = dot.f + 1.0f * product.f[3];
    length = square.f[0] + square.f[1];
    length = length + 1.0f * square.f[2];
    length = length + 1.0f * square.f[3];

    if ((s32)dot.u < 0) {
        for (k = 0; k < 4; k++) {
            sum.f[k] = a.f[k] - b.f[k];
            square.f[k] = sum.f[k] * sum.f[k];
        }
        length = square.f[0] + square.f[1];
        length = length + 1.0f * square.f[2];
        length = length + 1.0f * square.f[3];
    }
    scale = 1.0f / __builtin_sqrtf(length);
    for (k = 0; k < 4; k++) {
        sum.f[k] = sum.f[k] * scale;
    }
    return sum;
}

/* The keyframes' quaternions, two joints at a time. Of two keyframes that follow each other they
 * are mixed as they are; of any other two, the short way round and normalised. */
static void blend_quats(u32 joints, int adjacent, f32 rest, f32 t) {
    s32 left = joints;
    u32 joint = 0;

    do {
        int i, k;

        for (i = 0; i < 2; i++, joint++) {
            Vec a = quat(SPR_FROM, joint);
            Vec b = quat(SPR_TO, joint);
            Vec r;

            if (adjacent) {
                for (k = 0; k < 4; k++) {
                    r.f[k] = a.f[k] * rest + b.f[k] * t;
                }
            } else {
                for (k = 0; k < 4; k++) {
                    a.f[k] = a.f[k] * rest;
                    b.f[k] = b.f[k] * t;
                }
                r = short_mix(a, b);
            }
            entry_of(joint)->scaleFrom = r;
        }
        left -= 2;
    } while (left > 0);
}

/* The first keyframe's quaternions, four joints at a time. */
static void take_quats(u32 joints) {
    s32 left = joints;
    u32 joint = 0;

    do {
        int i;

        for (i = 0; i < 4; i++, joint++) {
            entry_of(joint)->scaleFrom = quat(SPR_FROM, joint);
        }
        left -= 4;
    } while (left > 0);
}

/* Mixes an overlay's records into the entries they name. The next record's entry is read after
 * this one's scale and translation are written and before its quaternion is. */
static void lay_over(Overlay *overlay, u32 joints) {
    u32 count = overlay->count;
    u32 record = SPR_FROM;
    u32 end;
    u32 target;
    f32 t, rest;
    Vec q, size, move, targetQ, targetSize, targetMove;

    copy_quads(SPR_FROM, overlay->records, (count * 3) & 0xFFFF);
    end = SPR_FROM + count * 48;
    t = as_float(overlay->weight);
    *(u32 *)(end + 0x2C) = SPR_SINK;
    rest = 1.0f - t;

    target = *(u32 *)(record + 0x2C);
    q = *vec(record);
    size = *vec(record + 16);
    move = *vec(record + 32);
    targetQ = *vec(target);
    targetSize = *vec(target + 16);
    targetMove = *vec(target + 32);
    do {
        u32 group;
        u32 next;
        Vec mixed;
        int k;

        if (!built(target, joints)) {
            break;
        }
        for (k = 0; k < 4; k++) {
            targetQ.f[k] = targetQ.f[k] * rest;
            q.f[k] = q.f[k] * t;
        }
        for (k = 0; k < 3; k++) {
            targetSize.f[k] = targetSize.f[k] * rest;
            size.f[k] = size.f[k] * t;
            targetMove.f[k] = targetMove.f[k] * rest;
            move.f[k] = move.f[k] * t;
        }
        for (k = 0; k < 3; k++) {
            targetSize.f[k] = targetSize.f[k] + size.f[k];
            targetMove.f[k] = targetMove.f[k] + move.f[k];
        }
        mixed = short_mix(targetQ, q);

        group = *(u32 *)(record + 0x1C);
        next = *(u32 *)(record + 0x5C);
        q = *vec(record + 48);
        size = *vec(record + 64);
        move = *vec(record + 80);
        *vec(target + 16) = targetSize;
        *vec(target + 32) = targetMove;
        targetQ = *vec(next);
        targetSize = *vec(next + 16);
        targetMove = *vec(next + 32);
        if (*(u32 *)(target + 0x1C) == 0) {
            *(u32 *)(target + 0x1C) = group;
        }
        record += 48;
        *vec(target) = mixed;
        target = next;
    } while (record != end);
}

static void adjust(Adjust *a) {
    u32 target = a->target;
    Vec q = *vec(target);
    Vec size = *vec(target + 16);
    Vec move = *vec(target + 32);
    Vec turn = a->quat;
    Vec scale = a->scale;
    Vec add = a->move;
    int k;

    if (a->blends == 0) {
        /* The quaternion product of `turn` and the joint's. */
        Vec r;
        f32 w, dot;

        w = turn.f[3] * q.f[3];
        dot = turn.f[0] * q.f[0] + turn.f[1] * q.f[1];
        dot = dot + 1.0f * (turn.f[2] * q.f[2]);
        for (k = 0; k < 3; k++) {
            int i = (k + 1) % 3, j = (k + 2) % 3;
            f32 cross = q.f[i] * turn.f[j] - turn.f[i] * q.f[j];

            r.f[k] = turn.f[k] * q.f[3] + q.f[k] * turn.f[3];
            r.f[k] = r.f[k] + cross;
        }
        r.f[3] = w - dot;
        q = r;
        for (k = 0; k < 3; k++) {
            size.f[k] = size.f[k] * scale.f[k];
            move.f[k] = move.f[k] + add.f[k];
        }
    } else {
        f32 t = as_float(a->amount);
        f32 rest = 1.0f - t;

        for (k = 0; k < 4; k++) {
            q.f[k] = q.f[k] * rest;
            turn.f[k] = turn.f[k] * t;
        }
        for (k = 0; k < 3; k++) {
            size.f[k] = size.f[k] * rest;
            scale.f[k] = scale.f[k] * t;
            move.f[k] = move.f[k] * rest;
            add.f[k] = add.f[k] * t;
        }
        for (k = 0; k < 3; k++) {
            size.f[k] = size.f[k] + scale.f[k];
            move.f[k] = move.f[k] + add.f[k];
        }
        q = short_mix(q, turn);
    }
    *vec(target) = q;
    *vec(target + 16) = size;
    *vec(target + 32) = move;
}

/* The entry's quaternion, scale and translation as a matrix under `parent`'s four rows. */
static void matrix(u32 at, const Vec parent[4]) {
    Vec q = *vec(at);
    Vec size = *vec(at + 16);
    Vec move = *vec(at + 32);
    Vec twice, row[4], out[4];
    f32 wx, wy, wz, xx, xy, xz, yy, yz, zz;
    int i, k;

    for (k = 0; k < 4; k++) {
        twice.f[k] = q.f[k] + q.f[k];
    }
    wx = twice.f[0] * q.f[3];
    wy = twice.f[1] * q.f[3];
    wz = twice.f[2] * q.f[3];
    xx = twice.f[0] * q.f[0];
    xy = twice.f[1] * q.f[0];
    xz = twice.f[2] * q.f[0];
    yy = twice.f[1] * q.f[1];
    yz = twice.f[2] * q.f[1];
    zz = twice.f[2] * q.f[2];
    row[0].f[0] = 1.0f - yy;
    row[0].f[0] = row[0].f[0] - zz;
    row[0].f[1] = xy - wz;
    row[0].f[2] = xz + wy;
    row[1].f[0] = 0.0f + wz;
    row[1].f[0] = row[1].f[0] + xy;
    row[1].f[1] = 1.0f - xx;
    row[1].f[1] = row[1].f[1] - zz;
    row[1].f[2] = yz - wx;
    row[2].f[0] = 0.0f - wy;
    row[2].f[0] = row[2].f[0] + xz;
    row[2].f[1] = 0.0f + wx;
    row[2].f[1] = row[2].f[1] + yz;
    row[2].f[2] = 1.0f - xx;
    row[2].f[2] = row[2].f[2] - yy;
    for (i = 0; i < 3; i++) {
        row[i].f[3] = 0.0f;
        for (k = 0; k < 3; k++) {
            row[i].f[k] = row[i].f[k] * size.f[i];
        }
    }
    for (k = 0; k < 3; k++) {
        row[3].f[k] = 0.0f + move.f[k];
    }
    row[3].f[3] = 1.0f;

    for (i = 0; i < 4; i++) {
        for (k = 0; k < 4; k++) {
            f32 sum = parent[0].f[k] * row[i].f[0] + parent[1].f[k] * row[i].f[1];

            sum = sum + parent[2].f[k] * row[i].f[2];
            if (i == 3) {
                sum = sum + parent[3].f[k] * 1.0f;
            }
            out[i].f[k] = sum;
        }
    }
    for (i = 0; i < 4; i++) {
        *vec(at + i * 16) = out[i];
    }
}

/* Every entry's matrix, parents first. The root's parent, and that of a joint with none, is the
 * identity. */
static void matrices(u32 joints) {
    u32 end = SPR + (joints << 6);
    u32 at = SPR;
    u32 from = 0;
    Vec parent[4];

    *(u32 *)(end + 0x2C) = SPR;
    do {
        u32 next = at + 64;
        u32 above;
        int i, k;

        if (from == 0) {
            for (i = 0; i < 4; i++) {
                for (k = 0; k < 4; k++) {
                    parent[i].f[k] = i == k ? 1.0f : 0.0f;
                }
            }
        } else {
            for (i = 0; i < 4; i++) {
                parent[i] = *vec(from + i * 16);
            }
        }
        above = *(u32 *)(next + 0x2C);
        matrix(at, parent);
        from = above;
        at = next;
    } while (at != end);
}

/* The joints' positions, a quadword each: to the start of the scratchpad (two at a time), and for a
 * `buffer` there too. */
static void pack_positions(u32 joints, s32 which) {
    u32 at = SPR;
    u32 to = SPR;
    u32 buffer = (u32)which;
    s32 left = (s32)joints;

    if (which < 0) {
        return;
    }
    do {
        Quad a = *(Quad *)(at + 0x30);
        Quad b = *(Quad *)(at + 0x70);

        *(Quad *)to = a;
        *(Quad *)(to + 16) = b;
        left -= 2;
        if (which > 0) {
            *(Quad *)(buffer & ~15u) = a;
            if (left >= 0) {
                *(Quad *)((buffer + 16) & ~15u) = b;
            }
            buffer += 32;
        }
        at += 0x80;
        to += 32;
    } while (left > 0);
}

void func_003C97F0(u32 object, s32 count, s32 which) {
    Moby *moby = (Moby *)object;
    Class *cls = moby->cls;
    u32 joints = (u32)count;
    u32 data;
    Overlay *overlay;
    Adjust *a;
    Vec one;
    u32 i;
    s32 left;

    *(s32 *)SPR_WHICH = which;
    copy_quads(SPR_REST, (u32)cls->rest, joints);
    copy_quads(SPR_FROM, (u32)moby->from + 16, (u32)(s32)moby->from->size & 0xFFFF);
    data = (u32)cls->joints << 3;
    *(u32 *)SPR_DATA = data;

    /* Every entry starts with a scale of one and its rest translation. */
    one.f[0] = one.f[1] = one.f[2] = 1.0f;
    one.f[3] = 0.0f;
    left = joints;
    i = 0;
    do {
        entry_of(i)->scaleFrom = one;
        entry_of(i)->scaleTo = one;
        entry_of(i + 1)->scaleFrom = one;
        entry_of(i + 1)->scaleTo = one;
        i += 2;
        left -= 2;
    } while (left > 0);

    left = joints;
    i = 0;
    do {
        Vec rest[4];
        int k, n;

        for (k = 0; k < 4; k++) {
            rest[k] = *vec(SPR_REST + (i + k) * 16);
        }
        for (k = 0; k < 4; k++) {
            entry_of(i + k)->transFrom = rest[k];
        }
        for (k = 0; k < 4; k++) {
            for (n = 0; n < 3; n++) {
                rest[k].f[n] = rest[k].f[n] * 1.0f;
            }
            rest[k].u[3] = 0;
            entry_of(i + k)->transTo = rest[k];
        }
        i += 4;
        left -= 4;
    } while (left > 0);

    if (moby->time != 0) {
        f32 t = as_float(moby->time);
        f32 rest = 1.0f - t;
        u32 apart = (moby->fromSequence - moby->toSequence) |
                    (moby->fromKeyframe + 1 - moby->toKeyframe);

        *(u32 *)SPR_ADJACENT = apart;
        copy_quads(SPR_TO, (u32)moby->to + 16, (u32)(s32)moby->to->size & 0xFFFF);
        blend_extras(moby, joints, data, rest, t);
        blend_quats(joints, apart == 0, rest, t);
    } else {
        take_extras(moby, joints, data);
        take_quats(joints);
    }

    for (overlay = moby->overlays; overlay != 0; overlay = overlay->next) {
        lay_over(overlay, joints);
    }
    for (a = moby->adjusts; a != 0; a = a->next) {
        if (built(a->target, joints)) {
            adjust(a);
        }
    }

    matrices(joints);
    pack_positions(joints, *(s32 *)SPR_WHICH);
}
