/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Up Your Arsenal (PAL) at 60 Hz (pal60.c): the in-game scenes, which PAL's disc holds at 50 frames
 * a second and NTSC-U's at 60.
 *
 * A scene is a row of blocks of 1.6 seconds: 80 frames on PAL's disc, 96 on NTSC-U's. The players
 * (0x003A6890, 0x003BDBF8 and Veldin's 0x004AD9A0 and 0x004BA278) step one frame a tick and take the
 * next block after 80 ticks at 50 Hz and 96 at 60 Hz, so a PAL block has to last 96 ticks. A block:
 * - +0x00 the scene's frames, +0x0C its mobys, +0x10 the camera's entries, +0x14 the mobys' offsets;
 * - a camera entry a frame, 0x20 bytes: the position, a byte at +0x0C set where the picture cuts to
 *   another view, then the angles and the field of view;
 * - for each moby a position and a pose every two frames, which the player blends half and half on
 *   the odd frames (on an odd frame with a cut it takes the later one whole).
 *
 * When a block is unpacked, its camera entries and positions are spread over 96 ticks, in memory of
 * the port's own (a level leaves none free beside the block). The poses stay the disc's: rac3_scene60_pose picks the two either side of the tick and the
 * part between them. Nothing is blended across a cut, which comes on the odd tick nearest to its
 * time, as on NTSC-U's disc (1045 of 1065 cuts on NTSC-U's own tick).
 */
#include "scene60.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "game_protos.h"
#include "openrac/game_host.h"
#include "rac3_version.h"

/* The scene being played: the boot program's and the front end's, and Veldin's (in the level loaded). */
#define SCENE RAC3_ADDR(0x00225700u)
#define LEVEL_SCENE OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001E6D80u))

#ifdef RAC3_NTSC

/* NTSC-U's scenes are 60 frames a second on its disc: they play as they are. */
static void spread_block(gaddr scene) {
    (void)scene;
}

void rac3_scene60_pose(gaddr moby, Rac3Scene60Copy copy) {
    (void)moby;
    (void)copy;
}

#else

#define BLOCK_FRAMES 80
#define BLOCK_TICKS 96

#define SCENE_TICK 0x38u   /* in the block */
#define SCENE_BLOCK 0x3Cu  /* which block */
#define SCENE_LENGTH 0x40u /* halfword: the whole scene's frames */
#define SCENE_MOBYS 0x44u  /* halfword */
#define SCENE_CAMERA 0x64u
#define SCENE_MOBY_LIST 0x1A0u

#define CAMERA_ENTRY 0x20u
#define CAMERA_CUT 0x0Cu
#define CAMERA_ANGLES 0x10u
#define POSITION 0x10u
#define TICK_POSITIONS (BLOCK_TICKS / 2 + 1)

#define MOBY_CLASS 0x24u
#define MOBY_POSE 0x40u      /* byte, and the next one's at +0x41 */
#define MOBY_POSE_LIST 0x42u /* byte: which of its class's lists */
#define MOBY_POSE_PART 0x44u
#define MOBY_POSITIONS 0x68u
#define CLASS_POSE_LISTS 0x48u
#define POSE_LIST_COUNT 0x10u

/* Room for a spread block: its camera entries and 22 mobys' positions (PAL's scenes have 10 at
 * most). */
#define SPREAD_ROOM 0x5000u

/* Where a tick of the block falls. */
typedef struct {
    int frame, next_frame; /* the camera's */
    float frame_part;
    int pose;
    float pose_part;
} TickPlace;

static gaddr s_scene;  /* the scene whose block was spread last, 0 for none */
static gaddr s_camera; /* its spread camera entries: the scene still points there while it plays */
static TickPlace s_places[BLOCK_TICKS + 1];

/* The tick a cut at a frame of PAL's comes on: the odd one nearest to its time. */
static int cut_tick(int frame) {
    return 2 * (frame * 6 / 10) + 1;
}

/* Whether the picture cuts to another view at a frame. A cut on the block's first has nothing before it. */
static int is_cut(gaddr camera, int frame, int frames) {
    return frame > 0 && frame < frames
           && GREF(uint8_t, camera + (gaddr)frame * CAMERA_ENTRY + CAMERA_CUT) == 1;
}

/* Where a tick falls among the block's frames and poses, on its own side of every cut. */
static TickPlace place_of(int tick, gaddr camera, int frames) {
    int first = 0;
    int last = frames - 1;
    TickPlace place;

    for (int frame = 1; frame < frames; frame++) {
        if (!is_cut(camera, frame, frames)) {
            continue;
        }

        /* A cut still ahead ends the view shown. */
        if (tick < cut_tick(frame)) {
            last = frame - 1;
            break;
        }

        first = frame;
    }

    float at = (float)tick * BLOCK_FRAMES / BLOCK_TICKS;

    at = fminf(fmaxf(at, (float)first), (float)last);
    place.frame = (int)at;
    place.frame_part = at - (float)place.frame;
    place.next_frame = place.frame < last ? place.frame + 1 : place.frame;

    place.pose = place.frame / 2;
    place.pose_part = at / 2.0f - (float)place.pose;

    /* A cut between two poses: one or the other. */
    for (int frame = 2 * place.pose + 1; frame <= 2 * place.pose + 2; frame++) {
        if (is_cut(camera, frame, frames)) {
            place.pose_part = tick >= cut_tick(frame) ? 1.0f : 0.0f;
            break;
        }
    }

    return place;
}

/* An angle part of the way to another, the short way round. */
static float blend_angle(float from, float to, float part) {
    return from + remainderf(to - from, 6.2831855f) * part;
}

static float blend(float from, float to, float part) {
    return from + (to - from) * part;
}

/* Writes the block's camera entries for each tick. */
static void spread_camera(gaddr camera, gaddr out, int frames) {
    for (int tick = 0; tick < BLOCK_TICKS; tick++) {
        const TickPlace* place = &s_places[tick];
        const gaddr from = camera + (gaddr)place->frame * CAMERA_ENTRY;
        const gaddr to = camera + (gaddr)place->next_frame * CAMERA_ENTRY;
        const gaddr entry = out + (gaddr)tick * CAMERA_ENTRY;

        memcpy(G(entry), G(from), CAMERA_ENTRY);
        GREF(uint8_t, entry + CAMERA_CUT) = 0;

        for (unsigned i = 0; i < 3; i++) {
            const gaddr angle = CAMERA_ANGLES + i * 4u;

            GREF(float, entry + i * 4u) =
                blend(GREF(float, from + i * 4u), GREF(float, to + i * 4u), place->frame_part);
            GREF(float, entry + angle) =
                blend_angle(GREF(float, from + angle), GREF(float, to + angle), place->frame_part);
        }

        GREF(float, entry + 0x1Cu) =
            blend(GREF(float, from + 0x1Cu), GREF(float, to + 0x1Cu), place->frame_part);
    }

    for (int frame = 1; frame < frames; frame++) {
        if (is_cut(camera, frame, frames)) {
            GREF(uint8_t, out + (gaddr)cut_tick(frame) * CAMERA_ENTRY + CAMERA_CUT) = 1;
        }
    }
}

/* How many poses a moby of the scene has in this block. */
static int pose_count(gaddr moby) {
    const gaddr lists = GREF(uint32_t, moby + MOBY_CLASS) + CLASS_POSE_LISTS;
    const gaddr list = GREF(uint32_t, lists + GREF(uint8_t, moby + MOBY_POSE_LIST) * 4u);

    return GREF(uint8_t, list + POSE_LIST_COUNT);
}

/* Writes a moby's positions, one every two ticks. */
static void spread_positions(gaddr positions, gaddr out, int count) {
    for (int i = 0; i < TICK_POSITIONS; i++) {
        const TickPlace* place = &s_places[i * 2];
        const int pose = place->pose < count ? place->pose : count - 1;
        const int next = pose + 1 < count ? pose + 1 : pose;
        const gaddr from = positions + (gaddr)pose * POSITION;
        const gaddr to = positions + (gaddr)next * POSITION;
        const gaddr entry = out + (gaddr)i * POSITION;

        memcpy(G(entry), G(from), POSITION);

        for (unsigned axis = 0; axis < 12u; axis += 4u) {
            GREF(float, entry + axis) =
                blend(GREF(float, from + axis), GREF(float, to + axis), place->pose_part);
        }
    }
}

/* The scene's length in ticks, from PAL's frames: NTSC-U's own for nearly every scene, and never
 * past the last block's 96 ticks. */
static int length_in_ticks(int frames) {
    const int ticks = 2 * (6 * (frames / 2) / 5 + 1);
    const int room = (frames + BLOCK_FRAMES - 1) / BLOCK_FRAMES * BLOCK_TICKS;

    return ticks < room ? ticks : room;
}

/* Spreads the block the game has just unpacked over 96 ticks. */
static void spread_block(gaddr scene) {
    static gaddr out;
    const gaddr camera = GREF(uint32_t, scene + SCENE_CAMERA);
    const int length = GREF(uint16_t, scene + SCENE_LENGTH);
    const int mobys = GREF(uint16_t, scene + SCENE_MOBYS);
    gaddr positions = 0;
    int frames = length - GREF(int32_t, scene + SCENE_BLOCK) * BLOCK_FRAMES;

    s_scene = 0;

    /* More mobys than any scene of PAL's disc has would run past the room. */
    if ((gaddr)mobys * TICK_POSITIONS * POSITION > SPREAD_ROOM - BLOCK_TICKS * CAMERA_ENTRY) {
        fprintf(stderr, "rac3: a scene of %d mobys is too large to play at 60 Hz\n", mobys);
        return;
    }

    /* One scene plays at a time, so one room serves them all. */
    if (out == 0) {
        out = openrac_guest_static(SPREAD_ROOM);
    }

    positions = out + BLOCK_TICKS * CAMERA_ENTRY;
    frames = frames < 1 ? 1 : frames > BLOCK_FRAMES ? BLOCK_FRAMES : frames;

    for (int tick = 0; tick <= BLOCK_TICKS; tick++) {
        s_places[tick] = place_of(tick, camera, frames);
    }

    /* The tick after the block's last: its last pose, which is the next block's first. */
    if (frames == BLOCK_FRAMES) {
        s_places[BLOCK_TICKS].pose = BLOCK_FRAMES / 2;
        s_places[BLOCK_TICKS].pose_part = 0.0f;
    }

    spread_camera(camera, out, frames);
    GREF(uint32_t, scene + SCENE_CAMERA) = out;

    for (int i = 0; i < mobys; i++) {
        const gaddr moby = GREF(uint32_t, scene + SCENE_MOBY_LIST + (gaddr)i * 4u);

        spread_positions(GREF(uint32_t, moby + MOBY_POSITIONS), positions, pose_count(moby));
        GREF(uint32_t, moby + MOBY_POSITIONS) = positions;
        positions += TICK_POSITIONS * POSITION;
    }

    GREF(uint16_t, scene + SCENE_LENGTH) = (uint16_t)length_in_ticks(length);
    s_scene = scene;
    s_camera = out;
}

void rac3_scene60_pose(gaddr moby, Rac3Scene60Copy copy) {
    const gaddr scene = s_scene;

    /* No scene, or its memory is another's by now. */
    if (scene == 0 || GREF(uint32_t, scene + SCENE_CAMERA) != s_camera) {
        return;
    }

    const int tick = GREF(int32_t, scene + SCENE_TICK);
    const int mobys = GREF(uint16_t, scene + SCENE_MOBYS);
    int i = 0;

    while (i < mobys && GREF(uint32_t, scene + SCENE_MOBY_LIST + (gaddr)i * 4u) != moby) {
        i++;
    }

    if (i == mobys || tick < 0 || tick >= BLOCK_TICKS) {
        return;
    }

    const int last = pose_count(moby) - 1;
    const int pose = s_places[tick].pose < last ? s_places[tick].pose : last;

    GREF(uint8_t, moby + MOBY_POSE) = (uint8_t)pose;
    GREF(uint8_t, moby + MOBY_POSE + 1u) = (uint8_t)(pose < last ? pose + 1 : last);

    /* The game's own step from the two numbers to the two poses' data. */
    switch (copy) {
        case RAC3_SCENE60_BOOT:
            func_003C2D68(moby);
            break;
        case RAC3_SCENE60_FRONTBIN:
            func_003C29B0__frontbin(moby);
            break;
        case RAC3_SCENE60_LEVEL:
            func_L01_00439430((int)moby);
            break;
    }

    GREF(float, moby + MOBY_POSE_PART) = s_places[tick].pose_part;
}

#endif

/* The loaders of a block: the scenes in memory or streamed, and the space scenes. Each has the boot
 * program's copy, the front end's and the levels'. */
void func_0039A818__game(void);
void func_0039A438__frontbin__game(void);
int func_L01_0042C4E8__game(void);
void func_003A70C8__game(void);
void func_003A6CC8__frontbin__game(void);
int func_L01_004AF6A8__game(void);

void func_0039A818(void) {
    func_0039A818__game();
    spread_block(SCENE);
}

void func_0039A438__frontbin(void) {
    func_0039A438__frontbin__game();
    spread_block(SCENE);
}

int func_L01_0042C4E8(void) {
    const int result = func_L01_0042C4E8__game();

    spread_block(LEVEL_SCENE);
    return result;
}

void func_003A70C8(void) {
    func_003A70C8__game();
    spread_block(SCENE);
}

void func_003A6CC8__frontbin(void) {
    func_003A6CC8__frontbin__game();
    spread_block(SCENE);
}

int func_L01_004AF6A8(void) {
    const int result = func_L01_004AF6A8__game();

    spread_block(LEVEL_SCENE);
    return result;
}
