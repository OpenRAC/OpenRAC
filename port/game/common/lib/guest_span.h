/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Keeps a copy of game memory inside game memory. One game address can never leave the 4 GB the
 * port keeps for the game, but an address and a length can. The game's own calls stay inside; bad
 * level data must not reach the host's memory through them. */
#ifndef OPENRAC_GUEST_SPAN_H
#define OPENRAC_GUEST_SPAN_H

#include <stddef.h>
#include <stdint.h>

#include "openrac/guest.h"

/* Returns `size`, or fewer when only that many bytes lie between `at` and the end of the game's
 * address space. */
static inline size_t openrac_guest_span(gaddr at, size_t size) {
    const uint64_t left = (UINT64_C(1) << 32) - at;

    return (uint64_t)size <= left ? size : (size_t)left;
}

#endif
