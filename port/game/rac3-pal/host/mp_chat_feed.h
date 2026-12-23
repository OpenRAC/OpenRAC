/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The map starts its chat timers on the first visible feed pass.
 */
#pragma once

#include <stdint.h>

/* Start queued lines once for both local views. Return zero while the feed is covered. */
int mp_chat_present(int64_t now);

/* Discard pending display times when leaving the match, keeping scrollback intact. */
void mp_chat_end_feed(void);
