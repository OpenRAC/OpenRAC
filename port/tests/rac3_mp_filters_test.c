/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * LIST2's public suffix and the fixed-width Medius password fields.
 */
#undef NDEBUG
#include <assert.h>

#include "mp_filters.h"

int main(void) {
    uint8_t row[79] =
        {1, 2, 3, 4, MP_LOCKED | MP_FULL | MP_VOICE, 1, 2, 31, 63, 0, 87, 1, 4, 0, 64};
    memset(row + 15, 'a', 64);
    mp_listing out;
    for (size_t n = 0; n < sizeof row; ++n) {
        assert(!mp_listing_read(&out, row, n));
    }
    assert(mp_listing_read(&out, row, sizeof row) == sizeof row);
    assert(out.revision == 0x01020304 && out.flags == 7 && out.phase && out.reserved == 2);
    assert(out.host_ms == 87 && out.latency_ms == 260 && strlen(out.host_key) == 64);
    row[78] = 'g';
    assert(!mp_listing_read(&out, row, sizeof row));
    row[14] = 63;
    assert(!mp_listing_read(&out, row, sizeof row));
    memset(row + 9, 255, 6);
    assert(mp_listing_read(&out, row, sizeof row) == 15);
    assert(!out.host_key[0] && out.latency_ms == -1 && out.host_ms == -1);
    row[7] = 0;
    assert(!mp_listing_read(&out, row, sizeof row));

    char secret[33];
    memset(row, 'x', sizeof row);
    mp_password_read(secret, row);
    assert(strlen(secret) == 32);
    row[1] = 0;
    mp_password_read(secret, row);
    assert(!strcmp(secret, "x"));
    return 0;
}
