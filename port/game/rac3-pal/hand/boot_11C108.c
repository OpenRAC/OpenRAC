/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The C library's printing to a file (without floats), whose matching C takes the console
 * compiler's va_list. That is an address, which the callers pass as one, and hostgen has the
 * host's own va_list for it. The same C here with the arguments at an address, a doubleword each. */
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
} PrintFile_0011C108;

extern u8 *D_0013D770[]; /* the library's state */
extern void func_001188C0(u8 *state); /* sets it up */
extern s32 func_0011C180(u8 *state, void *file, const char *fmt, char *ap);

/* Prints after giving the file the library's state, and setting that up the first time. */
s32 func_0011C108(void *file, const char *fmt, char *ap) {
    PrintFile_0011C108 *fp = file;

    if (fp->data == 0) {
        fp->data = D_0013D770[0];
    }

    if (*(s32 *)(fp->data + 0x38) == 0) {
        func_001188C0(fp->data);
    }

    return func_0011C180(fp->data, fp, fmt, ap);
}
