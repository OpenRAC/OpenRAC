// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// Seeds for the sky routines: the packet, the sky and its textures, the indices and vertices in the arena.
static void sky_seed(uint32_t* a) {
    uint32_t pkt = arena(16) + 0x40000, sky = arena(16) + 0x60000, tex = sky + 0x100;
    W32(0x001DA050, pkt);
    W32(0x001DA5F0, sky);
    W32(sky + 0x10, tex);
    W32(sky + 0x14, sky + 0x2000);
    for (int i = 0; i < 256; ++i) {
        uint32_t e = tex + 16 * i;
        if (rnd(2)) {
            W32(e, 0);
            W32(e + 4, 0);
        }
        W16(e + 8, rnd(200));
        W16(e + 10, rnd(200));
        W16(e + 12, 3 + rnd(8));
        W16(e + 14, 3 + rnd(8));
    }
    W32(0x001D9BFC, rnd(20));
    W32(0x001D4BB0, rnd(2) ? 0x200000 + 256 * rnd(100) : rnd(0x7fffffff));
}

static void idx_seed(uint32_t at, uint32_t verts, int n) {
    for (int i = 0; i <= n; ++i) {
        W32(at + 4 * i, (rnd(4) << 24) | rnd(0x1000000));
    }
    for (int i = 0; i < 256; ++i) {
        W8(verts + 16 * i + 15, rnd(2) ? 0 : rnd(4) ? rnd(64) : 0x80 + rnd(64));
    }
}

// The C keeps the sky's VU0 registers in a static struct, which the harness puts at 0x01EA0000: both sides start
// with the registers there, and the disc's last ones go there to be compared (vf24: only its low half is ever read).
static const int kSkyRegisters[] = {20, 21, 22, 23, 26, 27, 28, 29, 30, 31, 24};

template <typename Registers>
static void sky_registers(uint8_t* ram, const Registers& vf, size_t last) {
    for (int k = 0; k < 11; ++k) {
        memcpy(ram + 0x01EA0000u + 16 * k, vf[kSkyRegisters[k]].data(), k == 10 ? last : 16);
    }
}

#define VU0_BEFORE(vf) sky_registers(openrac_guest_base, vf, 16)
#define AFTER_DISC(ram, vf) sky_registers(ram, vf, 8)
