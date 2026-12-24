/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* A setting of the skill rating by its name (mp_skill_apply_setting), whose matching C holds in an s32 the double
 * func_00118F70 (atof) reads from the text. */
#include "common.h"

extern ApplySettingRecord D_L39_004B2258[];
extern f64 func_00118F70(s32);
extern f32 func_00131ED8(f64);
extern s32 func_001205B0(s32, s32);

/* mp_skill_apply_setting: (key, text) Parse a floating-point setting and write it through the
 * matching table entry. Return 1 for a recognized key, otherwise 0. */
s32 func_L39_006E1478(s32 key, s32 text) {
    s32 matched = 0;
    s32 i;
    f32 value;

    if (key != 0 && text != 0) {
        i = 0;
        value = func_00131ED8(func_00118F70(text));
        while (D_L39_004B2258[i].key != 0) {
            if (func_001205B0(key, D_L39_004B2258[i].key) == 0) {
                matched = 1;
                *D_L39_004B2258[i].ptr = value;
                break;
            }
            i++;
        }
    }
    return matched;
}
