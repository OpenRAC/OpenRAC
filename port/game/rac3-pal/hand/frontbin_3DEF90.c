/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's texture upload packets of the front end, in C: hand-written assembly in the
 * decompilation (ASM_FUNC in src/frontbin/3DEF90.c). It marks which textures the visible groups use
 * and writes the DMA packets that send them to video memory. Written from what the routine's
 * instructions do. */
#include "common.h"
#include "vu0.h"

#define GROUP_DISTANCE ((s32*)0x70003100)
#define TEXTURE_USE ((u8*)0x70003600) /* one byte per texture: bit 0 and bit 1, a level each */
#define GROUP_RADIUS ((s32*)0x003062C0)
#define VISIBLE_GROUPS ((s32*)0x003063C0)
#define GROUP_TEXTURES ((u8*)0x003068C0) /* 16 texture numbers per group, ended by 0xFF */
#define TEXTURES ((u32*)0x00305AC0)      /* top 4 bits: log2 of the size; the rest: address */
#define UPLOADED ((u16*)0x00305EC0)      /* two halfwords per texture: where each level went */
#define SKIPPED 0x7FFFFFFF
#define PAGE_LIMIT 0x3FFB

extern vu0_q D_001D75D0[5]; /* the packet's fixed quadwords */
extern u8* D_001DA050;      /* where the next packet goes */
extern u32 D_001DA744;      /* the number of groups */
extern u32 D_001DA75C;      /* the number of textures */

/* Writes one 0x70-byte upload packet of a texture of size 2^level and returns the number of
 * quadwords it sends. `address` is the texture's data, `page` where it goes. */
static inline u32 write_packet(u8* out, vu0_q* t, u32 page, s32 level, u32 address, u32 extra) {
    s32 wide = (u32)level - 6;
    u32 size;
    u32 area;
    u32 count;

    *(vu0_q*)(out + 0x00) = t[0];
    *(vu0_q*)(out + 0x10) = t[1];
    *(vu0_q*)(out + 0x20) = t[2];
    *(vu0_q*)(out + 0x30) = t[3];
    qzero(out + 0x40);
    *(vu0_q*)(out + 0x50) = t[4];
    *(u32*)(out + 0x48) = 0x53;
    *(u16*)(out + 0x24) = page;
    if (wide > 0) {
        out[0x26] = 1 << (wide & 31);
    }
    size = 1u << (level & 31);
    *(u32*)(out + 0x30) = size;
    *(u32*)(out + 0x34) = size;
    area = size << (level & 31);
    count = area >> 4;
    address += area * extra;
    *(u32*)(out + 0x50) = 0x8000 + count;
    qzero(out + 0x60);
    *(u32*)(out + 0x64) = address;
    *(u32*)(out + 0x60) = 0x30000000 + count;
    *(u32*)(out + 0x6C) = 0x50000000 + count;

    return count;
}

/* Marks the textures of the groups in reach, then uploads the marked ones from the video memory
 * address `start` on, until the pages run out. Returns the address after the last one. */
u32 func_003E0868(u32 start) {
    u32 group;
    u32 groups = D_001DA744;
    u32 page = start >> 8;
    u8* packet = D_001DA050;
    u8* textures = GROUP_TEXTURES;
    s32* visible = VISIBLE_GROUPS;
    vu0_q t[5];
    u8* use;
    u8* useEnd;
    u32* texture = TEXTURES;
    u16* uploaded = UPLOADED;
    s32 i;

    for (i = 0; i < 0x100; i += 0x20) {
        qzero(TEXTURE_USE + i);
        qzero(TEXTURE_USE + i + 0x10);
    }

    for (group = 0; group != groups; group++) {
        s32 distance = GROUP_DISTANCE[group];
        s32 radius = GROUP_RADIUS[group];
        u8* list;
        u32 bits;

        textures += 16;
        if (distance == SKIPPED) {
            continue;
        }
        *visible = group;
        if ((s32)(((u32)radius << 1) - (u32)distance) <= 0) {
            continue;
        }
        bits = (s32)((u32)radius - (u32)distance) <= 0 ? 1 : 3;
        visible++;
        for (list = textures - 16; *list != 0xFF; list++) {
            TEXTURE_USE[*list] |= bits;
        }
    }
    *visible = -1;

    t[0] = D_001D75D0[0];
    t[1] = D_001D75D0[1];
    t[2] = D_001D75D0[2];
    t[3] = D_001D75D0[3];
    t[4] = D_001D75D0[4];
    use = TEXTURE_USE;
    useEnd = use + D_001DA75C;

    while (use != useEnd) {
        u32 flags = *use++;
        u32 info = *texture++;
        s32 level = info >> 28;
        u32 address = info & 0x0FFFFFFF;
        u32 count;

        uploaded[0] = 0;
        uploaded[1] = 0;
        uploaded += 2;
        if (flags == 0) {
            continue;
        }
        if (flags & 2) {
            count = write_packet(packet, t, page, level, address, 0);
            uploaded[-2] = page;
            page += count >> 4;
            if ((s32)(page - PAGE_LIMIT) > 0) {
                break;
            }
            packet += 0x70;
        }
        /* The smaller level: its data follows the larger one's. */
        count = write_packet(packet, t, page, level - 1, address, 4);
        uploaded[-1] = page;
        page += count >> 4;
        if ((s32)(page - PAGE_LIMIT) > 0) {
            break;
        }
        packet += 0x70;
    }
    D_001DA050 = packet;

    return page << 8;
}
