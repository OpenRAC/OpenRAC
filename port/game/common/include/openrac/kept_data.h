/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Results that host code may keep between runs because they are slow to work out again
 * (program/kept_data.cpp), such as the ways through a map for the bots. They are files in the
 * port's cache folder: one that is gone or old is worked out again. */
#ifndef OPENRAC_KEPT_DATA_H
#define OPENRAC_KEPT_DATA_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Reads the kept data `name` into `out`, `most` bytes at most. Returns its size, or 0 when there is
 * none or it is larger. `name` is letters, digits, '-' and '_'. */
size_t openrac_kept_data_read(const char* name, void* out, size_t most);

/* Keeps `size` bytes under `name`, in place of older ones. A reader never sees half of them.
 * Returns 0 when the system refuses. */
int openrac_kept_data_write(const char* name, const void* data, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* OPENRAC_KEPT_DATA_H */
