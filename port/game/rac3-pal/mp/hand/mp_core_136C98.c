/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* newlib's pow and sqrt, as the multiplayer's rating reaches them. */
#include "common.h"

extern f64 func_00133648(f64 base, f64 power);
extern f64 func_00134598(f64 value);

/* The matched C of these two is `int (void *)`, which is all their jump needs on the console: a double is
 * one register there. On the host it cut each number of a player's rating to 32 bits. */
f64 func_00136C98(f64 base, f64 power) {
    return func_00133648(base, power);
}

f64 func_00136CB0(f64 value) {
    return func_00134598(value);
}
