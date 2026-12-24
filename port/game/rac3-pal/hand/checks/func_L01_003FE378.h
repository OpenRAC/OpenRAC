// SPDX-License-Identifier: GPL-3.0-or-later
// vf25-vf29 w start random on both sides (the C keeps them in a static at 0x01EA0000); triangles, segment and count are sane.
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
    uint32_t tris = arena(16) + 0x8000, from = arena(16) + 0x100, to = from + 0x10;
    int n = rnd(9);
    W32(0x001DFC08, tris);
    for (int i = 0; i < 8; ++i) {
        uint32_t t = tris + 0x40 * i;
        float z = rndf(-2, 2), s = rnd(2) ? 4.0f : -4.0f;
        vec_at(t, -3 + rndf(-1, 1), -3 + rndf(-1, 1), z, rndf(0, 3));
        vec_at(t + 0x10, s > 0 ? -3 : 6, s > 0 ? 6 : -3, z + rndf(-1, 1), 0);
        vec_at(t + 0x20, s > 0 ? 6 : -3, s > 0 ? -3 : 6, z + rndf(-1, 1), 0);
        vec_at(
            t + 0x30,
            rndf(-0.3f, 0.3f),
            rndf(-0.3f, 0.3f),
            rnd(6) ? rndf(0.5f, 2) : -1,
            rnd(8) ? rndf(0.5f, 4) : 0
        );
        W32(t + 0xC, rnd(0x2000));
        W32(t + 0x1C, rnd(100));
    }
    vec_at(from, rndf(-2, 2), rndf(-2, 2), rndf(1, 5), 1);
    vec_at(to, rndf(-2, 2), rndf(-2, 2), rndf(-5, 1), 1);
    a[0] = from;
    a[1] = to;
    a[3] = n;
    if (rnd(4)) {
        float r = rndf(0, 1.5f);
        memcpy(&a[2], &r, 4);
    }
}

#define SEED(a) seed(a)
