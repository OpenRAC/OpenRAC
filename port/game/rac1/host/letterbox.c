/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Ratchet & Clank: the letterbox bars as 2D quads (docs/port/RAC1_COVERS.md). The game's C runs
 * once, every time: it steps the bars' height and appends their packet, which the bars are read
 * from.
 */
#include "../../common/lib/letterbox.h"

#include "rac1.h"

#if !RAC1_OMIT(func_001F5148)
/* The 2D list's write pointer. */
#define LIST_CURSOR RAC1_ADDR(0x00161000u)

/* draw_letterbox_bars. */
void func_001F5148(void) {
    const gaddr cursor = OPENRAC_DATA(LIST_CURSOR);
    const gaddr before = GREF(gaddr, cursor);

    func_001F5148__game();
    openrac_record_letterbox(cursor, before, 1.0f);
}
#endif
