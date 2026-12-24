// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// a block list: used entries in block order in a table of 32 words
static void blocks_seed(uint32_t* a, bool freeing) {
    uint32_t table = 0x00500000, blocks = 0x00600000, n = 2 + rnd(20), at = 0, id[32], size[32],
             slot[32];
    for (int i = 0; i < 32; i++) {
        W32(table + 4 * i, 0);
    }
    uint32_t used = rnd(8) == 0 ? 0 : 1 + rnd(n < 7 ? n : 7);
    if (freeing && used == 0) {
        used = 1;
    }
    for (uint32_t i = 0; i < used; i++) {
        at += rnd(2) ? rnd(6) : 0;
        id[i] = at;
        size[i] = 1 + rnd(4);
        at += size[i];
        bool taken = true;
        while (taken) {
            slot[i] = rnd(n);
            taken = false;
            for (uint32_t j = 0; j < i; j++) {
                taken |= slot[j] == slot[i];
            }
        }
    }
    for (uint32_t i = 0; i < used; i++) {
        uint32_t next = i + 1 < used ? slot[i + 1] : 0xFFF;
        W32(table + 4 * slot[i], next << 20 | id[i] << 8 | size[i]);
    }
    uint32_t low = 0;
    while (low < n && R32(table + 4 * low) != 0) {
        low++;
    }
    W32(0x1DA4B0, blocks);
    W32(0x1DA4BC, table);
    W32(0x1DA4C0, used ? table + 4 * slot[0] : 0);
    W32(0x1DA4C4, used ? table + 4 * slot[used - 1] : 0);
    W32(0x1DA4C8, table + 4 * low);
    W32(0x1DA4B4, at + rnd(12));
    W32(0x1DA4CC, table + 4 * n);
    a[0] = freeing ? blocks + 64 * id[rnd(used)] : rnd(600);
}

#define SEED(a) blocks_seed(a, false)
