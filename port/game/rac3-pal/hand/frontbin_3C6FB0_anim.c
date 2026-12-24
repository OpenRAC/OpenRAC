/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's animation step of frontbin (the front end's program), in C: hand-written assembly in the
 * decompilation (ASM_FUNC in src/frontbin/3C6FB0.c). Written from what the routine's instructions do, with its
 * float operations and memory accesses in order; handdiff.py checks it against hostgen's
 * translation of the retail routine. */
#include "common.h"

/* A sequence is: frame count (byte 16), trigger frame (18), rate (24, 0: each frame has its own),
 * the frames' addresses from 28, and after them pairs of a sound and the time it plays at. */

extern s32 D_001D9D00; /* the game's frame counter */
extern s32 func_003A52A0(s32 id, s32 flags, u8 *obj);
extern void func_003C2A70(u8 *obj);

static u32 float_bits(f32 v) {
    union {
        f32 f;
        u32 u;
    } x;

    x.f = v;
    return x.u;
}

static f32 bits_float(u32 v) {
    union {
        u32 u;
        f32 f;
    } x;

    x.u = v;
    return x.f;
}

/* Advances the object's animation time by its speed, moving on to the next or the previous frames
 * (and to the wanted sequence) as the time passes a whole frame, then plays the sounds passed and
 * runs the trigger. */
f32 func_003C6FE0(u8 *obj) {
    u64 speed_rate = *(u64 *)((u32)(obj + 72) & ~7);
    u8 *cls = *(u8 **)(obj + 36);
    u32 current = obj[66];
    u32 wanted = obj[67];
    u32 state = *(u32 *)((u32)(obj + 108) & ~3);
    f32 time = *(f32 *)((u32)(obj + 68) & ~3);
    u32 speed_bits = (u32)speed_rate;
    u32 rate_bits = (u32)(speed_rate >> 32);
    f32 speed = bits_float(speed_bits);
    f32 rate = bits_float(rate_bits);
    f32 old_time = 0.0f;
    u32 old_frame = 0;
    u32 flags = 0;
    u32 frame;
    u32 next;
    u8 *seq;
    u8 *from;
    u32 bits;

    state = (state << 8) >> 8;
    if (rate_bits == 0) {
        goto trigger;
    }
    if (current == wanted) {
        speed = speed * 1.0f;
        time = (0.0f + time) + speed * rate;
    } else {
        time = time + rate * 1.0f;
    }

    frame = obj[64];
    if (speed_bits == 0) {
        goto trigger;
    }
    next = obj[65];
    old_time = *(f32 *)((u32)(obj + 68) & ~3);
    old_frame = frame;
    bits = float_bits(time);
    seq = *(u8 **)(cls + wanted * 4 + 72);

    if ((s32)bits >= 0x3F7F0000 && (s32)bits <= 0x3F808000) {
        /* Close enough to a whole frame: exactly one. */
        time = 1.0f;
    } else if ((s32)bits <= 0x3F800000) {
        if ((s32)bits < 0) {
            goto backwards;
        }
        *(f32 *)((u32)(obj + 68) & ~3) = time;
        if (state != 0xFFFF) {
            goto sounds;
        }
        obj[96] = flags;
        goto done;
    }

    /* Forwards, one frame at a time. */
    do {
        u8 *after;
        u32 count;
        u32 own_rate;

        time = time - 1.0f;
        frame = next;
        next = next + 1;
        from = *(u8 **)(obj + 92);
        if (current != wanted) {
            u32 byte = obj[126];
            u32 trigger_frame;

            current = wanted;
            trigger_frame = seq[18];
            if ((byte & 4) != 0) {
                trigger_frame = 0;
            }
            old_time = 0.0f;
            old_frame = 0;
            state = (trigger_frame << 16) | 0xFFFF;
            obj[110] = trigger_frame;
        }
        time = time / rate;
        flags |= 1;
        count = seq[16];
        own_rate = *(u32 *)(seq + 24);
        after = *(u8 **)(seq + next * 4 + 28);
        if ((s32)(count - next) <= 0) {
            next = 0;
            flags |= 2;
            after = *(u8 **)(seq + 28);
        }
        rate = bits_float(own_rate);
        if (own_rate == 0) {
            rate = *(f32 *)((u32)from & ~3);
        }
        time = time * rate;
        obj[66] = current;
        obj[64] = frame;
        obj[65] = next;
        *(u8 **)(obj + 88) = from;
        *(u8 **)(obj + 92) = after;
        bits = float_bits(time);
        *(f32 *)((u32)(obj + 76) & ~3) = rate;
        *(f32 *)((u32)(obj + 68) & ~3) = time;
    } while ((s32)bits > 0x3F800000);
    obj[96] = flags;
    if (state != 0xFFFF) {
        goto sounds;
    }
    goto done;

backwards:
    do {
        u8 *after;
        u32 own_rate;
        s32 previous;

        time = time / rate;
        next = frame;
        previous = (s32)frame - 1;
        after = *(u8 **)(obj + 88);
        flags |= 1;
        own_rate = *(u32 *)(seq + 24);
        if (previous < 0) {
            previous = seq[16];
            flags |= 2;
            previous = previous - 1;
        }
        frame = previous;
        from = *(u8 **)(seq + frame * 4 + 28);
        rate = bits_float(own_rate);
        if (own_rate == 0) {
            rate = *(f32 *)((u32)from & ~3);
        }
        time = time * rate;
        *(u8 **)(obj + 88) = from;
        obj[64] = frame;
        obj[65] = next;
        time = time + 1.0f;
        *(u8 **)(obj + 92) = after;
        bits = float_bits(time);
        *(f32 *)((u32)(obj + 76) & ~3) = rate;
        *(f32 *)((u32)(obj + 68) & ~3) = time;
    } while ((s32)bits < 0);
    obj[96] = flags;
    if (state == 0xFFFF) {
        goto done;
    }

sounds:
    obj[96] = flags;
    if (current == wanted) {
        s32 count = (s32)state >> 16;
        s32 now;
        s32 before;
        u8 *entry;
        u32 key;

        if (count <= 0) {
            goto trigger;
        }
        now = (s32)((frame << 4) + (u32)(s32)(time * 16.0f));
        before = (s32)((old_frame << 4) + (u32)(s32)(old_time * 16.0f));
        entry = seq + seq[16] * 4;
        if ((s32)((u32)now - (u32)before) <= 0) {
            goto trigger;
        }
        key = *(u16 *)(entry + 30);
        before++;
        /* The first sound between the old time (not included) and the new one. */
        for (;;) {
            u32 past;

            if (count <= 0) {
                goto trigger;
            }
            count--;
            past = (key - (u32)before) | ((u32)now - key);
            entry += 4;
            key = *(u16 *)(entry + 30);
            if ((s32)past >= 0) {
                break;
            }
        }
        func_003A52A0(*(u16 *)(entry + 24), 0, obj);
        goto done;
    }

trigger:
    obj[96] = flags;
    if ((state & 0xFFFF) != 0xFFFF) {
        if (((state >> 8) & 0xFF) == 0xFF && (D_001D9D00 & 3) != (((u32)obj >> 8) & 3)) {
            goto done;
        }
        func_003C2A70(obj);
    }

done:
    return 0.0f;
}
