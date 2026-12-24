// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A few shots of the row, what the line in front of each hits and who stands near the hit. */
static uint32_t mixed_(uint32_t n) {
    uint64_t x = next64() * 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 32)) * 0xD1342543DE82EF95ull;
    return static_cast<uint32_t>((x >> 33) % n);
}

static void seed_(uint32_t* a) {
    const uint32_t self = 0x01810000u, state = 0x01820000u, shots = 0x01830000u, hit = 0x01840000u, health = 0x01850000u;
    const uint32_t count = 1 + mixed_(4);
    /* A blow is made in a local variable nothing has set: only the first shot can meet it, in an even stack. */
    for (uint32_t p = kStackLow; p < kStack; p += 4) {
        W32(p, 0);
    }
    a[0] = self, W32(self + 0x68, state), W32(state + 0x44, count), W32(state + 0x48, mixed_(35)), W32(state + 0x68, mixed_(3) == 0);
    W32(0x001DC5C4u, shots);
    for (uint32_t i = 0; i < 35; i++) {
        const uint32_t e = shots + 0x40 * i;
        for (uint32_t k = 0; k < 0x30; k += 4) {
            WF(e + k, rndf(-90, 90));
        }
        W32(e + 0x34, mixed_(4) == 0), W32(e + 0x38, mixed_(3) - 1);
    }
    for (uint32_t k = 0; k < 4; k++) {
        WF(self + 0x10 + 4 * k, rndf(-90, 90)), WF(0x001EAA20u + 4 * k, rndf(-90, 90)), WF(0x001EAA40u + 4 * k, rndf(-1, 1));
    }
    W32(0x001EAA18u, mixed_(5) ? hit : 0), W32(hit + 0x24, hit + 0x200), W8(hit + 0x246, mixed_(2) ? 5 : 0);
    W16(hit + 0x34, mixed_(3) ? 0x1000 : 0), W16(hit + 0xAA, mixed_(9999)), W16(hit + 0xB2, mixed_(64)), W16(hit + 0xB6, mixed_(64));
    WF(health, rndf(-1, 40)), W8(health + 0xE, count == 1 && mixed_(2) ? 3 : 0);
    W8(0x001A4BE0u + 0x25C0 + 0x11, 0), W32(0x001A4BE0u + 0x25C0, 0x01860000u), W8(0x001425D1u, mixed_(8));
    W32(0x00142698u, mixed_(5000)), W32(0x001D545Cu, mixed_(36));
    for (uint32_t i = 0; i < 4; i++) {
        W32(0x001EEA80u + 4 * i, mixed_(4) ? 0x01870000u + 0x100 * i : 0x01860000u);
        WF(0x01870010u + 0x100 * i, rndf(-90, 90)), W16(0x018700AAu + 0x100 * i, mixed_(9999));
    }
    for (uint32_t i = 0; i < 0x200; i++) {
        W8(0x001BBE90u + 1024 * (mixed_(36)) + i, mixed_(256));
    }
    for (uint32_t i = 0; i < 256; i++) {
        W8(0x002C5600u + 240 * i + 1, mixed_(8)), WF(0x002C5600u + 240 * i + 0x6C, rndf(0, 40)), WF(0x002C5600u + 240 * i + 0x70, rndf(0, 40));
    }
}

static uint32_t returns_(uint32_t at, char kind) {
    static const uint32_t rolls[] = {0, 7, 11, 21, 22, 77, 154, 5};
    if (kind == 'f') {
        return fbits(rndf(-3, 3));
    }
    return at == 0x13D3E0u ? rolls[mixed_(8)] : at == 0x443828u ? (mixed_(6) ? 0x01850000u : 0) : mixed_(4);
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) returns_(at, kind)
