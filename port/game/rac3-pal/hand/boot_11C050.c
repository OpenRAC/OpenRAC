/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The C library's printing to a file that has no buffer (without floats), whose matching C takes
 * the console compiler's va_list. That is an address, which the callers pass as one, and hostgen
 * has the host's own va_list for it. The same C here with the arguments at an address, a
 * doubleword each. */
#include "common.h"

typedef struct {
    u8 *p;
    s32 r;
    s32 w;
    s16 flags;
    s16 file;
    u8 *base;
    s32 size;
    s32 lbfsize;
    void *cookie;
    void *read;
    void *write;
    void *seek;
    void *close;
    u8 pad30[0x24];
    u8 *data;
} PrintFile_0011C050;

extern s32 func_0011C108(void *file, const char *fmt, char *ap);
extern s32 func_00118720(PrintFile_0011C050 *fp); /* flushes */

/* Prints through a buffer on the stack, and passes on an error. */
s32 func_0011C050(void *file, const char *fmt, char *ap) {
    PrintFile_0011C050 *fp = file;
    PrintFile_0011C050 fake;
    u8 buf[1024];
    s32 ret;

    fake.data = fp->data;
    fake.flags = fp->flags & ~2;
    fake.file = fp->file;
    fake.cookie = fp->cookie;
    fake.write = fp->write;
    fake.base = fake.p = buf;
    fake.size = fake.w = sizeof(buf);
    fake.lbfsize = 0;
    ret = func_0011C108(&fake, fmt, ap);

    if (ret >= 0 && func_00118720(&fake) != 0) {
        ret = -1;
    }

    if (fake.flags & 0x40) {
        fp->flags |= 0x40;
    }

    return ret;
}
