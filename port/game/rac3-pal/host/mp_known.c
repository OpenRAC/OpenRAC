/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The player's servers in the text file rac3-servers.txt: after the version, a line for each with
 * its host, port, 1 when added by hand, accepted TLS key and rules digest ("-" for none) and name,
 * a tab between them. A line that does not read is left out, so one bad line costs one server. */
#include "mp_known.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mp_log.h"
#include "openrac/data_file.h"

#define FILE_NAME "rac3-servers.txt"
#define FILE_VERSION "1"
#define LINE_BYTES 448
#define FIELDS 6

static struct {
    mp_known_server rows[KNOWN_MOST];
    int count;
    int loaded;
} known;

static int digest(const char* text) {
    return strlen(text) == 64 && strspn(text, "0123456789abcdef") == 64;
}

/* A server's own name has no part in the format, whatever it says. */
static void copy_name(char out[33], const char* name) {
    int n = 0;

    for (; *name && n < 32; name++) {
        if (*name >= ' ' && *name <= '~') {
            out[n++] = *name;
        }
    }

    out[n] = 0;
}

static int same_address(const mp_known_server* row, const char* host, int port) {
    return row->port == port && !strcmp(row->host, host);
}

static int find(const char* host, int port) {
    for (int i = 0; i < known.count; i++) {
        if (same_address(&known.rows[i], host, port)) {
            return i;
        }
    }

    return -1;
}

static int added_count(void) {
    int count = 0;

    for (int i = 0; i < known.count; i++) {
        count += known.rows[i].added;
    }

    return count;
}

/* Reads the line `text`, which it cuts up. Returns 0 for one that names no server. */
static int read_line(char* text, mp_known_server* out) {
    char* fields[FIELDS];

    for (int i = 0; i < FIELDS; i++) {
        fields[i] = text;
        text += strcspn(text, "\t");

        if (*text) {
            *text++ = 0;
        } else if (i < FIELDS - 1) {
            return 0;
        }
    }

    const size_t host = strlen(fields[0]);
    const int accepted = digest(fields[3]) && digest(fields[4]);

    memset(out, 0, sizeof *out);
    out->port = atoi(fields[1]);
    out->added = fields[2][0] == '1';

    if (!host || host >= sizeof out->host || out->port < 1 || out->port > 65535
        || (!accepted && !out->added)) {
        return 0;
    }

    memcpy(out->host, fields[0], host + 1);

    if (accepted) {
        memcpy(out->key, fields[3], sizeof out->key);
        memcpy(out->policy, fields[4], sizeof out->policy);
    }

    copy_name(out->name, fields[5]);

    return 1;
}

static void load(void) {
    static char text[KNOWN_MOST * LINE_BYTES + 8];

    if (known.loaded) {
        return;
    }

    known.loaded = 1;

    if (openrac_data_file_read(FILE_NAME, text, sizeof text) < 0) {
        rac3_mp_log("[warning] rac3: %s cannot be read, no server is known\n", FILE_NAME);
        return;
    }

    char* line = text;

    for (int n = 0; *line && known.count < KNOWN_MOST; n++) {
        char* next = line + strcspn(line, "\r\n");

        while (*next == '\r' || *next == '\n') {
            *next++ = 0;
        }

        /* A later version's file is another format. */
        if (n == 0 && strcmp(line, FILE_VERSION)) {
            return;
        }

        mp_known_server* row = &known.rows[known.count];

        if (n > 0 && read_line(line, row) && find(row->host, row->port) < 0) {
            row->added = row->added && added_count() < KNOWN_ADDED_MOST;
            known.count += row->added || row->key[0];
        }

        line = next;
    }
}

static void save(void) {
    static char text[KNOWN_MOST * LINE_BYTES + 8];
    size_t used = (size_t)snprintf(text, sizeof text, FILE_VERSION "\n");

    for (int i = 0; i < known.count; i++) {
        const mp_known_server* row = &known.rows[i];

        used += (size_t)snprintf(
            text + used,
            sizeof text - used,
            "%s\t%d\t%d\t%s\t%s\t%s\n",
            row->host,
            row->port,
            row->added,
            row->key[0] ? row->key : "-",
            row->policy[0] ? row->policy : "-",
            row->name
        );
    }

    /* It still holds until the game ends; the rules are asked about again then. */
    if (!openrac_data_file_write(FILE_NAME, text)) {
        rac3_mp_log("[warning] rac3: %s cannot be saved\n", FILE_NAME);
    }
}

static void take_out(int at) {
    known.count--;
    memmove(
        &known.rows[at], &known.rows[at + 1], (size_t)(known.count - at) * sizeof known.rows[0]
    );
}

/* Puts a new server first. A full list loses the oldest that the player did not add. */
static void put_first(const char* host, int port) {
    for (int i = known.count - 1; known.count == KNOWN_MOST && i >= 0; i--) {
        if (!known.rows[i].added) {
            take_out(i);
        }
    }

    memmove(&known.rows[1], &known.rows[0], (size_t)known.count * sizeof known.rows[0]);
    known.rows[0] = (mp_known_server){.port = port};
    snprintf(known.rows[0].host, sizeof known.rows[0].host, "%s", host);
    known.count++;
}

const mp_known_server* mp_known(int* count) {
    load();
    *count = known.count;

    return known.rows;
}

int mp_known_accepted(const char* key, const char* policy) {
    load();

    for (int i = 0; i < known.count; i++) {
        if (known.rows[i].key[0] && !strcmp(known.rows[i].key, key)
            && !strcmp(known.rows[i].policy, policy)) {
            return 1;
        }
    }

    return 0;
}

int mp_known_added(const char* host, int port) {
    load();

    const int at = find(host, port);

    return at >= 0 && known.rows[at].added;
}

int mp_known_before(const char* host, int port) {
    load();

    const int at = find(host, port);

    return at >= 0 && known.rows[at].key[0];
}

void mp_known_accept(
    const char* host, int port, const char* key, const char* policy, const char* name
) {
    load();

    int at = find(host, port);

    if (at < 0) {
        put_first(host, port);
        at = 0;
    }

    /* A server in the list keeps its place: the game numbers the added ones by it. */
    mp_known_server* row = &known.rows[at];

    snprintf(row->key, sizeof row->key, "%s", key);
    snprintf(row->policy, sizeof row->policy, "%s", policy);
    copy_name(row->name, name);
    save();
}

int mp_known_add(const char* host, int port) {
    load();

    const int at = find(host, port);

    if (at >= 0 && known.rows[at].added) {
        return 1;
    }

    if (added_count() == KNOWN_ADDED_MOST) {
        return 0;
    }

    /* First, whatever it was before: the added ones are numbered in the order they came. */
    mp_known_server row = {.port = port};

    if (at >= 0) {
        row = known.rows[at];
        take_out(at);
    }

    put_first(host, port);
    memcpy(known.rows[0].key, row.key, sizeof row.key);
    memcpy(known.rows[0].policy, row.policy, sizeof row.policy);
    memcpy(known.rows[0].name, row.name, sizeof row.name);
    known.rows[0].added = 1;
    save();

    return 1;
}

void mp_known_remove(const char* host, int port) {
    load();

    const int at = find(host, port);

    if (at >= 0) {
        take_out(at);
        save();
    }
}
