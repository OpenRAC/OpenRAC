/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The levels' moby grid (hand-written MMI assembly, levels 31 and 36), in C: the routine of the boot
 * program's func_003C7D10 (boot_3C7368_mobys.c), with the level's grid and its first moby. A moby is
 * 256 bytes. */
#include "common.h"

typedef struct {
    u32 w[4];
} Quad;

extern u8 *D_L31_001DF79C;  /* the first moby */
extern u8 D_L31_002003E0[]; /* the grid: 64 rows of 64 cells, the lists of its cells after it */
extern s32 func_L01_0043C358(s32 block, s32 size);
extern s32 func_L01_0043C3B8(s32 size);

/* Whether cell (x, y) is outside the box of cells in `box` (x0, y0, x1, y1 as signed bytes). */
static int outside(u32 x, u32 y, u32 box) {
    return (s8)x < (s8)box || (s8)y < (s8)(box >> 8) || (s8)x > (s8)(box >> 16) ||
           (s8)y > (s8)(box >> 24);
}

static void copy_block(u8 *from, u8 *to, s32 count) {
    do {
        Quad a = *(Quad *)((u32)from & ~15);
        Quad b = *(Quad *)((u32)(from + 16) & ~15);

        *(Quad *)((u32)to & ~15) = a;
        count--;
        *(Quad *)((u32)(to + 16) & ~15) = b;
        from += 32;
        to += 32;
    } while (count > 0);
}

/* Moves `moby` in the grid from the box of cells it holds (at 164) to `box`: it leaves the lists
 * of the cells no longer covered and joins those newly covered. A list is made of blocks of
 * 16 entries, grown and shrunk by halves. */
s32 func_L31_00412928(u8 *moby, u32 box) {
    u32 index = (u32)(moby - D_L31_001DF79C) >> 8;
    u8 *grid = D_L31_002003E0;
    u8 *lists = grid + 0x4000;
    s32 word = *(s32 *)(moby + 164);
    u32 y = moby[165];
    u32 x = word & 0xFF;
    u32 old;

    /* Leave the old cells. */
    if (word >= 0) {
        for (;;) {
            u32 x_end;
            u32 y_end;

            if (outside(x, y, box)) {
                u8 *cell = grid + (x << 2) + (y << 8);
                u16 *entry = (u16 *)(lists + (*(u16 *)cell << 5));
                u16 *end = entry + cell[2];
                u32 count;
                u32 blocks;
                u32 found;
                u32 shrink;

                for (;;) {
                    found = *entry;
                    /* The moby is not in the list: the console stops here (break). */
                    if (entry == end) {
                        return y;
                    }
                    entry++;
                    if (found == index) {
                        break;
                    }
                }
                entry[-1] = end[-1];
                end[-1] = 0;
                count = cell[2] - 1;
                blocks = cell[3];
                cell[2] = count;
                shrink = count == 0;
                if (!shrink && blocks != 1) {
                    shrink = (s32)((blocks << 3) - 4 - count) > 0;
                }
                if (shrink) {
                    s32 old_block;
                    u32 size;

                    func_L01_0043C358(*(u16 *)cell, cell[3]);
                    size = cell[3];
                    old_block = *(s16 *)cell;
                    size >>= 1;
                    *(u16 *)cell = 0;
                    cell[3] = size;
                    if (size != 0) {
                        s32 block = func_L01_0043C3B8(size);

                        *(u16 *)cell = block;
                        copy_block(lists + ((u32)old_block << 5), lists + ((u32)block << 5),
                                   *(s8 *)(cell + 3));
                    }
                }
            }
            x_end = moby[166];
            y_end = moby[167];
            if (x++ != x_end) {
                continue;
            }
            x = moby[164];
            if (y++ == y_end) {
                break;
            }
        }
    }

    old = *(u32 *)(moby + 164);
    x = box & 0xFF;
    *(u32 *)(moby + 164) = box;
    y = (box & 0xFF00) >> 8;
    if ((s32)box < 0) {
        return y;
    }

    /* Join the new ones. */
    for (;;) {
        u32 x_end;
        u32 y_end;

        if (outside(x, y, old)) {
            u8 *cell = grid + (x << 2) + (y << 8);
            u32 blocks = cell[3];
            u32 count = cell[2];
            u32 block;

            if (blocks == 0 || (s32)((blocks << 4) - count) <= 0) {
                u32 was = cell[3];
                s32 size = (s32)(was << 1);
                s32 fresh;
                u32 old_block;

                size = size > 1 ? size : 1;
                cell[3] = size;
                fresh = func_L01_0043C3B8(size);
                old_block = *(u16 *)cell;
                *(u16 *)cell = fresh;
                if (was != 0) {
                    func_L01_0043C358(old_block, was);
                    copy_block(lists + (old_block << 5), lists + (*(u16 *)cell << 5),
                               cell[3] >> 1);
                }
                count = cell[2];
            }
            block = *(u16 *)cell;
            cell[2] = count + 1;
            *(u16 *)(lists + (block << 5) + (count << 1)) = index;
        }
        x_end = moby[166];
        y_end = moby[167];
        if (x++ != x_end) {
            continue;
        }
        x = moby[164];
        if (y++ == y_end) {
            break;
        }
    }
    return y;
}
