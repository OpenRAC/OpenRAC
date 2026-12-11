/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Ratchet & Clank: who a camera script belongs to (camera_script.c), with no game memory, so its
 * tests run alone (port/tests/camera_script_test.c).
 *
 * A script is the moby that calls CameraScript. The game knows one hero, so a moby the mods run for
 * a player of another game (the hero standing in elsewhere: world.c) would take this game's camera
 * for what that player did. Such a script is noted as the stand-in's: the game's C does not run,
 * its views are kept for the mods, and this game's camera is left alone, until that moby ends it.
 */
#ifndef RAC1_CAMERA_SCRIPT_H
#define RAC1_CAMERA_SCRIPT_H

#include <stdint.h>

/* The starts and ends a note holds for the mods before the oldest is dropped. */
#define RAC1_CAMERA_EVENTS 8

/* The camera script running now and the starts and ends not yet passed to the mods. */
typedef struct rac1_camera_note {
    int on;        /* a script is running */
    int stand_in;  /* the script is a stand-in's: this game's camera is not in it */
    uint32_t moby; /* the moby that runs it, 0 none */
    int32_t id;    /* its class: the script's id for the mods */

    /* Starts and ends the mods are still to hear of, oldest at `first`. */
    struct {
        int32_t id;  /* the script's class */
        int started; /* 1 a start, 0 an end */
    } events[RAC1_CAMERA_EVENTS];

    unsigned first; /* the oldest event */
    unsigned count; /* the events waiting */
} rac1_camera_note;

/* What a call that sets the script's view does. */
enum {
    RAC1_CAMERA_VIEW_RUN,  /* the game's C runs */
    RAC1_CAMERA_VIEW_KEEP, /* kept for the mods, not run */
    RAC1_CAMERA_VIEW_DROP  /* neither: another's, and this game has a script of its own */
};

/* Queues a start (`started` 1) or an end (0) of the script of class `id` for the mods. */
static inline void rac1_camera_note_event(rac1_camera_note* n, int32_t id, int started) {
    /* The mods hear once a tick: a full queue loses the oldest pair's start, not the news. */
    if (n->count == RAC1_CAMERA_EVENTS) {
        n->first = (n->first + 1u) % RAC1_CAMERA_EVENTS;
        --n->count;
    }

    const unsigned at = (n->first + n->count) % RAC1_CAMERA_EVENTS;

    n->events[at].id = id;
    n->events[at].started = started;
    ++n->count;
}

/* Ends the script noted, telling the mods if one was running. */
static inline void rac1_camera_note_end(rac1_camera_note* n) {
    /* The mods hear of an end only for a script they heard start. */
    if (n->on) {
        rac1_camera_note_event(n, n->id, 0);
    }

    n->on = 0;
    n->stand_in = 0;
    n->moby = 0;
}

/* Notes a script started by `moby` of class `id`, a stand-in's when `stand_in` is set. */
static inline void rac1_camera_note_begin(
    rac1_camera_note* n, uint32_t moby, int32_t id, int stand_in
) {
    n->on = 1;
    n->stand_in = stand_in;
    n->moby = moby;
    n->id = id;
    rac1_camera_note_event(n, id, 1);
}

/* CameraScript called by `moby` of class `id`, the hero standing in elsewhere or not: 1 when the
 * game's C runs. */
static inline int rac1_camera_note_start(
    rac1_camera_note* n, uint32_t moby, int32_t id, int standing
) {
    /* The moby running the script asks again: no new start. */
    if (n->on && n->moby == moby) {
        /* Asked again by the moby that runs it (several do so whenever the camera is not
         * theirs). */
        return !n->stand_in;
    }

    /* The hero stands in elsewhere, so this script is a stand-in's. */
    if (standing) {
        /* A script of this game's own keeps the camera from a stand-in's. */
        if (n->on && !n->stand_in) {
            return 0; /* this game's own goes on */
        }

        rac1_camera_note_end(n);
        rac1_camera_note_begin(n, moby, id, 1);
        return 0;
    }

    rac1_camera_note_end(n);
    rac1_camera_note_begin(n, moby, id, 0);

    return 1;
}

/* CameraScript2 called by `moby`: 1 when the game's C runs. */
static inline int rac1_camera_note_stop(rac1_camera_note* n, uint32_t moby, int standing) {
    /* No script is noted: the game's C runs unless the hero stands in elsewhere. */
    if (!n->on) {
        return !standing;
    }

    const int theirs = n->moby == moby;

    /* A stand-in's script ends by its own moby or by another stand-in call. */
    if (n->stand_in) {
        /* A call of this game's own from another moby runs and leaves the stand-in's note. */
        if (!theirs && !standing) {
            return 1;
        }

        rac1_camera_note_end(n);
        return 0;
    }

    /* A stand-in call from another moby does not end this game's own script. */
    if (standing && !theirs) {
        return 0;
    }

    rac1_camera_note_end(n);

    return 1;
}

/* set_camera_position or set_camera_rotation called by `moby`. */
static inline int rac1_camera_note_view(const rac1_camera_note* n, uint32_t moby, int standing) {
    /* A stand-in's script keeps every view its moby or another stand-in sets. */
    if (n->on && n->stand_in && (n->moby == moby || standing)) {
        return RAC1_CAMERA_VIEW_KEEP;
    }

    /* A stand-in's view while this game's own script runs is dropped. */
    if (n->on && !n->stand_in && standing && n->moby != moby) {
        return RAC1_CAMERA_VIEW_DROP;
    }

    return RAC1_CAMERA_VIEW_RUN;
}

/* The hero put in place by `moby` (Hero_ResetToPosition) in `state`, 0 his own control: 1 when the
 * game's C runs. For a stand-in it would be another player's hero, in this game, with the camera
 * started again behind him. A moby that holds this game's hero by a script of this game's still
 * lets him go, a member near or not. */
static inline int rac1_camera_note_reset(
    const rac1_camera_note* n, uint32_t moby, int state, int standing
) {
    /* The stand-in's own moby does not move this game's hero. */
    if (n->on && n->stand_in && n->moby == moby) {
        return 0;
    }

    /* Outside a stand-in, the game's C runs as it always does. */
    if (!standing) {
        return 1;
    }

    return state == 0 && n->on && n->moby == moby;
}

/* The states a moby's script holds the hero in, standing still for it: entered for a stand-in, they
 * are let go at once (rac1_stand_in_end). */
static inline int rac1_camera_hold_state(int state) {
    return state == 0x72 || state == 0x1F || state == 0x3B || state == 0x32;
}

#endif
