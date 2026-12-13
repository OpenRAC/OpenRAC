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

/* Runs `query` on the line from `from` to `to`, cut first to the cells the scratchpad holds.
 * Returns what `query` returns. */
int rac3_coll_line(rac3_coll_line_fn query, int from, int to, int flags, int moby, int x);

#endif
