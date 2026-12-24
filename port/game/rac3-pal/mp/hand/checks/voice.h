// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* The voice codec's routines of mp_core_184C60.c, mp_core_185180.c and mp_core_185320.c. */
static void seed_(uint32_t* a) {
    switch (ENTRY) {
        case 0x00184C60:
        case 0x00184C80:
            a[0] = fbits(rndf(-40, 40));
            break;
        case 0x00184F30:  // even sizes that reach past the first quadword, as retail's loop needs
            a[0] = 0x01810000u + 2 * rnd(16);
            a[2] = 32 + 2 * rnd(200);
            break;
        case 0x00184FF8: {
            const uint32_t step = 2u << rnd(4);
            a[0] = 0x01810000u + step * rnd(16);
            a[1] = 0x01820000u + step * rnd(16);
            a[2] = 2 + 2 * rnd(rnd(2) ? 12 : 200);
            break;
        }
        case 0x00185108:
            a[0] = 0x01810000u + 16 * rnd(16);
            a[1] = 0x11004000u + 16 * rnd(64);
            a[2] = 16 * rnd(150);
            break;
        case 0x00185180:  // seeds from 1 to 2, and few enough phases to start and end inside a quadword
            a[0] = 0x01810000u + 4 * rnd(16);
            a[1] = a[0] + 4 * rnd(rnd(2) ? 9 : 101);
            a[2] = 0x01820000u + 16 * rnd(16);
            a[3] = fbits(rnd(4) ? 6.28318548f : rndf(0, 10));
            for (uint32_t i = 0; i < 4; ++i) {
                W32(a[2] + 4 * i, 0x3F800000u | rnd(0x800000));
            }
            break;
        case 0x00185320: {  // peaks in order, the last past every bin
            const uint32_t peaks = 0x01810000u, energy = 0x01820000u, table = 0x01830000u;
            uint32_t bin = 0;
            for (uint32_t i = 0; i < 300; ++i) {
                bin += 1 + rnd(rnd(2) ? 3 : 20);
                W32(peaks + 4 * i, i < 299 ? bin : 100000);
                WF(energy + 4 * i, rndf(0, 100));
                WF(table + 4 * i, rndf(0, 1));
            }
            a[0] = fbits(rndf(10, 80));
            a[1] = peaks;
            a[3] = energy;
            a[4] = rnd(8) ? 20 + rnd(110) : rnd(4);
            a[5] = fbits(rndf(0, 2));
            W32(0x002409A0, table);
            break;
        }
        case 0x00185480:
            for (uint32_t i = 0; i < 2; ++i) {
                a[i] = 0x01810000u + 0x1000 * i + 4 * rnd(8);
                for (uint32_t k = 0; k < 200; ++k) {
                    WF(a[i] + 4 * k, rndf(-100, 100));
                }
            }
            a[2] = rnd(180);
            break;
        default:
            break;
    }
}

#define SEED(a) seed_(a)
