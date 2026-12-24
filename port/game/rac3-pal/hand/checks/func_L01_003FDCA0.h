// SPDX-License-Identifier: GPL-3.0-or-later
// vf25-vf29 w start random on both sides (the C keeps them in a static at 0x01EA0000); a mesh list of groups around the sphere, sometimes more than 64 touched faces.
static uint32_t tri_at;

template <typename Registers>
static void w_lanes(uint8_t* ram, const Registers& vf) {
    for (int k = 0; k < 5; ++k) {
        memcpy(
            ram + 0x01EA0000u + 4 * k, reinterpret_cast<const uint8_t*>(vf[25 + k].data()) + 12, 4
        );
    }
}

static void w_start() {
    for (int k = 0; k < 5; ++k) {
        WF(0x01EA0000u + 4 * k, rndf(-8, 8));
    }
}

#define VU0_BEFORE(vf)                                                                             \
    w_start();                                                                                     \
    for (int k = 0; k < 5; ++k)                                                                    \
    memcpy(                                                                                        \
        reinterpret_cast<uint8_t*>(vf[25 + k].data()) + 12,                                        \
        openrac_guest_base + 0x01EA0000u + 4 * k,                                                  \
        4                                                                                          \
    )
#define AFTER_DISC(ram, vf) w_lanes(ram, vf)

static void vec_at(uint32_t at, float x, float y, float z, float w) {
    WF(at, x);
    WF(at + 4, y);
    WF(at + 8, z);
    WF(at + 12, w);
}

static void seed(uint32_t* a) {
    uint32_t list = arena(16) + 0x8000, data = arena(16) + 0x10000, pos = arena(16) + 0x100;
    uint32_t out = arena(16) + 0x6000;
    const int c = 6400;
    int big = rnd(5) == 0;
    int n = big ? 2 : rnd(5);
    W32(0x001DFC00, rnd(12) ? list : 0);
    W32(0x001DFC04, R32(0x001DFC00));
    W32(list, n);
    for (int g = 0; g < n; ++g) {
        uint32_t e = list + 0x10 + 16 * g, d = data + 0x2000 * g;
        int verts = 4 + 2 * rnd(6), faces = big ? 90 + rnd(100) : 1 + rnd(12);
        int far = rnd(5) == 0 ? 2000 : 0;
        W16(e, c + far + (int)rnd(65) - 32);
        W16(e + 2, c + (int)rnd(65) - 32);
        W16(e + 4, c + (int)rnd(65) - 32);
        W16(e + 6, 100 + rnd(400));
        W8(e + 8, faces);
        W16(e + 10, verts);
        W32(e + 12, d);
        for (int i = 0; i < verts; ++i) {
            for (int k = 0; k < 3; ++k) {
                W16(d + 8 * i + 2 * k, c + (int)rnd(big ? 101 : 401) - (big ? 50 : 200));
            }
            W16(d + 8 * i + 6, rnd(0x10000));
        }
        uint32_t f = d + 8 * verts;
        for (int i = 0; i <= faces; ++i) {
            W32(f + 4 * i, rnd(verts) | rnd(verts) << 8 | rnd(verts) << 16 | rnd(256) << 24);
        }
    }
    WF(pos, 100 + rndf(-1, 1));
    WF(pos + 4, 100 + rndf(-1, 1));
    WF(pos + 8, 100 + rndf(-1, 1));
    WF(pos + 12, 1);
    float r = big ? rndf(2, 4) : rndf(0.1f, 3);
    a[0] = pos;
    a[1] = rnd(2) ? out + 0x1000 : 0;
    memcpy(&a[2], &r, 4);
}

#define SEED(a) seed(a)
