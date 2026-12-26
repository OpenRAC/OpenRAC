/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Size Matters' printing (NTSC-U). newlib's sprintf and snprintf find their arguments at a fixed
 * distance from a local, where the console's compiler saves the argument registers; the port's compiler
 * has no such place, and a double travels in a register of another kind. The port formats them itself
 * (common/lib/guest_format.h). printf and the kernel's two prints go to the log. */
#include <stdarg.h>
#include <string.h>

#include "game/common/lib/guest_format.h"
#include "game_protos.h"
#include "openrac/guest.h"

/* sprintf (0x01EC73D0) */
int game_sprintf(gaddr buffer, gaddr format, ...) {
    va_list args;

    va_start(args, format);
    const int count = openrac_guest_vsprintf(buffer, (const char*)G(format), args);
    va_end(args);

    return count;
}

/* snprintf (0x01EC7328): writes at most `size` bytes with the end. Returns the length of the text, or -1
 * when it did not fit, as retail does; a text of exactly `size` stays without its end there. */
int game_snprintf(gaddr buffer, unsigned int size, gaddr format, ...) {
    char text[1024];
    va_list args;

    va_start(args, format);
    const int count = openrac_guest_vformat(text, sizeof text, (const char*)G(format), args);
    va_end(args);

    /* It fits, with its end. */
    if ((unsigned int)count < size) {
        memcpy(G(buffer), text, (size_t)count + 1);
        return count;
    }

    memcpy(G(buffer), text, size);

    return (unsigned int)count == size ? count : -1;
}

/* printf (0x01EC7138) */
int game_printf(gaddr format, ...) {
    va_list args;

    va_start(args, format);
    const int count = openrac_guest_vprint((const char*)G(format), args);
    va_end(args);

    return count;
}

/* scePrintf (0x01ED3360) */
void game_scePrintf(gaddr format, ...) {
    va_list args;

    va_start(args, format);
    openrac_guest_vprint((const char*)G(format), args);
    va_end(args);
}

/* kprintf (0x01ED33E0) */
void game_kprintf(gaddr format, ...) {
    va_list args;

    va_start(args, format);
    openrac_guest_vprint((const char*)G(format), args);
    va_end(args);
}
