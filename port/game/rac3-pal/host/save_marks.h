/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/* The memory card page's MODS badges (save_marks.c), as the levels' GUI draw (hud.c) asks for
 * them. */
#pragma once

/* Draws the badges of the loaded level's card page (the pause menu's Save and Load pages), after
 * the level's GUI draw. */
void rac3_save_marks_draw_level(void);
