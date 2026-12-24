// SPDX-License-Identifier: GPL-3.0-or-later
// VU0 starts zero (the C does not take the caller's lanes); a level tree and mobys (meshes, the four primitive types) around the sphere.
#define VU0_BEFORE(vf)                                                                             \
    for (int k = 1; k < 32; ++k)                                                                   \
    memset(reinterpret_cast<uint8_t*>(vf[k].data()), 0, 16)

static void vec_at(uint32_t at, float x, float y, float z, float w) {
    WF(at, x);
    WF(at + 4, y);
    WF(at + 8, z);
    WF(at + 12, w);
}

static uint32_t corner() {
    int x = (int)rnd(101) - 50, y = (int)rnd(101) - 50, z = (int)rnd(401) - 200;
    return (x & 0x3FF) | (y & 0x3FF) << 10 | (uint32_t)(z & 0xFFF) << 20;
}

static void seed(uint32_t* a) {
    uint32_t base = arena(16);
    uint32_t tree = base + 0x1000, mobys = base + 0x20000, meshes = base + 0x30000;
    uint32_t cache = base + 0x50000, tags = base + 0x58000, out = base + 0x60000;
    uint32_t pos = base + 0x100;
    const float c = 100.0f;
    W32(0x001EAA00, tree);
    W32(0x001EAA04, cache);
    W32(0x001EAA08, tags);
    W32(0x001EAA0C, rnd(8));
    W32(0x001EAA10, 7);
    W32(0x001DFC08, out);
    W32(0x001E001C, mobys);
    // The level: z, then y, then x nodes over cells 23..27.
    uint32_t znode = 0x100, xnode = 0x300, data = 0x1000;
    W16(tree, 23);
    W16(tree + 2, 5);
    for (int z = 0; z < 5; ++z) {
        uint32_t yn = znode + 0x40 * z;
        W16(tree + 4 + 2 * z, rnd(8) ? yn / 4 : 0);
        W16(tree + yn, 23);
        W16(tree + yn + 2, 5);
        for (int y = 0; y < 5; ++y) {
            uint32_t xn = xnode + 0x20 * (5 * z + y);
            W32(tree + yn + 4 + 4 * y, rnd(8) ? xn : 0);
            W16(tree + xn, 23);
            W16(tree + xn + 2, 5);
            for (int x = 0; x < 5; ++x) {
                W32(tree + xn + 4 + 4 * x, rnd(3) ? (data << 8) | 8 : 0);
                int nv = rnd(12) ? 4 + 2 * rnd(5) : 0, nf = 1 + rnd(6), nq = rnd(nf + 1);
                uint32_t d = tree + data;
                W8(d, nf);
                W8(d + 2, nv);
                W8(d + 3, nq);
                for (int i = 0; i < nv; ++i) {
                    W32(d + 4 + 4 * i, corner());
                }
                uint32_t f = d + 4 + 4 * nv;
                for (int i = 0; i < nf; ++i) {
                    W32(f + 4 * i,
                        rnd(nv + 1 - 1) | rnd(nv ? nv : 1) << 8 | rnd(nv ? nv : 1) << 16
                            | rnd(256) << 24);
                }
                for (int i = 0; i < nq; ++i) {
                    W8(f + 4 * nf + i, rnd(nv ? nv : 1));
                }
                data += 0x80;
            }
        }
    }
    // The mobys' grid and lists.
    for (int y = 4; y < 9; ++y) {
        for (int x = 4; x < 9; ++x) {
            uint32_t e = 0x00201D60 + 4 * x + 256 * y, n = rnd(4) ? rnd(3) : 0;
            uint32_t slot = (y - 4) * 5 + (x - 4);
            W16(e, slot);
            W8(e + 2, n);
            for (uint32_t i = 0; i < n; ++i) {
                W16(0x00205D60 + 32 * slot + 2 * i, rnd(6));
            }
        }
    }
    for (int i = 0; i < 8; ++i) {
        W32(tags + 8 * i, rnd(2) ? 0x500 + rnd(6) : 0);
    }
    for (int m = 0; m < 6; ++m) {
        uint32_t o = mobys + 0x100 * m, s = meshes + 0x2000 * m;
        float x = c + rndf(-1, 1), y = c + rndf(-1, 1), z = c + rndf(-1, 1);
        vec_at(o, x * 1024, y * 1024, z * 1024, rndf(500, 8000));
        vec_at(o + 0x10, x, y, z, 1);
        WF(o + 0x2C, rndf(0.8f, 1.2f));
        W32(o + 0x98, rnd(10) ? s : 0);
        W32(o + 0x9C, rnd(4) ? rnd(16) : 0x80000000u | rnd(16));
        W32(o + 0xA0, rnd(8) ? 0 : 8);
        W32(o + 0xAC, 0x500 + m);
        vec_at(o + 0xC0, 1, rndf(-0.1f, 0.1f), 0, 0);
        vec_at(o + 0xD0, 0, 1, rndf(-0.1f, 0.1f), 0);
        vec_at(o + 0xE0, rndf(-0.1f, 0.1f), 0, 1, 0);
        int np = rnd(6), nv = 4 + 2 * rnd(4), nf = rnd(3) ? 1 + rnd(6) : 0;
        int vbytes = rnd(4) ? 8 * nv : 0;
        W16(s, rnd(3) ? 8 : 0);
        W16(s + 2, rnd(3) ? 8 : 0);
        W32(s + 4, 0x20 * np);
        W32(s + 8, 4 * nf);
        W32(s + 0xC, vbytes);
        for (int i = 0; i < np; ++i) {
            uint32_t p = s + 0x10 + 0x20 * i;
            int type = rnd(4);
            vec_at(
                p + 0x10, rndf(-2000, 2000), rndf(-2000, 2000), rndf(-2000, 2000), rndf(100, 2000)
            );
            W8(p, type);
            W16(p + 2, rnd(4) | (i == np - 1 ? 0x8000 : 0));
            if (type == 2) {
                W32(p + 4, rnd(8));
            } else if (type == 3) {
                WF(p + 4, rndf(100, 3000));
            } else {
                W16(p + 4, rnd(8));
                W16(p + 6, rnd(8));
            }
            WF(p + 0xC, rndf(100, 2000));
        }
        uint32_t v = s + 0x10 + 0x20 * np;
        for (int i = 0; i < nv + 2; ++i) {
            for (int k = 0; k < 3; ++k) {
                W16(v + 8 * i + 2 * k, (int)rnd(6001) - 3000);
            }
            W16(v + 8 * i + 6, rnd(0x10000));
        }
        uint32_t f = v + vbytes;
        for (int i = 0; i <= nf; ++i) {
            W32(f + 4 * i, rnd(nv) | rnd(nv) << 8 | rnd(nv) << 16 | rnd(256) << 24);
        }
    }
    for (int i = 0; i < 0x4000; i += 16) {
        vec_at(cache + i, rndf(-2000, 2000), rndf(-2000, 2000), rndf(-2000, 2000), 1);
    }
    for (int i = 0; i < 8; ++i) {
        vec_at(0x70000000 + 16 * i, rndf(-2000, 2000), rndf(-2000, 2000), rndf(-2000, 2000), 1);
    }
    vec_at(pos, c + rndf(-1, 1), c + rndf(-1, 1), c + rndf(-1, 1), 1);
    if (!rnd(30)) {
        WF(pos, rndf(-2, 1100));
    }
    float r = rnd(20) ? rndf(0.1f, 3) : rndf(-1, 12);
    a[0] = pos;
    a[1] = (rnd(4) ? 0 : 1) | (rnd(5) ? 0 : 2) | (rnd(2) ? 0 : 4) | (rnd(3) ? 0 : 0x10)
           | (rnd(4) ? 0 : 0x20) | (rnd(3) ? 0 : 0x40) | (rnd(5) ? 0 : 0x80) | rnd(32) << 8;
    a[2] = rnd(2) ? mobys + 0x100 * rnd(6) : 0;
    if (!rnd(25)) {
        // More touches than the buffer holds: 600 faces of one big triangle in one moby.
        uint32_t s = meshes, f = s + 0x10 + 8 * 4;
        W32(mobys + 0x98, s);
        W32(mobys + 0x9C, 0);
        W32(mobys + 0xA0, 0);
        vec_at(mobys, c * 1024, c * 1024, c * 1024, 8000);
        vec_at(mobys + 0x10, c, c, c, 1);
        W16(s, 0);
        W16(s + 2, 0);
        W32(s + 4, 0);
        W32(s + 8, 4 * 600);
        W32(s + 0xC, 8 * 4);
        const int v[4][3] = {{-6000, -6000, 0}, {6000, -6000, 0}, {0, 6000, 0}, {0, 0, 0}};
        for (int i = 0; i < 4; ++i) {
            for (int k = 0; k < 3; ++k) {
                W16(s + 0x10 + 8 * i + 2 * k, v[i][k]);
            }
        }
        for (int i = 0; i <= 600; ++i) {
            W32(f + 4 * i, 1 << 8 | 2 << 16);
        }
        W16(0x00201D60 + 4 * 6 + 256 * 6, 12);
        W8(0x00201D60 + 4 * 6 + 256 * 6 + 2, 1);
        W16(0x00205D60 + 32 * 12, 0);
        vec_at(pos, c, c, c + 0.5f, 1);
        a[1] = 0x51;
        a[2] = 0;
        r = 3;
    }
    memcpy(&a[3], &r, 4);
}

#define SEED(a) seed(a)
