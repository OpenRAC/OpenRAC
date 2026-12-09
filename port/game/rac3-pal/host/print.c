/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's sprintf, answered by the port.
 *
 * newlib's sprintf (0x0011B2E8) is variadic: its assembly saves $a2-$t3 and $f12-$f19 to an
 * argument save area and walks it, which the translated code has no way to fill (the callers'
 * calls carried the buffer and the format alone, and every %s printed "(null)": the Options page's
 * rows). The port formats it (common/lib/guest_format.h), as Going Commando's port does
 * (rac2/host/print.c). Floats travel in $f12-$f19 on the EE, not with the integers, so a %f is
 * not formatted from them; the front end's rows use %s, %c and %d.
 *
 * newlib's printf (0x0011AF48), variadic as well, writes to the console's TTY: here the text goes
 * to the log, as Ratchet & Clank's port does with its kernel prints (rac1-pal/host/kprintf.c).
 *
 * The SDK's own print core (0x00120908, its printf family 0x00121718, 0x00121760 and 0x001217E0)
 * is the game's, translated. Its double conversion (0x00120730) prints the digits and the exponent
 * through a variadic helper (0x001216C8) whose C reads the argument save area with GCC's
 * __builtin_args_info, which hostgen does not translate: that helper is here.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "game/common/lib/guest_format.h"
#include "game_protos.h"
#include "openrac/guest.h"

/* sprintf: the text is written into game memory at BUFFER. */
int func_0011B2E8(gaddr buffer, gaddr format, ...) {
    char out[1024];
    int n;
    va_list args;

    va_start(args, format);
    n = openrac_guest_vformat(out, sizeof(out), (const char*)G(format), args);
    va_end(args);
    memcpy(G(buffer), out, (size_t)n + 1);
    return n;
}

/* printf: the text to the log; the count of characters. */
int func_0011AF48(gaddr format, ...) {
    char out[1024];
    int n;
    va_list args;

    va_start(args, format);
    n = openrac_guest_vformat(out, sizeof(out), (const char*)G(format), args);
    va_end(args);
    fprintf(stderr, "[game] %s", out);
    return n;
}

/* 0x001216C8: FORMAT, with the one integer its callers pass (the digits, the exponent), through the
 * print core into OUT and CTX, at most *COUNT characters; *COUNT goes down by those printed, which
 * it returns. The core walks the console's argument save area, a doubleword a register, so the
 * integer is put in one, sign-extended, on the game's stack. */
int func_001216C8(gaddr out, int ctx, gaddr count, gaddr format, ...) {
    GFRAME(area, 8);
    va_list args;
    int n;

    va_start(args, format);
    GREF(int64_t, area) = (int64_t)va_arg(args, int);
    va_end(args);
    n = func_00120908(out, ctx, GREF(int32_t, count), format, area);
    GREF(int32_t, count) -= n;
    return n;
}
