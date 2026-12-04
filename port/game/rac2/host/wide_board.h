/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The Electrolyzer board's sides in a wide picture (wide_board.c). */
#ifndef OPENRAC_RAC2_WIDE_BOARD_H
#define OPENRAC_RAC2_WIDE_BOARD_H

/* Fills the window's sides past the 4:3 picture while the board is up; nothing otherwise. Call at
 * the list's place after the world and the board, before the HUD. */
void rac2_wide_board_sides(void);

#endif
