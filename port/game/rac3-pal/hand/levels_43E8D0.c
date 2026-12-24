/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The levels' pose decode routine, in C: hand-written EE and VU0 assembly in the decompilation
 * (ASM_FUNC in src/levels/shared/L01_0043E8D0.c, one copy in each level). Written from what the
 * routine's instructions do; discdiff.py checks it against the disc's own instructions.
 *
 * Decodes the pose between a layer's two keyframes for the joints the layer moves, and leaves one
 * 48-byte record per joint (quaternion, scale, translation; the translation's w is the joint's
 * address in a table of 64-byte entries) at the start of the scratchpad and in the layer's buffer.
 * The console's scratchpad DMA copies are plain loops here. */
#include "common.h"

#define REG(address) (*(volatile u32 *)(address))
#define D_STAT 0x1000E010

/* The scratchpad, as this routine shares it out. */
#define SPR 0x70000000u
#define SPR_SINK (SPR + 0x1E00)        /* where a walk down a list of joints ends */
#define SPR_NO_SLOT 0x7F               /* the slot of a joint the layer does not move */
#define SPR_REST (SPR + 0x2000)        /* each joint's rest translation */
#define SPR_SLOT_OF (SPR + 0x2800)     /* each joint's slot, one byte */
#define SPR_FROM (SPR + 0x3000)        /* the keyframe blended from */
#define SPR_TO (SPR + 0x3600)          /* the keyframe blended to */
#define SPR_SCALED (SPR + 0x3C00)      /* the slots whose scale is to blend */
#define SPR_MOVED (SPR + 0x3D00)       /* the slots whose translation is to blend */

typedef struct {
    u32 w[4];
} Quad;

typedef union {
    f32 f[4];
    u32 u[4];
    Quad q;
} Vec;

/* A joint the layer moves, while its two keyframes are decoded. The w of scaleFrom is -4 when
 * the first keyframe scales the joint, that of transTo when it translates it (0 otherwise). */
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

typedef struct {
    u8 pad0[2];
    u16 count; /* joints the layer moves */
    u8 pad4[8];
    u8 *list; /* and which */
    u8 *out;
    Class *cls;
    u8 pad18[8];
    u8 fromKeyframe;
    u8 toKeyframe;
    u8 fromSequence;
    u8 toSequence;
    u32 time; /* a float: 0 takes the first keyframe as it is */
    u8 pad28[0x10];
    Frame *from;
    Frame *to;
} Layer;

/* The scratchpad's DMA: whole quadwords. */
static void copy_quads(u32 to, u32 from, u32 count) {
    Quad *d = (Quad *)(to & ~15u);
    Quad *s = (Quad *)(from & ~15u);
    u32 i;

    for (i = 0; i < count; i++) {
        d[i] = s[i];
    }
}

static Slot *slot_of(u32 joint) {
    return (Slot *)(SPR + ((u32)*(u8 *)(SPR_SLOT_OF + joint) << 6));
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

/* Blends the keyframes by `t`: the first keyframe's scales and translations go into each slot,
 * then the second's, and every slot either keyframe changes is blended. */
static void blend_extras(Layer *layer, u32 joints, f32 rest, f32 t) {
    u32 *scaled = (u32 *)SPR_SCALED;
    u32 *moved = (u32 *)SPR_MOVED;
    s32 toSize = layer->to->size;
    s32 toScales = layer->to->scales;
    s32 toMoves;
    s32 n;
    Entry *e;

    toMoves = layer->to->moves;
    copy_quads(SPR_TO, (u32)layer->to + 16, (u32)toSize & 0xFFFF);

    e = (Entry *)(SPR_FROM + joints * 8);
    n = layer->from->scales;
    if (n != 0) {
        do {
            Slot *slot = slot_of(e->joint);

            *scaled++ = (u32)slot;
            slot->scaleTo.u[3] = (e->flags >> 6) - 1;
            slot->scaleFrom = scale_of(e);
            slot->scaleFrom.u[3] = (u32)-4;
            e++;
        } while (--n > 0);
    }
    n = layer->from->moves;
    if (n != 0) {
        do {
            Slot *slot = slot_of(e->joint);
            Vec v = move_of(e);

            *moved++ = (u32)slot;
            v.u[3] = slot->transFrom.u[3];
            slot->transFrom = v;
            slot->transTo.u[3] = (u32)-4;
            e++;
        } while (--n > 0);
    }

    /* A slot the first keyframe has not listed is listed now. */
    e = (Entry *)(SPR_TO + joints * 8);
    if (toScales != 0) {
        do {
            Slot *slot = slot_of(e->joint);
            u32 listed = slot->scaleFrom.u[3];

            slot->scaleTo = scale_of(e);
            slot->scaleTo.u[3] = (e->flags >> 6) - 1;
            *scaled = (u32)slot;
            scaled = (u32 *)((u32)scaled + 4 + listed);
            e++;
        } while (--toScales != 0);
    }
    if (toMoves != 0) {
        do {
            Slot *slot = slot_of(e->joint);
            u32 listed = slot->transTo.u[3];
            Vec v = move_of(e);

            v.u[3] = listed;
            slot->transTo = v;
            *moved = (u32)slot;
            moved = (u32 *)((u32)moved + 4 + listed);
            e++;
        } while (--toMoves > 0);
    }

    blend_list((u32 *)SPR_SCALED, scaled, 0, 1, rest, t);
    blend_list((u32 *)SPR_MOVED, moved, 2, 2, rest, t);
}

/* The first keyframe alone: its scales and translations go where the records are read from. */
static void take_extras(Layer *layer, u32 joints) {
    Entry *e = (Entry *)(SPR_FROM + joints * 8);
    s32 n = layer->from->scales;
    s32 moves = layer->from->moves;

    if (n != 0) {
        do {
            Slot *slot = slot_of(e->joint);

            slot->scaleTo = scale_of(e);
            slot->scaleTo.u[3] = (e->flags >> 6) - 1;
            e++;
        } while (--n > 0);
    }
    if (moves != 0) {
        do {
            slot_of(e->joint)->transFrom = move_of(e);
            e++;
        } while (--moves > 0);
    }
}

static void put_record(Slot *record, Vec *q, u32 joint) {
    record->transFrom.u[3] = SPR + (joint << 6);
    record->scaleFrom = *q;
}

/* Two keyframes that follow each other: their quaternions are mixed as they are. */
static void mix_quats(u8 *list, u32 count, f32 rest, f32 t) {
    u32 i = 0;

    do {
        u32 joint = list[i];
        Vec a = quat(SPR_FROM, joint);
        Vec b = quat(SPR_TO, joint);
        Vec r;
        int k;

        for (k = 0; k < 4; k++) {
            r.f[k] = a.f[k] * rest + b.f[k] * t;
        }
        put_record((Slot *)(SPR + (i << 6)), &r, joint);
        i++;
    } while (i != count);
}

/* Any other two: mixed the short way round and normalised. */
static void slerp_quats(u8 *list, u32 count, f32 rest, f32 t) {
    u32 i = 0;

    do {
        u32 joint = list[i];
        Vec a = quat(SPR_FROM, joint);
        Vec b = quat(SPR_TO, joint);
        Vec sum, product, square;
        union {
            f32 f;
            u32 u;
        } dot;
        f32 length, scale;
        int k;

        for (k = 0; k < 4; k++) {
            a.f[k] = a.f[k] * rest;
            b.f[k] = b.f[k] * t;
        }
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
        put_record((Slot *)(SPR + (i << 6)), &sum, joint);
        i++;
    } while (i != count);
}

void func_L01_0043E8D0(Layer *layer) {
    Class *cls = layer->cls;
    u32 joints = cls->joints;
    u32 count = layer->count;
    u8 *list = layer->list;
    u8 *out;
    Vec one;
    u32 i;
    s32 left;

    copy_quads(SPR_REST, (u32)cls->rest, joints);

    /* Which slot each joint has, if any. */
    for (i = 0; i < 16; i++) {
        ((u64 *)SPR_SLOT_OF)[i] = 0x7F7F7F7F7F7F7F7FULL;
    }
    i = 0;
    do {
        *(u8 *)(SPR_SLOT_OF + list[i]) = i;
        i++;
    } while (i != count);

    /* Every slot starts with a scale of one. */
    one.f[0] = one.f[1] = one.f[2] = 1.0f;
    one.f[3] = 0.0f;
    left = count;
    i = 0;
    do {
        Slot *slot = (Slot *)(SPR + (i << 6));

        slot[0].scaleFrom = one;
        slot[0].scaleTo = one;
        slot[1].scaleFrom = one;
        slot[1].scaleTo = one;
        i += 2;
        left -= 2;
    } while (left > 0);
    ((Slot *)SPR)[SPR_NO_SLOT].scaleFrom = one;
    ((Slot *)SPR)[SPR_NO_SLOT].scaleTo = one;

    copy_quads(SPR_FROM, (u32)layer->from + 16, (u32)(s32)layer->from->size & 0xFFFF);

    /* And with its rest translation. */
    i = 0;
    do {
        Slot *slot = (Slot *)(SPR + (i << 6));
        Quad rest = *(Quad *)(SPR_REST + ((u32)list[i] << 4));

        slot->transFrom.q = rest;
        slot->transTo.q = rest;
        slot->transTo.u[3] = 0;
        i++;
    } while (i != count);
    {
        Quad zero = {{0, 0, 0, 0}};

        ((Slot *)SPR)[SPR_NO_SLOT].transFrom.q = zero;
        ((Slot *)SPR)[SPR_NO_SLOT].transTo.q = zero;
    }

    if (layer->time != 0) {
        union {
            u32 u;
            f32 f;
        } t;
        f32 rest;

        t.u = layer->time;
        rest = 1.0f - t.f;
        blend_extras(layer, joints, rest, t.f);
        if (layer->fromSequence == layer->toSequence && layer->fromKeyframe + 1 == layer->toKeyframe) {
            mix_quats(list, count, rest, t.f);
        } else {
            slerp_quats(list, count, rest, t.f);
        }
    } else {
        take_extras(layer, joints);
        i = 0;
        do {
            u32 joint = list[i];
            Vec q = quat(SPR_FROM, joint);

            put_record((Slot *)(SPR + (i << 6)), &q, joint);
            i++;
        } while (i != count);
    }

    /* The 64-byte slots close up into 48-byte records. */
    left = count;
    i = 0;
    do {
        Quad *slot = (Quad *)(SPR + i * 64);
        Quad *record = (Quad *)(SPR + i * 48);
        Quad a = slot[0], b = slot[1], c = slot[2];

        left--;
        record[0] = a;
        record[1] = b;
        record[2] = c;
        i++;
    } while (left > 0);

    out = layer->out;
    if (out != 0) {
        REG(D_STAT) = 0x100;
        copy_quads((u32)out, SPR, count * 3);
    }
}
