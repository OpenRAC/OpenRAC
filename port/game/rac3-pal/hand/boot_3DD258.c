/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's texture memory cache of boot_elf, in C: hand-written assembly in the
 * decompilation (ASM_FUNC in src/boot_elf/text/3D9730.c). Blocks of texture memory form a doubly
 * linked list kept in RAM. Each frame it drops the blocks no longer wanted, closes the holes this leaves
 * in the list and places the wanted textures in the gaps, the largest that fits first. */
#include "common.h"

/* An entry of the table D_001DA704 points to. */
typedef struct {
    u8 pad00[0x14];
    u16 where; /* start of its block, 0xFFFF when it has none */
    u16 size;
    u8 pad18[7];
    u8 state;
} Texture;

/* One block: `link` holds the texture (bits 0-11), the next block (12-21) and the previous one
 * (22-31), 0x3FF for none. The next block lies below this one in texture memory. */
typedef struct {
    u16 start;
    u16 size;
    u32 link;
} Block;

typedef struct {
    u64 lo, hi;
} Quad;

extern u32 D_001DA704;    /* the texture table */
extern u32 D_001DA718;    /* bytes of the list of textures to keep */
extern u32 D_001DA71C;    /* bytes of the list of textures to place */
extern u32 D_001DA728;    /* lowest block's offset in the block area, -1 for none */
extern u32 D_001DA72C;    /* highest block's offset */
extern u32 D_001DA730;    /* bytes of blocks */
extern u32 D_001DA734;    /* the blocks' home in RAM */
extern u32 D_001DA738;    /* size of texture memory */
extern u32 D_00301CC0[];  /* textures to keep, one per word */
extern u16 D_00302CC0[];  /* textures to place; bit 15 also marks a block to drop */

#define SPR 0x70000000u
#define SPR_LIST ((u16*)0x70000000)
#define SPR_KEEP ((u32*)0x70000000)
#define SPR_SIZES ((u16*)0x70000800) /* per entry of the list: its texture's size */
#define SPR_FLAGS ((u8*)0x70001000)  /* per texture: 1 keep, -1 drop */
#define SPR_BLOCKS 0x70002000u
#define BLOCKS_END 0x3FF8

/* Brings `count` quadwords from RAM into the scratchpad. */
static void to_spr(u32 spr, u32 from, u32 count) {
    u32 i;

    for (i = 0; i != count; i++) {
        ((Quad*)(spr & ~15u))[i] = ((Quad*)(from & ~15u))[i];
    }
}

static Texture* texture(u32 table, u32 id) {
    return (Texture*)(table + (id << 5));
}

static Block* block(u32 index) {
    return (Block*)(SPR_BLOCKS + (index << 3));
}

static u32 index_of(u32 at) {
    return (at >> 3) & 0x3FF;
}

static void set_prev(Block* b, u32 index) {
    b->link = (b->link & 0x003FFFFF) | (index << 22);
}

static void set_next(Block* b, u32 index) {
    b->link = (b->link & 0xFFC00FFF) | (index << 12);
}

/* The smallest size still to place, reading the sizes two at a time. */
static u32 smallest_size(s32 bytes) {
    u16* size = SPR_SIZES;
    s32 least = 0x40000000;
    s32 left = bytes;

    if (bytes != 0) {
        do {
            if (size[0] < least) {
                least = size[0];
            }
            if (size[1] < least) {
                least = size[1];
            }
            size += 2;
            left -= 4;
        } while (left > 0);
    }
    return least;
}

/* The place in the list of the largest size up to `room` (the last of equals). */
static u32 best_fit(s32 bytes, s32 room, u32* found) {
    u32 count = (((u32)bytes + 6) & 0xFFF8) >> 1;
    s32 best = 0;
    u32 pos = 0;
    u32 i = 0;

    do {
        u32 end = i + 4;

        for (; i != end; i++) {
            s32 size = SPR_SIZES[i];

            if (size <= room && size >= best) {
                best = size;
                pos = i;
            }
        }
    } while (i != count);
    *found = best & 0xFFFF;
    return pos;
}

/* Drops the block at `at`, moving the last block of the area into its place. Returns the next
 * block to look at (`up` is the dropped block's previous one), or 0 when none is left. */
static u32 remove_block(u32 at, u32 link, u32 up, u32* low, u32* high, u32* top) {
    u32 last = *top - 8;
    u32 next_at = SPR_BLOCKS + ((link >> 22) << 3);
    Block moved;

    if (at == last) {
        *top -= 8;
        *(u64*)at = 0;
        return up == BLOCKS_END ? 0 : SPR + up;
    }
    moved = *(Block*)last;
    *(Block*)at = moved;
    if (last == next_at) {
        next_at = at;
    }
    if (last == *low) {
        *low = at;
    } else {
        set_prev(block((moved.link >> 12) & 0x3FF), index_of(at));
    }
    if (*top - 8 == *high) {
        *high = at;
    } else {
        set_next(block(moved.link >> 22), index_of(at));
    }
    *top -= 8;
    *(u64*)*top = 0;
    return next_at == SPR + BLOCKS_END ? 0 : next_at;
}

/* Walks the blocks upwards from the lowest, dropping those whose texture is not kept. */
static void drop_blocks(u32 table, u32* low, u32* high, u32* top) {
    u32 at = *low;

    for (;;) {
        Block current = *(Block*)at;
        u32 id = current.link & 0xFFF;
        Texture* t = texture(table, id);
        s32 flag = (s8)SPR_FLAGS[id];
        u32 up = ((current.link >> 22) << 3) + 0x2000;

        if (flag > 0) {
            if (at == *high) {
                return;
            }
            at = SPR + up;
            continue;
        }
        if (flag == 0) {
            t->state = 0xFF;
        }
        t->where = 0xFFFF;
        if (*low == *high) {
            *(u64*)at = 0;
            *low = -1;
            *high = -1;
            *top = SPR_BLOCKS;
            return;
        }
        if (at == *low) {
            *low = SPR_BLOCKS + ((current.link >> 22) << 3);
        } else {
            set_prev(block((current.link >> 12) & 0x3FF), current.link >> 22);
        }
        if (at == *high) {
            *high = SPR_BLOCKS + (((current.link >> 12) & 0x3FF) << 3);
        } else {
            set_next(block(current.link >> 22), (current.link >> 12) & 0x3FF);
        }
        at = remove_block(at, current.link, up, low, high, top);
        if (at == 0) {
            return;
        }
    }
}

/* Places textures in the gaps between blocks, from the lowest block to the highest. Returns 1 when
 * the space above the highest is next, with *end its start; 0 when nothing is left to place. */
static s32 fill_gaps(u32 table, s32* bytes, u32* low, u32 high, u32* top, u32* end) {
    u32 at = *low;
    u32 floor = 0;
    u32 least = smallest_size(*bytes);

    for (;;) {
        s32 room = *(u16*)at - floor;
        u32 link;

        while ((s32)(room - least) >= 0) {
            u32 size, pos, last, id, moved_size, moved_id, next;
            Block* made = (Block*)*top;
            Block* under = (Block*)at;

            pos = best_fit(*bytes, room, &size);
            id = SPR_LIST[pos];
            *bytes -= 2;
            last = *bytes >> 1;
            moved_size = SPR_SIZES[last];
            moved_id = SPR_LIST[last];
            SPR_LIST[pos] = moved_id;
            id &= 0x7FFF;
            SPR_SIZES[pos] = moved_size;
            SPR_SIZES[last] = 0xFFFF;
            if (size == least) {
                least = smallest_size(*bytes);
            }

            made->start = floor;
            room -= size;
            made->size = size;
            texture(table, id)->where = floor;
            floor += size;
            link = under->link;
            next = link & 0x003FF000;
            made->link = id | next | (index_of(at) << 22);
            link ^= next;
            if (at != *low) {
                set_prev((Block*)(SPR_BLOCKS + (next >> 9)), index_of(*top));
            } else {
                *low = *top;
            }
            under->link = link | (index_of(*top) << 12);
            *top += 8;
            if (*bytes == 0) {
                return 0;
            }
        }
        link = ((Block*)at)->link;
        if (at == high) {
            break;
        }
        floor = ((Block*)at)->start + ((Block*)at)->size;
        at = SPR_BLOCKS + ((link >> 22) << 3);
    }
    *end = ((Block*)high)->start + ((Block*)high)->size;
    return 1;
}

/* Places the rest, taken from the list's end, above the highest block. */
static void stack_blocks(u32 table, s32 bytes, u32 floor, u32* high, u32* top) {
    s32 room = D_001DA738 - floor;

    do {
        u32 size, id;
        Block* made = (Block*)*top;
        Block* under;

        bytes -= 2;
        size = SPR_SIZES[bytes >> 1];
        id = SPR_LIST[bytes >> 1];
        made->start = floor;
        made->size = size;
        if ((s32)(room - size) < 0) {
            texture(table, id & 0x7FFF)->state = 0xFF;
            continue;
        }
        id &= 0x7FFF;
        room -= size;
        texture(table, id)->where = floor;
        floor += size;
        under = (Block*)*high;
        under->link = (under->link & 0x003FFFFF) | (index_of(*top) << 22);
        id |= index_of(*high) << 12;
        *high = *top;
        made->link = id | 0xFFC00000;
        *top += 8;
    } while (bytes > 0);
}

/* The first block of an empty cache, the list's last texture. Returns the list's bytes left. */
static s32 first_block(u32 table, s32 bytes, u32* floor, u32* low, u32* high, u32* top) {
    Block* made = (Block*)*top;
    u32 id, size;

    bytes -= 2;
    id = *(u16*)(SPR + bytes) & 0x7FFF;
    size = *(u16*)(SPR + bytes + 0x800);
    *low = *top;
    *high = *top;
    made->start = 0;
    made->size = size;
    texture(table, id)->where = 0;
    *floor = size;
    made->link = id | 0xFFFFF000;
    *top += 8;
    return bytes;
}

/* Updates the texture cache from the two lists and writes the block list back to RAM. */
void func_003DD258(void) {
    u32 table = D_001DA704;
    u32 low = D_001DA728;
    u32 high = D_001DA72C;
    u32 top = D_001DA730;
    u32 count = (D_001DA718 + 12) >> 4;
    s32 bytes;
    u32 i;

    if (count != 0) {
        to_spr(SPR, (u32)D_00301CC0, count);
    }
    if (top != 0) {
        to_spr(SPR_BLOCKS, D_001DA734, (top + 8) >> 4);
        for (i = 0; i != 0x100; i++) {
            Quad zero = {0, 0};

            ((Quad*)SPR_FLAGS)[i] = zero;
        }
        for (i = 0; i != D_001DA718; i += 4) {
            SPR_FLAGS[SPR_KEEP[i >> 2] & 0xFFF] = 1;
        }
    }
    count = (D_001DA71C + 14) >> 4;
    if (count != 0) {
        to_spr(SPR, (u32)D_00302CC0, count);
    }

    if (top != 0) {
        for (i = 0; i != D_001DA71C; i += 2) {
            u32 entry = SPR_LIST[i >> 1];

            if (entry & 0x8000) {
                SPR_FLAGS[entry & 0x7FFF] = 0xFF;
            }
        }
        low += SPR_BLOCKS;
        high += SPR_BLOCKS;
        top += SPR_BLOCKS;
        drop_blocks(table, &low, &high, &top);
    } else {
        low = -1;
        high = -1;
        top = SPR_BLOCKS;
    }

    bytes = D_001DA71C;
    if (bytes != 0) {
        u32 floor = 0;
        s32 above = 1;

        *(u64*)((((SPR + bytes) >> 3) << 3) + 0x800) = ~(u64)0;
        i = 0;
        do {
            SPR_SIZES[i >> 1] = texture(table, SPR_LIST[i >> 1] & 0x7FFF)->size;
            i += 2;
        } while (i != (u32)bytes);

        if ((s32)low >= 0) {
            above = fill_gaps(table, &bytes, &low, high, &top, &floor);
        } else {
            bytes = first_block(table, bytes, &floor, &low, &high, &top);
            above = bytes != 0;
        }
        if (above) {
            stack_blocks(table, bytes, floor, &high, &top);
        }
    }

    if ((s32)low >= 0) {
        u32 size = (top - SPR - 0x1FF8) >> 4;
        Quad* home = (Quad*)(D_001DA734 & ~15u);

        for (i = 0; i != size; i++) {
            home[i] = ((Quad*)SPR_BLOCKS)[i];
        }
        low -= SPR_BLOCKS;
        high -= SPR_BLOCKS;
        top -= SPR_BLOCKS;
    } else {
        top = 0;
    }
    D_001DA728 = low;
    D_001DA72C = high;
    D_001DA730 = top;
}
