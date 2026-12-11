/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/* Expanded RAC1 collision grid. The retail grid remains untouched for the 32 MiB path. */
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "openrac/game_host.h"
#include "rac1.h"

/* A float of game memory at `a`. */
#define F32(a) GREF(float, (a))

/* The expanded grid's layout from its base, in bytes: the 64 x 64 direct cells ({first block,
 * count, capacity in blocks}), the pool of 32-byte blocks of u16 moby ids and its bitmap, the
 * hash cells for the rest of the world (the direct cell's fields and the key), and each moby's
 * bounds. */
enum {
    GRID_HEADER = 0x10,
    GRID_CELLS = GRID_HEADER,
    GRID_CELL_SIZE = 12,
    GRID_CELL_COUNT = 64 * 64,
    GRID_CELLS_SIZE = GRID_CELL_SIZE * GRID_CELL_COUNT,
    GRID_POOL = GRID_CELLS + GRID_CELLS_SIZE,
    GRID_POOL_BYTES = 232 * 64 * 1024, /* 14.5 MiB of blocks: a size, not a game address */
    GRID_BLOCK_SIZE = 32,
    GRID_BLOCKS = GRID_POOL_BYTES / GRID_BLOCK_SIZE,
    GRID_BITMAP = GRID_POOL + GRID_POOL_BYTES,
    GRID_BITMAP_WORDS = GRID_BLOCKS / 32,
    GRID_HASH = GRID_BITMAP + GRID_BITMAP_WORDS * 4,
    GRID_HASH_COUNT = 262144,
    GRID_HASH_CELL_SIZE = 16,
    GRID_BOUNDS = GRID_HASH + GRID_HASH_COUNT * GRID_HASH_CELL_SIZE,
    GRID_BOUNDS_COUNT = 32768,
    GRID_USED_BYTES = GRID_BOUNDS + GRID_BOUNDS_COUNT * 8
};

/* A hash cell's key once its cell emptied: probes go on past it. */
#define GRID_HASH_TOMBSTONE UINT32_MAX

_Static_assert(
    GRID_USED_BYTES <= OPENRAC_EXPANDED_MOBY_GRID_RESERVE,
    "expanded moby grid exceeds its guest RAM reservation"
);
_Static_assert(
    GUEST_RAM_EXPANDED_SIZE > OPENRAC_EXPANDED_RAC1_RESERVE,
    "expanded RAC1 reservation leaves no heap"
);

/* The program load the grid was cleared for; a new load clears it again. Game thread only. */
static uint32_t grid_program_load = UINT32_MAX;
/* Non-authoritative next-fit hints, one for each power-of-two block size. */
static uint32_t grid_allocator_cursor[20];

/* Host collision queries and the translated updater use the same expanded grid. A new
 * ParseBin load starts with empty cells and an empty pool. Guest RAM snapshots include the grid. */
gaddr rac1_expanded_grid_base(void) {
    /* The console's 32 MiB has no expanded grid. */
    if (openrac_guest_ram_size <= GUEST_RAM_SIZE) {
        return 0;
    }

    const gaddr base = openrac_guest_ram_size - OPENRAC_EXPANDED_RAC1_RESERVE;
    const uint32_t load = rac1_program_loads();

    /* The first use in a new program load starts from an empty grid. */
    if (grid_program_load != load) {
        memset(G(base), 0, GRID_USED_BYTES);
        memset(G(base + GRID_BOUNDS), 0xFF, GRID_BOUNDS_COUNT * 8u);
        GREF(uint32_t, base + GRID_BITMAP) = 1; /* block 0 is the null block index */
        memset(grid_allocator_cursor, 0, sizeof grid_allocator_cursor);
        grid_program_load = load;
    }

    return base;
}

/* Returns the block pool of the grid at `base`. */
static gaddr grid_pool(gaddr base) {
    return base + GRID_POOL;
}

/* Returns the pool's bitmap of used blocks, one bit a block. */
static gaddr grid_bitmap(gaddr base) {
    return base + GRID_BITMAP;
}

/* Returns 1 when `blocks` blocks from `first` are all free in `bitmap`; `blocks` is not 0. */
static int grid_range_free(gaddr bitmap, uint32_t first, uint32_t blocks) {
    const uint32_t end = first + blocks;

    /* Each 32-bit word the range touches, its bits from lo to hi. */
    for (uint32_t word = first >> 5; word <= (end - 1) >> 5; ++word) {
        const uint32_t word_first = word << 5;
        /* The range's part of this word: from its first bit or 0, to its end or 32. */
        const uint32_t lo = first > word_first ? first - word_first : 0;
        const uint32_t hi = end < word_first + 32 ? end - word_first : 32;
        const uint32_t width = hi - lo;
        /* A whole word would shift by 32, which C leaves undefined. */
        const uint32_t mask = width == 32 ? UINT32_MAX : ((1u << width) - 1u) << lo;

        /* One used block in the range is enough to refuse it. */
        if (GREF(uint32_t, bitmap + word * 4) & mask) {
            return 0;
        }
    }

    return 1;
}

/* Marks `blocks` blocks from `first` used or free in `bitmap`; `blocks` is not 0. */
static void grid_range_mark(gaddr bitmap, uint32_t first, uint32_t blocks, int used) {
    const uint32_t end = first + blocks;

    /* Each 32-bit word the range touches, its bits from lo to hi. */
    for (uint32_t word = first >> 5; word <= (end - 1) >> 5; ++word) {
        const uint32_t word_first = word << 5;
        /* The range's part of this word: from its first bit or 0, to its end or 32. */
        const uint32_t lo = first > word_first ? first - word_first : 0;
        const uint32_t hi = end < word_first + 32 ? end - word_first : 32;
        const uint32_t width = hi - lo;
        /* A whole word would shift by 32, which C leaves undefined. */
        const uint32_t mask = width == 32 ? UINT32_MAX : ((1u << width) - 1u) << lo;

        /* Set the bits to use the blocks, clear them to free them. */
        if (used) {
            GREF(uint32_t, bitmap + word * 4) |= mask;
        } else {
            GREF(uint32_t, bitmap + word * 4) &= ~mask;
        }
    }
}

/* Finds `blocks` free blocks (a power of two), aligned to their size, from the size's next-fit
 * hint; marks them used and puts the first in `first_out`. 0 when the pool has no such run. */
static int grid_allocate(gaddr base, uint32_t blocks, uint32_t* first_out) {
    /* Only a power of two the pool can hold has an order and an alignment. */
    if (blocks == 0 || (blocks & (blocks - 1)) != 0 || blocks > GRID_BLOCKS) {
        return 0;
    }

    const gaddr bitmap = grid_bitmap(base);
    const uint32_t aligned_end = GRID_BLOCKS & ~(blocks - 1u);
    unsigned order = 0;

    /* The order is log2 of the size, which picks its hint. */
    for (uint32_t size = blocks; size > 1; size >>= 1) {
        ++order;
    }

    /* A hint past the aligned end starts from the pool's start. */
    const uint32_t start =
        grid_allocator_cursor[order] < aligned_end ? grid_allocator_cursor[order] : 0;

    /* Two passes: from the hint to the end, then from the start to the hint. */
    for (unsigned pass = 0; pass < 2; ++pass) {
        /* The first pass from the hint on, the second up to it. */
        const uint32_t from = pass == 0 ? start : 0;
        const uint32_t to = pass == 0 ? aligned_end : start;

        /* Aligned runs only, so a run never straddles another size's. */
        for (uint32_t first = from; first < to; first += blocks) {
            /* The first free run is taken. */
            if (grid_range_free(bitmap, first, blocks)) {
                grid_range_mark(bitmap, first, blocks, 1);
                *first_out = first;
                grid_allocator_cursor[order] = first + blocks;

                /* The hint wraps to the start once it reaches the end. */
                if (grid_allocator_cursor[order] >= aligned_end) {
                    grid_allocator_cursor[order] = 0;
                }

                return 1;
            }
        }
    }

    return 0;
}

/* Frees `blocks` blocks from `first`; an empty or out-of-pool range frees nothing. */
static void grid_free(gaddr base, uint32_t first, uint32_t blocks) {
    /* Only a range inside the pool is marked. */
    if (blocks != 0 && first + blocks <= GRID_BLOCKS) {
        grid_range_mark(grid_bitmap(base), first, blocks, 0);
    }
}

/* Cells in the original 64x64 area retain their compact direct table. The rest of the
 * expanded 8192x8192 world uses a fixed open-addressed hash table stored in guest RAM. Empty
 * slots terminate probes; tombstones preserve probe chains while allowing emptied cells to be
 * reused during a level load. */
static gaddr grid_cell_address(gaddr base, unsigned x, unsigned y, int create) {
    /* The original 64 x 64 area has a cell of its own for each place. */
    if (x < 64 && y < 64) {
        return base + GRID_CELLS + (x + y * 64u) * GRID_CELL_SIZE;
    }

    /* Past the expanded world's 8192 x 8192 cells there is no cell. */
    if (x >= 8192 || y >= 8192) {
        return 0;
    }

    /* Key 0 marks an empty slot, so keys start at 1; 2654435761 is Knuth's multiplicative hash
     * (documented). */
    const uint32_t key = 1u + x + y * 8192u;
    uint32_t slot = (key * 2654435761u) & (GRID_HASH_COUNT - 1u);
    uint32_t tombstone = GRID_HASH_COUNT;

    /* Linear probing, at most once round the table. */
    for (uint32_t probe = 0; probe < GRID_HASH_COUNT; ++probe) {
        const gaddr cell = base + GRID_HASH + slot * GRID_HASH_CELL_SIZE;
        const uint32_t found = GREF(uint32_t, cell + 12u);

        /* The cell exists. */
        if (found == key) {
            return cell;
        }

        /* An empty slot ends the probe: the cell is not there. */
        if (found == 0) {
            /* A lookup only: no cell. */
            if (!create) {
                return 0;
            }

            /* A tombstone passed on the way is reused before the empty slot. */
            const gaddr insert =
                base + GRID_HASH
                + (tombstone < GRID_HASH_COUNT ? tombstone : slot) * GRID_HASH_CELL_SIZE;
            GREF(uint32_t, insert + 12u) = key;
            return insert;
        }

        /* A tombstone keeps the chain going; the first one is kept for an insert. */
        if (found == GRID_HASH_TOMBSTONE) {
            /* Only the first tombstone of the probe is remembered. */
            if (create && tombstone == GRID_HASH_COUNT) {
                tombstone = slot;
            }
        }

        slot = (slot + 1u) & (GRID_HASH_COUNT - 1u);
    }

    /* A full table of keys and tombstones: the first tombstone takes the new cell. */
    if (create && tombstone < GRID_HASH_COUNT) {
        const gaddr insert = base + GRID_HASH + tombstone * GRID_HASH_CELL_SIZE;

        GREF(uint32_t, insert + 12u) = key;
        return insert;
    }

    return 0;
}

/* Returns 1 when `cell` is a hash cell, not one of the direct 64 x 64 table. */
static int grid_is_hash_cell(gaddr base, gaddr cell) {
    return cell >= base + GRID_HASH && cell < base + GRID_BOUNDS;
}

/* Adds moby `id` to the cell at (x, y), growing its list as needed; 0 when there is no cell or
 * no room in the pool. */
static int grid_add(gaddr base, unsigned x, unsigned y, uint16_t id) {
    const gaddr cell = grid_cell_address(base, x, y, 1);

    /* Outside the world, or a full hash table. */
    if (cell == 0) {
        return 0;
    }

    uint32_t first = GREF(uint32_t, cell);
    uint32_t count = GREF(uint32_t, cell + 4);
    uint32_t capacity = GREF(uint32_t, cell + 8);

    /* A full list (16 ids a block) doubles its blocks, from one for a new cell. */
    if (count == capacity * 16u) {
        /* A new cell starts with one block. */
        const uint32_t grown_capacity = capacity ? capacity * 2u : 1u;
        uint32_t grown_first;

        /* The pool has no run that size. */
        if (!grid_allocate(base, grown_capacity, &grown_first)) {
            /* A hash cell made for this add and left empty goes back to a tombstone. */
            if (count == 0 && grid_is_hash_cell(base, cell)) {
                GREF(uint32_t, cell + 12u) = GRID_HASH_TOMBSTONE;
            }

            return 0;
        }

        /* The ids move to the new blocks and the old ones go back to the pool. */
        if (count != 0) {
            memcpy(
                G(grid_pool(base) + grown_first * GRID_BLOCK_SIZE),
                G(grid_pool(base) + first * GRID_BLOCK_SIZE),
                count * sizeof(uint16_t)
            );
            grid_free(base, first, capacity);
        }

        first = grown_first;
        capacity = grown_capacity;
        GREF(uint32_t, cell) = first;
        GREF(uint32_t, cell + 8) = capacity;
    }

    GREF(uint16_t, grid_pool(base) + first * GRID_BLOCK_SIZE + count * 2u) = id;
    GREF(uint32_t, cell + 4) = count + 1;

    return 1;
}

/* Removes moby `id` from the cell at (x, y), shrinking its list; 0 when it was not there. */
static int grid_remove(gaddr base, unsigned x, unsigned y, uint16_t id) {
    const gaddr cell = grid_cell_address(base, x, y, 0);

    /* No cell: the id is not in it. */
    if (cell == 0) {
        return 0;
    }

    const uint32_t first = GREF(uint32_t, cell);
    const uint32_t count = GREF(uint32_t, cell + 4);
    uint32_t capacity = GREF(uint32_t, cell + 8);

    /* An empty cell holds no id. */
    if (count == 0 || capacity == 0) {
        return 0;
    }

    const gaddr entries = grid_pool(base) + first * GRID_BLOCK_SIZE;
    uint32_t found = 0;

    /* The id's place in the list, or count when it is not there. */
    while (found < count && GREF(uint16_t, entries + found * 2u) != id) {
        ++found;
    }

    /* Not in the list. */
    if (found == count) {
        return 0;
    }

    const uint32_t new_count = count - 1;

    /* The last id fills the gap, so the list stays packed. */
    if (found != new_count) {
        GREF(uint16_t, entries + found * 2u) = GREF(uint16_t, entries + new_count * 2u);
    }

    GREF(uint16_t, entries + new_count * 2u) = 0;
    GREF(uint32_t, cell + 4) = new_count;

    /* An emptied cell gives its blocks back; a hash cell becomes a tombstone. */
    if (new_count == 0) {
        grid_free(base, first, capacity);
        GREF(uint32_t, cell) = 0;
        GREF(uint32_t, cell + 8) = 0;

        /* Only a hash cell has a key to retire. */
        if (grid_is_hash_cell(base, cell)) {
            GREF(uint32_t, cell + 12u) = GRID_HASH_TOMBSTONE;
        }
    } else {
        /* Return half of an underused list as it shrinks. Keep four spare entries, as the
         * retail grid does, to avoid reallocating on small count fluctuations. */
        while (capacity > 1 && new_count < capacity * 8u - 4u) {
            capacity >>= 1;
            grid_free(base, first + capacity, capacity);
            GREF(uint32_t, cell + 8) = capacity;
        }
    }

    return 1;
}

/* The cells a moby's bounding sphere covers, inclusive, or none when `valid` is 0. */
typedef struct {
    unsigned x0, y0, x1, y1; /* The first and last cells on x and y. */
    int valid;               /* Whether the moby is on the grid at all. */
} GridRect;

/* Puts the cell a coordinate in 1/1024 units falls in (16 units a cell) in `cell`; 0 for a
 * coordinate that is not finite or not in an int's range. */
static int floor_cell(float x1024, int64_t* cell) {
    /* NaN or infinity has no cell. */
    if (!isfinite(x1024)) {
        return 0;
    }

    const double q = floor((double)x1024 / 16384.0);

    /* Far past any world: no cell. */
    if (q < INT32_MIN || q > INT32_MAX) {
        return 0;
    }

    *cell = (int64_t)q;

    return 1;
}

/* Returns the cells moby `moby`'s bounding sphere covers, clamped to the 8192 x 8192 world; none
 * for a bad radius, a coordinate with no cell, or a sphere wholly outside the world. */
static GridRect moby_rect(gaddr moby) {
    GridRect rect = {0, 0, 0, 0, 0};

    int64_t x0, y0, x1, y1;
    const float radius = F32(moby + 0xCu);

    /* A negative or NaN radius, a coordinate with no cell, or wholly outside: off the grid. */
    if (!(radius >= 0.0f) || !floor_cell(F32(moby) - radius, &x0)
        || !floor_cell(F32(moby + 4u) - radius, &y0) || !floor_cell(F32(moby) + radius, &x1)
        || !floor_cell(F32(moby + 4u) + radius, &y1) || x1 < 0 || y1 < 0 || x0 >= 8192
        || y0 >= 8192) {
        return rect;
    }

    /* What lies partly outside the world is clamped to its edge cells. */
    if (x0 < 0) {
        x0 = 0;
    }

    /* The same on y. */
    if (y0 < 0) {
        y0 = 0;
    }

    /* The far edge on x. */
    if (x1 >= 8192) {
        x1 = 8191;
    }

    /* The far edge on y. */
    if (y1 >= 8192) {
        y1 = 8191;
    }

    rect.x0 = (unsigned)x0;
    rect.y0 = (unsigned)y0;
    rect.x1 = (unsigned)x1;
    rect.y1 = (unsigned)y1;
    rect.valid = rect.x0 <= rect.x1 && rect.y0 <= rect.y1;

    return rect;
}

/* Returns 1 when the cell (x, y) is in `rect`. */
static int grid_rect_contains(GridRect rect, unsigned x, unsigned y) {
    return rect.valid && x >= rect.x0 && x <= rect.x1 && y >= rect.y0 && y <= rect.y1;
}

/* Returns how many cells `rect` covers; 0 for none. */
static uint64_t grid_rect_area(GridRect rect) {
    /* No rectangle covers no cells. */
    return rect.valid ? ((uint64_t)rect.x1 - rect.x0 + 1u) * ((uint64_t)rect.y1 - rect.y0 + 1u) : 0;
}

/* Returns `rect` packed as the retail grid's word, a byte a corner coordinate (x0, y0, x1, y1). */
static uint32_t grid_rect_packed(GridRect rect) {
    /* No rectangle packs as 0. */
    return rect.valid ? ((rect.x0 & 255u) | ((rect.y0 & 255u) << 8) | ((rect.x1 & 255u) << 16)
                         | ((rect.y1 & 255u) << 24))
                      : 0;
}

/* Returns the cells moby `id` was last put in; x0 of 0xFFFF marks none. */
static GridRect grid_rect_load(gaddr base, uint16_t id) {
    const gaddr at = base + GRID_BOUNDS + (gaddr)id * 8u;
    const unsigned x0 = GREF(uint16_t, at);

    GridRect rect = {
        x0, GREF(uint16_t, at + 2u), GREF(uint16_t, at + 4u), GREF(uint16_t, at + 6u), x0 != 0xFFFFu
    };

    return rect;
}

/* Stores the cells moby `id` is in; none is stored as x0 0xFFFF. */
static void grid_rect_store(gaddr base, uint16_t id, GridRect rect) {
    const gaddr at = base + GRID_BOUNDS + (gaddr)id * 8u;

    GREF(uint16_t, at) = rect.valid ? (uint16_t)rect.x0 : 0xFFFFu;
    GREF(uint16_t, at + 2u) = rect.valid ? (uint16_t)rect.y0 : 0;
    GREF(uint16_t, at + 4u) = rect.valid ? (uint16_t)rect.x1 : 0;
    GREF(uint16_t, at + 6u) = rect.valid ? (uint16_t)rect.y1 : 0;
}

/* Adds `id` to each cell of `rect` not in `keep` (it is there already); 0 at the first failure. */
static int grid_add_wide_rect(gaddr base, GridRect rect, GridRect keep, uint16_t id) {
    /* No rectangle: nothing to add. */
    if (!rect.valid) {
        return 1;
    }

    /* Row by row. */
    for (unsigned y = rect.y0; y <= rect.y1; ++y) {
        /* Each cell of row y. */
        for (unsigned x = rect.x0; x <= rect.x1; ++x) {
            /* Cells in `keep` hold the id already; a failed add stops the walk. */
            if (!grid_rect_contains(keep, x, y) && !grid_add(base, x, y, id)) {
                return 0;
            }
        }
    }

    return 1;
}

/* Removes `id` from each cell of `rect` not in `keep`; with `require_all` a missing id ends the
 * program, as the grid has lost track of the moby. */
static void grid_remove_wide_rect(
    gaddr base, GridRect rect, GridRect keep, uint16_t id, int require_all
) {
    /* No rectangle: nothing to remove. */
    if (!rect.valid) {
        return;
    }

    /* Row by row. */
    for (unsigned y = rect.y0; y <= rect.y1; ++y) {
        /* Each cell of row y. */
        for (unsigned x = rect.x0; x <= rect.x1; ++x) {
            /* A cell outside `keep` that no longer holds the id is a lost index. */
            if (!grid_rect_contains(keep, x, y) && !grid_remove(base, x, y, id) && require_all) {
                openrac_game_crash("expanded moby collision grid lost a moby index");
                return;
            }
        }
    }
}

/* Takes back what a failed grid_add_wide_rect added: `id` out of each cell of `rect` not in
 * `keep`, whether or not it got there. */
static void grid_rollback_wide_rect(gaddr base, GridRect rect, GridRect keep, uint16_t id) {
    /* No rectangle: nothing was added. */
    if (!rect.valid) {
        return;
    }

    /* Row by row. */
    for (unsigned y = rect.y0; y <= rect.y1; ++y) {
        /* Each cell of row y. */
        for (unsigned x = rect.x0; x <= rect.x1; ++x) {
            /* Cells in `keep` held the id before and keep it. */
            if (!grid_rect_contains(keep, x, y)) {
                grid_remove(base, x, y, id);
            }
        }
    }
}

/* Hostgen calls this only in expanded RAM. Moby sphere coordinates use x1024 units; 16-unit
 * cells therefore map to 16384 in the stored sphere representation. */
void game_rac1_update_expanded_moby_grid(gaddr moby, uint32_t next) {
    const uint32_t raw_id = GREF(uint32_t, moby + 0xACu);

    /* A moby index past the bounds table has no place on the grid. */
    if (raw_id >= GRID_BOUNDS_COUNT) {
        game_rac1_warn_moby_grid_full();
        return;
    }

    const uint16_t id = (uint16_t)raw_id;
    const gaddr base = rac1_expanded_grid_base();
    const GridRect old = grid_rect_load(base, id);
    /* A rectangle with bit 31 set takes the moby off the grid, as in retail (DeleteMoby passes
     * 0x807F7F7F). A packed rectangle can also have bit 31 at a valid expanded coordinate, so
     * compare it with the sphere's own low-byte rectangle before treating it as removal. */
    GridRect fresh = moby_rect(moby);

    /* Bit 31 set and not the sphere's own packed rectangle: the moby leaves the grid. */
    if ((next & 0x80000000u) != 0 && grid_rect_packed(fresh) != next) {
        fresh.valid = 0;
    }

    /* The same cells as before: nothing to move. */
    if (old.valid == fresh.valid
        && (!old.valid
            || (old.x0 == fresh.x0 && old.y0 == fresh.y0 && old.x1 == fresh.x1
                && old.y1 == fresh.y1))) {
        return;
    }

    /* A bounding sphere wider than the complete addressable cell table cannot be represented.
     * Reject it before walking the rectangle, keeping malformed or intentionally enormous bounds
     * from stalling a frame while retaining the moby's previous valid coverage. */
    if (grid_rect_area(fresh) > GRID_HASH_COUNT + GRID_CELL_COUNT) {
        game_rac1_warn_moby_grid_full();
        return;
    }

    /* New cells first, so a failure can be taken back and the old ones still hold the moby. */
    if (!grid_add_wide_rect(base, fresh, old, id)) {
        grid_rollback_wide_rect(base, fresh, old, id);
        game_rac1_warn_moby_grid_full();
        return;
    }

    grid_remove_wide_rect(base, old, fresh, id, 1);
    grid_rect_store(base, id, fresh);
    /* Native readers never consume this field in expanded mode; mark it outside the retail grid. */
    GREF(uint32_t, moby + 0xA0u) = 0x80000000u;
}

/* Returns the moby ids of the expanded grid's cell (x, y) and puts their count in `count`; 0 and
 * a count of 0 for a cell outside the world or with none. */
gaddr rac1_expanded_grid_cell(unsigned x, unsigned y, int* count) {
    const gaddr base = rac1_expanded_grid_base();

    /* Outside the world: no cell. */
    if (x >= 8192 || y >= 8192) {
        *count = 0;
        return 0;
    }

    const gaddr cell = grid_cell_address(base, x, y, 0);

    /* No cell made there: no mobys. */
    if (cell == 0) {
        *count = 0;
        return 0;
    }

    *count = (int)GREF(uint32_t, cell + 4u);

    return base + GRID_POOL + GREF(uint32_t, cell) * GRID_BLOCK_SIZE;
}
