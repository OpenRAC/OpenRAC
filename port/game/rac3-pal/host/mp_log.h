/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The online code's lines (mp_net.c, mp_room.c, mp_ui.c, mp_wide.c, mp_fixes.c) in the port's log,
 * and so in the session's file a player sends: written to stderr alone they were lost. Formatted
 * as they were for stderr, "[info] ..." or "[warning] ..." ending in a newline; a line may come in
 * parts, and goes to the log when its newline comes. */
#ifndef OPENRAC_RAC3_MP_LOG_H
#define OPENRAC_RAC3_MP_LOG_H

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
void rac3_mp_log(const char* format, ...);

#endif
