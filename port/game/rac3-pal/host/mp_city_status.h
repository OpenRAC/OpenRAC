/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * City metadata for the game thread. Addresses and names live until the next list change. */
#ifndef OPENRAC_RAC3_MP_CITY_STATUS_H
#define OPENRAC_RAC3_MP_CITY_STATUS_H

#ifdef __cplusplus
extern "C" {
#endif

/* Lock is -1 without a reviewed sample. Zero milliseconds means no timing sample. */
typedef struct {
    const char* region;
    const char* name;
    const char* host;
    int port, players, locked, ping_ms;
} mp_city_status;

/* Count the cities in the current list, in display order. */
int mp_city_status_count(void);
/* Read a zero-based row. Returns zero if the list changed or the row is absent. */
int mp_city_status_read(int row, mp_city_status* result);

#ifdef __cplusplus
}
#endif
#endif
