// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// A creature with a state of its own, and the numbers its branches ask for more often than not.
#define SEED(a)                                                       \
    {                                                                 \
        const uint32_t types = arena(), st = arena(), type = rnd(4);  \
        const uint32_t kinds[] = {1, 2, 10, 11, 3};                   \
        W32(0x001DE184, types);                                       \
        W16(a[0] + 0x84, type);                                       \
        W32(types + type * 0x20 + 0x1C, st);                          \
        W16(st + 0x48, rnd(3));                                       \
        W16(st + 0x4A, rnd(2));                                       \
        W16(st + 0x2C, kinds[rnd(5)]);                                \
        W16(st + 0x2E, rnd(2));                                       \
        W8(0x001A71C4, 1 + rnd(2));                                   \
        W16(0x001A4BE0 + 0x36C, rnd(4));                              \
        W32(0x001D545C, rnd(4) ? 14 : rnd(20));                       \
        W32(0x001A4BE0 + 0x280C, rnd(2) ? 13 : rnd(20));              \
        W32(0x001A71AC, rnd(2) ? 26 : rnd(40));                       \
    }
