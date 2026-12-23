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

    uint8_t modern[22] = {0, 0,  0,   1,   MP_VOICE, 0, 0, 5,   47, 0, 30,
                          0, 60, 255, 255, 2,        5, 0, 100, 2,  1, 3};
    for (size_t i = 0; i < sizeof modern; ++i) {
        assert(!mp_listing_decode(&out, modern, i, 1));
    }
    assert(mp_listing_decode(&out, modern, sizeof modern, 1) == sizeof modern);
    assert(out.host_platform == 2 && out.host_input == 5 && out.max_ping == 100);
    assert(out.voice_mode == 2 && out.denial == 3 && out.remove_idle);
    for (int i = 15; i < 22; ++i) {
        uint8_t before = modern[i];
        modern[i] = 255;
        if (i != 18) {
            assert(!mp_listing_decode(&out, modern, sizeof modern, 1));
        }
        modern[i] = before;
    }
    assert(mp_filter_inputs(1) == 47 && mp_filter_inputs(2) == 16);
    assert(mp_label_valid((const uint8_t*)"1234567890123456 #ABCD", 22));
    assert(!mp_label_valid((const uint8_t*)"12345678901234567", 17));
    assert(!mp_label_valid((const uint8_t*)"x\ny", 3));
    assert(!mp_label_valid((const uint8_t*)"", 0));
    assert(mp_advert_valid(1, 8, 2, 0, 1 << 3, 1, 8));
    assert(mp_advert_valid(1, 8, 2, 0, 16 << 3, 1, 8));
    assert(!mp_advert_valid(1, 8, 2, 0, 17 << 3, 1, 8));
    assert(!mp_advert_valid(1, 8, -1, 0, 8, 1, 8));
    assert(!mp_advert_valid(1, 255, 40, 0, 8, 1, 8));
    assert(!mp_advert_valid(1, 8, 40, 0, (3 << 11) | 8, 1, 8));

    char secret[33];
    memset(row, 'x', sizeof row);
    mp_password_read(secret, row);
    assert(strlen(secret) == 32);
    row[1] = 0;
    mp_password_read(secret, row);
    assert(!strcmp(secret, "x"));
    return 0;
}
