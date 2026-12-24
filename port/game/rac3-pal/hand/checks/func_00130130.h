/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A matrix, an angle and the sine series' coefficients. */
#define SEED(a)                                                                                    \
    do {                                                                                           \
        const float k[4] = {2.601887e-06f, -1.9807414e-04f, 8.3330255e-03f, -1.6666567e-01f};      \
        for (int i = 0; i < 4; i++)                                                                \
            WF(0x1415B0 + 4 * i, k[i]);                                                            \
        for (int i = 0; i < 16; i++)                                                               \
            WF((a)[1] + 4 * i, rndf(-10, 10));                                                     \
    } while (0)
