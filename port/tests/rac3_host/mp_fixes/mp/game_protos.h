/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Test stand-in for the generated prototypes mp_fixes.c calls: one line a function of
 * mp_fixes.h's rows, for every map. WRAPPED: the game's copy beside the port's; CALLED: the
 * port only calls it. */
#ifndef OPENRAC_TESTS_RAC3_HOST_MP_FIXES_MP_GAME_PROTOS_H
#define OPENRAC_TESTS_RAC3_HOST_MP_FIXES_MP_GAME_PROTOS_H

void mp_func_L39_0059A660__game(int, int);
void mp_func_L39_006AB8A8(gaddr);
void mp_func_L39_006AB8A8__game(gaddr);
void mp_func_L39_006AE3D8__game(gaddr);
void mp_func_L39_006B6C48__game(gaddr);

/* clang-format off */
#define CALLED(m, place, type, ...) type mp_func_L##m##_##place(__VA_ARGS__);
#define WRAPPED(m, place, type, ...) type mp_func_L##m##_##place(__VA_ARGS__); \
    type mp_func_L##m##_##place##__game(__VA_ARGS__);
#define WRAPPED_DROID(m, place) WRAPPED(m, place, void, gaddr)
#define MP_FIX(m, \
    gadget_equip, equip, create_moby, player_hit, weapon_update, pad_pressed, flux_fire, \
    delete_light, state_fresh, net_apply, local_update, player_update, gadget_event, \
    head_point, end_results, profile_reset, pad_delay, camera_steer, camera_page, \
    camera_commit, camera_stick, in_session, unit_receive, unit_allocate, find_unit, \
    unit_pending, find_class, release_node, unit_attach, unit_destroy, ball_update, \
    random_range, mine_event, find_mine, mine_flight, morph_ray, moby_sound, \
    remote_update, remote_pad, damage_queue, damage_add, hit_attacker, vehicle_motion, \
    turret_update, turret_think, moby_guber, weapon_give, ...) \
    CALLED(m, gadget_equip, int, int, int) \
    WRAPPED(m, equip, int, int) \
    WRAPPED(m, create_moby, int, int, int) \
    WRAPPED(m, player_hit, int, int, int) \
    WRAPPED(m, weapon_update, int, int, int) \
    WRAPPED(m, pad_pressed, int, int) \
    WRAPPED(m, flux_fire, int, int, int, int, int, int) \
    CALLED(m, delete_light, int, int) \
    WRAPPED(m, state_fresh, int, int) \
    WRAPPED(m, net_apply, int, int) \
    WRAPPED(m, local_update, float, int) \
    WRAPPED(m, player_update, int, int) \
    WRAPPED(m, gadget_event, float, int, int, int, int, int, int) \
    WRAPPED(m, head_point, float, int) \
    WRAPPED(m, end_results, int, int) \
    CALLED(m, profile_reset, int, int) \
    WRAPPED(m, pad_delay, int, int, int) \
    WRAPPED(m, camera_steer, int, int, int, int, int, int, int, float) \
    WRAPPED(m, camera_page, int, int) \
    WRAPPED(m, camera_commit, int, void) \
    WRAPPED(m, camera_stick, void, int, int, int) \
    CALLED(m, in_session, int, int) \
    WRAPPED(m, unit_receive, int, int, int, int, int) \
    WRAPPED(m, unit_allocate, int, int) \
    CALLED(m, find_unit, int, int) \
    WRAPPED(m, unit_pending, int, void) \
    CALLED(m, find_class, int, int) \
    CALLED(m, release_node, int, int, int) \
    WRAPPED(m, unit_attach, gaddr, int, int, int, int, gaddr) \
    WRAPPED(m, unit_destroy, void, gaddr) \
    WRAPPED(m, ball_update, void, gaddr) \
    WRAPPED(m, random_range, int, int, int) \
    WRAPPED(m, mine_event, void, gaddr) \
    CALLED(m, find_mine, gaddr, int, int) \
    WRAPPED(m, mine_flight, void, gaddr) \
    WRAPPED(m, morph_ray, void, gaddr) \
    WRAPPED(m, moby_sound, int, int, int, gaddr) \
    WRAPPED(m, remote_update, void, gaddr) \
    WRAPPED(m, remote_pad, void, gaddr) \
    WRAPPED(m, damage_queue, void, gaddr, gaddr) \
    WRAPPED(m, damage_add, void, gaddr, gaddr, int, gaddr, gaddr, float) \
    WRAPPED(m, hit_attacker, int, int, int, int) \
    WRAPPED(m, vehicle_motion, void, gaddr, int) \
    WRAPPED(m, turret_update, void, gaddr) \
    CALLED(m, turret_think, int, gaddr, int) \
    CALLED(m, moby_guber, gaddr, gaddr) \
    CALLED(m, weapon_give, void, gaddr, int, int) \
    __VA_OPT__(WRAPPED_DROID(m, __VA_ARGS__))
/* clang-format on */

#include "mp_fixes.h"

#undef MP_FIX
#undef WRAPPED_DROID
#undef WRAPPED
#undef CALLED

#endif
