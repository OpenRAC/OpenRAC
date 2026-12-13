/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * guest.h from C, the way translated game code uses it. */
#include "openrac/guest.h"

/* A local whose address the game takes lives in a frame on the game stack;
 * the frame is given back when the function returns. */
gaddr test_frame_address(gaddr* sp_inside) {
    GFRAME(frame, 24);
    GREF(int, frame + 4) = 7;
    *sp_inside = openrac_guest_sp;
    return frame;
}

/* Returns the guest address of a string literal the game would read. */
gaddr test_string(void) {
    return GSTR("ratchet");
}

/* Returns `a` plus `b`: the host function registered at a guest address. */
static int add(int a, int b) {
    return a + b;
}

/* The one function the test registers, at the start of the executable's range. */
static const openrac_fn_entry k_functions[] = {
    {0x00100000u, (openrac_host_fn)add, "add"},
};

/* Registers `add` with the executable's overlay. */
void test_register(void) {
    openrac_guest_register(OPENRAC_OVERLAY_EXE, k_functions, 1);
}

/* Calls the host function registered at guest address `fn` with `a` and `b`. */
int test_call(gaddr fn, int a, int b) {
    return GFN(int (*)(int, int), fn)(a, b);
}
