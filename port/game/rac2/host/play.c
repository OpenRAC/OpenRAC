/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Going Commando: what the mods' play calls need of the game (game_host.h, openrac_game_play; the
 * multiplayer mod): the phase and the level, the hero's pose, figures that look like the hero, a
 * game started or a level travelled to from code, the saves, and the level's mobys read and posed.
 * rac1/host/play.c is the model; this is the same approach on rac2's records. tools.c installs it.
 * One copy for every disc (README.md): the hero's fields are read from his record's base, which is
 * g_heroPos less 0x80 on every disc (rac2_addresses.h carries g_heroPos to each).
 *
 * The phase. The executable's program is the title and its menus; a start from it holds the level
 * on its way (tools.c) and asks RequestLevelExit (0x00288CB0), which sets g_nLevelExitRequested and
 * g_nLevelExitDestination: a level is on its way. In a level's program the game state
 * (g_nGameState, the level loop's switch, func_L00_002A3B88) is 0 play, 1 and 2 a scene, 3 the pause
 * menu, 4 a dialog, 5 a vendor, 6 a program's load or the landing that follows it (func_002B49E0
 * requests them). A level asked to end (g_nLevelExitRequested) is on its way to the next.
 *
 * A figure is a moby of the hero's class (his moby's +0xAA), made by SpawnMoby (func_0029EFD0), the
 * routine the game makes the hero's items with (func_L00_002AFBF0). InitMobyFromClass
 * (func_0029F0C8) gives it the class's update, which would run the hero's code: it is cleared (+0x64).
 * The moby loop (UpdateMobys, func_L00_0032CF60) rebuilds its matrix from its rotation (flag 4
 * clear, func_00312B78: +0xF0 into the rows at +0xC0, scaled by +0x2C), so the mod sets its place
 * and the game turns it. Its collision pointer (+0x98) is cleared: func_00312B78 then never puts it
 * in the moby cells (func_002A0F48) and nothing collides with it; its cell rectangle stays the empty
 * one InitMobyFromClass writes (+0xA4, negative), which FreeMoby's cell removal (func_002A0C68)
 * skips. Its look is the hero's: alpha, scale, colour words (+0x38, as the item mobys copy them) and
 * bangles. Its pvars (+0x68, zeroed by SpawnMoby) carry a mark and the program load it was made in.
 *
 * Its animation does not follow the pose yet. The hero's class keeps its frames packed (seq_plain):
 * only his own update unpacks them, through his pose layers, into the two frames his moby shows. A
 * figure shows a copy of the frame the hero showed when it was made, and the moby loops leave its
 * animation alone (flag 0x40); a figure that animated by the moby loop's advance read a packed
 * frame's tagged pointer as an address. Unpacking the pose's seq and key for a figure is the next
 * step (the pose layers, func_L00_00310D30 and MobyBuildPose, func_L00_00316F60). Mobys of other
 * classes, posed by moby_pose, animate as rac1's do (openrac/pose_anim.h).
 *
 * Starting and travelling. A new game is tools.c's start (NewGameInit, 0x00298E08, then the level
 * held as the destination). A save: NewGameInit's fresh state, then SaveUnpack (0x00298D28) of a copy
 * in game memory, the 40-byte settings block kept as NewGameInit keeps it, then the same start to
 * the save's level (or the one asked). A travel is RequestLevelExit to the level, as tools.c's
 * start from a level; -1 is the title, as Quit Game asks it.
 *
 * Saves: save_format.h. SavePack (0x0029ADA0) writes the progress now, as the card's file.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "enemy_copies.h"
#include "game_protos.h"
#define RAC2_MOBY_TARGET_RECORD func_002AB1F0
#include "moby_checks.h"
#include "moby_pool.h"
#include "openrac/game_host.h"
#include "openrac/host_env.h"
#include "openrac/pose_anim.h"
#include "rac2.h"
#include "save_format.h"
#include "ship_shack.h"
#include "weapon_shots.h"

/* The levels the game numbers, one program each (rac2.h). */
#define LEVELS RAC2_LEVELS
/* The museum is 21 to the game's level word and 30 to its program (level.c). */
#define MUSEUM_GAME 21
#define MUSEUM_PROGRAM 30

/* The hero's record (D_00189E20 on v1.01): g_heroPos is its +0x80. */
#define HERO (RAC2_g_heroPos - 0x80u)
#define HERO_POS RAC2_g_heroPos
#define HERO_ROT RAC2_g_heroOrientVec
#define HERO_MOBY RAC2_g_pHeroMoby
#define HERO_STATE RAC2_g_heroState
#define HERO_HEALTH RAC2_g_health
/* A short counted while he is off the ground (the follow camera's, func_L00_00420C38). */
#define HERO_FRAMES_OFF_GROUND (HERO + 0x34Cu)
/* His height over the ground: the follow camera's ground is this far below him while he is off it. */
#define HERO_GROUND_DISTANCE (HERO + 0x31Cu)
/* Past the top of a jump (a byte), and the frames to landing: the follow camera holds its height in
 * the air until he is past the top (cam_update_pivot_state). */
#define HERO_PAST_JUMP_APEX (HERO + 0x49Eu)
#define HERO_FRAMES_TO_LAND (HERO + 0x4AEu)
/* His item slots, 0x50 bytes each (func_L00_002AFBF0): slot 0 the hand, its moby +0, its item +0x28. */
#define HERO_ITEM_MOBY (HERO + 0x1220u)
#define HERO_ITEM_ID (HERO + 0x1248u)

/* The game state (g_nGameState) and the end of a level's loop: the boot program's words, a level's
 * copy through OPENRAC_DATA. */
#define GAME_STATE OPENRAC_DATA(RAC2_g_nGameState)
#define EXIT_REQUESTED OPENRAC_DATA(RAC2_g_nLevelExitRequested)
#define EXIT_DESTINATION OPENRAC_DATA(RAC2_g_nLevelExitDestination)
#define STATE_PLAY 0
#define STATE_LOADING 6

/* The settings block NewGameInit keeps over its SaveUnpack (D_001A7B90, 40 bytes): g_playerProgress
 * + 0x1A0 on every disc (the PAL executable's data from g_playerProgress is 0x88 bytes on, alike). */
#define SETTINGS (RAC2_g_playerProgress + 0x1A0u)
#define SETTINGS_SIZE 40u

/* A moby (InitMobyFromClass's layout, func_0029F0C8; the moby loop's and MobyProc's reads). */
enum {
    MOBY_POS = 0x10,
    MOBY_STATE = 0x20, /* 0x80 and over: dead or free (0xFD a placed one deleted, 0xFE free) */
    MOBY_ALPHA = 0x23,
    MOBY_CLASS = 0x24,
    MOBY_SCALE = 0x2C,
    MOBY_UPDATE_DIST = 0x30,
    MOBY_DRAWN = 0x31,
    MOBY_DRAW_DIST = 0x32,
    MOBY_FLAGS = 0x34,
    MOBY_COLOUR = 0x38, /* 8 bytes */
    MOBY_FRAME = 0x40,
    MOBY_NEXT_FRAME = 0x41,
    MOBY_SEQ = 0x42,        /* 0xFF while a blend plays (func_002A7470) */
    MOBY_TARGET_SEQ = 0x43, /* the seq a blend goes to; the seq itself otherwise */
    MOBY_ANIM_TIME = 0x44,
    MOBY_ANIM_SPEED = 0x48,
    MOBY_FRAME_NOW = 0x58, /* the frame shown and the next (func_0029F390) */
    MOBY_FRAME_NEXT = 0x5C,
    MOBY_UPDATE = 0x64,
    MOBY_PVARS = 0x68,
    MOBY_BANGLES = 0x7C,
    MOBY_COLLISION = 0x98,
    MOBY_OCLASS = 0xAA,
    MOBY_UID = 0xB2,
    MOBY_ROT = 0xF0
};

/* A moby record's size in the table (seen in game code: InitMobyFromClass). */
#define MOBY_SIZE 0x100u

/* Moby flags: not run by the moby loop, matrix not rebuilt, animation not advanced. */
#define FLAG_NOT_RUN 0x2u
#define FLAG_KEEP_MATRIX 0x4u
#define FLAG_NO_ANIMATION 0x40u
/* The flags that keep a moby from being drawn (render.c); a mod hides one with the first. */
#define FLAG_HIDDEN 0x81u
/* A class's seq count and seq table, a seq's key count (func_002A7398, MobyAnimAdvance). */
#define CLASS_SEQ_COUNT 0x0Cu
#define CLASS_SEQS 0x48u
/* A class's kind (+0x46): 5 a creature, an enemy (enemy_copies.c). */
#define CLASS_KIND 0x46u
#define KIND_CREATURE 5
/* openrac_moby's flags (openrac_mod.h). */
#define OPENRAC_MOBY_UPDATES 0x1u
#define OPENRAC_MOBY_PLACED 0x4u
#define OPENRAC_MOBY_CREATURE 0x8u
#define OPENRAC_MOBY_HIDDEN 0x40u
#define OPENRAC_MOBY_DRAWN 0x80u
/* A seq's frame count and its frame table (seen in game code: MobyAnimAdvance). */
#define SEQ_FRAMES 0x10u
#define SEQ_FRAME_TABLE 0x1Cu

/* The word a figure's pvars start with, so a figure is told from the hero's other mobys. */
#define FIGURE_MARK 0x4F504647u /* "OPFG" */
/* Below this no moby's pvars are (the executable's code). */
#define RAC2_PVARS_LOW 0x00100000u
/* The blend length a figure's posed seq is given, in frames (assumed). */
#define FIGURE_BLEND 4
/* How far away a figure is drawn (+0x32; MobyProc caps it by the level's own limit). */
#define FIGURE_DRAW_DIST 400

/* The largest save a trace reads (the game's are RAC2_SAVE_SIZE). A save on its way in or out
 * of the game is on the game's stack for the call (GFRAME): the statics region has no room for
 * one. */
#define SAVE_ROOM 0x20000u

/* The moby table (the level's copy of the pointers): its first moby, the first that is not one the
 * level placed, and its end. */
#define MOBY_BASE OPENRAC_DATA(RAC2_g_mobyTableBase)
#define MOBY_DYNAMIC OPENRAC_DATA(RAC2_g_mobyTableBase + 4u)
#define MOBY_END OPENRAC_DATA(RAC2_g_mobyTableEnd)

/* Returns whether a level's program is loaded (the title's is not). */
static int level_loaded(void) {
    const int level = openrac_game_loaded_overlay();

    return level >= 0 && level < LEVELS;
}

/* A level's program runs and its loop is not told to end: its mobys and the hero are the level's. */
static int in_level(void) {
    return level_loaded() && GREF(int32_t, EXIT_REQUESTED) == 0;
}

/* The game's level word as the play calls number it (the museum's program number). */
static int32_t play_level(int32_t game_level) {
    /* The museum has a program number of its own. */
    if (game_level == MUSEUM_GAME) {
        return MUSEUM_PROGRAM;
    }

    return game_level >= 0 && game_level < LEVELS && rac2_level_names[game_level] != NULL
               ? game_level
               : -1;
}

/* Returns the play phase (OPENRAC_GAME_PHASE_*) and writes the level it is in, or on its way to,
 * into `level` (-1 for the title). */
static int phase(int32_t* level) {
    /* The executable's program: the title and its menus. */
    if (!level_loaded()) {
        /* The title, until a level is on its way. */
        *level = -1;

        /* A start from the title asked for a level, or the game is loading one. */
        if (GREF(int32_t, EXIT_REQUESTED) != 0 || GREF(int32_t, GAME_STATE) == STATE_LOADING) {
            *level = play_level(GREF(int32_t, EXIT_DESTINATION));
            return OPENRAC_GAME_PHASE_LOADING;
        }

        return OPENRAC_GAME_PHASE_FRONT_END;
    }

    /* A level's program runs but its loop was told to end. */
    if (!in_level()) {
        /* The loop's end: the flight or the load of the level asked for (-1: the title). */
        *level = play_level(GREF(int32_t, EXIT_DESTINATION));
        return OPENRAC_GAME_PHASE_LOADING;
    }

    *level = openrac_game_loaded_overlay();

    /* What the level loop's state means to a mod (the file's head lists the states). */
    switch (GREF(int32_t, GAME_STATE)) {
        case STATE_PLAY:
            /* In play once the hero's moby exists; before that the level is still loading. */
            return GREF(gaddr, HERO_MOBY) != 0 ? OPENRAC_GAME_PHASE_PLAYING
                                               : OPENRAC_GAME_PHASE_LOADING;
        /* States 1 and 2 are a scene (seen in game code: func_L00_002A3B88). */
        case 1:
        case 2:
        case STATE_LOADING: /* the landing after the load, in the new level */
            return OPENRAC_GAME_PHASE_SCENE;
        /* The pause menu, a dialog or a vendor. */
        default:
            return OPENRAC_GAME_PHASE_MENU;
    }
}

/* Returns the count of program loads, which tells one level's visit from the next. */
static uint32_t loads(void) {
    return rac2_program_loads();
}

/* Returns the hero's moby, 0 outside a level's play. */
static uint32_t hero_moby(void) {
    return in_level() ? GREF(gaddr, HERO_MOBY) : 0;
}

/* The hero's own sounds for a mod (openrac_api.hero_sound_play): PlayMobySound (func_002E5CF8) on
 * him, flag 4 looping, as his slot sounds start theirs. A voice is stopped (snd_stop_voice,
 * func_002E59F8) only while it still plays on him, as his own code checks first. */
/* The sound voices: their pool, count and size, and each voice's state and owner moby
 * (assumed). */
#define VOICE_POOL RAC2_ADDR(0x00188660u)
#define VOICES 52
#define VOICE_BYTES 0x70u
#define VOICE_STATE 0x74u
#define VOICE_OWNER 0x88u

/* Plays sound `sound` on the hero, looped when `loop` is set; returns its voice, or -1 with no
 * hero. */
static int hero_sound_play(int sound, int loop) {
    const gaddr moby = hero_moby();

    /* With no hero, or no sound, nothing plays. */
    if (moby == 0 || sound < 0) {
        return -1;
    }

    /* Flag 4 loops the sound. */
    return func_002E5CF8(sound, loop ? 4 : 0, (int)moby);
}

/* Stops voice `voice` when it still plays on the hero. */
static void hero_sound_stop(int voice) {
    const gaddr moby = hero_moby();

    /* With no hero, or a voice outside the pool, there is nothing to stop. */
    if (moby == 0 || voice < 0 || voice >= VOICES) {
        return;
    }

    const gaddr slot = OPENRAC_DATA(VOICE_POOL) + (gaddr)voice * VOICE_BYTES;

    /* A voice that ended may be another moby's by now, so only his live one is stopped. */
    if (GREF(uint32_t, slot + VOICE_OWNER) == moby && GREF(uint8_t, slot + VOICE_STATE) != 0) {
        func_002E59F8(voice);
    }
}

/* The seq `seq` of a moby's class: its key count, 0 for a seq the class has not. */
static int seq_frames(gaddr moby, uint32_t seq) {
    const gaddr cls = GREF(gaddr, moby + MOBY_CLASS);

    /* A class with no seq table, or a seq past its count, has no keys. */
    if (cls == 0 || seq >= GREF(uint8_t, cls + CLASS_SEQ_COUNT)) {
        return 0;
    }

    const gaddr entry = GREF(gaddr, cls + CLASS_SEQS + 4u * seq);

    return entry != 0 ? GREF(uint8_t, entry + SEQ_FRAMES) : 0;
}

/* His velocity: his move between the last two frames (play_frame), in units a second. The record's
 * own velocity is not known on this game. */
static struct {
    /* The program load the last place belongs to, whether it holds a place, the last place and the
     * velocity. */
    uint32_t loads;
    int valid;
    float last[3];
    float velocity[3];
} motion;

/* Takes the hero's velocity from his move since the last frame. */
static void follow_motion(void) {
    /* No hero: the next frame starts again from his place. */
    if (hero_moby() == 0) {
        motion.valid = 0;
        return;
    }

    const float* now = (const float*)G(HERO_POS);

    /* Two places in the same load give a move; a load moves him without his motion. */
    if (motion.valid && motion.loads == rac2_program_loads()) {
        /* Each of x, y and z, scaled from a frame's move to a second's. */
        for (unsigned i = 0; i < 3; ++i) {
            motion.velocity[i] = (now[i] - motion.last[i]) * (float)openrac_game.frame_rate;
        }
    } else {
        memset(motion.velocity, 0, sizeof motion.velocity);
    }

    memcpy(motion.last, now, sizeof motion.last);
    motion.loads = rac2_program_loads();
    motion.valid = 1;
}

/* Writes the hero's pose into `out`; returns 0 with no hero. */
static int hero_pose(openrac_game_pose* out) {
    const gaddr moby = hero_moby();

    /* No hero in play, no pose. */
    if (moby == 0) {
        return 0;
    }

    out->level = openrac_game_loaded_overlay();

    /* Each of x, y and z. */
    for (unsigned i = 0; i < 3; ++i) {
        out->position[i] = GREF(float, moby + MOBY_POS + 4u * i);
        out->rotation[i] = GREF(float, moby + MOBY_ROT + 4u * i);
        /* The velocity is zero until two frames were seen. */
        out->velocity[i] = motion.valid ? motion.velocity[i] : 0.0f;
    }

    out->scale = GREF(float, moby + MOBY_SCALE);
    out->state = GREF(int32_t, HERO_STATE);
    out->health = GREF(int32_t, HERO_HEALTH);
    /* With nothing in his hand there is no item. */
    out->item = GREF(gaddr, HERO_ITEM_MOBY) != 0 ? GREF(int32_t, HERO_ITEM_ID) : -1;
    /* A blend (func_002A7470): the seq is 0xFF, the target the new one; the key it arrives at is
     * the next key. */
    const uint8_t seq = GREF(uint8_t, moby + MOBY_SEQ);
    const uint8_t target = GREF(uint8_t, moby + MOBY_TARGET_SEQ);

    out->seq = target;
    out->next_frame = GREF(uint8_t, moby + MOBY_NEXT_FRAME);

    /* A blend plays: its next key is the frame. */
    if (seq != target) {
        out->frame = out->next_frame;
        out->anim_time = 0.0f;
        out->flags = 1u; /* OPENRAC_POSE_BLENDING */
    } else {
        out->frame = GREF(uint8_t, moby + MOBY_FRAME);
        out->anim_time = GREF(float, moby + MOBY_ANIM_TIME);
        out->flags = 0;
    }

    /* Off the ground counts frames, so any count is in the air. */
    if (GREF(int16_t, HERO_FRAMES_OFF_GROUND) != 0) {
        out->flags |= 16u; /* OPENRAC_POSE_AIRBORNE */
    }

    out->anim_speed = GREF(float, moby + MOBY_ANIM_SPEED);

    return 1;
}

/* ---- The hero moved by a mod (openrac_api.hero_set_pose) ----
 *
 * For a mod that holds Hero_Update and does not call it. This does what the update does to show
 * him: his animation, his place, rotation and velocity, his matrices, then the steps after his
 * movement (blinks, face, moby, helmet, held item, scale). His state machine, the stick, ledges and
 * rails do not run. */
#define HERO_MOTION_POS (HERO + 0x80u)
#define HERO_MOTION_ROT (HERO + 0x90u)
#define HERO_INV_ROT_MATRIX (HERO + 0x40u)
/* A tick's move (UpdateHeroMotion's velocity). */
#define HERO_VELOCITY (HERO + 0x160u)
/* The animation's speed and rate (AdvanceHeroAnimation: the time steps by speed times rate). */
#define HERO_ANIM_SPEED (HERO + 0xC20u)
/* A vehicle or ship is driving him (the frame update hands over to its own update). */
#define HERO_VEHICLE (HERO + 0x22B4u)
/* The ticks a new seq blends in over, as set_hero_animation's callers pass. */
#define HERO_SET_BLEND 4.0f

/* Shows the hero in `pose`, as his update would (the head of this part says what runs); returns 0
 * with no hero or while a vehicle drives him. */
static int hero_set_pose(const openrac_game_pose* pose) {
    const gaddr moby = hero_moby();

    /* No hero, or a vehicle drives him and its own update shows him. */
    if (moby == 0 || GREF(uint8_t, HERO_VEHICLE) != 0) {
        return 0;
    }

    const int frames = seq_frames(moby, pose->seq);

    /* A new seq the class has starts its blend, at a frame it has. */
    if (frames > 0 && pose->seq != GREF(uint8_t, moby + MOBY_TARGET_SEQ)) {
        func_L00_002D2168(
            (int)pose->seq,
            /* A frame past the seq's last is held at its last. */
            (int)pose->frame < frames ? (int)pose->frame : frames - 1,
            HERO_SET_BLEND
        );
    }
    /* A queued seq or frame his last state asked for is for that state's animation. */
    func_L00_002D24B8();
    GREF(float, HERO_ANIM_SPEED) = pose->anim_speed;
    func_L00_002D24E8();

    /* Each of x, y and z; the velocity from a second's move to a tick's. */
    for (unsigned i = 0; i < 3; ++i) {
        GREF(float, HERO_MOTION_POS + 4u * i) = pose->position[i];
        GREF(float, HERO_MOTION_ROT + 4u * i) = pose->rotation[i];
        GREF(float, HERO_VELOCITY + 4u * i) = pose->velocity[i] / (float)openrac_game.frame_rate;
    }

    /* On the ground or in the air, as the mod says (OPENRAC_POSE_ON_GROUND, _IN_AIR): the fields
     * the follow camera reads. In the air, 30 makes it look for the ground itself (func_0032EB28's
     * line down), so it does not keep a height from before the ride. */
    if (pose->flags & 2u) {
        GREF(int16_t, HERO_FRAMES_OFF_GROUND) = 0;
        GREF(float, HERO_GROUND_DISTANCE) = 0.0f;
        GREF(uint8_t, HERO_PAST_JUMP_APEX) = 0;
        GREF(int16_t, HERO_FRAMES_TO_LAND) = 0;
    } else if (pose->flags & 4u) {
        const int16_t off = GREF(int16_t, HERO_FRAMES_OFF_GROUND);

        /* The count stops at the largest short. */
        GREF(int16_t, HERO_FRAMES_OFF_GROUND) = (int16_t)(off < 0x7FFF ? off + 1 : off);
        GREF(float, HERO_GROUND_DISTANCE) = 30.0f;
        /* Past the top once he no longer rises. */
        GREF(uint8_t, HERO_PAST_JUMP_APEX) = (uint8_t)(pose->velocity[2] < 0.001f ? 1 : 0);
        GREF(int16_t, HERO_FRAMES_TO_LAND) = 0;
    }

    func_00283410(HERO, HERO_MOTION_ROT);

    /* His inverse rotation matrix: the 3x3 rows transposed, the rest of a 4x4 identity. */
    for (unsigned r = 0; r < 4; ++r) {
        /* Each column of the row. */
        for (unsigned c = 0; c < 4; ++c) {
            const float v =
                r < 3 && c < 3 ? GREF(float, HERO + 16u * c + 4u * r) : (r == c ? 1.0f : 0.0f);
            GREF(float, HERO_INV_ROT_MATRIX + 16u * r + 4u * c) = v;
        }
    }
    /* His blinks (ClampHeroControlAndUpdateEffects): the face's manipulators on their timer, as
     * his update runs them, so a blink under way when the mod took over does not hold his eyes
     * shut. */
    func_L00_002A5518();
    func_L00_002A5840();
    func_L00_002A5368();
    func_L00_002A9460();
    func_L00_002AA178(0);
    func_L00_002B2120();
    func_L00_002AFBC0();
    func_L00_002A7748();
    /* The steps of his update that tell the level where he is: each region's list of who is in it
     * (RebuildRegionObjectMembership), which the enemies pick their target from; the map's
     * explored cells (coll_clear_map_bits_around_pos); and his height for what hits him
     * (UpdateHeroMobyProbedHeightBounds). */
    func_L00_002AE0C8();
    func_L00_003080D0(HERO_POS);
    func_L00_002A9760();

    return 1;
}

static int32_t slot_of(gaddr moby);

/* Returns whether `moby` is a figure made in this level and program load, still alive. */
static int figure_alive(gaddr moby) {
    /* A moby of this level's table (a figure of a level before is an address of another table),
     * live, with its pvars in memory and marked as made in this program load. */
    if (moby == 0 || !in_level() || slot_of(moby) < 0 || GREF(uint8_t, moby + MOBY_STATE) >= 0x80) {
        return 0;
    }

    const gaddr pvars = GREF(gaddr, moby + MOBY_PVARS);

    return pvars >= RAC2_PVARS_LOW && pvars < openrac_guest_ram_size - 16u
           && GREF(uint32_t, pvars) == FIGURE_MARK
           && GREF(uint32_t, pvars + 4u) == rac2_program_loads()
           && GREF(int32_t, pvars + 8u) == GREF(int16_t, moby + MOBY_OCLASS);
}

/* Whether seq `seq` of a moby's class has frames the moby loop's animation reads (MobyAnimAdvance,
 * func_002A7470): the hero's class (0) keeps its frames packed, their pointers tagged with 0xF in
 * the top nibble, and only his own update unpacks them (his pose layers at +0x50, func_L00_00310D30
 * masks the tag) into two buffers his moby's +0x58 and +0x5C point at; the moby loop's advance
 * reads a tagged pointer as an address (a crash). */
/* A class with no keys in the seq has nothing to read. */
static int seq_plain(gaddr moby, uint32_t seq) {
    /* The seq has no keys. */
    if (seq_frames(moby, seq) == 0) {
        return 0;
    }

    const gaddr cls = GREF(gaddr, moby + MOBY_CLASS);
    const gaddr entry = GREF(gaddr, cls + CLASS_SEQS + 4u * seq);

    return (GREF(uint32_t, entry + SEQ_FRAME_TABLE) >> 28) == 0;
}

/* A figure's frame: room for one unpacked frame of the hero's (his two buffers are 0x600 bytes
 * apart), a few figures' worth taken in turn. */
#define FIGURE_FRAME_BYTES 0x600u
#define FIGURE_FRAMES 8

/* Returns the room for one figure's frame, the next of the ring in turn (the oldest is reused). */
static gaddr figure_frame(void) {
    static gaddr room;
    static unsigned next;

    /* The room is taken once and kept. */
    if (room == 0) {
        room = openrac_guest_static(FIGURE_FRAME_BYTES * FIGURE_FRAMES);
    }

    return room + FIGURE_FRAME_BYTES * (next++ % FIGURE_FRAMES);
}

/* Makes a figure of the hero (the file's head says how); returns its moby, 0 with no hero or no
 * room. */
static gaddr figure_spawn(void) {
    const gaddr hero = hero_moby();

    /* With no hero there is nothing to copy. */
    if (hero == 0) {
        return 0;
    }

    const int32_t oclass = GREF(int16_t, hero + MOBY_OCLASS);
    /* No room in the level's pool: no figure. */
    const gaddr moby = func_0029EFD0(oclass);

    /* The pool had no free moby. */
    if (moby == 0) {
        return 0;
    }

    GREF(gaddr, moby + MOBY_UPDATE) = 0;
    GREF(gaddr, moby + MOBY_COLLISION) = 0;
    GREF(uint16_t, moby + MOBY_FLAGS) =
        (uint16_t)(GREF(uint16_t, moby + MOBY_FLAGS) & ~(FLAG_NOT_RUN | FLAG_KEEP_MATRIX));

    /* The hero's class keeps its frames packed (below): the figure holds the frame he shows now,
     * a copy of his unpacked one, and the moby loops leave its animation alone. */
    if (!seq_plain(moby, GREF(uint8_t, moby + MOBY_TARGET_SEQ))) {
        const gaddr frame = figure_frame();

        memcpy(G(frame), G(GREF(gaddr, hero + MOBY_FRAME_NOW)), FIGURE_FRAME_BYTES);
        GREF(gaddr, moby + MOBY_FRAME_NOW) = frame;
        GREF(gaddr, moby + MOBY_FRAME_NEXT) = frame;
        GREF(float, moby + MOBY_ANIM_TIME) = 0.0f;
        GREF(uint16_t, moby + MOBY_FLAGS) =
            (uint16_t)(GREF(uint16_t, moby + MOBY_FLAGS) | FLAG_NO_ANIMATION);
    }
    /* The hero's look, drawn as far as a player can be seen (the item mobys' 1 at +0x31 too). */
    GREF(uint8_t, moby + MOBY_ALPHA) = GREF(uint8_t, hero + MOBY_ALPHA);
    GREF(float, moby + MOBY_SCALE) = GREF(float, hero + MOBY_SCALE);
    GREF(uint8_t, moby + MOBY_DRAWN) = 1;
    GREF(int16_t, moby + MOBY_DRAW_DIST) = FIGURE_DRAW_DIST;
    memcpy(G(moby + MOBY_COLOUR), G(hero + MOBY_COLOUR), 8);
    GREF(int16_t, moby + MOBY_BANGLES) = GREF(int16_t, hero + MOBY_BANGLES);
    /* Where the hero is until the mod poses it. */
    memcpy(G(moby + MOBY_POS), G(hero + MOBY_POS), 16);
    memcpy(G(moby + MOBY_ROT), G(hero + MOBY_ROT), 16);
    const gaddr pvars = GREF(gaddr, moby + MOBY_PVARS);

    /* The mark tells the figure from other mobys of the hero's class. */
    if (pvars != 0) {
        GREF(uint32_t, pvars) = FIGURE_MARK;
        GREF(uint32_t, pvars + 4u) = rac2_program_loads();
        GREF(int32_t, pvars + 8u) = oclass;
    }

    return moby;
}

/* A moby put in a pose: its place, rotation and scale, and its animation, blended into a new seq and
 * kept to the pose's place in it by its speed (openrac/pose_anim.h). */
static void pose_moby(gaddr moby, const openrac_game_pose* pose) {
    /* Each of x, y and z. */
    for (unsigned i = 0; i < 3; ++i) {
        GREF(float, moby + MOBY_POS + 4u * i) = pose->position[i];
        GREF(float, moby + MOBY_ROT + 4u * i) = pose->rotation[i];
    }

    /* A pose with no scale keeps the moby's. */
    if (pose->scale > 0.0f) {
        GREF(float, moby + MOBY_SCALE) = pose->scale;
    }

    const int frames = seq_frames(moby, pose->seq);

    /* A seq with no keys, packed keys, or a moby whose animation is held is not animated. */
    if (frames == 0 || !seq_plain(moby, pose->seq)
        || (GREF(uint16_t, moby + MOBY_FLAGS) & FLAG_NO_ANIMATION) != 0) {
        return;
    }

    const pose_anim_in in = {
        .frames = frames,
        .moby_seq = GREF(uint8_t, moby + MOBY_SEQ),
        .moby_target = GREF(uint8_t, moby + MOBY_TARGET_SEQ),
        .moby_frame = GREF(uint8_t, moby + MOBY_FRAME),
        .moby_time = GREF(float, moby + MOBY_ANIM_TIME),
        .pose_seq = (int)pose->seq,
        .pose_frame = (int)pose->frame < frames ? (int)pose->frame : frames - 1,
        .pose_time = pose->anim_time,
        .pose_speed = pose->anim_speed,
        .pose_blending = (pose->flags & 1u) != 0, /* OPENRAC_POSE_BLENDING */
    };
    float speed = 0.0f;

    /* What the moby's animation needs to follow the pose (openrac/pose_anim.h). */
    switch (pose_anim_step(&in, &speed)) {
        case POSE_ANIM_BLEND:
            /* A new seq: blended into, as the game's mobys change theirs (func_002A7470, which sets
             * the speed itself). */
            func_002A7470(moby, in.pose_seq, in.pose_frame, FIGURE_BLEND);
            return;
        /* A blend under way is left to finish. */
        case POSE_ANIM_BLENDING:
            return;
        /* The same seq: set to the pose's frame, and its time when it is not blending. */
        case POSE_ANIM_SET:
            func_002A7398(moby, in.pose_seq, in.pose_frame);
            GREF(float, moby + MOBY_ANIM_TIME) = in.pose_blending ? 0.0f : in.pose_time;
            break;
        /* The animation follows the pose already. */
        default:
            break;
    }

    GREF(float, moby + MOBY_ANIM_SPEED) = speed;
}

/* Puts figure `moby` in `pose`, when it is still a live figure. */
static void figure_pose(gaddr moby, const openrac_game_pose* pose) {
    /* A figure gone with its level, or a moby that is not one, is left alone. */
    if (figure_alive(moby)) {
        pose_moby(moby, pose);
    }
}

/* Takes figure `moby` out of the level, when it is still a live figure. */
static void figure_remove(gaddr moby) {
    /* A moby that is not a live figure is not the mod's to remove. */
    if (!figure_alive(moby)) {
        return;
    }

    /* The mark is cleared first, so the freed slot is not taken for a figure. */
    GREF(uint32_t, GREF(gaddr, moby + MOBY_PVARS)) = 0;
    func_0029F338(moby);
}

/* ---- The level's mobys (read, posed, deleted) ---- */

/* Reads the moby table's first moby, its first moby the level did not place, and its end;
 * returns 0 outside a level or when the words do not make a table. */
static int moby_table(gaddr* base, gaddr* dynamic, gaddr* end) {
    /* Outside a level the table words hold no table. */
    if (!in_level()) {
        return 0;
    }

    *base = GREF(gaddr, MOBY_BASE);
    *dynamic = GREF(gaddr, MOBY_DYNAMIC);
    *end = GREF(gaddr, MOBY_END);
    return *base != 0 && *end > *base && (*end - *base) % MOBY_SIZE == 0 && *dynamic >= *base
           && *dynamic <= *end;
}

/* Returns the live moby in table slot `slot`, 0 when the slot is out of range, dead or free. */
static gaddr moby_at(int32_t slot) {
    gaddr base, dynamic, end;

    /* A negative slot, or no table, names no moby. */
    if (slot < 0 || !moby_table(&base, &dynamic, &end)) {
        return 0;
    }

    const gaddr m = base + (gaddr)slot * MOBY_SIZE;

    return m < end && GREF(uint8_t, m + MOBY_STATE) < 0x80 ? m : 0;
}

/* Returns the table slot of `moby`, or -1 when it is not a record of the level's table. */
static int32_t slot_of(gaddr moby) {
    gaddr base, dynamic, end;

    /* No moby, no table, or an address off the table's records has no slot. */
    if (moby == 0 || !moby_table(&base, &dynamic, &end) || moby < base || moby >= end
        || (moby - base) % MOBY_SIZE != 0) {
        return -1;
    }

    return (int32_t)((moby - base) / MOBY_SIZE);
}

/* A placed moby's key: its id in the level's file (+0xB2); one the game made has none. */
static int32_t moby_key(gaddr moby, gaddr dynamic) {
    return moby < dynamic ? GREF(int16_t, moby + MOBY_UID) : -1;
}

/* Writes up to `max` live mobys of the table into `out` (NULL counts only); returns how many are
 * live. */
static int mobys(openrac_game_moby_state* out, int max) {
    gaddr base, dynamic, end;

    /* Outside a level there are no mobys to read. */
    if (!moby_table(&base, &dynamic, &end)) {
        return 0;
    }

    int n = 0;

    /* Every record of the table, placed ones first. */
    for (gaddr m = base; m < end; m += MOBY_SIZE) {
        /* A dead or free record is no moby. */
        if (GREF(uint8_t, m + MOBY_STATE) >= 0x80) {
            continue;
        }

        /* Past `max` the mobys are counted, not written. */
        if (out != NULL && n < max) {
            openrac_game_moby_state* s = &out[n];

            s->slot = (int32_t)((m - base) / MOBY_SIZE);
            s->key = moby_key(m, dynamic);
            s->oclass = GREF(int16_t, m + MOBY_OCLASS);
            const gaddr cls = GREF(gaddr, m + MOBY_CLASS);

            s->flags =
                (GREF(gaddr, m + MOBY_UPDATE) != 0 ? OPENRAC_MOBY_UPDATES : 0u)
                | (m < dynamic ? OPENRAC_MOBY_PLACED : 0u)
                /* The class kind is read only when the class is in memory. */
                | (rac2_ram_at(cls, CLASS_KIND + 2u)
                           && GREF(int16_t, cls + CLASS_KIND) == KIND_CREATURE
                       ? OPENRAC_MOBY_CREATURE
                       : 0u)
                | ((GREF(uint16_t, m + MOBY_FLAGS) & FLAG_HIDDEN) != 0 ? OPENRAC_MOBY_HIDDEN : 0u)
                | (GREF(uint8_t, m + MOBY_DRAWN) != 0 ? OPENRAC_MOBY_DRAWN : 0u);
            s->state = GREF(uint8_t, m + MOBY_STATE);

            /* Each of x, y and z. */
            for (unsigned i = 0; i < 3; ++i) {
                s->position[i] = GREF(float, m + MOBY_POS + 4u * i);
                s->rotation[i] = GREF(float, m + MOBY_ROT + 4u * i);
            }

            s->scale = GREF(float, m + MOBY_SCALE);
            s->seq = GREF(uint8_t, m + MOBY_TARGET_SEQ);
            s->frame = GREF(uint8_t, m + MOBY_FRAME);
            s->next_frame = GREF(uint8_t, m + MOBY_NEXT_FRAME);
            s->anim_time = GREF(float, m + MOBY_ANIM_TIME);
            s->anim_speed = GREF(float, m + MOBY_ANIM_SPEED);
        }

        ++n;
    }

    return n;
}

/* A mod hides a moby (openrac_api.moby_hide) as the game hides one: flag 0x1, which the drawing
 * reads. Shown again, only that flag is cleared. */
static void moby_hide(gaddr moby, int hidden) {
    /* A moby outside the table, dead or free, is left alone. */
    if (slot_of(moby) < 0 || GREF(uint8_t, moby + MOBY_STATE) >= 0x80) {
        return;
    }

    const uint16_t flags = GREF(uint16_t, moby + MOBY_FLAGS);

    GREF(uint16_t, moby + MOBY_FLAGS) = (uint16_t)(hidden ? flags | 0x1u : flags & ~0x1u);
}

/* What the hero holds (openrac_api.hero_held): the item in his hand (+0x1220, its id +0x1248), as
 * the one piece of hand slot 0. */
/* Writes what the hero holds into `out`; it always succeeds, with no pieces when his hand is
 * empty. */
static int hero_held(openrac_game_held* out) {
    memset(out, 0, sizeof *out);
    const gaddr item = GREF(gaddr, HERO_ITEM_MOBY);

    /* An empty hand, or an item moby no longer live, holds nothing. */
    if (item == 0 || slot_of(item) < 0 || GREF(uint8_t, item + MOBY_STATE) >= 0x80) {
        return 1;
    }

    openrac_game_held_piece* p = &out->pieces[0];

    p->slot = 0;
    p->item = GREF(int32_t, HERO_ITEM_ID);
    p->oclass = GREF(int16_t, item + MOBY_OCLASS);

    /* Each of x, y and z. */
    for (unsigned i = 0; i < 3; ++i) {
        p->position[i] = GREF(float, item + MOBY_POS + 4u * i);
        p->rotation[i] = GREF(float, item + MOBY_ROT + 4u * i);
    }

    out->count = 1;

    return 1;
}

/* Returns the slot of the live placed moby whose key is `key`, or -1 when none has it. */
static int32_t moby_slot(int32_t key) {
    gaddr base, dynamic, end;

    /* A negative key, or no table, names no moby. */
    if (key < 0 || !moby_table(&base, &dynamic, &end)) {
        return -1;
    }

    /* Only placed mobys have keys, and they come before the dynamic ones. */
    for (gaddr m = base; m < dynamic; m += MOBY_SIZE) {
        /* The first live one with the key. */
        if (GREF(uint8_t, m + MOBY_STATE) < 0x80 && GREF(int16_t, m + MOBY_UID) == key) {
            return (int32_t)((m - base) / MOBY_SIZE);
        }
    }

    return -1;
}

/* Deletes `moby` for a mod, as the game deletes one, and tells the enemy copies it is gone. */
static void moby_kill(gaddr moby) {
    /* Only a live moby of the table, never the hero. */
    if (slot_of(moby) >= 0 && GREF(uint8_t, moby + MOBY_STATE) < 0x80 && moby != hero_moby()) {
        func_0029F338(moby);
        rac2_copy_gone(moby);
    }
}

/* A moby of class `oclass` made for a mod (openrac_api moby_spawn), as the game's spawners make
 * theirs: CreateMoby (func_0029EFD0), which leaves the distances it is updated (+0x30) and drawn
 * (+0x32) within at 0, never in range; a mod's moby gets the spawners' widest where CreateMoby left
 * nothing (the scenes' 0x1FF drawn, func_00291758's), and is drawn (+0x31). A class the level has
 * not loaded (InitMobyFromClass leaves it with no class, +0x24) is given back. The place is the
 * hero's until the mod poses it. */
static int32_t moby_spawn(int32_t oclass) {
    /* Mods make mobys only in a level's play, and the place to start from is the hero's. */
    if (!in_level() || oclass < 0 || hero_moby() == 0) {
        return -1;
    }

    const gaddr m = func_0029EFD0(oclass);

    /* The pool had no free moby. */
    if (m == 0) {
        return -1;
    }

    /* A class the level did not load: the moby is given back. */
    if (GREF(gaddr, m + MOBY_CLASS) == 0) {
        func_0029F338(m);
        return -1;
    }

    /* An update distance of 0 would never run it: the widest instead. */
    if (GREF(uint8_t, m + MOBY_UPDATE_DIST) == 0) {
        GREF(uint8_t, m + MOBY_UPDATE_DIST) = 0xFFu;
    }

    /* A draw distance of 0 would never draw it: the scenes' 0x1FF instead. */
    if (GREF(int16_t, m + MOBY_DRAW_DIST) == 0) {
        GREF(int16_t, m + MOBY_DRAW_DIST) = 0x1FF;
    }

    GREF(uint8_t, m + MOBY_DRAWN) = 1;
    memcpy(G(m + MOBY_POS), G(hero_moby() + MOBY_POS), 16);

    return slot_of(m);
}

/* Copies of the level's placed enemies (enemy_copies.c), in the level's table as play.c reads it. */
static int copy_table(rac2_moby_table* t) {
    return moby_table(&t->base, &t->dynamic, &t->end);
}

/* Returns the copy state of `moby` (enemy_copies.h), unknown outside a level. */
static int moby_copy_check(uint32_t moby) {
    rac2_moby_table t;

    /* Outside a level a copy cannot be checked. */
    return copy_table(&t) ? rac2_copy_check(&t, moby) : RAC2_COPY_UNKNOWN;
}

/* Makes copy number `index` of the placed enemy `moby`; returns its slot, or -1. */
static int32_t moby_copy(uint32_t moby, int index) {
    rac2_moby_table t;

    /* Outside a level no copy can be made. */
    if (!copy_table(&t)) {
        return -1;
    }

    const gaddr m = rac2_copy_make(&t, moby, index);

    /* No copy made, no slot. */
    return m != 0 ? slot_of(m) : -1;
}

/* Returns the hero's slot, -1 outside a level's play. */
static int32_t hero_slot(void) {
    return slot_of(hero_moby());
}

/* Writes the camera's place into `out`; returns 0 outside a level. */
static int camera_position(float out[3]) {
    /* Outside a level the camera word is not the level's. */
    if (!in_level()) {
        return 0;
    }

    memcpy(out, G(OPENRAC_DATA(RAC2_g_cameraPos)), 12);

    return 1;
}

/* Adds `add` bolts (negative takes them) and returns the count after. */
static int32_t bolts(int32_t add) {
    GREF(int32_t, RAC2_g_boltCount) += add;
    return GREF(int32_t, RAC2_g_boltCount);
}

/* ---- Starting, travelling, saves ---- */

/* Reads a save's level, bolts, gold bolts and play time (save_format.h). */
static int save_info(
    const uint8_t* save,
    uint32_t size,
    int32_t* level,
    int32_t* bolts_out,
    int32_t* gold_bolts,
    int32_t* seconds
) {
    return rac2_save_info(save, size, level, bolts_out, gold_bolts, seconds);
}

/* Returns whether `save` is a whole save with a level the game knows. */
static int save_check(const uint8_t* save, uint32_t size) {
    int32_t level, b, gold, seconds;
    return rac2_save_whole(save, size) && rac2_save_info(save, size, &level, &b, &gold, &seconds)
           && play_level(level) >= 0;
}

/* Starts a new game at `level` (-1 the first), or loads `save` and goes to its level or to
 * `level`; only from the title. Returns 0 when it cannot. */
static int start(int level, const uint8_t* save, uint32_t size) {
    /* Only from the title, to a level the game numbers. */
    if (level >= LEVELS || level_loaded()) {
        return 0;
    }

    /* No save: a new game. */
    if (save == NULL) {
        /* A new game with no level asked starts at the first. */
        const int to = level < 0 ? 0 : level;

        /* A level with no name has no program to load. */
        if (rac2_level_names[to] == NULL) {
            return 0;
        }

        rac2_start_level(to, 1);
        return 1;
    }

    /* A save that does not read whole, or a level asked that has no program, is refused. */
    if (!save_check(save, size) || (level >= 0 && rac2_level_names[level] == NULL)) {
        return 0;
    }

    GFRAME(room, RAC2_SAVE_SIZE);
    memcpy(G(room), save, size);
    /* A fresh state under the save, then the save over it, the player's settings kept. */
    func_00298E08();
    uint8_t settings[SETTINGS_SIZE];

    memcpy(settings, G(SETTINGS), SETTINGS_SIZE);
    func_00298D28(room);
    memcpy(G(SETTINGS), settings, SETTINGS_SIZE);
    /* With no level asked, the save's own level. */
    const int to = level >= 0 ? level : play_level(GREF(int32_t, RAC2_g_playerProgress));

    /* The save names a level the game does not know. */
    if (to < 0) {
        return 0;
    }

    rac2_start_level(to, 0);

    return 1;
}

/* Sends the hero to `level` from a level's play, or to the title for -1; returns 0 when it
 * cannot. */
static int travel(int level) {
    /* -1 is the title, as Quit Game goes there. */
    if (level < -1 || level >= LEVELS || !in_level()
        || (level >= 0 && rac2_level_names[level] == NULL)) {
        return 0;
    }

    /* The title is a level exit to -1; a level is a start held as the destination. */
    if (level < 0) {
        func_00288CB0(-1, 0);
    } else {
        rac2_start_level(level, 0);
    }

    return 1;
}

/* Writes the progress now, as the card's file, into `out` when it has room; returns the save's
 * size, 0 outside a level or when the packed sizes are not a save's. */
static uint32_t save_capture(uint8_t* out, uint32_t size) {
    /* Outside a level there is no progress to pack. */
    if (!in_level()) {
        return 0;
    }

    GFRAME(room, RAC2_SAVE_SIZE);
    func_0029ADA0(room);
    const uint8_t* bytes = (const uint8_t*)G(room);

    /* A pack with section sizes other than the save's is not a save. */
    if (rac2_save_u32(bytes) != RAC2_SAVE_GLOBAL_SIZE
        || rac2_save_u32(bytes + 4) != RAC2_SAVE_LEVEL_SIZE) {
        return 0;
    }

    /* With no room, or no buffer, only the size is told. */
    if (out != NULL && size >= RAC2_SAVE_SIZE) {
        memcpy(out, bytes, RAC2_SAVE_SIZE);
    }

    return RAC2_SAVE_SIZE;
}

/* The slot of the save the game in progress was loaded from or last saved to (lib/mc.c), or -1 at
 * the title, while a level loads, or in a new game that has played fewer seconds than that save.
 * The mods' save data (mods.cpp follow_saves) needs it, as in rac1/host/play.c. Not Save_NewGame
 * (func_00298E08): Load Game runs it too, before it unpacks the save. The play time is read from
 * its chunk, not through rac2_save_info, whose checksum check can fail on a save taken mid-frame
 * and would make the game look new. */
static int save_slot_current(void) {
    static uint8_t now[RAC2_SAVE_SIZE];
    int32_t level = -1;

    /* No save in use, or the title: no slot. */
    if (openrac_game_save_in_use < 0 || phase(&level) == OPENRAC_GAME_PHASE_FRONT_END) {
        return -1;
    }

    /* No progress to read, no slot. */
    if (save_capture(now, sizeof now) == 0) {
        return -1;
    }

    uint32_t bytes = 0;

    /* The global section starts after the two section sizes (8 bytes). */
    const uint8_t* at =
        rac2_save_chunk(now + 8, RAC2_SAVE_GLOBAL_SIZE, RAC2_SAVE_CHUNK_TIME, &bytes);

    /* No play time chunk of 4 bytes: the slot cannot be checked. */
    if (at == NULL || bytes != 4) {
        return -1;
    }

    const int32_t seconds = (int32_t)(rac2_save_u32(at) / RAC2_SAVE_TICKS_A_SECOND);

    /* A game that played fewer seconds than its save is a new one. */
    return seconds >= openrac_game_save_in_use_seconds ? openrac_game_save_in_use : -1;
}

/* The card's folder (the game forms it from the disc's serial: "B" + the region's letter + the
 * serial, then "RATCHET"), and the world a game's discs belong to. */
static char save_folder[32];
static char world_family[32];

static void play_trace(void);

void rac2_play_frame(void) {
    rac2_shots_frame();
    follow_motion();
    play_trace();
}

/* The play calls the mods reach through openrac_game_play (game_host.h). */
static openrac_game_play play = {
    .levels = LEVELS,
    .level_names = rac2_level_names,
    .phase = phase,
    .loads = loads,
    .hero_pose = hero_pose,
    .hero_set_pose = hero_set_pose,
    .hero_sound_play = hero_sound_play,
    .hero_sound_stop = hero_sound_stop,
    .collision_triangles = rac2_collision_triangles,
    .hero_update_hook = "Hero_Update",
    .figure_spawn = figure_spawn,
    .figure_alive = figure_alive,
    .figure_pose = figure_pose,
    .figure_remove = figure_remove,
    .start = start,
    .travel = travel,
    .save_capture = save_capture,
    .save_folder = save_folder,
    .save_file = "save%d.bin",
    .save_slots = 4,
    .save_info = save_info,
    .save_check = save_check,
    .save_slot_current = save_slot_current,
    .mobys = mobys,
    .moby_slot = moby_slot,
    .moby_at = moby_at,
    .slot_of = slot_of,
    .moby_pose = pose_moby,
    .moby_kill = moby_kill,
    .moby_spawn = moby_spawn,
    .hero_slot = hero_slot,
    .hero_held = hero_held,
    .moby_hide = moby_hide,
    .bolts = bolts,
    .camera_position = camera_position,
    .world_family = world_family,
    .hero_moby = hero_moby,
    .moby_copy_check = moby_copy_check,
    .moby_copy = moby_copy,
    .moby_pool_raise = rac2_pool_raise,
    .moby_pool_status = rac2_pool_status,
    .post_hit = rac2_post_hit,
    .weapon_refire = rac2_shot_refire,
    .moby_spawn_live = rac2_shot_spawn_live,
    .moby_status = rac2_moby_status,
    .weapon_record = rac2_weapon_record,
    .weapon_ignore_culling = rac2_weapon_ignore_culling,
    .vendor_paint_color_set = rac2_ship_shack_color_set,
    .vendor_row_add = rac2_ship_shack_row_add,
};

void rac2_install_play(void) {
    /* SCUS_972.68 -> BASCUS-97268RATCHET; SCES_516.07 -> BESCES-51607RATCHET. */
    const char* serial = openrac_game.serial != NULL ? openrac_game.serial : "SCUS_972.68";
    char digits[8] = {0};
    int n = 0;

    /* The five digits after the serial's four letters and underscore. */
    for (const char* c = serial + 4; *c != '\0' && n < 5; ++c) {
        /* The dot between them is skipped. */
        if (*c >= '0' && *c <= '9') {
            digits[n++] = *c;
        }
    }

    snprintf(
        save_folder,
        sizeof save_folder,
        "B%c%.4s-%sRATCHET",
        serial[2] == 'E' ? 'E' : 'A',
        serial,
        digits
    );
    /* Each disc its own world until the three are shown to share their levels' data and ticks:
     * PAL runs at 50 Hz with code of its own, v2.00 has 1,117 functions of its own. */
    snprintf(world_family, sizeof world_family, "%s-1", openrac_game.id);
    openrac_game_play_host = &play;
}

/* ---- OPENRAC_PLAY_TRACE: the play calls run without a mod, for a hidden run's log ----
 *
 * Its value lists what to do, by commas: every change of the phase, the level and the loads, and the
 * hero's pose every 120 frames, are printed on stderr (PTRACE lines) whatever it says; `figure` makes
 * a figure once the hero plays and poses it each frame as the hero was 30 frames before, 2 units to
 * his side; `capture` takes the save 300 frames into play and checks it whole; `travel=N` leaves for
 * level N 600 frames into play; `start=FILE` starts the save in FILE from the title, `start=N` a new
 * game in level N (docs/port/DEBUGGING.md). */
/* The frames a traced figure trails the hero by. */
#define TRACE_DELAY 30

/* Prints pose `p` of `who` on stderr as one PTRACE line. */
static void print_pose(const char* who, const openrac_game_pose* p) {
    fprintf(
        stderr,
        "PTRACE %s level %d pos %.2f %.2f %.2f rot %.3f %.3f %.3f scale %.3f vel %.2f %.2f %.2f "
        "state %d health %d item %d seq %u frame %u next %u time %.3f speed %.3f flags %u\n",
        who,
        (int)p->level,
        p->position[0],
        p->position[1],
        p->position[2],
        p->rotation[0],
        p->rotation[1],
        p->rotation[2],
        p->scale,
        p->velocity[0],
        p->velocity[1],
        p->velocity[2],
        (int)p->state,
        (int)p->health,
        (int)p->item,
        (unsigned)p->seq,
        (unsigned)p->frame,
        (unsigned)p->next_frame,
        p->anim_time,
        p->anim_speed,
        (unsigned)p->flags
    );
}

/* Runs the trace's `start=` item, a new game or a save from a file, and prints what it did. */
static void trace_start(const char* what) {
    /* Only a `start=` item starts anything. */
    if (strncmp(what, "start=", 6) != 0) {
        return;
    }

    const char* arg = what + 6;
    char* end = NULL;
    const long level = strtol(arg, &end, 10);
    int ok;

    /* A number is a level for a new game; anything else is a file name. */
    if (end != arg && (*end == '\0' || *end == ',')) {
        ok = start((int)level, NULL, 0);
        fprintf(stderr, "PTRACE start new game %ld: %d\n", level, ok);
        return;
    }

    char path[512];
    size_t n = 0;

    /* The file name runs to the next comma, cut to the buffer. */
    while (arg[n] != '\0' && arg[n] != ',' && n + 1 < sizeof path) {
        path[n] = arg[n];
        ++n;
    }

    path[n] = '\0';
    static uint8_t bytes[SAVE_ROOM];
    FILE* f = fopen(path, "rb");
    const size_t size = f != NULL ? fread(bytes, 1, sizeof bytes, f) : 0;

    /* A file that did not open read 0 bytes, which the start refuses. */
    if (f != NULL) {
        fclose(f);
    }

    int32_t lv = -1, b = 0, gold = 0, seconds = 0;
    const int info = save_info(bytes, (uint32_t)size, &lv, &b, &gold, &seconds);

    ok = start(-1, bytes, (uint32_t)size);
    fprintf(
        stderr,
        "PTRACE start save %s: %zu bytes, info %d level %d bolts %d seconds %d, check %d, started "
        "%d\n",
        path,
        size,
        info,
        (int)lv,
        (int)b,
        (int)seconds,
        save_check(bytes, (uint32_t)size),
        ok
    );
}

/* `copies`: once a load, as soon as the level's loop runs, every placed moby the bestiary counts with
 * what moby_copy_check says of it (PTRACE copy lines), and a count by answer; `copies=N` then makes N
 * copies of each one it allows (a hidden run's proof that copies are made and run). */
static void trace_copies(const char* script) {
    static uint32_t seen_loads;
    const char* c = strstr(script, "copies");
    rac2_moby_table t;

    /* No `copies` item, or no level table: nothing to trace. */
    if (c == NULL || !copy_table(&t)) {
        return;
    }

    /* Each program load is traced once. */
    if (seen_loads == loads()) {
        return;
    }

    seen_loads = loads();
    /* `copies=N` asks N copies of each enemy; plain `copies` only lists. */
    const int each = c[6] == '=' ? atoi(c + 7) : 0;
    int by_answer[8] = {0}, unknown = 0, made = 0, asked = 0;

    /* Each moby the level placed. */
    for (gaddr m = t.base; m < t.dynamic; m += MOBY_SIZE) {
        const int why = rac2_copy_check(&t, m);

        /* Not an enemy, or not live: not counted. */
        if (why == RAC2_COPY_NOT_ENEMY || GREF(uint8_t, m + MOBY_STATE) >= 0x80) {
            continue;
        }

        /* A negative answer is one the copies cannot give yet. */
        if (why < 0) {
            ++unknown;
            continue;
        }

        ++by_answer[why & 7];
        fprintf(
            stderr,
            "PTRACE copy level %d slot %d class %d uid %d bolts %d answer %d why %d pos %.1f %.1f "
            "%.1f\n",
            openrac_game_loaded_overlay(),
            (int)slot_of(m),
            (int)GREF(int16_t, m + MOBY_OCLASS),
            (int)GREF(int16_t, m + 0xB2u),
            (int)GREF(int16_t, m + 0xB4u),
            why,
            rac2_copy_detail(&t, m),
            GREF(float, m + MOBY_POS),
            GREF(float, m + MOBY_POS + 4u),
            GREF(float, m + MOBY_POS + 8u)
        );

        /* An enemy the copies allow is copied `each` times. */
        for (int k = 0; why == RAC2_COPY_OK && k < each; ++k) {
            ++asked;
            made += rac2_copy_make(&t, m, k) != 0;
        }
    }

    int free_slots = 0;

    /* Free records past the placed ones: 0xFE free, 0xFF the end of the used part. */
    for (gaddr m = t.dynamic; m < t.end; m += MOBY_SIZE) {
        /* From the first 0xFF on, every record is free. */
        if (GREF(uint8_t, m + MOBY_STATE) == 0xFFu) {
            free_slots += (int)((t.end - m) / MOBY_SIZE);
            break;
        }

        free_slots += GREF(uint8_t, m + MOBY_STATE) == 0xFEu;
    }

    fprintf(
        stderr,
        "PTRACE copies level %d loads %u: ok %d scripted %d listed %d not_placed %d "
        "no_room %d unknown %d; made %d of %d; pool %d placed %d free %d\n",
        openrac_game_loaded_overlay(),
        (unsigned)loads(),
        by_answer[RAC2_COPY_OK],
        by_answer[RAC2_COPY_SCRIPTED],
        by_answer[RAC2_COPY_LISTED],
        by_answer[RAC2_COPY_NOT_PLACED],
        by_answer[RAC2_COPY_NO_ROOM],
        unknown,
        made,
        asked,
        (int)((t.end - t.base) / MOBY_SIZE),
        (int)((t.dynamic - t.base) / MOBY_SIZE),
        free_slots
    );
}

/* `copywatch`: every 30 frames of play, each copy of this load whose original is within 45 units of
 * the hero, and that original (state, place, update, seq, flags, pvars, group, alpha), and every
 * SetDeathBits (PTRACE copy death and orig death lines); `copykill=F` (and `origkill=F`): from F
 * frames into play, for 600 frames, a hit of 10,000 every 30 frames on each such copy (each such
 * original) through QueueMobyImpact, a shot's and a blast's in turn: a hidden run's proof that copies
 * wake, fight, die, drop their bolts once and go as their originals do. */
/* Prints moby `m` as copy or original number `i` of `who` on stderr, one PTRACE line. */
static void watch_one(const char* who, int i, gaddr m) {
    fprintf(
        stderr,
        "PTRACE %s %d slot %d state 0x%X class %d uid %d pos %.2f %.2f %.2f update 0x%X seq %u "
        "flags 0x%X pvars 0x%X impact %u group %u alpha %u drawn %u dist %u\n",
        who,
        i,
        (int)slot_of(m),
        (unsigned)GREF(uint8_t, m + MOBY_STATE),
        (int)GREF(int16_t, m + MOBY_OCLASS),
        (int)GREF(int16_t, m + MOBY_UID),
        GREF(float, m + MOBY_POS),
        GREF(float, m + MOBY_POS + 4u),
        GREF(float, m + MOBY_POS + 8u),
        (unsigned)GREF(gaddr, m + MOBY_UPDATE),
        (unsigned)GREF(uint8_t, m + MOBY_SEQ),
        (unsigned)GREF(uint16_t, m + MOBY_FLAGS),
        (unsigned)GREF(gaddr, m + MOBY_PVARS),
        (unsigned)GREF(uint8_t, m + 0xA8u),
        (unsigned)GREF(uint8_t, m + 0x21u),
        (unsigned)GREF(uint8_t, m + MOBY_ALPHA),
        (unsigned)GREF(uint8_t, m + MOBY_DRAWN),
        (unsigned)GREF(uint8_t, m + MOBY_UPDATE_DIST)
    );
}

/* Posts a hit of 10,000 from the hero on moby `m` (the `copykill` and `killnear` items). */
static void hit_hard(gaddr m) {
    static unsigned turn;
    const gaddr hero = hero_moby();

    GFRAME(req, 48);
    memset(G(req), 0, 48);
    GREF(float, req + 8u) = 0.1f;
    GREF(gaddr, req + 0x10u) = hero;
    /* A shot's kind of hit, then a blast's, in turn (classes read one or the other). */
    GREF(int32_t, req + 0x14u) = (turn++ & 1) != 0 ? 0x830000 : 0x210000;
    GREF(uint8_t, req + 0x18u) = 1;
    GREF(uint8_t, req + 0x19u) = 3;
    GREF(int16_t, req + 0x1Au) = hero != 0 ? GREF(int16_t, hero + MOBY_OCLASS) : 0;
    GREF(float, req + 0x1Cu) = 10000.0f;
    GREF(int32_t, req + 0x20u) = 1;
    func_002A8E20(m, req);
}

/* `coins`: every 30 frames of play, the bolts and each bolt pickup (classes 13 to 19) within 40
 * units of the hero: its state, place, update, its distances and whether it is drawn, its flags, its
 * pickup kind and its parent, to see each coin a drop makes flown to the hero and collected. */
static void trace_coins(const char* script, unsigned playing) {
    rac2_moby_table t;
    const gaddr hero = hero_moby();

    /* No level table or no hero: nothing to watch. */
    if (!copy_table(&t) || hero == 0) {
        return;
    }
    /* `killnear=F`: from F frames into play, for 600 frames, every enemy (the bestiary's kind)
     * within 25 units of the hero, copy or not, hit hard every 30 frames. */
    const char* kn = strstr(script, "killnear=");
    const unsigned kill_at = kn != NULL ? (unsigned)atoi(kn + 9) : 0u;

    /* `killnear` hits for 600 frames from its frame, every 30 frames. */
    if (kill_at != 0 && playing >= kill_at && playing < kill_at + 600 && playing % 30 == 0) {
        /* Every moby of the table. */
        for (gaddr m = t.base; m < t.end; m += MOBY_SIZE) {
            const gaddr cls = GREF(gaddr, m + MOBY_CLASS);

            /* Only live creatures (class kind 5), never the hero. */
            if (GREF(uint8_t, m + MOBY_STATE) >= 0x80 || !rac2_ram_at(cls, 0x48u) || m == hero
                || GREF(int16_t, cls + 0x46u) != 5) {
                continue;
            }

            const float dx = GREF(float, m + MOBY_POS) - GREF(float, hero + MOBY_POS);
            const float dy = GREF(float, m + MOBY_POS + 4u) - GREF(float, hero + MOBY_POS + 4u);

            /* Within 25 units on the level plane. */
            if (dx * dx + dy * dy < 25.0f * 25.0f) {
                hit_hard(m);
            }
        }
    }

    /* No `coins` item, or not its frame of the 30. */
    if (strstr(script, "coins") == NULL || playing % 30 != 1) {
        return;
    }

    int n = 0;

    /* Every moby of the table. */
    for (gaddr m = t.base; m < t.end; m += MOBY_SIZE) {
        const int16_t c = GREF(int16_t, m + MOBY_OCLASS);

        /* Only live bolt pickups (classes 13 to 19). */
        if (GREF(uint8_t, m + MOBY_STATE) >= 0x80 || c < 13 || c > 19) {
            continue;
        }

        const float dx = GREF(float, m + MOBY_POS) - GREF(float, hero + MOBY_POS);
        const float dy = GREF(float, m + MOBY_POS + 4u) - GREF(float, hero + MOBY_POS + 4u);

        /* Only those within 40 units on the level plane. */
        if (dx * dx + dy * dy > 40.0f * 40.0f) {
            continue;
        }

        const gaddr pv = rac2_moby_pvars(m, 1);

        ++n;
        fprintf(
            stderr,
            "PTRACE coin %u slot %d class %d state 0x%X pos %.2f %.2f %.2f update 0x%X dist %u "
            "drawn "
            "%u draw %d flags 0x%X kind %u vflags 0x%X parent 0x%X\n",
            playing,
            (int)slot_of(m),
            (int)c,
            (unsigned)GREF(uint8_t, m + MOBY_STATE),
            GREF(float, m + MOBY_POS),
            GREF(float, m + MOBY_POS + 4u),
            GREF(float, m + MOBY_POS + 8u),
            (unsigned)GREF(gaddr, m + MOBY_UPDATE),
            (unsigned)GREF(uint8_t, m + MOBY_UPDATE_DIST),
            (unsigned)GREF(uint8_t, m + MOBY_DRAWN),
            (int)GREF(int16_t, m + MOBY_DRAW_DIST),
            (unsigned)GREF(uint16_t, m + MOBY_FLAGS),
            pv != 0 ? (unsigned)GREF(uint8_t, pv + 0x40u) : 0u,
            pv != 0 ? (unsigned)GREF(uint8_t, pv + 0x55u) : 0u,
            (unsigned)GREF(gaddr, m + 0xB8u)
        );
    }

    fprintf(
        stderr,
        "PTRACE coins %u near %d bolts %d hero %.2f %.2f %.2f\n",
        playing,
        n,
        (int)GREF(int32_t, OPENRAC_DATA(RAC2_g_boltCount)),
        GREF(float, hero + MOBY_POS),
        GREF(float, hero + MOBY_POS + 4u),
        GREF(float, hero + MOBY_POS + 8u)
    );
}

/* `mobys`: every 30 frames of play, the moby table's size and what fills it: the slots in all, those
 * in use, free, the bolt pickups (classes 13 to 19) and the copies; with `copies`, each copy's place,
 * state, draw flag and update distance, to find the game's moby limits and copies the player never
 * sees. */
static void trace_mobys(const char* script, unsigned playing) {
    rac2_moby_table t;

    /* No `mobys` item, not its frame of the 30, or no level table. */
    if (strstr(script, "mobys") == NULL || playing % 30 != 2 || !copy_table(&t)) {
        return;
    }

    int used = 0, freed = 0, coins = 0, copies = 0, asleep = 0;

    /* The table's records up to the end of its used part. */
    for (gaddr m = t.base; m < t.end; m += MOBY_SIZE) {
        const uint8_t st = GREF(uint8_t, m + MOBY_STATE);
        const int16_t c = GREF(int16_t, m + MOBY_OCLASS);

        /* 0xFF ends the used part of the table. */
        if (st == 0xFF) {
            break;
        }

        /* 0xFE is a free record. */
        if (st >= 0xFE) {
            ++freed;
            continue;
        }

        /* A dead moby still in its record is neither used nor free. */
        if (st >= 0x80) {
            continue;
        }

        ++used;
        coins += c >= 13 && c <= 19;

        /* The copies are counted, and with `copies` each is printed with its original. */
        if (rac2_copy_is(m)) {
            ++copies;
            asleep += GREF(uint8_t, m + MOBY_DRAWN) == 0;

            /* Each copy is printed only with the `copies` item. */
            if (strstr(script, "copies") != NULL) {
                fprintf(
                    stderr,
                    "PTRACE copy %u slot %d class %d state 0x%X pos %.1f %.1f %.1f update 0x%X "
                    "dist %u drawn %u flags 0x%X\n",
                    playing,
                    (int)slot_of(m),
                    (int)c,
                    (unsigned)st,
                    GREF(float, m + MOBY_POS),
                    GREF(float, m + MOBY_POS + 4u),
                    GREF(float, m + MOBY_POS + 8u),
                    (unsigned)GREF(gaddr, m + MOBY_UPDATE),
                    (unsigned)GREF(uint8_t, m + MOBY_UPDATE_DIST),
                    (unsigned)GREF(uint8_t, m + MOBY_DRAWN),
                    (unsigned)GREF(uint16_t, m + MOBY_FLAGS)
                );
                gaddr orig = 0;

                /* The original is the one the copies' list pairs with this copy. */
                for (int i = 0; rac2_copy_at(i, &orig) != m && i < rac2_copy_count(); ++i) {
                    orig = 0;
                }

                /* A copy whose original was not found prints alone. */
                if (orig != 0) {
                    fprintf(
                        stderr,
                        "PTRACE orig %u slot %d state 0x%X pos %.1f %.1f %.1f update 0x%X dist %u "
                        "drawn %u flags 0x%X draw %d / copy draw %d\n",
                        playing,
                        (int)slot_of(orig),
                        (unsigned)GREF(uint8_t, orig + MOBY_STATE),
                        GREF(float, orig + MOBY_POS),
                        GREF(float, orig + MOBY_POS + 4u),
                        GREF(float, orig + MOBY_POS + 8u),
                        (unsigned)GREF(gaddr, orig + MOBY_UPDATE),
                        (unsigned)GREF(uint8_t, orig + MOBY_UPDATE_DIST),
                        (unsigned)GREF(uint8_t, orig + MOBY_DRAWN),
                        (unsigned)GREF(uint16_t, orig + MOBY_FLAGS),
                        (int)GREF(int16_t, orig + MOBY_DRAW_DIST),
                        (int)GREF(int16_t, m + MOBY_DRAW_DIST)
                    );
                }
            }
        }
    }

    fprintf(
        stderr,
        "PTRACE mobys %u table %u placed %u pool %u used %d free %d coins %d copies %d "
        "copies_undrawn %d\n",
        playing,
        (unsigned)((t.end - t.base) / MOBY_SIZE),
        (unsigned)((t.dynamic - t.base) / MOBY_SIZE),
        (unsigned)((t.end - t.dynamic) / MOBY_SIZE),
        used,
        freed,
        coins,
        copies,
        asleep
    );
}

/* Runs the `copywatch`, `copykill` and `origkill` items (the comment above watch_one). */
static void trace_copy_watch(const char* script, unsigned playing) {
    const int watch = strstr(script, "copywatch") != NULL;

    rac2_copy_trace = watch;
    const char* ck = strstr(script, "copykill=");
    const char* ok = strstr(script, "origkill=");
    const unsigned copy_at = ck != NULL ? (unsigned)atoi(ck + 9) : 0u;
    const unsigned orig_at = ok != NULL ? (unsigned)atoi(ok + 9) : 0u;

    /* Every copy the copies' list holds; it ends at the first index with none. */
    for (int i = 0;; ++i) {
        gaddr orig = 0;
        const gaddr m = rac2_copy_at(i, &orig);

        /* No copy at this index: the list ends. */
        if (m == 0) {
            break;
        }

        const gaddr hero = hero_moby();

        const float dx =
            hero != 0 ? GREF(float, orig + MOBY_POS) - GREF(float, hero + MOBY_POS) : 0.0f;
        const float dy = hero != 0
                             ? GREF(float, orig + MOBY_POS + 4u) - GREF(float, hero + MOBY_POS + 4u)
                             : 0.0f;

        /* Only copies whose original is within 45 units of the hero on the level plane. */
        if (dx * dx + dy * dy > 45.0f * 45.0f) {
            continue;
        }

        /* `copywatch` prints both every 30 frames. */
        if (watch && playing % 30 == 1) {
            watch_one("copywatch copy", i, m);
            watch_one("copywatch orig", i, orig);
        }

        /* `copykill` hits a live copy for 600 frames from its frame, every 30 frames. */
        if (copy_at != 0 && playing >= copy_at && playing < copy_at + 600 && playing % 30 == 0
            && GREF(uint8_t, m + MOBY_STATE) < 0x80) {
            hit_hard(m);
        }

        /* `origkill` hits a live original the same way. */
        if (orig_at != 0 && playing >= orig_at && playing < orig_at + 600 && playing % 30 == 0
            && GREF(uint8_t, orig + MOBY_STATE) < 0x80) {
            hit_hard(orig);
        }
    }
}

/* Runs OPENRAC_PLAY_TRACE once a frame (the comment above TRACE_DELAY says what it does). */
static void play_trace(void) {
    static const char* script;
    static int read;

    /* The variable is read once, at the first frame. */
    if (!read) {
        read = 1;
        script = openrac_env_string("OPENRAC_PLAY_TRACE");
    }

    /* No trace asked. */
    if (script == NULL) {
        return;
    }

    static int last_phase = -99, last_level = -99, started, captured, travelled, playing;
    static uint32_t last_loads;
    static unsigned frame;
    static gaddr figure;
    static openrac_game_pose history[TRACE_DELAY];

    ++frame;
    int32_t level = -1;
    const int now = phase(&level);

    /* Any change of the phase, the level or the loads is printed. */
    if (now != last_phase || level != last_level || loads() != last_loads) {
        fprintf(
            stderr,
            "PTRACE frame %u phase %d level %d loads %u overlay %d game_state %d exit %d dest %d "
            "hero_moby 0x%X\n",
            frame,
            now,
            (int)level,
            (unsigned)loads(),
            openrac_game_loaded_overlay(),
            (int)GREF(int32_t, GAME_STATE),
            (int)GREF(int32_t, EXIT_REQUESTED),
            (int)GREF(int32_t, EXIT_DESTINATION),
            (unsigned)GREF(gaddr, HERO_MOBY)
        );
        last_phase = now;
        last_level = level;
        last_loads = loads();

        /* Play counts its frames again from its next start. */
        if (now != OPENRAC_GAME_PHASE_PLAYING) {
            playing = 0;
        }
    }

    trace_copies(script);

    /* `start=` runs once from the title, after 30 frames for the title to settle (assumed). */
    if (now == OPENRAC_GAME_PHASE_FRONT_END && !started
        && GREF(int32_t, RAC2_g_frameCounter) >= 30) {
        const char* s = strstr(script, "start=");

        /* No `start=` item. */
        if (s != NULL) {
            started = 1;
            trace_start(s);
        }
    }

    openrac_game_pose pose;

    /* The rest follows the hero in play only. */
    if (now != OPENRAC_GAME_PHASE_PLAYING || !hero_pose(&pose)) {
        return;
    }

    ++playing;
    trace_copy_watch(script, (unsigned)playing);
    trace_coins(script, (unsigned)playing);
    trace_mobys(script, (unsigned)playing);
    history[playing % TRACE_DELAY] = pose;

    /* Every 120 frames the hero's pose and moby are printed. */
    if (playing % 120 == 1) {
        const gaddr hero = hero_moby();
        const gaddr cls = GREF(gaddr, hero + MOBY_CLASS);

        print_pose("hero", &pose);
        fprintf(
            stderr,
            "PTRACE hero moby 0x%X class %d seqs %u record rot %.3f %.3f %.3f pos %.2f %.2f %.2f "
            "slot %d mobys %d camera %d\n",
            (unsigned)hero,
            (int)GREF(int16_t, hero + MOBY_OCLASS),
            cls != 0 ? (unsigned)GREF(uint8_t, cls + CLASS_SEQ_COUNT) : 0u,
            GREF(float, HERO_ROT),
            GREF(float, HERO_ROT + 4u),
            GREF(float, HERO_ROT + 8u),
            GREF(float, HERO_POS),
            GREF(float, HERO_POS + 4u),
            GREF(float, HERO_POS + 8u),
            (int)hero_slot(),
            mobys(NULL, 0),
            (int)(moby_at(hero_slot()) == hero)
        );
    }

    /* `figure` keeps a figure trailing the hero. */
    if (strstr(script, "figure") != NULL) {
        /* A figure gone (or none yet) is made again. */
        if (!figure_alive(figure)) {
            /* A figure made before is reported gone. */
            if (figure != 0) {
                fprintf(stderr, "PTRACE figure 0x%X gone\n", (unsigned)figure);
            }

            figure = figure_spawn();
            fprintf(
                stderr,
                "PTRACE figure spawn 0x%X slot %d alive %d\n",
                (unsigned)figure,
                (int)slot_of(figure),
                figure_alive(figure)
            );
        }

        /* The figure takes the hero's pose from TRACE_DELAY frames before, once there is one. */
        if (figure != 0 && playing > TRACE_DELAY) {
            openrac_game_pose late = history[(playing + 1) % TRACE_DELAY];

            late.position[0] += 2.0f;
            figure_pose(figure, &late);

            /* Every 120 frames the figure's own pose is printed. */
            if (playing % 120 == 1) {
                openrac_game_pose seen = late;

                seen.seq = GREF(uint8_t, figure + MOBY_TARGET_SEQ);
                seen.frame = GREF(uint8_t, figure + MOBY_FRAME);
                seen.next_frame = GREF(uint8_t, figure + MOBY_NEXT_FRAME);
                seen.anim_time = GREF(float, figure + MOBY_ANIM_TIME);
                seen.anim_speed = GREF(float, figure + MOBY_ANIM_SPEED);

                /* Each of x, y and z. */
                for (unsigned i = 0; i < 3; ++i) {
                    seen.position[i] = GREF(float, figure + MOBY_POS + 4u * i);
                    seen.rotation[i] = GREF(float, figure + MOBY_ROT + 4u * i);
                }

                print_pose("figure", &seen);
                fprintf(
                    stderr,
                    "PTRACE figure state %u flags 0x%X update 0x%X drawn %u row0 %.3f %.3f %.3f\n",
                    (unsigned)GREF(uint8_t, figure + MOBY_STATE),
                    (unsigned)GREF(uint16_t, figure + MOBY_FLAGS),
                    (unsigned)GREF(gaddr, figure + MOBY_UPDATE),
                    (unsigned)GREF(uint8_t, figure + MOBY_DRAWN),
                    GREF(float, figure + 0xC0u),
                    GREF(float, figure + 0xC4u),
                    GREF(float, figure + 0xC8u)
                );
            }
        }
    }

    /* `capture` takes the save once, 300 frames into play. */
    if (strstr(script, "capture") != NULL && !captured && playing == 300) {
        captured = 1;
        static uint8_t bytes[SAVE_ROOM];
        const uint32_t size = save_capture(bytes, sizeof bytes);
        int32_t lv = -1, b = 0, gold = 0, seconds = 0;
        const int info = save_info(bytes, size, &lv, &b, &gold, &seconds);

        fprintf(
            stderr,
            "PTRACE capture %u bytes whole %d info %d level %d bolts %d gold %d seconds %d\n",
            (unsigned)size,
            rac2_save_whole(bytes, size),
            info,
            (int)lv,
            (int)b,
            (int)gold,
            (int)seconds
        );
        const char* out = openrac_env_string("OPENRAC_PLAY_TRACE_SAVE");
        FILE* f = out != NULL ? fopen(out, "wb") : NULL;

        /* OPENRAC_PLAY_TRACE_SAVE names a file to keep the save in. */
        if (f != NULL) {
            fwrite(bytes, 1, size, f);
            fclose(f);
        }
    }

    const char* t = strstr(script, "travel=");

    /* `travel=N` leaves once, 600 frames into play. */
    if (t != NULL && !travelled && playing == 600) {
        travelled = 1;

        /* A figure is taken out first, to show it goes with the level. */
        if (figure != 0) {
            figure_remove(figure);
            fprintf(stderr, "PTRACE figure removed, alive %d\n", figure_alive(figure));
        }

        fprintf(stderr, "PTRACE travel %d: %d\n", atoi(t + 7), travel(atoi(t + 7)));
    }
}
