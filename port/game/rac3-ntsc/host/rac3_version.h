/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * NTSC-U's (SCUS-97353) addresses for the shared host C (port/game/rac3-pal/host, written with PAL's,
 * rac3-pal/host/rac3_version.h): this folder is first on the NTSC-U program's include path, so the
 * shared C reads this one. Each RAC3_ADDR(0x...u) and RAC3_LADDR(level, 0x...u) is NTSC-U's value from rac3_addresses.h, written by
 * port/trespasser/translator/match/release_carry_rac3.py. */
#ifndef OPENRAC_RAC3_VERSION_H
#define OPENRAC_RAC3_VERSION_H

/* The release the shared host C is built for here. */
#define RAC3_NTSC 1

/* Each macro turns PAL's address into the name of NTSC-U's value in rac3_addresses.h. */
#define RAC3_ADDR(a) RAC3_ADDR_##a
#define RAC3_LADDR(level, a) RAC3_LADDR_##level##_##a
#define RAC3_MADDR(a) RAC3_MADDR_##a
/* The boot executable SYSTEM.CNF starts, which leaving multiplayer starts again. */
#define RAC3_BOOT_FILE "SCUS_973.53"
/* The game's folder on the memory card (measured: the folder the game makes on a fresh card). */
#define RAC3_SAVE_FOLDER "BASCUS-97353RATCHET"

/* Frontbin's program-record entry; the boot front-end function is at 0x00381280 (measured). */
#define RAC3_FRONTBIN_ENTRY 0x0037D200u

#include "rac3_addresses.h"

#endif /* OPENRAC_RAC3_VERSION_H */
