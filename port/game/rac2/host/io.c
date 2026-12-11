/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Going Commando's file I/O entry points that the generated binding cannot
 * take: sceOpen (0x0011E0D8, libkernl's fileio client) is declared variadic
 * in the decompilation, as the library declares it; the mode is its only
 * optional argument. The shared replacement answers it.
 */
#include "openrac/game_lib.h"
#include "openrac/guest.h"
#include "rac2.h"

/* Opens the file at guest path `path` with `flags`; the optional mode is not read. */
int func_0011E0D8(gaddr path, int flags, ...) {
    return openrac_lib_sceOpen(path, flags);
}
