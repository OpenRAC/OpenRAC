// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// a few objects near the point in every cell, with random meshes, spheres, capsules and records
static void seed_(uint32_t* a) {
    const uint32_t objects = 0x1810000, shapes = 0x1820000, keys = 0x1830000, buffers = 0x1840000;
    const uint32_t point = 0x1850000, damage = 0x1850100;
    float c[3];
    for (int k = 0; k < 3; k++) {
        c[k] = rndf(20, 1000);
    }
    if (rnd(30) == 0) {
        c[rnd(3)] = rnd(2) ? rndf(-1, 1) : rndf(1022, 1026);
    }
    for (int k = 0; k < 4; k++) {
        WF(point + k * 4, k < 3 ? c[k] : rndf(-1, 1));
    }
    float radius = rnd(40) == 0 ? rndf(-1, 0) : rndf(0.1f, rnd(2) ? 8.0f : 1.0f);

    W32(0x227644, buffers);
    W32(0x227648, keys);
    W32(0x22764C, rnd(8));
    int stamp = rnd(30) == 0 ? -5 : 10 + rnd(4);
    W32(0x227650, stamp);
    W32(0x227654, rnd(64));
    W32(0x1DC8B0 - 0x2414, objects);

    for (int i = 0; i < 8; i++) {
        W32(keys + i * 8, 100 + rnd(30));
        W32(keys + i * 8 + 4, rnd(1000));
    }
    for (int i = 0; i < 0x400; i++) {
        WF(buffers + i * 16 / 4 * 4, rndf(-1500, 1500));
    }
    for (int i = 0; i < 8 * 0x800; i += 4) {
        WF(buffers + i, rndf(-1500, 1500));
    }
    for (int i = 0; i < 0x200; i += 4) {
        WF(0x70000000 + i, rndf(-1500, 1500));
    }

    // the grid: every cell names one of a few lists
    for (int i = 0; i < 4096; i++) {
        W16(0x2DF320 + i * 4, rnd(8));
        W8(0x2DF320 + i * 4 + 2, rnd(8) == 0 ? rnd(4) : 0);
        W8(0x2DF320 + i * 4 + 3, 0);
    }
    for (int i = 0; i < 8; i++) {
        for (int k = 0; k < 16; k++) {
            W16(0x2DF320 + 0x4000 + i * 32 + k * 2, rnd(8));
        }
    }

    for (int i = 0; i < 8; i++) {
        uint32_t o = objects + i * 0x100, s = shapes + i * 0x1000;
        float p[3], scale = rndf(0.5f, 1.5f);
        for (int k = 0; k < 3; k++) {
            p[k] = c[k] + rndf(-2, 2);
        }
        for (int k = 0; k < 3; k++) {
            WF(o + k * 4, (p[k] + rndf(-1, 1)) * 1024);
        }
        WF(o + 12, rndf(100, 5000));
        for (int k = 0; k < 4; k++) {
            WF(o + 0x10 + k * 4, k < 3 ? p[k] : 1);
        }
        WF(o + 0x2C, scale);
        W16(o + 0x34, rnd(2) ? 0x4000 | rnd(16) : rnd(16));
        W32(o + 0x98, rnd(10) == 0 ? 0 : s);
        W32(o + 0x9C, rnd(8) == 0 ? 0x80000000u | rnd(16) : rnd(2) ? 0 : rnd(16));
        W32(o + 0xA0, rnd(8) == 0 ? stamp + 1 : 0);
        W8(o + 0xA8, rnd(2) ? 0xFF : rnd(64));
        W32(o + 0xAC, 100 + rnd(30));
        for (int r = 0; r < 3; r++) {
            for (int k = 0; k < 4; k++) {
                WF(o + 0xC0 + r * 16 + k * 4, r == k ? rndf(0.8f, 1.2f) : rndf(-0.3f, 0.3f));
            }
        }

        const int verts = 2 * (1 + rnd(4)), faces = rnd(14), prims = 1 + rnd(5);
        const uint32_t off = 0x10 + prims * 0x20 + 0x10;
        W16(s, rnd(4) == 0 ? 0 : 1 + rnd(16));
        W16(s + 2, rnd(4) == 0 ? 0 : 1 + rnd(16));
        W32(s + 4, rnd(6) == 0 ? 0 : off);
        const uint32_t corners = s + (R32(s + 4) ? off : 0) + 0x10;
        W32(s + 8, faces * 4);
        W32(s + 0xC, rnd(5) == 0 ? 0 : verts * 8);
        for (int k = 0; k < prims; k++) {
            uint32_t m = s + 0x10 + k * 0x20;
            W8(m, rnd(3) == 0 ? (rnd(2) ? 0 : 4) : rnd(5));
            W8(m + 1, 0);
            uint16_t tags = rnd(4) | (k == prims - 1 ? 0x8000 : 0);
            W16(m + 2, tags);
            // the joint numbers of kinds 0 and 3..4, or the one of kind 2, or kind 1 and 3's place
            if (*mem(m) == 2) {
                W32(m + 4, rnd(16));
            } else {
                W16(m + 4, rnd(16));
                W16(m + 6, rnd(16));
            }
            if (*mem(m) == 3) {
                WF(m + 4, rndf(-800, 800));
            }
            WF(m + 8, rndf(-500, 500));
            WF(m + 12, rndf(50, 2000));
            for (int j = 0; j < 4; j++) {
                WF(m + 0x10 + j * 4, j < 3 ? rndf(-1500, 1500) : rndf(50, 2000));
            }
        }
        // the mesh about the point, in the object's own units
        for (int k = 0; k < verts; k++) {
            const float spread = rnd(2) ? 600.0f : 4000.0f;
            for (int j = 0; j < 3; j++) {
                float v = (c[j] - p[j]) * 1024 / scale + rndf(-spread, spread);
                W16(corners + k * 8 + j * 2, (int)(v < -32000 ? -32000 : v > 32000 ? 32000 : v));
            }
            W16(corners + k * 8 + 6, rnd(100));
        }
        for (int f = 0; f < faces; f++) {
            uint32_t face = rnd(verts) | rnd(verts) << 8 | rnd(verts) << 16;
            face |= (rnd(2) ? rnd(4) : rnd(256)) << 24;
            W32(corners + verts * 8 + f * 4, face);
        }
    }

    for (int i = 0; i < 0x28; i += 4) {
        W32(damage + i, rnd(1000));
    }
    W32(damage + 0x1C, rnd(8));
    for (int i = 0; i < 64; i++) {
        W32(0x22B8C0 + i * 0x40 + 0x24, rnd(256));
        W32(0x22B8C0 + i * 0x40 + 0x2C, rnd(8));
        W32(0x22B8C0 + i * 0x40 + 0x38, objects + rnd(8) * 0x100);
    }
    // half of the objects' records are their own
    for (int i = 0; i < 8; i++) {
        int held = (int8_t)*mem(objects + i * 0x100 + 0xA8);
        if (held >= 0 && rnd(2)) {
            W32(0x22B8C0 + held * 0x40 + 0x38, objects + i * 0x100);
        }
    }

    a[0] = point;
    a[1] = (rnd(2) ? 4 : 0) | (rnd(2) ? 0x10 : 0) | (rnd(3) == 0 ? 0x20 : 0) | (rnd(2) ? 0x80 : 0)
           | (rnd(4) << 8);
    a[2] = rnd(3) == 0 ? objects + rnd(8) * 0x100 : 0;
    a[3] = rnd(3) == 0 ? 0 : damage;
    a[4] = fbits(radius);
}

#define SEED(a) seed_(a)
