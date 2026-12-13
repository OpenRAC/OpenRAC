/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The online code's lines in the port's log (mp_log.h). */
#include "mp_log.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "openrac/game_host.h"

/* One whole line of rac3_mp_log's: a warning, or else a notable event, without its "[...] " (the
 * log writes its own). */
static void mp_log_line(const char* text) {
    /* A warning, a note, or a line with no level, which is a note. */
    if (strncmp(text, "[warning] ", 10) == 0) {
        openrac_game_warn(text + 10);
    } else if (strncmp(text, "[info] ", 7) == 0) {
        openrac_game_note(text + 7);
    } else {
        openrac_game_note(text);
    }
}

/* The game's thread writes every line, so one buffer gathers a line's parts. A line longer than
 * the buffer goes in pieces. */
static char line[1024];
static size_t used;

/* Adds `n` characters of `text` to the line, writing each line that ends. */
static void mp_log_text(const char* text, size_t n) {
    /* Each character; a newline or a full buffer ends the line. */
    for (size_t i = 0; i < n; i++) {
        /* The line ends here: written, and the buffer starts again. */
        if (text[i] == '\n' || used == sizeof line - 1) {
            line[used] = 0;
            mp_log_line(line);
            used = 0;

            /* The newline itself is not kept. */
            if (text[i] == '\n') {
                continue;
            }
        }

        line[used++] = text[i];
    }
}

/* Formats a line or a part of one, as printf would, into the log (mp_log.h). */
void rac3_mp_log(const char* format, ...) {
    char text[1024];

    va_list args, again;
    va_start(args, format);
    va_copy(again, args);
    const int n = vsnprintf(text, sizeof text, format, args);

    va_end(args);

    /* Longer than the buffer: formatted again into one of its size, or cut when none. */
    if (n >= (int)sizeof text) {
        char* whole = malloc((size_t)n + 1);

        /* The whole text, or the buffer's part of it when no memory is left. */
        if (whole != NULL) {
            vsnprintf(whole, (size_t)n + 1, format, again);
            mp_log_text(whole, (size_t)n);
            free(whole);
        } else {
            mp_log_text(text, sizeof text - 1);
        }
    } else if (n > 0) {
        mp_log_text(text, (size_t)n);
    }

    va_end(again);
}
