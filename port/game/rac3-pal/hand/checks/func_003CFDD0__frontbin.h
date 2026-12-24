// SPDX-License-Identifier: GPL-3.0-or-later
// A few lists of spheres around a camera looking along z; the C's VU0 registers are its static at 0x01EA0000.
static void vis_seed() {
    uint32_t e = arena(16) + 0x40000;
    int lists = rnd(4);
    for (int l = 0; l < 4; l++) {
        int n = rnd(12);
        W32(0x70003400 + 8 * l, l < lists ? e : 0);
        W32(0x70003404 + 8 * l, n);
        for (int i = 0; i < n; i++, e += 16) {
            WF(e, (float)(rnd(400) - 200));
            WF(e + 4, (float)(rnd(400) - 200));
            WF(e + 8, (float)(rnd(600) - 100));
            W16(e + 12, rnd(50));
            W8(e + 14, rnd(6));
            W8(e + 15, rnd(16));
        }
    }
    W32(0x70003400 + 32, 0);
}

template <typename Registers>
static void vis_registers(uint8_t* ram, Registers& vf) {
    static const int kView[] = {24, 26, 28, 29, 30, 31};
    for (int k = 0; k < 6; ++k) {
        for (int c = 0; c < 4; ++c) {
            float f = k == 0   ? 1.0f
                      : k == 1 ? 1.4f
                      : k == 2 ? (float)(rnd(21) - 10)
                               : (c == k - 3 ? 1.0f : (rnd(8) - 4) / 64.0f);
            uint32_t u;
            memcpy(&u, &f, 4);
            vf[kView[k]][c] = u;
        }
        memcpy(ram + 0x01EA0000u + 16 * k, vf[kView[k]].data(), 16);
    }
}

#define SEED(a) vis_seed()
#define VU0_BEFORE(vf) vis_registers(openrac_guest_base, vf)
