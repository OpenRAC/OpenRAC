/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Compile like rac3_mp_netcore_test.c. Pass rac3-relays.tsv as argv[1].
 * The same seeds, prefix cuts and single-bit mutations run in Rac3RelayTests. */
#undef NDEBUG
#include <assert.h>

#include "../game/rac3-pal/host/mp_validate.c"

static int decode(const uint8_t* data, size_t len) {
    if (!len) {
        return 0;
    }
    int kind = data[0], flags = 0;
    size_t at = 1;
    if (kind == 10) {
        if (len < 2) {
            return 0;
        }
        flags = data[1];
        at++;
        kind = 1;
    }
    return mp_validate_body(kind, flags, data + at, len - at, 8);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    FILE* file = fopen(argv[1], "r");
    assert(file);
    char hex[4097], name[128];
    int expected;
    unsigned accepted = 0, total = 0, seeds = 0;
    while (fscanf(file, "%d %127s %4096s", &expected, name, hex) == 3) {
        const size_t len = strlen(hex) / 2;
        uint8_t data[2048];
        for (size_t i = 0; i < len; i++) {
            assert(sscanf(hex + 2 * i, "%2hhx", data + i) == 1);
        }
        if (decode(data, len) != expected) {
            fprintf(stderr, "relay seed %s\n", name);
            abort();
        }
        seeds++;
        for (size_t i = 0; i < len; i++) {
            /* An exact allocation makes an over-read visible to ASan. */
            uint8_t* cut = malloc(i ? i : 1);
            assert(cut);
            memcpy(cut, data, i);
            accepted += decode(cut, i);
            free(cut);
            total++;
            for (unsigned bit = 1; bit < 256; bit <<= 1) {
                data[i] ^= bit;
                accepted += decode(data, len);
                data[i] ^= bit;
                total++;
            }
        }
    }
    assert(feof(file));
    fclose(file);
    assert(seeds == 148 && total == 237483 && accepted == 188862);

    printf("%u seeds, %u mutations, %u accepted\n", seeds, total, accepted);
}
