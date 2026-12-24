/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's moby draw list and moby grid of frontbin (the front end's program), in C:
 * hand-written assembly in the decompilation (ASM_FUNC in src/frontbin/3C6FB0.c). Written from
 * what the routines' instructions do, with their memory accesses in order; handdiff.py checks
 * each against hostgen's translation of the retail routine. A moby is 256 bytes. */
#include "common.h"

typedef struct {
    u32 w[4];
} Quad;

extern u8 *D_001DA49C;   /* the first moby */
extern s32 D_001DA4D8;   /* the number of groups */
extern f32 D_001D9B00[]; /* the camera: its position is the first quadword */
extern u16 *D_002FB3E0[]; /* each group's mobys, the last one marked with bit 15 */
extern u8 *D_002FB820[];  /* the mobys to update, ended by 0 */
extern u8 D_002DF320[];   /* the grid: 64 rows of 64 cells, the lists of its cells after it */
extern s32 func_003C7880(s32 block, s32 size);
extern s32 func_003C78E0(s32 size);

#define SPR 0x70000000
#define BUCKETS ((u8 **)0x70000000) /* a head and a tail for each of 240 classes */
#define ACTIVE ((u16 *)0x70000800)  /* the numbers of the mobys to update */
#define GROUPS ((u8 *)0x70000D00)   /* a mark for each group with a moby in range */

#define LINK(moby) (*(u8 **)((u32)((moby) + 40) & ~3))

/* Appends `moby` to its class's bucket. */
static void append(u8 *moby, u32 class_number) {
    u8 **bucket = (u8 **)(SPR + class_number * 8);
    u8 *tail = bucket[1];

    bucket[1] = moby;
    if (tail != 0) {
        LINK(tail) = moby;
    } else {
        bucket[0] = moby;
    }
}

/* Sorts the mobys to draw by class into one list: returns its first and stores its last in
 * `last_out`. Also lists the mobys to update in D_002FB820. */
u8 *func_003C7550(u8 **last_out) {
    f32 *camera = D_001D9B00;
    Quad zero = {{0, 0, 0, 0}};
    f32 cx;
    f32 cy;
    f32 cz;
    u16 *active = ACTIVE;
    u8 *moby;
    u8 *group;
    u8 *group_end;
    u16 **lists;
    u8 *first;
    u8 *last;
    u8 *first_moby;
    u16 *number_at;
    u8 **to_update;
    u32 at;
    s32 number = -1;
    Quad copy[4];
    int i;

    for (i = 0; i < 4; i++) {
        copy[i] = *(Quad *)((u32)(camera + i * 4) & ~15);
    }
    cx = ((f32 *)copy)[0];
    cy = ((f32 *)copy)[1];
    cz = ((f32 *)copy)[2];

    /* The buckets, the list of numbers and the marks cleared, by quadwords. */
    for (at = 0; at < 0x780; at += 16) {
        *(Quad *)(SPR + at) = zero;
    }
    for (at = 0x800; at < 0xC00; at += 16) {
        *(Quad *)(SPR + at) = zero;
    }
    for (at = 0xD00; at < 0xE00; at += 16) {
        *(Quad *)(SPR + at) = zero;
    }

    moby = D_001DA49C - 0x100;
    for (;;) {
        u8 *link = LINK(moby + 0x100);
        s32 state;
        f32 *position;
        u32 range;
        u32 flags;
        u32 held;
        f32 r;
        f32 dx;
        f32 dy;
        f32 dz;
        s32 in_group;
        u32 class_number;
        u32 updates;

        moby += 0x100;
        state = *(s8 *)(moby + 32);
        number++;
        if (link != 0) {
            LINK(moby) = 0;
        }
        if (state < 0) {
            if (state != -1) {
                continue;
            }
            break;
        }

        position = (f32 *)((u32)(moby + 16) & ~15);
        range = moby[48];
        flags = *(u16 *)(moby + 52);
        dx = position[0] - cx;
        dy = position[1] - cy;
        dz = position[2] - cz;
        held = moby[49];
        r = (f32)(s32)range;

        /* Updated when flagged so, never sorted. */
        if (flags & 2) {
            u32 keep = moby[126] & 2;

            *active = number;
            if (keep != 0) {
                active++;
            }
            continue;
        }
        dx = dx * dx;
        dy = dy * dy;
        dz = dz * dz;

        /* Out of its draw range. */
        if (held == 0 && range != 255) {
            f32 left = r * r;
            union {
                f32 f;
                u32 u;
            } bits;

            left = left - 1.0f * dx;
            left = left - 1.0f * dy;
            bits.f = left - 1.0f * dz;
            if ((s32)bits.u < 0) {
                continue;
            }
        }

        in_group = *(s8 *)(moby + 33);
        updates = (flags & 0x1000) == 0;
        class_number = moby[34];
        *(GROUPS + in_group) = 1;
        if (in_group >= 0) {
            continue;
        }
        *active = number;
        updates = updates == 0;
        active += updates;
        append(moby, class_number);
    }

    /* The mobys of each marked group. */
    lists = D_002FB3E0;
    group = GROUPS;
    group_end = group + D_001DA4D8;
    first_moby = D_001DA49C;
    for (;;) {
        u32 marked = *group;
        u16 *list;
        s32 entry;

        if (group == group_end) {
            break;
        }
        group++;
        lists++;
        if (marked == 0) {
            continue;
        }
        list = lists[-1];
        entry = 0;
        for (;;) {
            u32 index;
            u8 *other;
            s32 state;
            u32 flags;
            u32 class_number;

            if (entry < 0) {
                break;
            }
            entry = *(s16 *)list;
            list++;
            index = entry & 0x7FFF;
            other = first_moby + (index << 8);
            *active = index;
            state = *(s8 *)(other + 32);
            flags = *(u16 *)(other + 52);
            class_number = other[34];
            if (state < 0 || (flags & 2) != 0) {
                continue;
            }
            active += (flags & 0x1000) != 0;
            append(other, class_number);
        }
    }

    /* The addresses of the mobys to update. */
    number_at = ACTIVE;
    to_update = D_002FB820;
    {
        u32 index = *number_at;

        if (number_at != active) {
            do {
                u8 *other = first_moby + (index << 8);

                number_at++;
                index = *number_at;
                *to_update++ = other;
            } while (number_at != active);
        }
    }
    *to_update = 0;

    /* The buckets joined into one list. */
    first = 0;
    last = 0;
    for (at = SPR;; ) {
        u8 *head = *(u8 **)at;
        u8 *tail;

        if (at == SPR + 0x780) {
            break;
        }
        at += 8;
        if (head == 0) {
            continue;
        }
        tail = *(u8 **)(at - 4);
        if (first == 0) {
            first = head;
        } else {
            LINK(last) = head;
        }
        last = tail;
        LINK(tail) = 0;
    }
    *last_out = last;
    return first;
}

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
s32 func_003C7958(u8 *moby, u32 box) {
    u32 index = (u32)(moby - D_001DA49C) >> 8;
    u8 *grid = D_002DF320;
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

                    func_003C7880(*(u16 *)cell, cell[3]);
                    size = cell[3];
                    old_block = *(s16 *)cell;
                    size >>= 1;
                    *(u16 *)cell = 0;
                    cell[3] = size;
                    if (size != 0) {
                        s32 block = func_003C78E0(size);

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
                fresh = func_003C78E0(size);
                old_block = *(u16 *)cell;
                *(u16 *)cell = fresh;
                if (was != 0) {
                    func_003C7880(old_block, was);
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
