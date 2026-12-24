/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's animation key unpacking of the levels' shared code, in C: hand-written assembly
 * in the decompilation (ASM_FUNC in src/levels/shared/L01_0043C8F8.c). It turns a packed key into
 * joint positions and rotations. The VU0 registers it leaves are read by no caller. Written from
 * what the instructions do, in the same order. */
#include "common.h"

/* The unpacked key's header, 16 bytes. */
typedef struct {
    f32 rate; /* 1 / the key's length */
    s16 step;
    s16 rotationBytes;
    s16 size;
    s16 extraCount;
    s16 extraBytes;
    s16 lastCount;
} Header;

/* Positions of the joints: each component is kept, moved by a byte or a 10-bit step (in quarters
 * of a unit), or read anew, by the low two bits of the base value. */
typedef struct {
    u16* literals;
    s8* bytes;
    s32* bits;
    s32 shift;
} Streams;

static inline u32 position_component(u32 value, Streams* s) {
    u32 mode = value & 3;

    if (mode == 1) {
        value += (u32)(s32)*s->bytes++ << 2;
    } else if (mode == 2) {
        s32 step = (s32)((u32)*s->bits << (s->shift & 31));

        s->shift -= 10;
        step >>= 22;
        if (s->shift <= 0) {
            s->shift = 22;
            s->bits++;
        }
        value += (u32)step << 2;
    } else if (mode == 3) {
        value = *(s16*)s->literals++;
    }

    return value;
}

/* A component of an extra record: kept, moved by a byte (mode 1) or replaced (mode 2). */
static inline u32 extra_component(u32 value, u32 mode, u8** data) {
    u8* p = *data;

    if (mode == 1) {
        value += (u32)(s32)*(s8*)p << 2;
        *data = p + 1;
    } else if (mode == 2) {
        value = (u32)(s32)((s8*)p)[1] << 8;
        value |= p[0];
        *data = p + 2;
    }

    return value;
}

/* Unpacks `count` records of 8 bytes, each taking a mode byte from the stream. */
static inline void unpack_extras(s16** in, s16** out, u8** data, s32 count) {
    do {
        s16 w = (*in)[3];
        u32 modes = *(*data)++;
        s32 k;

        (*out)[3] = w;
        count--;
        for (k = 0; k < 3; k++) {
            u32 value = (*in)[k];

            value = extra_component(value, modes & 3, data);
            modes >>= 2;
            (*out)[k] = value;
        }
        *in += 4;
        *out += 4;
    } while (count > 0);
}

/* The squared fourth component left by a rotation's x, y and z (15 fraction bits). */
static inline f32 remainder_squared(s16* q) {
    f32 x = (f32)q[0] / 32768.0f;
    f32 y = (f32)q[1] / 32768.0f;
    f32 z = (f32)q[2] / 32768.0f;
    f32 one = 1.0f;
    f32 xx = x * x;
    f32 yy = y * y;
    f32 zz = z * z;
    f32 r = 1.0f - xx;

    r = r - one * yy;
    r = r - one * zz;

    return r > 0.0f ? r : 0.0f;
}

/* Unpacks the key at `key` against the joint table `joints` of `count` joints into `out`. */
void func_L01_0043C8F8(u8* joints, u8* key, u8* out, s32 count) {
    u8* data = (u8*)(((u32)key << 4) >> 4);
    Header* header = (Header*)out;
    Streams streams;
    u16 length = *(u16*)data;
    u8* counts = joints + (u32)count * 6;
    u32 extra = counts[4];
    u32 last = counts[5];
    f32 rate = (f32)length;
    u16 step = *(u16*)(data + 2);
    s16* base;
    s16* record;
    s32 left;
    u32 word;
    u8* stream;
    u32 signs;
    s32 bit;
    f32 square;
    s16* in;
    s16* to;

    rate = 1.0f / rate;
    header->step = step;
    header->size = (u32)count << 3;
    header->rotationBytes = ((u32)count + extra + last + 1) >> 1;
    header->extraCount = extra;
    header->extraBytes = (extra << 3) + ((u32)count << 3);
    header->lastCount = last;
    *(u32*)out = 0;
    if (length != 0) {
        header->rate = rate;
    }

    /* Positions. */
    base = (s16*)(joints + 4);
    record = (s16*)(out + 16);
    left = count;
    word = *(u32*)joints;
    streams.shift = 22;
    streams.bits = (s32*)(data + 4);
    streams.bytes = (s8*)(data + 4 + ((word >> 10) & 0x7FF));
    streams.literals = (u16*)(data + 4 + (word & 0x3FF));
    do {
        u32 x = base[0];
        u32 y = base[1];
        u32 z = base[2];

        x = position_component(x, &streams);
        y = position_component(y, &streams);
        z = position_component(z, &streams);
        base += 3;
        record[0] = x;
        left--;
        record[1] = y;
        record += 4;
        record[-2] = z;
    } while (left > 0);

    /* Rotations: the fourth component from the other three, its sign from a bit stream. */
    stream = data + 4 + (*(u32*)joints >> 21);
    record = (s16*)(out + 16);
    left = count;
    bit = 8;
    signs = *stream++;
    square = remainder_squared(record);
    record += 4;
    do {
        f32 w = __builtin_sqrtf(square);
        s32 fixed;

        square = remainder_squared(record);
        record += 4;
        w = 0.0f + w;
        fixed = (s32)(w * 32768.0f);
        left--;
        if (bit <= 0) {
            signs = *stream++;
            bit = 7;
        } else {
            bit--;
        }
        if (fixed > 0x7FFF) {
            fixed = 0x7FFF;
        }
        if (signs & 1) {
            fixed = 0u - (u32)fixed;
        }
        signs >>= 1;
        record[-5] = fixed;
    } while (left != 0);

    /* The two lists of extra records after the joint table. */
    counts = joints + (u32)count * 6;
    to = (s16*)(out + (u32)count * 8 + 16);
    extra = counts[4];
    last = counts[5];
    in = (s16*)(counts + 6);
    if (extra != 0) {
        unpack_extras(&in, &to, &stream, extra);
    }
    if (last != 0) {
        unpack_extras(&in, &to, &stream, last);
    }
    *(u64*)to = 0;
}
