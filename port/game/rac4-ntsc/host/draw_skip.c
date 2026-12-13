/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * A draw pass the port does not run yet.
 *
 * func_00470B38 (hand-written assembly; the levels' copy is func_L00_005E4560) walks a list of
 * draw entries: for each one func_0046E2F0 and func_0043FC30 build VIF packets on the scratchpad
 * with VU0 microprograms from microcode blocks uploaded on demand (vcallms 0x0, 0xA40), which the
 * port does not have. func_0043FC30 returns the next entry; as a stub it returned 0 and the loop
 * read guest address 0 for ever (the level loader hung at frame ~1200 once 0xB58 was native).
 * Until those microprograms are translated the pass draws nothing. */
#include "openrac/guest.h"

void func_00470B38(int a0, int a1, int a2, int a3, int a4, int a5) {
    (void)a0, (void)a1, (void)a2, (void)a3, (void)a4, (void)a5;
}

void func_L00_005E4560(int a0, int a1, int a2, int a3, int a4, int a5) {
    (void)a0, (void)a1, (void)a2, (void)a3, (void)a4, (void)a5;
}
