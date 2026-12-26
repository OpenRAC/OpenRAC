/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The threads of Size Matters (threads.c). */
#ifndef OPENRAC_RAC5_THREADS_H
#define OPENRAC_RAC5_THREADS_H

#include <stdint.h>

/* Runs `start` as the game's main thread, and the threads it makes beside it, until the main thread
 * ends. Returns what `start` returns. */
int rac5_threads_run(int (*start)(void));

/* The scheduler's clock, in microseconds since the start. */
uint64_t rac5_threads_clock(void);

#endif
