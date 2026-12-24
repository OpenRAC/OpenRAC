// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// The vector registers the function stores or keeps without setting them are 0, as the C has them;
// the vectors are floats, some of them zero or the same one.
#define VU0_BEFORE(vf)           \
    for (int k = 1; k < 32; ++k) \
    memset(reinterpret_cast<uint8_t*>(vf[k].data()), 0, 16)

inline void unset_vectors(uint32_t* a) {
    for (uint32_t i = 1; i < 4; ++i) {
        if (a[i] >= kArena && a[i] < kArena + kArenaBytes) {
            a[i] = rnd(12) ? a[i] : a[rnd(i)];
            const bool none = rnd(8) == 0;

            for (uint32_t at = 0; at < 16; at += 4) {
                W32((a[i] & ~15u) + at, none ? 0 : pick_float());
            }
        }
    }
}

#define SEED(a) unset_vectors(a)
