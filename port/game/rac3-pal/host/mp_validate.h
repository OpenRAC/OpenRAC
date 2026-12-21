/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors */
#ifndef OPENRAC_RAC3_MP_VALIDATE_H
#define OPENRAC_RAC3_MP_VALIDATE_H

#include <stddef.h>
#include <stdint.h>

/* Body excludes the kind and optional send flags. No guest memory reads. */
int mp_validate_body(int kind, int flags, const uint8_t* body, size_t bytes, int width);

/* The caller has checked the body and resolved the session in FIFO order. */
int mp_validate_sender(int kind, const uint8_t* body, size_t bytes, int client, int host);
int mp_validate_unit_class(int map, int id);
#endif
