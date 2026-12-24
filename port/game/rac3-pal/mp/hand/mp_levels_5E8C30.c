/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The multiplayer menus' look of a table's cell, whose twin in the front end (func_003BABE8) reads cells of
 * another size: they are 36 bytes here, with the cell's state at 0x20. */
#include "common.h"

typedef struct {
    u8 p0[0x20];
    u32 state;
} Cell_005E8C30;

typedef struct {
    u8 p0[0x8C];
    s32 looks[4];
} Table_005E8C30;

extern Cell_005E8C30* func_L39_005E7FF8(void* table, s32 column, s32 row);
extern s32 func_L39_005E8018(void* table, s32 column, s32 line);
extern s32 func_L39_00611838(s32 element, s32 look);

/* Gives the screen's element for the cell on `line` the look the table has for the state of the cell at `row`:
 * states 0 to 3 have one each, state 4 has state 1's, and any other leaves the element alone. */
void func_L39_005E8C30(Table_005E8C30* table, s32 column, s32 line, s32 row) {
    u32 state = func_L39_005E7FF8(table, column, row)->state;

    if (state <= 4) {
        s32 element = func_L39_005E8018(table, column, line);

        func_L39_00611838(element, table->looks[state == 4 ? 1 : state]);
    }
}
