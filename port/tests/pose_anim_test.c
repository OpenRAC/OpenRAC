/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * A posed moby's animation (openrac/pose_anim.h), against a moby that animates as the game's do
 * (its time to the next key on by its speed times the key's length each tick, round the seq):
 * - a new seq is blended into, a blend plays on at its own speed, a moby far from the pose is put
 *   there;
 * - while the poses stop coming (a stall of the sender's), the moby stops within a key of the
 *   last one, and is never put back, which would show as rubberbanding;
 * - at the end of a seq that plays once, the moby ahead of the poses (as it comes out of its
 *   blend) does not run round into the seq's start;
 * - while the sender blends, the moby waits on the key the blend goes to;
 * - running with the poses, it keeps to them within a fraction of a key;
 * - a pose's velocity is a tick's move by the port's 60 ticks a second on every disc.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "openrac/pose_anim.h"

/* Stops the program with the line and the condition when the condition is false. */
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

/* A key's length at speed 1, in keys a tick (the hero's walk and stop seqs). */
#define KEY 0.25f

/* A moby that animates as the game's do, with counts of what happened to it. */
typedef struct {
    int frames;  /* The keys in its seq. */
    int frame;   /* The key it is on. */
    float time;  /* Its time into the key, 0 to 1. */
    float speed; /* Its speed, as the step set it. */
    int wrapped; /* Times it came round to its first key. */
    int set;     /* Times it was put at a pose. */
} Moby;

/* The pose's place `place` keys into seq 3 at `speed`; one tick of the moby after it. */
static int tick(Moby* m, float place, float speed, int blending) {
    pose_anim_in in = {
        .frames = m->frames,
        .moby_seq = 3,
        .moby_target = 3,
        .moby_frame = m->frame,
        .moby_time = m->time,
        .pose_seq = 3,
        .pose_frame = (int)place,
        .pose_time = place - floorf(place),
        .pose_speed = speed,
        .pose_blending = blending,
    };
    float s = 0.0f;
    const int action = pose_anim_step(&in, &s);

    /* The step put the moby at the pose: on its key, at the start of it while blending. */
    if (action == POSE_ANIM_SET) {
        m->frame = in.pose_frame;
        m->time = blending ? 0.0f : in.pose_time;
        ++m->set;
    }

    m->speed = s;
    m->time += s * KEY;

    /* Move on a key each time the time passes 1. */
    while (m->time >= 1.0f) {
        m->time -= 1.0f;

        /* Past the last key, round to the first. */
        if (++m->frame == m->frames) {
            m->frame = 0;
            ++m->wrapped;
        }
    }

    return action;
}

/* The keys the moby is ahead of `place`, the short way round. */
static float ahead(const Moby* m, float place) {
    float d = (float)m->frame + m->time - place;

    /* More than half the seq ahead is behind, the other way round. */
    while (d > 0.5f * (float)m->frames) {
        d -= (float)m->frames;
    }

    /* More than half the seq behind is ahead. */
    while (d < -0.5f * (float)m->frames) {
        d += (float)m->frames;
    }

    return d;
}

/* Checks each action the step picks: blend into a new seq, wait in a blend, put the moby, run. */
static void the_actions(void) {
    pose_anim_in in =
        {.frames = 13,
         .moby_seq = 3,
         .moby_target = 3,
         .moby_frame = 4,
         .pose_seq = 5,
         .pose_frame = 4,
         .pose_speed = 0.55f};
    float s = 0.0f;

    CHECK(pose_anim_step(&in, &s) == POSE_ANIM_BLEND);
    in.pose_seq = 3;
    in.moby_seq = 0xFF; /* in its blend */
    CHECK(pose_anim_step(&in, &s) == POSE_ANIM_BLENDING);
    in.moby_seq = 3;
    in.pose_frame = 9;
    CHECK(pose_anim_step(&in, &s) == POSE_ANIM_SET && s == 0.55f);
    /* Round the seq the short way: key 12 to key 0 is one key on, not twelve back. */
    in.moby_frame = 12;
    in.pose_frame = 0;
    CHECK(fabsf(pose_anim_error(&in) - 1.0f) < 1e-6f);
    CHECK(pose_anim_step(&in, &s) == POSE_ANIM_RUN && s > 0.55f);
}

/* Checks that while the poses stall, the moby stops within a key of the last one and is never
 * put. */
static void a_stall(void) {
    Moby m = {.frames = 22};
    float place = 0.0f;

    /* Ten seconds of ticks. */
    for (int t = 0; t < 600; ++t) {
        /* Running at 1.33 but for ticks 200 to 260 (the poses held at the last one). */
        const int stalled = t >= 200 && t < 260;

        /* The poses move on only when not stalled. */
        if (!stalled) {
            place = fmodf(place + 1.33f * KEY, 22.0f);
        }

        tick(&m, place, 1.33f, 0);
        CHECK(ahead(&m, place) <= 1.0f + 1e-4f);

        /* Once the moby has caught up, and before the stall, it keeps close to the poses. */
        if (t > 30 && t < 200) {
            CHECK(fabsf(ahead(&m, place)) < 0.6f);
        }
    }

    CHECK(m.set == 0);
    /* Back with the poses: a tick on from the last (its own tick follows the pose's). */
    CHECK(fabsf(ahead(&m, place) - 1.33f * KEY) < 0.05f);
}

/* Checks that the moby ahead of the poses at the end of a seq that plays once does not wrap. */
static void the_end_of_a_seq_that_plays_once(void) {
    /* The stop seq: 13 keys, from key 4 at 0.55 then 1.0, the last pose at 11.59, held there
     * until the next seq comes (12 ticks later); the moby out of its blend 0.9 of a key ahead. */
    Moby m = {.frames = 13, .frame = 4, .time = 0.9f};
    float place = 4.0f;

    /* A second of ticks: slow at first, then at full speed, the poses held at the end. */
    for (int t = 0; t < 60; ++t) {
        const float speed = t < 20 ? 0.55f : 1.0f;

        place = fminf(place + speed * KEY, 11.59f);
        tick(&m, place, speed, 0);
        CHECK(m.frame >= 4 && ahead(&m, place) <= 1.0f + 1e-4f);
    }

    CHECK(m.wrapped == 0 && m.set == 0);
}

/* Checks that while the sender blends, the moby waits on the key the blend goes to. */
static void the_sender_blends(void) {
    /* Out of its own (shorter) blend on key 8, the moby waits there while the sender's goes on. */
    Moby m = {.frames = 22, .frame = 8};

    /* Ten ticks of the sender's blend. */
    for (int t = 0; t < 10; ++t) {
        tick(&m, 8.0f, 0.6f, 1);
        CHECK(m.frame == 8 && m.time == 0.0f && m.speed == 0.0f);
    }
    /* Behind the key, it runs to it. */
    m.frame = 7;
    m.time = 0.5f;
    tick(&m, 8.0f, 0.6f, 1);
    CHECK(m.speed > 0.0f);
}

/* Checks a tick's move at 60 ticks a second, whichever disc's video rate. */
static void a_velocity(void) {
    CHECK(POSE_TICKS_A_SECOND == 60);
    CHECK(pose_velocity(0.25f) == 15.0f);
    CHECK(pose_velocity(-0.1f) == -0.1f * 60.0f);
}

/* Runs each check; a failed check stops the program. */
int main(void) {
    a_velocity();
    the_actions();
    a_stall();
    the_end_of_a_seq_that_plays_once();
    the_sender_blends();
    puts("pose_anim: all passed");

    return 0;
}
