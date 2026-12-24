// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* func_003D1708__frontbin: up to 3 objects, each with a mesh of up to 6 points and lines. */
static void seed_(uint32_t* a) {
    int k, i, j;
    W32(0x1DA4E0, 1 + rnd(3));
    for (k = 0; k < 3; k++) {
        uint32_t obj = 0x01810000u + 0x400 * k, mesh = obj + 0x200, rec = 0x01820000u + 0x400 * k;
        uint32_t skip = rnd(4) ? rnd(32) : 0;
        int n = 1 + rnd(6);
        W32(0x2FC020 + 8 * k, obj);
        W16(0x2FC024 + 8 * k, rnd(0x2000)), W16(0x2FC026 + 8 * k, rnd(0x10000));
        for (i = 0; i < 0x100; i += 4) {
            WF(obj + i, rndf(-4, 4));
        }
        W32(obj + 36, mesh);
        W32(obj + 112, static_cast<uint32_t>(next64())),
            W32(obj + 116, static_cast<uint32_t>(next64()));
        W8(obj + 189, rnd(2) ? rnd(8) : 255), W8(obj + 191, skip);
        W8(mesh + 8, rnd(8)), W8(mesh + 15, rnd(4));
        W32(mesh + 20, rec + 16u * *mem(mesh + 15));
        for (i = 0; i < n; i++) {
            int line = rnd(2);
            W8(rec, line), W8(rec + 1, i == n - 1);
            if (line) {
                W16(rec + 4, rnd(8)), W16(rec + 6, rnd(8));
                for (j = 8; j < 16; j += 4) {
                    W32(rec + j, rnd(2) ? 0u - rnd(0x1000) - 1 : rnd(0x1000));
                }
            } else {
                W32(rec + 4, rnd(8)), W32(rec + 8, static_cast<uint32_t>(next64()));
            }
            for (j = 16; j < (line ? 48 : 32); j += 4) {
                WF(rec + j, rndf(-10, 10));
            }
            rec += line ? 48 : 32;
        }
    }
    for (i = 0; i < 0x200; i += 4) {
        WF(0x1DA4F0 + i, rndf(-10, 10)), WF(0x70000000u + i, rndf(-4, 4));
    }
    /* Apart from the meshes: a list written over its own mesh is no case of the game. */
    a[0] = 0x01830000u;
    a[1] = 0x1000 + rnd(1200);
}

#define SEED(a) seed_(a)
