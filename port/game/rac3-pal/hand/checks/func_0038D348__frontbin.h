/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Angles in [-4, pi], below -pi to fold the cosine at the second argument, some of them zero. */
#define SEED(a)                                                                                    \
    do {                                                                                           \
        for (int i = 0; i < 3; i++)                                                                \
            WF((a)[1] + 4 * i, rnd(4) ? rndf(-4.0f, 3.14159f) : 0.0f);                             \
    } while (0)
