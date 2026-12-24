// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A block list of up to 24 textures in a shuffled block area, a list to keep and one to place. */
static void seed_(uint32_t* a) {
    uint32_t tab = arena(16) & ~0xFu, home = tab + 0x1000;
    int n = rnd(5) ? rnd(24) : rnd(3), k, i, m = 0, nk = 0, nd = 0;
    int order[64], ids[64], mode = rnd(4);
    uint32_t at = 0, keep_odds = mode == 0 ? 0 : mode == 1 ? 10 : 1 + rnd(9);
    (void)a;
    for (k = 0; k < 64; k++) {
        ids[k] = k;
        order[k] = k;
    }
    for (k = 63; k > 0; k--) {
        int j = rnd(k + 1), v = ids[k];
        ids[k] = ids[j];
        ids[j] = v;
    }
    for (k = n - 1; k > 0; k--) {
        int j = rnd(k + 1), v = order[k];
        order[k] = order[j];
        order[j] = v;
    }
    for (k = 0; k < 64; k++) {
        W16(tab + 32 * k + 0x14, rnd(0x10000));
        W16(tab + 32 * k + 0x16, rnd(8) ? 1 + rnd(30) : rnd(4));
        W8(tab + 32 * k + 0x1F, rnd(100));
    }
    for (i = 0; i < n; i++) {
        int size = 1 + rnd(30), p = order[i], next = i ? order[i - 1] : 0x3FF,
            prev = i + 1 < n ? order[i + 1] : 0x3FF;
        at += rnd(3) ? rnd(40) : 0;
        W16(home + 8 * p, at);
        W16(home + 8 * p + 2, size);
        W32(home + 8 * p + 4, ids[i] | (next << 12) | ((uint32_t)prev << 22));
        at += size;
        if (rnd(10) < keep_odds) {
            W32(0x301CC0 + 4 * nk++, ids[i] | (rnd(4) << 16));
        }
    }
    for (i = n; i < n + 6; i++) {
        if (rnd(3) == 0) {
            W32(0x301CC0 + 4 * nk++, ids[i]);
        }
    }
    int np = rnd(5) ? rnd(24) : rnd(3);
    for (i = 0; i < np && n + 6 + i < 64; i++) {
        W16(0x302CC0 + 2 * m++, ids[n + 6 + i]);
    }
    for (i = 0; i < n; i++) {
        if (rnd(8) == 0) {
            W16(0x302CC0 + 2 * m++, ids[i] | 0x8000);
            nd++;
        }
    }
    W32(0x1DA704, tab);
    W32(0x1DA734, home);
    W32(0x1DA718, 4 * nk);
    W32(0x1DA71C, 2 * m);
    W32(0x1DA728, n ? 8 * order[0] : 0xFFFFFFFFu);
    W32(0x1DA72C, n ? 8 * order[n - 1] : 0xFFFFFFFFu);
    W32(0x1DA730, 8 * n);
    W32(0x1DA738, at + (rnd(3) ? rnd(600) : rnd(40)));
}

#define SEED(a) seed_(a)
