/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/*
 * Up Your Arsenal's cameras turned by the mouse itself, and the places its keyboard and mouse reads
 * (game/rac3/keyboard_mouse). The follow camera: each tick, right after it reads the sticks
 * (camera_latch.c, func_L01_003E92F8) and before it turns by them, the hook gets the camera and the
 * two stick values it will use. The free-look camera (first person and lock-strafe): each tick,
 * right before it turns by the stick (fps_mouse.c, func_L01_00413138), the hook gets its state.
 * A multiplayer map's copies of both (mp_fixes.c: the steer, and the follow camera's stick read in
 * third person) go to the same hooks for the first local player. Null hooks: nothing happens.
 * Vehicles and turrets have no hook: the mouse turns their angles at the pad's read
 * (vehicle_mouse.c).
 */
#ifndef OPENRAC_RAC3_MOUSE_CAMERAS_H
#define OPENRAC_RAC3_MOUSE_CAMERAS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* camera: the follow camera (its data at +0x70); turn, tilt: the guest addresses of the floats it
 * turns and tilts by; up: the axis it turns about (the player's camera entry). */
typedef void (*openrac_rac3_follow_mouse_fn)(
    uint32_t camera, uint32_t turn, uint32_t tilt, const float up[3]
);

/* Sets the follow camera's mouse hook, or clears it with null. */
void openrac_rac3_set_follow_mouse(openrac_rac3_follow_mouse_fn fn);

/* fps: the free-look camera's state (FpsCamVars: yaw +0x40, pitch +0x60 > 0 looks down, the pitch
 * limits +0xB4 and +0xB8, the frame it is held in +0xE8, its flags +0xE0, its look +0xF0).
 * orbit: nonzero for the multiplayer third-person camera, which has the same state but orbits the
 * player as the follow camera does. Returns nonzero while the player aims with the mouse. */
typedef int (*openrac_rac3_fps_mouse_fn)(uint32_t fps, int orbit);

/* Sets the free-look camera's mouse hook, or clears it with null. */
void openrac_rac3_set_fps_mouse(openrac_rac3_fps_mouse_fn fn);

/* The multiplayer camera's steer (mp_fixes.c), before it turns by the stick: `body` its state (as
 * FpsCamVars), `mode` the camera mode it runs in (0 third person, 1 lock-strafe, 2 first person,
 * -1 lock-strafe or first person). Hands it to the free-look hook and returns its answer. */
int openrac_rac3_mp_steer(uint32_t body, int mode);

/* The multiplayer follow camera's stick read (mp_fixes.c, third person) just ran for `camera` into
 * the values at `x` and `y`; `axis` holds the three floats its arm turns about. Hands them to the
 * follow camera's hook. */
void openrac_rac3_mp_follow(uint32_t camera, uint32_t x, uint32_t y, uint32_t axis);

/* Nonzero while the multiplayer program runs: the places below are the single-player program's,
 * and its maps have no Mirrored Levels cheat. */
int openrac_rac3_kbm_multiplayer(void);

/* Where the keyboard and mouse reads the game, on the running disc. */
typedef struct openrac_rac3_kbm_places {
    uint32_t hero;         /* the hero's block: +0x1228 the item in his hand */
    uint32_t quick_select; /* the first Quick Select ring: eight item words, 0 for an empty slot */
    uint32_t mirror;       /* the Mirrored Levels cheat's byte, set while it is on */
} openrac_rac3_kbm_places;

/* Fills `out` for the running disc. */
void openrac_rac3_kbm_places_of(openrac_rac3_kbm_places* out);

/* The running program's font table, where the keys' icons are painted (key_icons.hpp): +0 the two
 * fonts' headers, +8 their glyph tables. */
uint32_t openrac_rac3_kbm_fonts(void);
/* Multiplayer: equips gadget `gadget` (a base id: 1 N60 ... 9 Morph) for the first local player
 * as the game's own equip by id does. Returns 0 when the player does not own it or no match runs. */
int openrac_rac3_mp_equip(int gadget);

/* Multiplayer: the gadget in the first local player's hand (its id, upgraded ones from 16, 10 the
 * wrench), 0 for none (with a flag, in a vehicle, dead) or when no match runs. */
int openrac_rac3_mp_held(void);
/* Multiplayer: the weapon that player held last, the one in hand when it is a weapon; 0 for none. */
int openrac_rac3_mp_last_weapon(void);

/* Multiplayer: how far the first local player's view is zoomed in, as the game scales its sticks by
 * it: 1 for none (or when no match runs), less through a scope. */
float openrac_rac3_mp_zoom(void);
/* Multiplayer: whether that player is dead, on the map that picks where to come back. */
int openrac_rac3_mp_dead(void);

/* Turns the vehicle or turret the player is in (`touch`, the on-screen pad's context) by the mouse
 * itself, `yaw` radians to the left and `down` radians down (vehicle_mouse.c). Called every tick in
 * one, also with no motion. Returns 0 when it is not the mouse's to turn: another camera hook, or
 * the right stick, does. */
int openrac_rac3_vehicle_mouse(const char* touch, float yaw, float down);
/* The player is in no vehicle: the driver's look around is over. */
void openrac_rac3_vehicle_left(void);

/* Single player's Hovership, a tick: the mouse turned `yaw` radians to the left and `down` radians
 * down. Sets the right stick (x right, y down, -1 to 1) that turns the ship there by the game's own
 * steering. Returns 0 when the hero flies none. */
int openrac_rac3_ship_stick(float yaw, float down, float* x, float* y);

/* Asks for `item` in the hero's hand as the game's own request does (hero_item_request, in the
 * loaded level). Returns 0 when no single-player level is loaded or the game refuses it. */
int openrac_rac3_equip(int item);

#ifdef __cplusplus
}
#endif

#endif
