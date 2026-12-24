/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The opening of the multiplayer's connection to the other players. The decompilation's C hands nothing back,
 * though retail leaves the status of func_00175FB8 in $v0 and the caller (func_00174BE0) stops on it: a socket
 * that would not open went unseen. */
#include "common.h"

s32 func_0017C130(void** out, void* params) {
    void* peer = func_00175EA8();
    s32 status = func_00175FB8(peer, params);

    *out = peer;
    return status;
}
