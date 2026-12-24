/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* A one-line call that stands for one in each level, by hand: its matching C drops the result, which the
 * console leaves for the caller. */
#include "common.h"

s32 func_L01_0033D298(void *p) {
    s32 (*call)(void *, s32) = (s32 (*)(void *, s32))func_L01_0033D188_0033D298;

    return call(p, 0);
}
