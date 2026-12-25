/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * What a server tells its players in the description it may send (PACKET_UI, docs/port/
 * MULTIPLAYER_LOBBY.md): its message of the day, its announcements, how many players a room holds
 * and its own pages, which the online menus show. They last as long as the session with that
 * server. The description's object also holds the touch
 * on the picture and the clipboard for whoever draws the menus. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mp_log.h"
#include "mp_net_internal.h"
#include "mp_ui_parts.h"
#include "openrac/host_env.h"
#include "openrac/mp_front.h"

/* The largest description read from a file, a server's own limit. */
#define DESCRIPTION_BYTES 32768

static openrac_mp_ui* g_ui;
static int g_described;   /* 1 once a server, or a file, has described its texts and limits */
static int32_t g_session; /* the session they are for */

/* Takes the description in the file OPENRAC_RAC3_MP_UI names, to try one without a server. */
static void describe_from_file(void) {
    const char* path = openrac_env_string("OPENRAC_RAC3_MP_UI");

    if (path == NULL || path[0] == 0) {
        return;
    }

    FILE* file = fopen(path, "rb");

    if (file == NULL) {
        rac3_mp_log("[warning] rac3: server description: cannot read %s\n", path);
        return;
    }

    static char json[DESCRIPTION_BYTES];
    const size_t size = fread(json, 1, sizeof json, file);

    fclose(file);
    g_described = size < sizeof json && openrac_mp_ui_describe(g_ui, json, size)
                  && openrac_front_describe(json, size);
}

void rac3_mp_ui_reset(void) {
    mp_ui_keyboard_keep(0);
    openrac_mp_ui_destroy(g_ui);
    g_ui = NULL;
    openrac_front_describe(NULL, 0);
    g_described = 0;
    mp_ui_forget();
    mp_ui_drop_notices();
    g_session = rac3_mp_net_session();
}

void mp_ui_sync(void) {
    if (g_session != rac3_mp_net_session()) {
        rac3_mp_ui_reset();
    }
}

openrac_mp_ui* mp_ui_context(void) {
    mp_ui_sync();

    if (g_ui == NULL) {
        g_ui = openrac_mp_ui_create();

        if (g_ui != NULL) {
            describe_from_file();
        }
    }

    return g_ui;
}

int rac3_mp_ui_describe(const char* json, size_t size) {
    openrac_mp_ui* ui = mp_ui_context();

    if (ui == NULL) {
        return 0;
    }

    /* A description that is refused leaves the one before it. */
    if (!openrac_mp_ui_describe(ui, json, size)) {
        if (mp_net_log()) {
            rac3_mp_log("[info] rac3: ui drop=description bytes=%zu\n", size);
        }
        return 0;
    }

    g_described = 1;
    openrac_front_describe(json, size);

    return 1;
}

int rac3_mp_ui_max_players(int fallback) {
    mp_ui_sync();

    const int disc = mp_net_width();
    const char* setting = openrac_env_string("OPENRAC_RAC3_MAX_PLAYERS");
    const int configured = setting ? atoi(setting) : 0;
    int limit = g_ui ? openrac_mp_ui_max_players(g_ui, disc) : disc;

    /* The smallest of what the server, the settings and the disc allow. */
    if (configured >= 2 && configured < limit) {
        limit = configured;
    }
    if (fallback >= 2 && fallback < limit) {
        limit = fallback;
    }

    return limit < disc ? limit : disc;
}

/* The plain letter of each of U+00C0 to U+00FF, for one the game's font does not have. */
static const char LATIN1_LETTERS[] =
    "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";

/* The font prints ASCII, the button signs from 0x10 to 0x1F and the letters of its languages, two
 * bytes each (mp_ui_keyboard_share). Any other character becomes a question mark, a control
 * character a space. */
void mp_ui_printable(const char* text, char* out, size_t size) {
    size_t n = 0;
    const unsigned char* p = (const unsigned char*)text;

    while (*p != 0 && n + 1 < size) {
        const unsigned c = *p++;

        if (c < 0x80) {
            out[n++] = (c >= 0x10 && c != 0x7F) ? (char)c : ' ';
            continue;
        }
        /* A byte in the middle of a character, whose first byte is missing. */
        if (c < 0xC0) {
            continue;
        }

        /* U+00A1 to U+00FF, the letters the disc can have. */
        const unsigned letter = c <= 0xC3 && (*p & 0xC0) == 0x80 ? (c & 3u) << 6 | (*p & 0x3Fu) : 0;
        const unsigned code = openrac_online.hud.glyphs[letter];

        if (code > 0xFF && n + 2 < size) {
            out[n++] = (char)(code >> 8);
            out[n++] = (char)code;
        } else {
            out[n++] = c == 0xC3 && letter != 0 ? LATIN1_LETTERS[letter & 0x3F] : '?';
        }

        while ((*p & 0xC0) == 0x80) {
            p++;
        }
    }

    out[n] = 0;
}

int rac3_mp_ui_news(int n, char* out, size_t size) {
    mp_ui_sync();

    const char* text = g_ui != NULL && g_described ? openrac_mp_ui_text(g_ui, n) : NULL;

    if (text == NULL) {
        return 0;
    }

    mp_ui_printable(text, out, size);

    return 1;
}
