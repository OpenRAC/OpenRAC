/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Tests the player's file of game servers (mp_known.c): what is kept, in which order, and that a
 * file written by another version, by hand or by a crash never does harm. */
#undef NDEBUG
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>

#include "../game/rac3-pal/host/mp_known.c"

#define KEY "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define POLICY "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
#define OTHER "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"

static char disk[65536];
static int unreadable;

int openrac_data_file_read(const char* name, char* out, size_t size) {
    (void)name;

    if (unreadable || strlen(disk) >= size) {
        out[0] = 0;
        return -1;
    }

    snprintf(out, size, "%s", disk);

    return (int)strlen(disk);
}

int openrac_data_file_write(const char* name, const char* text) {
    (void)name;
    snprintf(disk, sizeof disk, "%s", text);
    return 1;
}

void rac3_mp_log(const char* format, ...) {
    (void)format;
}

/* Starts the game again with `text` on the disk, or with what is there. Returns the servers. */
static int start(const char* text) {
    if (text) {
        snprintf(disk, sizeof disk, "%s", text);
    }

    memset(&known, 0, sizeof known);
    int count;

    mp_known(&count);

    return count;
}

static void test_a_consent_is_kept(void) {
    assert(start("") == 0 && !mp_known_accepted(KEY, POLICY));
    mp_known_accept("a.example", 7770, KEY, POLICY, "A\t\n server");
    assert(start(NULL) == 1 && mp_known_accepted(KEY, POLICY));
    assert(!mp_known_accepted(KEY, OTHER) && !mp_known_accepted(OTHER, POLICY));
    assert(!mp_known_accepted("", "") && !mp_known_added("a.example", 7770));
    assert(mp_known_before("a.example", 7770) && !mp_known_before("a.example", 7771));
    assert(!strcmp(known.rows[0].name, "A server"));

    /* New rules take the place of the old ones, and adding the server keeps them. */
    mp_known_accept("a.example", 7770, KEY, OTHER, "A");
    assert(mp_known_add("a.example", 7770) && start(NULL) == 1);
    assert(mp_known_accepted(KEY, OTHER) && !mp_known_accepted(KEY, POLICY));
    assert(mp_known_added("a.example", 7770));
    mp_known_remove("a.example", 7770);
    mp_known_remove("a.example", 7770);
    assert(start(NULL) == 0);
}

static void test_a_bad_file(void) {
    static const char* const EMPTY[] = {
        "2\na\t1\t1\t-\t-\t\n",
        "\n",
        "a\t1\t1\t-\t-\t\n",
        "1",
        "1\n\t7770\t1\t-\t-\t\n",
        "1\na\t0\t1\t-\t-\t\n",
        "1\na\t65536\t1\t-\t-\t\n",
        "1\na\t7770\t1\t-\t-",
        "1\na\t7770\t0\t-\t-\tNobody needs this one\n",
        "1\na\t7770\t0\t" KEY "\t" KEY "x\tA\n",
        "1\na\t7770\t0\tAAAA\t" POLICY "\tA\n",
        "\x1b\xFF\xFE",
    };

    for (size_t i = 0; i < sizeof EMPTY / sizeof EMPTY[0]; i++) {
        assert(start(EMPTY[i]) == 0);
    }

    /* A bad line costs only itself; Windows' line ends and a missing last one do no harm. */
    assert(
        start("1\r\njunk\r\n\r\na\t7770\t1\t-\t-\tA\r\na\t7770\t1\t-\t-\tAgain\r\nb\t1\t1\t-\t-\tB")
        == 2
    );
    assert(!strcmp(known.rows[0].name, "A") && !strcmp(known.rows[1].host, "b"));

    /* An unreadable file is no server, not a crash. */
    unreadable = 1;
    assert(start(NULL) == 0);
    unreadable = 0;
}

static void test_the_limits(void) {
    char host[254];

    start("");

    for (int i = 0; i < KNOWN_ADDED_MOST; i++) {
        snprintf(host, sizeof host, "own%d", i);
        assert(mp_known_add(host, 7770));
    }

    assert(!mp_known_add("one.more", 7770) && mp_known_add("own0", 7770));

    /* The longest of everything, more often than there is room for. */
    memset(host, 'h', 253);
    host[253] = 0;

    for (int i = 1; i <= 3 * KNOWN_MOST; i++) {
        mp_known_accept(host, i, KEY, POLICY, "A name that is longer than the one of 32 bytes");
    }

    assert(start(NULL) == KNOWN_MOST && known.rows[0].port == 3 * KNOWN_MOST);
    assert(added_count() == KNOWN_ADDED_MOST && strlen(known.rows[0].name) == 32);
    assert(mp_known_added("own0", 7770) && !mp_known_before(host, 1));
}

/* Any bytes at all in the file. */
static void test_noise(void) {
    static const char LETTERS[] = "1\t\t\t\n\r-a7:.\xC3";
    uint32_t seed = 1;
    char text[600];

    for (int round = 0; round < 20000; round++) {
        size_t n = 0;

        text[n++] = '1';
        text[n++] = '\n';

        for (size_t most = round % (sizeof text - 3); n < most;) {
            seed = seed * 1664525u + 1013904223u;
            text[n++] = LETTERS[(seed >> 16) % (sizeof LETTERS - 1)];
        }

        text[n] = 0;
        assert(start(text) <= KNOWN_MOST);
    }
}

int main(void) {
    test_a_consent_is_kept();
    test_a_bad_file();
    test_the_limits();
    test_noise();
    puts("rac3 known servers passed");

    return 0;
}
