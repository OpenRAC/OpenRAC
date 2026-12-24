/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A sphere, a view near the identity and small clip vectors, so that all three answers occur. */
#define SEED(a)                                                                                    \
    do {                                                                                           \
        for (int i = 0; i < 3; i++) {                                                              \
            WF((a)[0] + 4 * i, rndf(-10, 10));                                                     \
            WF((a)[1] + 0x30 + 4 * i, rndf(-1, 1));                                                \
            for (int j = 0; j < 4; j++)                                                            \
                WF((a)[1] + 16 * i + 4 * j, i == j ? 1.0f : rndf(-0.1f, 0.1f));                    \
        }                                                                                          \
        WF((a)[0] + 12, rndf(0, 2));                                                               \
        for (int i = 0; i < 4; i++) {                                                              \
            WF(0x25D980 + 4 * i, rndf(0.5f, 2));                                                   \
            WF(0x25D990 + 4 * i, rndf(0.5f, 4));                                                   \
            WF(0x25D9A0 + 4 * i, rndf(0.5f, 2));                                                   \
        }                                                                                          \
        WF(0x25D9B0, rndf(2048, 16384));                                                           \
        WF(0x25D9B4, rndf(0, 2048));                                                               \
    } while (0)
