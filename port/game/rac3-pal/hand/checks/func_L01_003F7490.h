// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A volume of each kind, its record in the kind's list, and a point in or near it. */
#include "called.h"
static void seed_(uint32_t* a) {
    static const uint32_t kinds[] = {3, 5, 6, 7, 7, 1}, lists[] = {0x001E0100u, 0x001E0124u, 0x001E012Cu, 0x001E011Cu};
    const uint32_t list = 0x01850000u, k = rnd(5);
    for (uint32_t at : lists) {
        W32(at, list);
    }
    for (uint32_t i = 0; i < 0x900; i += 4) {
        WF(list + i, rndf(-2, 2));
    }
    a[0] = 0x01840000u, a[1] = 0x01841000u, a[2] = fbits(rndf(0, 2));
    for (uint32_t i = 0; i < 4; i++) {
        WF(a[0] + 4 * i, rndf(-3, 3));
    }
    W32(a[1] + 0x10, rnd(4) ? kinds[k] : rnd(9)), W32(a[1] + 0x14, rnd(16));
}
static void called_(uint32_t at, const std::vector<uint32_t>& args) {
    if (at == 0x0040E800u) {
        vector_out_(args[0], args[1], args[2]);
    }
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) ((kind) == 'f' ? fbits(rndf(0, 3)) : rnd(2))
