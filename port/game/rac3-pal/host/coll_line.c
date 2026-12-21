/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * coll_line (the hand-written line query, IDENTIFIED.tsv; the boot program's 0x003D4068,
 * frontbin's 0x003D3CB0, Veldin's 0x003FA5F0 and every level's copy) walks a line through the
 * 4-unit cells of the world and gathers the cells it crosses in the scratchpad: each axis's
 * crossings at 0x70003000/3200/3400, merged into 8-byte entries from 0x70003800 up to the byte
 * flags at 0x70003FFC. It sets no bound on their count, as on the console: a line crossing more
 * than about 254 cells (|dx| + |dy| + |dz| over about 1,000 units) writes past the scratchpad's
 * 16 KB, where the console's TLB maps nothing and the game would stop. Retail's lines are shorter;
 * the port's teleports and jumps make longer ones (an enemy's sight line to the hero far away).
 *
 * Single-player cuts an overlong line to the scratchpad limit. Multiplayer needs
 * a decision for the whole segment. A partial cast can report a hit against a
 * different target, so an overlong multiplayer line takes the native miss path.
 *
 * The console's floats hold no NaN (they saturate), so retail never sends the query one; the port's
 * can, when an update divides by zero. A line with a NaN end is a miss here (the query's own miss:
 * 0, nothing written), and in the single-player levels a moby whose bounding sphere is not finite
 * is left out of the query, as rac1's collision leaves it out (rac1/host/collision.c, unbounded):
 * the query's sphere test on a NaN gives a NaN whose sign the host's CPU decides, so on some hosts
 * such a moby would be in every line that crosses its cell, and the follow camera's line would be
 * blocked by it.
 *
 *   int coll_line(const vec4 *from, const vec4 *to, int flags, int moby, int x)
 */
#include <math.h>
#include <rac3_version.h>
#include <stdint.h>

#include "mp_log.h"
#include "openrac/guest.h"
#include "rac3_coll_line.h"

int mp_net_log(void);

/* The entries from 0x70003800 to the flags at 0x70003FFC: 255, one the line's start; a margin of
 * three for the cells each axis's ends add. */
#define CELLS_HELD 248.0f
#define CELL 4.0f

/* The single-player levels' moby table (Veldin's addresses, the loaded level's through
 * OPENRAC_LDATA; the query reads the same words, $gp + 0x376C on Veldin) and the line hit record
 * the query keeps its count in (Veldin's 0x001EAA00, +0x10: the query adds one at its start and
 * stops at once while it is negative). */
#define MOBY_FIRST OPENRAC_LDATA(1, (gaddr)RAC3_LADDR(1, 0x001E001Cu))
#define MOBY_END OPENRAC_LDATA(1, (gaddr)RAC3_LADDR(1, 0x001E0024u))
#define LINE_HIT OPENRAC_LDATA(1, (gaddr)RAC3_LADDR(1, 0x001EAA00u))
#define LINE_COUNT 0x10u
#define MOBY_SIZE 0x100u
/* A moby's collision (0 for none: the query skips it) and the count of the last query that met it
 * (one equal to the query's own: already met, skipped). */
#define MOBY_COLLISION 0x98u
#define MOBY_LINE_COUNT 0xA0u

/* A point with a coordinate that is not finite. */
static int unbounded_point(const float* p) {
    return !isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2]);
}

/* The bounding sphere (+0x00 centre, +0x0C radius) is not finite. */
static int unbounded(gaddr m) {
    const float* sphere = (const float*)G(m);

    return unbounded_point(sphere) || !isfinite(sphere[3]);
}

/* Marks each moby with collision whose bounding sphere is not finite as met by the query about to
 * run (its count is the hit record's plus one), so the query passes it by. */
static void skip_unbounded_mobys(void) {
    const gaddr first = GREF(gaddr, MOBY_FIRST);
    const gaddr end = GREF(gaddr, MOBY_END);
    const int32_t count = GREF(int32_t, LINE_HIT + LINE_COUNT);

    /* No table (a level still loading), one outside the RAM, or a count that stops the query. */
    if (first == 0 || end <= first || end > openrac_guest_ram_size || (end - first) % MOBY_SIZE != 0
        || count < 0) {
        return;
    }

    /* Each moby of the table. */
    for (gaddr m = first; m < end; m += MOBY_SIZE) {
        /* Only a moby the query would test: one with collision. */
        if (GREF(uint32_t, m + MOBY_COLLISION) != 0 && unbounded(m)) {
            GREF(uint32_t, m + MOBY_LINE_COUNT) = (uint32_t)count + 1u;
        }
    }
}

/* func_003D3CB0 and its copies. Map zero uses the single-player clipping
 * rule. The multiplayer maps and menu preserve the hit record on a miss. */
int rac3_coll_line(int map, rac3_coll_line_fn query, int from, int to, int flags, int moby, int x) {
    const float* a = (const float*)G((gaddr)from);
    const float* b = (const float*)G((gaddr)to);

    /* A NaN end: a miss, as the query's (0, and the hit record left as it was). */
    if (unbounded_point(a) || unbounded_point(b)) {
        return 0;
    }

    const float d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const float cells = (fabsf(d[0]) + fabsf(d[1]) + fabsf(d[2])) / CELL;

    /* A line the scratchpad holds runs as it comes. */
    if (!(cells > CELLS_HELD)) {
        return query(from, to, flags, moby, x);
    }

    if (map) {
        if (mp_net_log()) {
            rac3_mp_log(
                "[warning] rac3: drop collision map=%d moby=%08x cells=%g "
                "from=(%g,%g,%g) to=(%g,%g,%g)\n",
                map,
                (unsigned)moby,
                cells,
                a[0],
                a[1],
                a[2],
                b[0],
                b[1],
                b[2]
            );
        }
        return 0;
    }

    GFRAME(cut, 16);
    float* end = (float*)G(cut);
    const float s = CELLS_HELD / cells;

    end[0] = a[0] + d[0] * s;
    end[1] = a[1] + d[1] * s;
    end[2] = a[2] + d[2] * s;
    end[3] = b[3];

    return query(from, (int)cut, flags, moby, x);
}

/* The boot program's copy, frontbin's, and the single-player levels' (Veldin's place, the
 * catalogue's row func_003D3CB0). Level 39's and the maps' are in mp.c and mp_maps.c. */
int func_003D4068__game(int from, int to, int flags, int moby, int x);
int func_003D3CB0__frontbin__game(int from, int to, int flags, int moby, int x);
int func_L01_003FA5F0__game(int from, int to, int flags, int moby, int x);

/* Runs the boot program's coll_line on a line the scratchpad can hold. */
int func_003D4068(int from, int to, int flags, int moby, int x) {
    return rac3_coll_line(0, func_003D4068__game, from, to, flags, moby, x);
}

/* Runs frontbin's coll_line on a line the scratchpad can hold. */
int func_003D3CB0__frontbin(int from, int to, int flags, int moby, int x) {
    return rac3_coll_line(0, func_003D3CB0__frontbin__game, from, to, flags, moby, x);
}

/* Runs the single-player levels' coll_line on a line the scratchpad can hold. */
int func_L01_003FA5F0(int from, int to, int flags, int moby, int x) {
    skip_unbounded_mobys();
    return rac3_coll_line(0, func_L01_003FA5F0__game, from, to, flags, moby, x);
}
