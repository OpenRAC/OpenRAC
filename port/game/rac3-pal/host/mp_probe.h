/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The multiplayer probe (mp_probe.c): test-only lines in the log that say what this console sees of
 * every player and networked object, for the harness to compare across clients. */
#ifndef OPENRAC_RAC3_MP_PROBE_H
#define OPENRAC_RAC3_MP_PROBE_H

/* Called once a frame (from the local player's update wrap in mp_fixes.c) with map `map` and the
 * local hero struct `player`. Does nothing unless OPENRAC_RAC3_MP_PROBE is set. */
void rac3_mp_probe_tick(int map, int player);

#endif
