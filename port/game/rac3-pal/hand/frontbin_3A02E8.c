/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Frontbin's upload packets for a list of textures (hand-written assembly), in C: for each entry,
 * one packet for its palette and one for its pixels, from a five-quadword template. */
#include "common.h"
#include "vu0.h"

#define PACKET_SIZE 0x70

extern u8 D_001D75D0[0x50]; /* the template's five quadwords */
extern s32 D_001D9BFC;      /* the number of entries */
extern u32 D_001DA050;      /* where the next packet goes */
extern u8 D_00225C00[];     /* the entries, 16 bytes each */

typedef struct {
    u32 palette;      /* 0x0: address, 0 for none */
    u16 format;       /* 0x4 */
    u16 paletteBase;  /* 0x6 */
    u32 pixels;       /* 0x8: address, 0 for none */
    u16 shape;        /* 0xC: log2 width in the low byte, log2 height in the high */
    u16 pixelBase;    /* 0xE */
} Upload3A02E8;

/* Lays the template down: its first four quadwords, a zero one, and the fifth. */
static void begin(u8 *packet, vu0_q *quads) {
    *(vu0_q *)(packet + 0x00) = quads[0];
    *(vu0_q *)(packet + 0x10) = quads[1];
    *(vu0_q *)(packet + 0x20) = quads[2];
    *(vu0_q *)(packet + 0x30) = quads[3];
    qzero(packet + 0x40);
    *(vu0_q *)(packet + 0x50) = quads[4];
    *(u32 *)(packet + 0x48) = 0x53;
}

/* The tags around the data of `count` quadwords at `address`. */
static void finish(u8 *packet, u32 address, u32 count) {
    *(u32 *)(packet + 0x50) = count | 0x8000;
    qzero(packet + 0x60);
    *(u32 *)(packet + 0x64) = address;
    *(u32 *)(packet + 0x60) = 0x30000000 + count;
    *(u32 *)(packet + 0x6C) = 0x50000000 + count;
}

void func_003A02E8(void) {
    vu0_q quads[5];
    u8 *packet;
    Upload3A02E8 *entry = (Upload3A02E8 *)D_00225C00;
    s32 left;
    s32 i;

    for (i = 0; i < 5; i++) {
        quads[i] = *(vu0_q *)(D_001D75D0 + 16 * i);
    }

    left = D_001D9BFC;
    packet = (u8 *)D_001DA050;

    for (; left != 0; left--, entry++) {
        u32 address = entry->palette;
        u32 format = entry->format;
        u32 base = entry->paletteBase;
        u32 shape;

        if (address != 0) {
            begin(packet, quads);
            packet[0x27] = format;
            *(u16 *)(packet + 0x24) = base;
            *(u32 *)(packet + 0x30) = 0x10;
            *(u32 *)(packet + 0x34) = 0x10;
            finish(packet, address, 0x40u >> ((format >> 1) & 31));
            packet += PACKET_SIZE;
        }

        address = entry->pixels;
        shape = entry->shape;

        if (address != 0 && shape != 0) {
            u32 widthLog = shape & 0xFF;
            u32 height = 1u << ((shape >> 8) & 31);
            u32 count;

            begin(packet, quads);
            *(u16 *)(packet + 0x24) = entry->pixelBase;

            if (widthLog > 6) {
                packet[0x26] = 1u << ((widthLog - 6) & 31);
            }

            *(u32 *)(packet + 0x34) = height;
            *(u32 *)(packet + 0x30) = 1u << (widthLog & 31);
            count = (height << (widthLog & 31)) >> 4;

            /* With less than a quadword of pixels the packet stays unfinished and the next one
             * is written over it. */
            if (count != 0) {
                finish(packet, address, count);
                packet += PACKET_SIZE;
            }
        }
    }

    D_001DA050 = (u32)packet;
}
