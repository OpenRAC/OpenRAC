// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* Reading an ASN.1 bit string: sensible lengths and the right tag mostly. func_L39_004F9E08 fills local
   variables with the length and the tag, so they are put where each side has them. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    const uint32_t out = 0x01810000u, object = 0x01811000u, in = 0x01812000u, bytes = 0x01813000u;
    const uint32_t length = mixed_(6) ? mixed_(3) ? 1 + mixed_(40) : 1 : mixed_(3) - 2u, tag = mixed_(8) ? 3 : mixed_(9);
    for (const uint32_t at : {kStack - 0x78, kStack - 0x18}) {
        W32(at, length), W32(at + 4, static_cast<int32_t>(length) < 0 ? ~0u : 0), W32(at + 8, tag);
    }
    W32(out, mixed_(4) ? object : 0), W32(in, bytes + mixed_(16)), W32(object + 8, mixed_(2) ? bytes + 0x800 : 0);
    a[0] = mixed_(4) ? out : 0;
    a[1] = in;
    a[2] = mixed_(6) ? 45 + mixed_(99) : mixed_(9);
}

static uint32_t returns_(uint32_t at) {
    switch (at) {
        case 0x4FA480: return mixed_(6) ? 0x01814000u : 0;
        case 0x4F9E08: return mixed_(8) ? mixed_(128) : 0x80 + mixed_(128);
        case 0x4BEED8: return mixed_(6) ? 0x01815000u + mixed_(64) : 0;
        default: return mixed_(3);
    }
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) returns_(at)
