/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's text with numbers after it, whose matching C counts its arguments with a
 * builtin of the console's compiler that hostgen does not have (__builtin_args_info). */
#include "common.h"

extern void func_L03_0044DC88(s32 out, s32 text, char *numbers);

/* Writes text to out with the numbers after it, a -1 last. Six of the eight argument registers are
 * left for the numbers, a doubleword each. */
void func_L03_0044DC40(s32 out, s32 text, ...) {
    func_L03_0044DC88(out, text, (char *)__builtin_next_arg(text) - 6 * 8);
}
