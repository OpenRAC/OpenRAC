/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * A small text file of the port's own in the player's data folder, for the games' C. */
#ifndef OPENRAC_DATA_FILE_H
#define OPENRAC_DATA_FILE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Reads the file `name` into `out` with a zero after it. Returns its length, 0 when there is none,
 * or -1 when it cannot be read or does not fit. */
int openrac_data_file_read(const char* name, char* out, size_t size);

/* Replaces the file `name` with `text`, whole or not at all. Returns 1, or 0 when it could not. */
int openrac_data_file_write(const char* name, const char* text);

#ifdef __cplusplus
}
#endif

#endif /* OPENRAC_DATA_FILE_H */
