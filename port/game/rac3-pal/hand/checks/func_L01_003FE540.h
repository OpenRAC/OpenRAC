// SPDX-License-Identifier: GPL-3.0-or-later
// vf25-vf29 w start random on both sides (the C keeps them in a static at 0x01EA0000); a face, edge or point and a sweep near it.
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
    uint32_t t = arena(16) + 0x8000, from = arena(16) + 0x100, to = from + 0x10;
    int kind = rnd(3);
    float s = rnd(2) ? 1.0f : -1.0f;
    vec_at(t, rndf(-2, 2), rndf(-2, 2), rndf(-1, 1), rndf(0, 1));
    vec_at(t + 0x10, rndf(-2, 2) + 2 * s, rndf(-2, 2), rndf(-1, 1), 0);
    vec_at(t + 0x20, rndf(-2, 2), rndf(-2, 2) + 2 * s, rndf(-1, 1), 0);
    vec_at(
        t + 0x30, rndf(-0.3f, 0.3f), rndf(-0.3f, 0.3f), rndf(0.5f, 2), kind == 0 ? rndf(0.5f, 4) : 0
    );
    if (kind == 2) {
        W32(t + 0x10, 0);
        W32(t + 0x14, 0);
    }
    W32(t + 0xC, rnd(0x2000));
    W32(t + 0x1C, rnd(100));
    vec_at(from, rndf(-3, 3), rndf(-3, 3), rndf(-1, 5), 1);
    vec_at(to, rndf(-3, 3), rndf(-3, 3), rndf(-5, 2), 1);
    float r = rndf(0.05f, 2), l = rnd(4) ? 1.0f : rndf(0, 1);
    a[0] = from;
    a[1] = to;
    memcpy(&a[2], &r, 4);
    memcpy(&a[3], &l, 4);
    a[4] = t;
}

#define SEED(a) seed(a)
