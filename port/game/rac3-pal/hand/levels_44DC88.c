/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's text with numbers in it, whose matching C calls the number's printer by the
 * name of another level's routine (func_L01_003242C8). It is func_L03_0044DB30. */
#include "common.h"

extern void func_0011BB58(char *to, char *from, int size); /* strncpy */
extern void func_L03_0044DB30(char *to, int value, int flag);

/* Writes text to out, "%d" the next of the numbers and "%1x" the one with that index. numbers is a
 * doubleword each, ten at most, up to a -1. */
void func_L03_0044DC88(s32 out, s32 text, char *numbers) {
    s32 *from = (s32 *)numbers;
    u8 *at = (u8 *)0x70000000;
    char *to = (char *)out;
    s32 table[10];
    u8 digits[32];
    s32 count = 0;
    s32 next = 0;

    func_0011BB58((char *)0x70000000, (char *)text, 0xFF);

    while (count < 10 && *from != -1) {
        table[count] = *from;
        from += 2;
        count++;
    }

    while (*at != 0) {
        s32 which;
        s32 k;

        if (*at != '%') {
            *to = *at;
            at++;
            to++;
            continue;
        }

        if (at[1] == 'd') {
            which = next;
            next++;
            at += 2;
        } else {
            which = at[1] - '0';
            at += 3;
        }

        func_L03_0044DB30((char *)digits, table[which], 0);

        for (k = 0; k < 32 && digits[k] != 0; k++) {
            *to = digits[k];
            to++;
        }

        *to = 0;
    }

    *to = 0;
}
