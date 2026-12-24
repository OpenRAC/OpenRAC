/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's ERR_add_error_data, whose matching C finds its variable arguments with the console
 * compiler's __builtin_args_info, which hostgen does not know. Here with va_arg. */
#include "common.h"

extern void func_001202F4(char *, char *);
extern s32 func_00120884(char *);
extern char *func_L39_004BEED8(s32);
extern char *func_L39_004BEF00(char *, s32, s32);
extern void func_L39_004BEF28(char *);
extern void func_L39_005049D8(char *, s32);

/* Joins `num` strings and hands the text on as the last error's data. */
void func_L39_004DE348(s32 num, ...) {
    __builtin_va_list args;
    s32 length = 0;
    s32 capacity = 64;
    s32 i;
    char *text = func_L39_004BEED8(capacity + 1);
    char *grown;
    char *part;

    if (text == 0) {
        return;
    }
    text[0] = 0;
    __builtin_va_start(args, num);
    for (i = 0; i < num; i++) {
        part = (char *)__builtin_va_arg(args, s32);
        if (part == 0) {
            continue;
        }
        length += func_00120884(part);
        if (length > capacity) {
            grown = func_L39_004BEF00(text, length + 21, capacity + 1);
            capacity = length + 20;
            if (grown == 0) {
                func_L39_004BEF28(text);
                return;
            }
            text = grown;
        }
        func_001202F4(text, part);
    }
    func_L39_005049D8(text, 3);
}
