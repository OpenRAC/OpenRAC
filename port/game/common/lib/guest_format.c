/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The games' printf conversions (guest_format.h), with the host's snprintf doing each one. */
#include "game/common/lib/guest_format.h"

#include <stdio.h>
#include <string.h>

#include "openrac/guest.h"

/* True when `s` lies in [base, base + size). */
static int in_region(gaddr s, gaddr base, uint32_t size) {
    return s >= base && s - base < size;
}

/* The text of a %s argument: a game address in RAM (direct or by an uncached alias), in the
 * scratchpad (Up Your Arsenal builds its message boxes' text there: "Progress is saving..."), or in
 * the port's own regions (a translated function's locals, string literals); "(null)" for 0 or for
 * an address that is no memory at all. A format that reads more arguments than its caller handed
 * on takes what the registers or the stack held (a %s over such leftovers read 0xFFFFFFC0 and took
 * the host down), and the console would have printed whatever lay there or faulted. */
static const char* guest_string(gaddr s) {
    const uint32_t ram = openrac_guest_ram_size;

    /* A null pointer prints as the host's printf prints one. */
    if (s == 0) {
        return "(null)";
    }

    /* The scratchpad and the port's regions are mapped as they are, with no RAM alias to undo. */
    if (in_region(s, GUEST_SCRATCHPAD, GUEST_SCRATCHPAD_SIZE)
        || in_region(s, GUEST_PORT, GUEST_PORT_SIZE)
        || in_region(s, GUEST_PORT_LOW, GUEST_PORT_LOW_SIZE)) {
        return (const char*)G(s);
    }

    const int in_ram = s < ram || in_region(s, GUEST_RAM_UNCACHED, ram)
                       || in_region(s, GUEST_RAM_UNCACHED_ACCEL, ram);

    return in_ram ? (const char*)G(openrac_guest_ram_address(s)) : "(null)";
}

int openrac_guest_vformat(char* out, size_t size, const char* f, va_list args) {
    size_t n = 0;

    /* An empty buffer has no room even for the terminating zero. */
    if (size == 0) {
        return 0;
    }

    /* Each pass copies one plain character or one conversion; it stops at the format's end or a full
     * buffer. */
    while (*f != '\0' && n + 1 < size) {
        char spec[32];
        size_t k = 0;
        char piece[512];
        int made = 0;

        /* Plain text is copied as it is. */
        if (*f != '%') {
            out[n++] = *f++;
            continue;
        }

        spec[k++] = *f++;

        /* The flags, width and precision go into the host's spec unchanged, as far as it has room. A
         * star takes its number from the next argument, an int, written into the spec in its place:
         * Up Your Arsenal names an online game "%.*s's" from the profile's name, and without it the
         * name was left out. */
        while (*f != '\0' && strchr("-+ #0123456789.*", *f) != NULL && k + 2 < sizeof(spec)) {
            if (*f == '*') {
                const int value = va_arg(args, int);
                size_t room;
                int wrote;

                f++;

                /* A negative precision counts as none (C's rule); a negative width is the '-' flag
                 * with that width, which writing the number gives. */
                if (value < 0 && spec[k - 1] == '.') {
                    k--;
                    continue;
                }

                /* Two bytes stay free for the conversion letter and the terminating zero. */
                room = sizeof(spec) - k - 2;
                wrote = snprintf(spec + k, room + 1, "%d", value);
                if (wrote > 0) {
                    k += (size_t)wrote < room ? (size_t)wrote : room;
                }
                continue;
            }
            spec[k++] = *f++;
        }

        /* Length modifiers are dropped: every integer argument arrives as a host int. */
        while (*f == 'l' || *f == 'h') {
            f++; /* the game's int and long are passed as host ints here */
        }

        /* A format that ends inside a conversion prints nothing for it. */
        if (*f == '\0') {
            break;
        }

        spec[k++] = *f;
        spec[k] = '\0';

        /* The conversion letter picks how the next argument is read. */
        switch (*f++) {
            /* Integers and characters are passed as ints. */
            case 'd':
            case 'i':
            case 'u':
            case 'x':
            case 'X':
            case 'o':
            case 'c':
                made = snprintf(piece, sizeof(piece), spec, va_arg(args, int));
                break;
            /* A string is a game address, read through guest_string. */
            case 's': {
                made = snprintf(piece, sizeof(piece), spec, guest_string((gaddr)va_arg(args, int)));
                break;
            }
            /* Floating point is passed as a double, as C's varargs promote it. */
            case 'f':
            case 'e':
            case 'g':
                made = snprintf(piece, sizeof(piece), spec, va_arg(args, double));
                break;
            /* A literal percent sign takes no argument. */
            case '%':
                made = snprintf(piece, sizeof(piece), "%%");
                break;
            /* An unknown conversion prints nothing and reads no argument. */
            default:
                made = 0;
                break;
        }

        /* snprintf answers the length it wanted; only what fit in `piece` is copied. */
        if (made > 0) {
            size_t take = (size_t)made < sizeof(piece) ? (size_t)made : sizeof(piece) - 1;

            /* The output keeps one byte for its terminating zero; the rest of the piece is cut. */
            if (n + take >= size) {
                take = size - 1 - n;
            }

            memcpy(out + n, piece, take);
            n += take;
        }
    }

    out[n] = '\0';

    return (int)n;
}

int openrac_guest_vsprintf(uint32_t buffer, const char* format, va_list args) {
    char out[1024];
    const int n = openrac_guest_vformat(out, sizeof(out), format, args);

    memcpy(G(buffer), out, (size_t)n + 1);
    return n;
}

int openrac_guest_vprint(const char* format, va_list args) {
    char out[1024];
    const int n = openrac_guest_vformat(out, sizeof(out), format, args);

    fprintf(stderr, "[game] %s", out);
    return n;
}
