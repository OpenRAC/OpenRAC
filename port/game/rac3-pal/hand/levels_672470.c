/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* A setting of the multiplayer menu by its name, whose matching C holds in an s32 the double func_00118F70 (atof)
 * reads from the text, and func_00131ED8 (__truncdfsf2) makes a float of. */
#include "common.h"

extern ConfigArrays D_1A6D90;
extern char D_00246430[];
extern char D_00246438[];
extern char D_00246440[];
extern char D_00246448[];
extern char D_00246450[];
extern char D_00246458[];
extern char D_00246460[];
extern char D_00246468[];
extern char D_00246470[];
extern char D_00246478[];
extern char D_00246480[];
extern char *func_120EE8(char *, char *);
extern s32 func_118F88(char *);
extern s32 func_120B70(char *, char *, s32);
extern f64 func_00118F70(char *);
extern f32 func_00131ED8(f64);
extern s32 func_1205B0(char *, char *);

s32 func_L39_00672470(char *key, char *value_text) {
    s32 handled = 0;
    char *sep;
    u32 index;
    f32 number;

    sep = func_120EE8(key, D_00246430);
    if (sep != 0) {
        index = func_118F88(sep + 1);
        if (index < 26) {
            if (func_120B70(key, D_00246438, 2) == 0) {
                handled = 1;
                D_1A6D90.ints[index] = func_118F88(value_text);
            } else if (func_120B70(key, D_00246440, 3) == 0) {
                handled = 1;
                D_1A6D90.floats_b[index] = func_00131ED8(func_00118F70(value_text));
            } else if (func_120B70(key, D_00246448, 3) == 0) {
                handled = 1;
                D_1A6D90.floats_c[index] = func_00131ED8(func_00118F70(value_text));
            } else if (func_120B70(key, D_00246450, 3) == 0) {
                handled = 1;
                D_1A6D90.floats_d[index] = func_00131ED8(func_00118F70(value_text));
            } else if (func_120B70(key, D_00246458, 3) == 0) {
                handled = 1;
                D_1A6D90.floats_e[index] = func_00131ED8(func_00118F70(value_text));
            }
        }
    } else {
        number = func_00131ED8(func_00118F70(value_text));
        if (func_1205B0(key, D_00246460) == 0) {
            handled = 1;
            D_1A6D90.floats_f[0] = number;
        } else if (func_1205B0(key, D_00246468) == 0) {
            handled = 1;
            D_1A6D90.floats_f[1] = number;
        } else if (func_1205B0(key, D_00246470) == 0) {
            handled = 1;
            D_1A6D90.floats_f[2] = number;
        } else if (func_1205B0(key, D_00246478) == 0) {
            handled = 1;
            D_1A6D90.floats_f[3] = number;
        } else if (func_1205B0(key, D_00246480) == 0) {
            handled = 1;
            D_1A6D90.floats_f[4] = number;
        }
    }
    return handled;
}
