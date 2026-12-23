/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Game link state for the online menu. Read it on the game thread.
 */
#ifndef OPENRAC_RAC3_MP_CONNECTION_H
#define OPENRAC_RAC3_MP_CONNECTION_H

#include <stdint.h>

typedef struct {
    int server_ms, host_ms;
    uint64_t received, missing;
    double loss_percent;
    int udp, running, bound, state_relay, state_healthy;
    int tls;
    char protocol[24], certificate[65], server_key[65];
} mp_connection_info;

/* Read live round trips and inbound UDP totals. Unknown latencies and loss are -1. */
mp_connection_info mp_connection(void);

/* Remaining seconds round up. A normal connected session reports zero. */
typedef struct {
    int reconnecting, seconds_left;
} mp_reconnect_state;

/* Return the state of the 120 second automatic retry. */
mp_reconnect_state mp_reconnect(void);
/* Stop retrying and release the local room on the next pump. */
void mp_reconnect_cancel(void);

#endif
