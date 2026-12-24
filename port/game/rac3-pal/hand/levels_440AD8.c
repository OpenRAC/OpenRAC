/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The levels' moby pose routine, in C: hand-written EE and VU0 assembly in the decompilation
 * (ASM_FUNC in src/levels/shared/L01_00440AD8.c, one copy in each level). Written from what the
 * routine's instructions do; discdiff.py checks it against the disc's own instructions.
 *
 * Builds the pose of all of a moby's joints in the scratchpad, one 64-byte entry per joint
 * (quaternion, scale, translation): decodes it between the two keyframes, mixes in the moby's
 * overlay poses (list at 0x50), then applies its joint adjustments (list at 0x54). The console's
 * scratchpad DMA copies are plain loops here. */
#include "common.h"

/* The scratchpad, as this routine shares it out. */
#define SPR 0x70000000u
#define SPR_REST (SPR + 0x2000)    /* each joint's rest translation; later an overlay's records */
#define SPR_FROM (SPR + 0x3000)    /* the keyframe blended from */
#define SPR_TO (SPR + 0x3600)      /* the keyframe blended to */
#define SPR_SCALED (SPR + 0x3C00)  /* the entries whose scale is to blend */
#define SPR_MOVED (SPR + 0x3D00)   /* the entries whose translation is to blend */
#define SPR_SINK SPR_REST          /* where a walk down a list of entries ends */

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

/* Blends the keyframes' scales and translations by `t`. A scale entry with no flag is left out. */
static void blend_extras(Moby *moby, u32 joints, f32 rest, f32 t) {
    u32 *scaled = (u32 *)SPR_SCALED;
    u32 *moved = (u32 *)SPR_MOVED;
    s32 toSize = moby->to->size;
    s32 toScales = moby->to->scales;
    s32 toMoves = moby->to->moves;
    s32 n;
    Entry *e;

    copy_quads(SPR_TO, (u32)moby->to + 16, (u32)toSize & 0xFFFF);

    e = (Entry *)(SPR_FROM + joints * 8);
    for (n = moby->from->scales; n > 0; n--, e++) {
        Slot *slot = entry_of(e->joint);

        if ((e->flags >> 6) != 0) {
            *scaled++ = (u32)slot;
            slot->scaleFrom = scale_of(e);
            slot->scaleFrom.u[3] = (u32)-4;
        }
    }
    n = moby->from->moves;
    if (n != 0) {
        do {
            Slot *slot = entry_of(e->joint);
            Vec v = move_of(e);

            *moved++ = (u32)slot;
            v.u[3] = slot->transFrom.u[3];
            slot->transFrom = v;
            slot->transTo.u[3] = (u32)-4;
            e++;
        } while (--n > 0);
    }

    /* An entry the first keyframe has not listed is listed now. */
    e = (Entry *)(SPR_TO + joints * 8);
    for (n = toScales; n > 0; n--, e++) {
        Slot *slot = entry_of(e->joint);
        u32 listed = slot->scaleFrom.u[3];

        *scaled = (u32)slot;
        if ((e->flags >> 6) != 0) {
            slot->scaleTo = scale_of(e);
            scaled = (u32 *)((u32)scaled + 4 + listed);
        }
    }
    if (toMoves != 0) {
        do {
            Slot *slot = entry_of(e->joint);
            u32 listed = slot->transTo.u[3];
            Vec v = move_of(e);

            slot->transTo = v; /* its w stays one */
            *moved = (u32)slot;
            moved = (u32 *)((u32)moved + 4 + listed);
            e++;
        } while (--toMoves > 0);
    }

    blend_list((u32 *)SPR_SCALED, scaled, 0, 1, rest, t);
    blend_list((u32 *)SPR_MOVED, moved, 2, 2, rest, t);
}

/* The first keyframe alone. */
static void take_extras(Moby *moby, u32 joints) {
    Entry *e = (Entry *)(SPR_FROM + joints * 8);
    s32 n = moby->from->scales;
    s32 moves = moby->from->moves;

    for (; n > 0; n--, e++) {
        if ((e->flags >> 6) != 0) {
            entry_of(e->joint)->scaleTo = scale_of(e);
        }
    }
    if (moves != 0) {
        do {
            Slot *slot = entry_of(e->joint);
            Vec v = move_of(e);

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
static void lay_over(Overlay *overlay) {
    u32 count = overlay->count;
    u32 record = SPR_REST;
    u32 end;
    u32 target;
    f32 t, rest;
    Vec q, size, move, targetQ, targetSize, targetMove;

    copy_quads(SPR_REST, overlay->records, (count * 3) & 0xFFFF);
    end = SPR_REST + count * 48;
    t = as_float(overlay->weight);
    *(u32 *)(end + 0x2C) = SPR_REST;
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

void func_L01_00440AD8(Moby *moby) {
    Class *cls = moby->cls;
    u32 joints = cls->joints;
    Overlay *overlay;
    Adjust *a;
    Vec one;
    u32 i;
    s32 left;

    copy_quads(SPR_REST, (u32)cls->rest, joints);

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

    copy_quads(SPR_FROM, (u32)moby->from + 16, (u32)(s32)moby->from->size & 0xFFFF);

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
        int adjacent =
            moby->fromSequence == moby->toSequence && moby->fromKeyframe + 1 == moby->toKeyframe;

        blend_extras(moby, joints, rest, t);
        blend_quats(joints, adjacent, rest, t);
    } else {
        take_extras(moby, joints);
        take_quats(joints);
    }

    for (overlay = moby->overlays; overlay != 0; overlay = overlay->next) {
        lay_over(overlay);
    }
    for (a = moby->adjusts; a != 0; a = a->next) {
        adjust(a);
    }
}
