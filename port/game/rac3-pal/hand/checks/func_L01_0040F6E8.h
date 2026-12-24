/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A sphere and a view near the identity, with radii large enough to fill the whole fade. */
#define SEED(a)                                                                                    \
    do {                                                                                           \
        for (int i = 0; i < 32; i++)                                                               \
            WF(0x1E7800 + 4 * i, 0.0f);                                                            \
        for (int i = 0; i < 3; i++) {                                                              \
            for (int j = 0; j < 3; j++)                                                            \
                WF(0x1E7800 + 16 * i + 4 * j, i == j ? 1.0f : rndf(-0.1f, 0.1f));                  \
            WF(0x1E7830 + 4 * i, rndf(-1, 1));                                                     \
            WF((a)[0] + 4 * i, rndf(-10, 10));                                                     \
        }                                                                                          \
        WF(0x1E783C, rndf(0.5f, rnd(4) ? 2.0f : 1000.0f));                                         \
        WF((a)[0] + 12, rndf(0, 2));                                                               \
        for (int i = 0; i < 3; i++) {                                                              \
            WF(0x1E7840 + 4 * i, rndf(0.5f, 2));                                                   \
            WF(0x1E7850 + 4 * i, rndf(0.5f, 4));                                                   \
            WF(0x1E7860 + 4 * i, rndf(0.5f, 2));                                                   \
        }                                                                                          \
        WF(0x1E7870, rndf(2, 16000));                                                              \
        WF(0x1E7874, rndf(0, 4));                                                                  \
        a[2] = fbits(rndf(0, rnd(4) ? 100.0f : 30000.0f));                                         \
    } while (0)
