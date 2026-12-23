/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Server measurements shared by the scoreboard and the roster. */
#pragma once

#include "mp_net_internal.h"
#include "openrac/game_host.h"

/* Accept a complete TIME extension. Sessions that left during transit are harmless. */
static inline int mp_score_pings(reader r) {
    if (!r.n) {
        return 0;
    }
    const int count = mp_net_rd_u8(&r);
    if (!count || count > 24 || r.n != 6u * (unsigned)count) {
        return 0;
    }
    int32_t sessions[24];
    int samples[sizeof openrac_online.members / sizeof openrac_online.members[0]] = {0};
    for (int i = 0; i < count; ++i) {
        const int32_t session = mp_net_rd_i32(&r);
        const int ms = mp_net_rd_u16(&r);
        if (session <= 0 || (ms > 10000 && ms != 65535)) {
            return 0;
        }
        for (int j = 0; j < i; ++j) {
            if (sessions[j] == session) {
                return 0;
            }
        }
        sessions[i] = session;
        for (int j = 0; j < openrac_online.count; ++j) {
            if (openrac_online.members[j].session == session) {
                samples[j] = ms == 65535 ? 0 : ms + 1;
            }
        }
    }
    for (int i = 0; i < openrac_online.count; ++i) {
        openrac_online.members[i].ping_ms_plus_one = samples[i];
    }
    return 1;
}
