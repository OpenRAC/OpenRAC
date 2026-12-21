/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * RAC3 room policy. Only the server's public projection belongs in the browser.
 */
#ifndef OPENRAC_RAC3_MP_FILTERS_H
#define OPENRAC_RAC3_MP_FILTERS_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define MP_POLICY_VERSION 1
#define MP_LOCKED 1
#define MP_FULL 2
#define MP_VOICE 4
#define MP_HIDDEN 8
#define MP_TRUSTED 16
#define MP_PASSWORD_BYTES 32
#define MP_POLICY_KEYS 64

typedef struct {
    int32_t revision;
    int flags, phase, reserved, platforms, inputs;
    int host_ms, latency_ms;
    char host_key[65];
} mp_listing;

/* LIST2 follows the v1 advert with this exact public suffix. Validate lengths
 * before reading any field, including the optional public root key. */
static inline size_t mp_listing_read(mp_listing* out, const uint8_t* data, size_t size) {
    if (size < 15) {
        return 0;
    }
    const int len = data[13] << 8 | data[14];
    const size_t n = len == 0xFFFF ? 0 : (size_t)len;
    if ((n && n != 64) || size < 15 + n || (data[4] & ~31) || data[5] > 1 || data[6] > 24
        || !data[7] || data[7] > 31 || !data[8] || data[8] > 63) {
        return 0;
    }
    for (size_t i = 0; i < n; ++i) {
        const int c = data[15 + i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return 0;
        }
    }
    out->revision = (int32_t)((uint32_t)data[0] << 24 | data[1] << 16 | data[2] << 8 | data[3]);
    out->flags = data[4];
    out->phase = data[5];
    out->reserved = data[6];
    out->platforms = data[7];
    out->inputs = data[8];
    out->host_ms = (int16_t)(data[9] << 8 | data[10]);
    out->latency_ms = (int16_t)(data[11] << 8 | data[12]);
    memcpy(out->host_key, data + 15, n);
    out->host_key[n] = 0;
    return out->revision && out->host_ms >= -1 && out->latency_ms >= -1 ? 15 + n : 0;
}

/* All three disc forms use fixed buffers. A full field must not consume the
 * adjacent spectator password, host type or stack padding. */
static inline void mp_password_read(char out[33], const uint8_t* field) {
    size_t n = 0;
    while (n < MP_PASSWORD_BYTES && field[n]) {
        out[n] = (char)field[n];
        ++n;
    }
    out[n] = 0;
}

int mp_filters_secure(void);
int mp_filters_prompt(void);
unsigned mp_filters_keyboard_begin(void);
void mp_filters_keyboard_end(unsigned generation, const char* password);
void mp_filters_unlock(int32_t session, const char* password);
const mp_listing* mp_filters_listing(int32_t world);
const char* mp_filters_invitation(void);
int32_t mp_filters_code_world(const char* code);
int mp_filters_action(int32_t session, int action);
int mp_filters_kick(int32_t session);
int mp_filters_count(void);
unsigned mp_filters_actions(int32_t session);
const char* mp_filters_label(int32_t session, int action);

#endif
