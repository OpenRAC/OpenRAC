/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/* Exchanges the two mobys of part_spawn_sparks_between_mobys (NTSC-U v1.01's 0x003ADCD8), so that
 * each spark leaves from a random one of the two. `x` and `y` are the addresses of its two
 * parameters. The decompilation does it with quadword moves in inline assembly, which exchange the
 * 16 bytes each parameter has on the console's stack; here a parameter is its 4 bytes alone. */
static __inline__ void swap16(void *x, void *y)
{
    int first = *(int *)x;

    *(int *)x = *(int *)y;
    *(int *)y = first;
}
