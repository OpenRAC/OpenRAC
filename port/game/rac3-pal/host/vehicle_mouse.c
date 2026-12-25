/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Up Your Arsenal: vehicles and turrets turned by the mouse itself (mouse_cameras.h). The game
 * turns them by the pad's stick, through speeds it eases; the mouse turns the same angles at once.
 * All of it runs at the pad's read, before the tick's updates, which clamp the angles and build the
 * gun, the ship and the camera from them as after a stick's turn. With no motion nothing is
 * written.
 *
 * - The mounted turret (single player: Marcadia, the Kerwan missions; mounted_turret_update,
 *   func_L04_003D1550): the turret's yaw and its pitch, from which it places its camera.
 * - A match's Hovership, its driver (hover_vehicle_fly, func_L39_005446C0): the ship's yaw and
 *   pitch, and the camera's arm with them, which would else ease after the ship.
 * - A match's Hovership, its gunner (hover_vehicle_gunner_update, func_L39_00545B20): the player's
 *   camera angles, which that update reads, clamps and places the camera by.
 * - The Turboslider's driver (vehicle_camera_move, func_L09_00407670; a match's
 *   camera_vehicle_move_mp, func_L39_00572490): the camera's arm, so the driver looks around. The
 *   car does not turn with it. The view goes back behind the car when the mouse rests.
 *
 * Single player's Hovership keeps the game's own steering, and its speed: the mouse says where the
 * ship should point, and the right stick is held as the game needs it to get there and stop.
 */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "mouse_cameras.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "rac3_version.h"

#define FIRST_MP_MAP 40
#define RADIANS 0.017453292f /* a degree */
#define PI_F 3.1415927f

/* The vehicle single player's hero rides, and its camera entry (Veldin's 0x001E2A40). */
#define HERO_VEHICLE RAC3_ADDR(0x001A65C0u)
#define CAMERA_ENTRIES RAC3_LADDR(1, 0x001E2A40u)
/* A match's player: a word above 0 while it cannot act, its vehicle, its camera entry. */
#define PLAYER_STUNNED 0x320u
#define PLAYER_VEHICLE 0x2528u
#define PLAYER_CAMERA 0x2530u
/* A match's vehicle record: its moby, its driver, its health. */
#define VEHICLE_MOBY 0x2D0u
#define VEHICLE_DRIVER 0x2D8u
#define VEHICLE_HEALTH 0x308u

/* A moby: its state, its variables, its class and its yaw. */
#define MOBY_STATE 0x20u
#define MOBY_VARS 0x68u
#define MOBY_CLASS 0xAAu
#define MOBY_YAW 0xF8u
#define CLASS_TURBOSLIDER 0x107C       /* a match's and the museum's */
#define CLASS_TURBOSLIDER_STORY 0x1A17 /* single player's */
#define CLASS_HOVERSHIP 0x107E

/* A camera entry: its pitch (> 0 looks down) and yaw, its camera, the camera asked for. A
 * camera's data has the arm from what it looks at to itself. */
#define ENTRY_PITCH 0x14u
#define ENTRY_YAW 0x18u
#define ENTRY_CAMERA 0x50u
#define ENTRY_ASKED 0x24Cu
#define ASKED_VEHICLE 0x1D
#define CAMERA_DATA 0x70u
#define DATA_ARM 0x70u

/* The turret's variables: its pitch (> 0 looks up) within 30 degrees; its state with the hero in
 * it. */
#define TURRET_PITCH 0xA0u
#define TURRET_PITCH_MAX 0.52359879f
#define TURRET_RIDDEN 2

/* The Hovership's variables: its pitch (> 0 looks down) within its limits, whether it flies over
 * flat ground (else it turns about its own axis), its gunner's camera (-1: not set up yet). */
#define SHIP_PITCH 0x350u
#define SHIP_PITCH_MAX (20.0f * RADIANS)
#define SHIP_PITCH_MIN (-15.0f * RADIANS)
#define SHIP_FLAT 0x3BCu
#define SHIP_GUNNER_CAMERA 0x3ACu

/* What part of the way a vehicle camera's arm eases a tick (vec3_lerp in the two updates). */
#define ARM_EASE 0.045f
/* The driver's look: how high the arm goes, how long it stays after the mouse rests (ticks), and
 * what part of it is left each tick on its way back. */
#define LOOK_ARM_MIN (4.0f * RADIANS)
#define LOOK_ARM_MAX (65.0f * RADIANS)
#define LOOK_REST_TICKS 75
#define LOOK_KEPT 0.94f
#define LOOK_END 0.002f

gaddr rac3_mp_touch_player(void); /* mp_fixes.c */

/* The Turboslider's look: the camera it is for, its turn and tilt, the arm the game would have,
 * the arm written last and the ticks since the mouse moved. */
typedef struct DriverLook {
    gaddr camera;
    float yaw;
    float down;
    float own[3];
    float written[3];
    int rest;
} DriverLook;

static DriverLook s_look;

/* Returns `value` within `low` and `high`. */
static float within(float value, float low, float high) {
    return value < low ? low : value > high ? high : value;
}

/* Returns angle `a` brought into -pi to pi. */
static float wrapped(float a) {
    return remainderf(a, 2.0f * PI_F);
}

/* Returns whether `size` bytes at `a` are in the game's memory. */
static int in_memory(gaddr a, uint32_t size) {
    return a >= 0x00100000u && a < openrac_guest_ram_size - size;
}

/* Returns moby `moby`'s variables, 0 for none in memory. */
static gaddr vars_of(gaddr moby) {
    const gaddr vars = in_memory(moby, 0x100u) ? GREF(gaddr, moby + MOBY_VARS) : 0;

    return in_memory(vars, 0x400u) ? vars : 0;
}

/* Returns the arm of the vehicle camera of entry `entry`, 0 when another camera runs. */
static gaddr vehicle_arm(gaddr entry) {
    /* No entry, or the player's camera is not a vehicle's. */
    if (!in_memory(entry, 0x460u) || GREF(int32_t, entry + ENTRY_ASKED) != ASKED_VEHICLE) {
        return 0;
    }

    const gaddr camera = GREF(gaddr, entry + ENTRY_CAMERA);
    const gaddr data = in_memory(camera, 0x100u) ? GREF(gaddr, camera + CAMERA_DATA) : 0;

    return in_memory(data, 0x100u) ? data + DATA_ARM : 0;
}

/* Turns the vector `v` by `yaw` about the world's up and raises it by `up`, kept from `low` to
 * `high` above the ground. */
static void turn_arm(float v[3], float yaw, float up, float low, float high) {
    const float flat = hypotf(v[0], v[1]);
    const float length = hypotf(flat, v[2]);
    const float to = atan2f(v[1], v[0]) + yaw;
    const float now = atan2f(v[2], flat);

    /* An arm already past a limit is not pushed further, nor pulled back by it. */
    const float height = within(now + up, fminf(low, now), fmaxf(high, now));

    v[0] = length * cosf(height) * cosf(to);
    v[1] = length * cosf(height) * sinf(to);
    v[2] = length * sinf(height);
}

/* The mounted turret `moby`: its yaw and pitch. */
static int turn_turret(gaddr moby, float yaw, float down) {
    const gaddr vars = vars_of(moby);

    /* Only with the hero in it. */
    if (vars == 0 || GREF(uint8_t, moby + MOBY_STATE) != TURRET_RIDDEN) {
        return 0;
    }

    /* No motion: the turret stands as it is. */
    if (yaw != 0.0f || down != 0.0f) {
        const float pitch = GREF(float, vars + TURRET_PITCH) - down;

        GREF(float, moby + MOBY_YAW) = wrapped(GREF(float, moby + MOBY_YAW) + yaw);
        GREF(float, vars + TURRET_PITCH) = within(pitch, -TURRET_PITCH_MAX, TURRET_PITCH_MAX);
    }

    return 1;
}

/* A match's Hovership `moby` flown by the player of camera entry `entry`: the ship and its
 * camera's arm. */
static int turn_ship(gaddr moby, gaddr entry, float yaw, float down) {
    const gaddr vars = vars_of(moby);

    /* Off flat ground the ship turns about an axis of its own: the stick turns it. */
    if (vars == 0 || GREF(int32_t, vars + SHIP_FLAT) == 0) {
        return 0;
    }

    /* No motion: the ship flies on. */
    if (yaw == 0.0f && down == 0.0f) {
        return 1;
    }

    const float was = GREF(float, vars + SHIP_PITCH);
    const float pitch = within(was + down, SHIP_PITCH_MIN, SHIP_PITCH_MAX);
    const gaddr arm = vehicle_arm(entry);

    GREF(float, moby + MOBY_YAW) = wrapped(GREF(float, moby + MOBY_YAW) + yaw);
    GREF(float, vars + SHIP_PITCH) = pitch;

    /* The camera turns with the ship, not after it. */
    if (arm != 0) {
        float v[3] = {GREF(float, arm), GREF(float, arm + 4u), GREF(float, arm + 8u)};

        turn_arm(v, yaw, pitch - was, -1.4f, 1.4f);
        GREF(float, arm) = v[0];
        GREF(float, arm + 4u) = v[1];
        GREF(float, arm + 8u) = v[2];
    }

    return 1;
}

/* A match's Hovership `moby` with the player of camera entry `entry` at its bombs: that camera's
 * angles, which the gunner's update turns on from and clamps. */
static int turn_gunner(gaddr moby, gaddr entry, float yaw, float down) {
    const gaddr vars = vars_of(moby);

    /* The gunner's camera is not set up yet. */
    if (vars == 0 || !in_memory(entry, 0x460u) || GREF(int32_t, vars + SHIP_GUNNER_CAMERA) == -1) {
        return 0;
    }

    /* No motion: the camera stands. */
    if (yaw != 0.0f || down != 0.0f) {
        GREF(float, entry + ENTRY_YAW) = wrapped(GREF(float, entry + ENTRY_YAW) + yaw);
        GREF(float, entry + ENTRY_PITCH) = wrapped(GREF(float, entry + ENTRY_PITCH) + down);
    }

    return 1;
}

/* The look of the driver of a Turboslider with camera entry `entry`: the camera's arm turned about
 * the car. The game goes on easing the arm it would have, which is followed from what it made of
 * the arm written last. */
static int look_around(gaddr entry, float yaw, float down) {
    const gaddr arm = vehicle_arm(entry);

    /* Another camera runs, a scene's say. */
    if (arm == 0) {
        s_look = (DriverLook){0};
        return 0;
    }

    const float now[3] = {GREF(float, arm), GREF(float, arm + 4u), GREF(float, arm + 8u)};
    const int ran =
        now[0] != s_look.written[0] || now[1] != s_look.written[1] || now[2] != s_look.written[2];

    /* A new camera, or no look: the arm is the game's own. */
    if (s_look.camera != arm || (s_look.yaw == 0.0f && s_look.down == 0.0f)) {
        s_look = (DriverLook){.camera = arm, .own = {now[0], now[1], now[2]}};
    } else if (ran) {
        /* What the game added to the arm written goes to its own one. */
        for (int i = 0; i < 3; ++i) {
            s_look.own[i] = now[i] + (1.0f - ARM_EASE) * (s_look.own[i] - s_look.written[i]);
        }
    }

    /* The mouse at rest for a while: the view goes back behind the car. */
    if (yaw != 0.0f || down != 0.0f) {
        s_look.rest = 0;
    } else if (++s_look.rest > LOOK_REST_TICKS) {
        s_look.yaw *= LOOK_KEPT;
        s_look.down *= LOOK_KEPT;

        /* Near enough: the game's own view again. */
        if (fabsf(s_look.yaw) + fabsf(s_look.down) < LOOK_END) {
            s_look.yaw = s_look.down = 0.0f;
        }
    }

    const float rise = atan2f(s_look.own[2], hypotf(s_look.own[0], s_look.own[1]));

    s_look.yaw = wrapped(s_look.yaw + yaw);
    s_look.down = within(
        s_look.down + down, fminf(LOOK_ARM_MIN - rise, 0.0f), fmaxf(LOOK_ARM_MAX - rise, 0.0f)
    );

    float v[3] = {s_look.own[0], s_look.own[1], s_look.own[2]};

    /* No look: the arm stays the game's, to the bit. */
    if (s_look.yaw != 0.0f || s_look.down != 0.0f) {
        turn_arm(v, s_look.yaw, s_look.down, LOOK_ARM_MIN, LOOK_ARM_MAX);

        /* The game eases the arm towards its own this tick: written that much too far, the look
         * comes out whole. */
        for (int i = 0; i < 3; ++i) {
            v[i] = (v[i] - ARM_EASE * s_look.own[i]) / (1.0f - ARM_EASE);
        }

        GREF(float, arm) = v[0];
        GREF(float, arm + 4u) = v[1];
        GREF(float, arm + 8u) = v[2];
    }

    /* What the game starts from, to see next tick what it added. */
    for (int i = 0; i < 3; ++i) {
        s_look.written[i] = v[i];
    }

    return 1;
}

/* A match: the first local player's vehicle. */
static int turn_match_vehicle(float yaw, float down) {
    const gaddr player = rac3_mp_touch_player();
    const gaddr vehicle = player != 0 ? GREF(gaddr, player + PLAYER_VEHICLE) : 0;

    /* On foot, or a vehicle that blew up. */
    if (!in_memory(vehicle, 0x340u) || !(GREF(float, vehicle + VEHICLE_HEALTH) > 0.0f)) {
        return 0;
    }

    const gaddr moby = GREF(gaddr, vehicle + VEHICLE_MOBY);
    const gaddr entry = GREF(gaddr, player + PLAYER_CAMERA);
    const int drives = GREF(gaddr, vehicle + VEHICLE_DRIVER) == player;

    /* No moby in memory: nothing to turn. */
    if (!in_memory(moby, 0x100u)) {
        return 0;
    }

    /* While the player cannot act the game stops the stick, so the mouse too. */
    if (GREF(int16_t, player + PLAYER_STUNNED) > 0) {
        yaw = down = 0.0f;
    }

    /* The Turboslider's other seat has the first-person camera, which has its own hook. */
    switch (GREF(int16_t, moby + MOBY_CLASS)) {
        case CLASS_HOVERSHIP:
            return drives ? turn_ship(moby, entry, yaw, down) : turn_gunner(moby, entry, yaw, down);
        case CLASS_TURBOSLIDER:
        case CLASS_TURBOSLIDER_STORY:
            return drives ? look_around(entry, yaw, down) : 0;
        default:
            return 0;
    }
}

int openrac_rac3_vehicle_mouse(const char* touch, float yaw, float down) {
    /* A motion that is no number turns nothing. */
    if (!isfinite(yaw) || !isfinite(down)) {
        yaw = down = 0.0f;
    }

    /* A match has its own players and records. */
    if (openrac_game_loaded_overlay() >= FIRST_MP_MAP) {
        return turn_match_vehicle(yaw, down);
    }

    /* The hero's turret, or his Turboslider. */
    if (strcmp(touch, "turret") == 0) {
        return turn_turret(GREF(gaddr, HERO_VEHICLE), yaw, down);
    }

    return strcmp(touch, "turboslider") == 0
           && look_around(OPENRAC_LDATA(1, (gaddr)CAMERA_ENTRIES), yaw, down);
}

/* ---- Single player's Hovership ---- */

/* Single player's camera settings: the mode in use, and for each of the three modes 8 players'
 * words that say whether its up/down and its left/right are inverted. */
#define CAMERA_MODE RAC3_ADDR(0x001439F4u)
#define CAMERA_INVERT_H RAC3_ADDR(0x00143A70u)
#define CAMERA_INVERT_V (CAMERA_INVERT_H - 0x60u)
#define CAMERA_MODES 3

/* The ship's turn a tick, radians to the left (its variables' +0x2A8). Each tick keeps SHIP_KEPT
 * of it and adds the stick's x times SHIP_TURN; the stick's y times SHIP_TILT goes to the pitch
 * (vehicle_drive_update.c, func_L18_00352350, at the port's 60 ticks). */
#define SHIP_RATE 0x2A8u
#define SHIP_KEPT 0.9166667f
#define SHIP_TURN 0.002424f
#define SHIP_TILT 0.01f
/* The ship's pitch limits there: 30 degrees down, 25 up. */
#define STORY_PITCH_MAX (30.0f * RADIANS)
#define STORY_PITCH_MIN (-25.0f * RADIANS)
/* The most the ship can be behind the mouse, and the least that still moves the stick. */
#define SHIP_BEHIND_MAX 0.8f
#define SHIP_BEHIND_MIN 0.0008f
/* A turn a tick that has run out. */
#define SHIP_AT_REST 0.0001f
/* The part of the way left that one tick takes, and the part of the stick's power that the ship
 * counts on to stop. */
#define SHIP_GAIN 0.35f
#define SHIP_BRAKE 0.85f

static int s_steers;   /* the mouse has steered since the ship was boarded */
static float s_behind; /* how far the ship still has to turn, radians to the left */
static float s_lower;  /* how far down its nose still has to go */
static float s_yaw;    /* its yaw at the last tick */
static float s_pitch;  /* its pitch at the last tick */

int openrac_rac3_ship_stick(float yaw, float down, float* x, float* y) {
    const gaddr vars = vars_of(GREF(gaddr, HERO_VEHICLE));

    *x = *y = 0.0f;

    /* No ship, or a motion that is no number. */
    if (vars == 0 || !isfinite(yaw) || !isfinite(down)) {
        s_steers = 0;
        return vars != 0;
    }

    const float rate = GREF(float, vars + SHIP_RATE);
    const float heading = GREF(float, GREF(gaddr, HERO_VEHICLE) + MOBY_YAW);
    const float pitch = GREF(float, vars + SHIP_PITCH);

    /* A mouse that takes over starts from the way the ship points. */
    if (!s_steers) {
        s_steers = 1;
        s_behind = s_lower = 0.0f;
        s_yaw = heading;
        s_pitch = pitch;
    }

    /* What the last tick turned is done. */
    s_behind = within(s_behind - wrapped(heading - s_yaw) + yaw, -SHIP_BEHIND_MAX, SHIP_BEHIND_MAX);
    s_lower = within(
        s_lower - (pitch - s_pitch) + down, STORY_PITCH_MIN - pitch, STORY_PITCH_MAX - pitch
    );
    s_yaw = heading;
    s_pitch = pitch;

    /* As fast as the ship can turn and still stop where the mouse points. A turn too small to see
     * waits for more. */
    if (fabsf(s_behind) >= SHIP_BEHIND_MIN || fabsf(rate) >= SHIP_AT_REST) {
        const float left = fabsf(s_behind);
        const float stops = SHIP_BRAKE * sqrtf(2.0f * SHIP_TURN * left);
        const float wanted = copysignf(fminf(SHIP_GAIN * left, stops), s_behind);

        *x = within((SHIP_KEPT * rate - wanted) / SHIP_TURN, -1.0f, 1.0f);
    }

    /* The pitch has no run-out. */
    if (fabsf(s_lower) >= SHIP_BEHIND_MIN) {
        *y = within(s_lower / SHIP_TILT, -1.0f, 1.0f);
    }

    const gaddr mode = GREF(uint8_t, CAMERA_MODE);

    /* The game knows three camera modes. */
    if (mode >= CAMERA_MODES) {
        return 1;
    }

    /* As the ship's update flips the two, which the mouse is not to feel: never left and right in
     * third person. */
    if (mode != 0 && GREF(int32_t, CAMERA_INVERT_H + 0x20u * mode) != 0) {
        *x = -*x;
    }

    /* Its up and down in every mode. */
    if (GREF(int32_t, CAMERA_INVERT_V + 0x20u * mode) != 0) {
        *y = -*y;
    }

    return 1;
}

void openrac_rac3_vehicle_left(void) {
    s_look = (DriverLook){0};
    s_steers = 0;
}
