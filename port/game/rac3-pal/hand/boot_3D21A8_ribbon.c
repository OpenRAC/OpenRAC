/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's line packet builder of the boot program, in C: hand-written assembly in the
 * decompilation (ASM_FUNC in src/boot_elf/text/3D21A8.c). Written from what the routine's
 * instructions do, with its memory accesses in order; handdiff.py checks it against hostgen's
 * translation of the retail routine. */
#include "common.h"

typedef struct {
    u32 w[4];
} Quad;

extern s32 D_001DA6F0; /* the number of points */
extern u8 *D_001DA050; /* the end of the packet being built */
extern s32 D_001DA6F8;
extern s32 D_001DA6FC;

static Quad load_quad(u32 at) {
    return *(Quad *)(at & ~15);
}

static void store_quad(u8 *at, Quad q) {
    *(Quad *)((u32)at & ~15) = q;
}

/* The 48 bytes in front of a list of quadwords (the words it does not set stay). */
static void list_header(u8 *head, u32 tag, u32 colour, u32 reg, u32 count, u32 end,
                        u32 format) {
    *(u32 *)head = 1;
    *(u64 *)((u32)(head + 8) & ~7) = 1;
    *(u32 *)(head + 4) = tag;
    *(u32 *)(head + 16) = colour;
    *(u32 *)(head + 20) = 0x44000000;
    *(u64 *)((u32)(head + 24) & ~7) = reg;
    *(u32 *)(head + 32) = count;
    *(u32 *)(head + 36) = end;
    *(u64 *)((u32)(head + 40) & ~7) = format;
}

/* A list of one quadword of each point, from `from` in steps of 32 bytes. Returns its end. */
static u8 *point_list(u8 *head, u32 from, u32 colour) {
    u8 *out = head + 48;
    s32 left = D_001DA6F0;
    u32 n = 0;

    do {
        Quad q;

        left--;
        q = load_quad(from);
        n++;
        from += 32;
        store_quad(out, q);
        out += 16;
    } while (left != 0);

    if (n != 0) {
        *(u32 *)head = 1;
        *(u32 *)(head + 4) = 0x24000000;
        *(u64 *)((u32)(head + 8) & ~7) = 1;
        *(u32 *)(head + 16) = colour;
        *(u32 *)(head + 20) = 0x44000000;
        *(u64 *)((u32)(head + 24) & ~7) = 0x55;
        *(u32 *)(head + 32) = n;
        *(u32 *)(head + 36) = 0x24000000;
        *(u64 *)((u32)(head + 40) & ~7) = 0x52;
    }
    return out;
}

/* Builds the packet for the points in the scratchpad (two quadwords each): the segments whose
 * flag byte (at 0x70003000) is `kind`, then a list of one side of the points for each of the two
 * signed settings (both negated when `kind` is 2). */
void func_003D2738(s32 kind, u32 colour) {
    s32 last = D_001DA6F0 - 1;
    u8 *out = D_001DA050;
    u32 point = 0x70000000;
    s8 *flag = (s8 *)0x70003000;
    s8 *end;
    u8 *head;
    s32 value;
    s32 first_side;
    s32 second_side;

    if (last <= 0) {
        return;
    }
    *(u32 *)out = 1;
    *(u32 *)(out + 4) = 0x10000000;
    *(u32 *)(out + 8) = 14;
    *(u32 *)(out + 24) = 0x3F;
    head = out + 32;
    out = head + 48;

    value = *flag;
    end = flag + last;
    do {
        Quad a = load_quad(point);

        if (value == kind) {
            Quad b = load_quad(point + 16);

            store_quad(out, a);
            store_quad(out + 16, b);
            a = load_quad(point + 32);
            b = load_quad(point + 48);
            store_quad(out + 32, a);
            store_quad(out + 48, b);
            out += 64;
        }
        value = flag[1];
        flag++;
        point += 32;
    } while (flag != end);

    list_header(head, 0x24000000, colour, 0x54, (u32)(out - head - 12) >> 6, 0x84000000,
                0x5252D2D2);

    first_side = D_001DA6F8;
    second_side = D_001DA6FC;
    if (kind == 2) {
        first_side = (s32)(0 - (u32)first_side);
        second_side = (s32)(0 - (u32)second_side);
    }
    if (first_side >= 0) {
        out = point_list(out, 0x70000000, colour);
    }
    if (second_side < 0) {
        out = point_list(out, 0x70000010, colour);
    }
    D_001DA050 = out;
}
