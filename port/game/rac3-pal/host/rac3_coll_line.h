/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * coll_line with its gather bounded to the scratchpad (coll_line.c): the host C of each copy's wrap
 * row calls this with the copy's own translation. */
#ifndef RAC3_COLL_LINE_H
#define RAC3_COLL_LINE_H

/* A translated copy of coll_line: the line from `from` to `to` (game addresses of vec4s), then its
 * flags, moby and last argument. */
typedef int (*rac3_coll_line_fn)(int from, int to, int flags, int moby, int x);

/* func_003D3CB0 and its copies. Map zero uses the single-player clipping
 * rule. The multiplayer maps and menu preserve the hit record on a miss. */
int rac3_coll_line(int map, rac3_coll_line_fn query, int from, int to, int flags, int moby, int x);

#endif
