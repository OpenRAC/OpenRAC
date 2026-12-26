/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The bot's view. A hand turns it: a turn builds up, has a fastest speed and overshoots a target
 * that changes its way, and the hand shakes more in a fast turn and right after a foe appeared.
 * The camera's steer calls it (fps_mouse.c), as it calls the mouse for a player. */
#include <math.h>

#include "mp_bot_mind.h"

/* The camera's state (mouse_cameras.h). */
#define BODY_YAW 0x40u
#define BODY_PITCH 0x60u
#define BODY_PITCH_UP 0xB4u
#define BODY_PITCH_DOWN 0xB8u

/* The share of the way that is left which one tick turns, in a fight and while looking around. */
#define TENSE_PULL 0.24f
#define CALM_PULL 0.09f
/* Looking around is this much slower than the fastest turn. */
#define CALM_SPEED 0.45f

/* The hand's error comes and goes: the share that fades in a tick, and what is added. */
#define SHAKE_FADES 0.05f
#define SHAKE_COMES 0.31f
/* The error grows by this much in the fastest turn, and by this much when a foe appears. */
#define SHAKE_OF_TURN 2.5f
#define SHAKE_OF_SURPRISE 2.0f

/* Returns the next speed of a turn that has `left` to go. */
static float turn_speed(float speed, float left, float pull, float fastest) {
    const float build = mind.traits->turn_build;
    float wanted = left * pull;

    wanted = fmaxf(-fastest, fminf(fastest, wanted));

    return speed + fmaxf(-build, fminf(build, wanted - speed));
}

/* Lets the hand's error drift. */
static float shake_on(float error, float size) {
    return error * (1.0f - SHAKE_FADES) + (mind_chance() * 2.0f - 1.0f) * size * SHAKE_COMES;
}

/* Returns how much more than usual the hand is off now. */
static float shake_now(void) {
    float more = 1.0f + SHAKE_OF_TURN * fabsf(mind.yaw_speed) / mind.traits->turn_fastest;

    /* The first second on a foe is the worst. */
    if (mind.foe >= 0 && mind.foes[mind.foe].visible) {
        const unsigned seen = mind.tick - mind.foes[mind.foe].seen_since;

        more += SHAKE_OF_SURPRISE * fmaxf(0.0f, 1.0f - (float)seen / MIND_SECOND);
    }

    return more * mind.traits->shake;
}

int mp_bot_steer(gaddr body) {
    /* A player turns their own view. */
    if (!mp_bot()) {
        return 0;
    }

    /* Between two lives the camera is the game's. */
    if (mind.hero == 0 || mind.traits == NULL) {
        return 1;
    }

    const float x = mind.look[0] - mind.at[0], y = mind.look[1] - mind.at[1];
    const float down = mind.at[2] + MIND_EYES - mind.look[2];
    const float yaw = GREF(float, body + BODY_YAW), pitch = GREF(float, body + BODY_PITCH);
    const float size = mind.look_tense ? shake_now() : 0.0f;
    const float pull = mind.look_tense ? TENSE_PULL : CALM_PULL;
    const float fastest = mind.traits->turn_fastest * (mind.look_tense ? 1.0f : CALM_SPEED);

    mind.shake_yaw = shake_on(mind.shake_yaw, size);
    mind.shake_pitch = shake_on(mind.shake_pitch, size * 0.5f);

    const float yaw_left = mind_wrap(atan2f(y, x) - yaw);
    const float pitch_left = atan2f(down, hypotf(x, y)) - pitch;

    mind.off_target = hypotf(yaw_left, pitch_left);
    mind.yaw_speed = turn_speed(mind.yaw_speed, yaw_left + mind.shake_yaw, pull, fastest);
    mind.pitch_speed = turn_speed(mind.pitch_speed, pitch_left + mind.shake_pitch, pull, fastest);
    mind.yaw = mind_wrap(yaw + mind.yaw_speed);
    mind.pitch = pitch + mind.pitch_speed;

    const float up = GREF(float, body + BODY_PITCH_UP), low = GREF(float, body + BODY_PITCH_DOWN);

    mind.pitch = fmaxf(fminf(up, low), fminf(fmaxf(up, low), mind.pitch));
    GREF(float, body + BODY_YAW) = mind.yaw;
    GREF(float, body + BODY_PITCH) = mind.pitch;

    return 1;
}
