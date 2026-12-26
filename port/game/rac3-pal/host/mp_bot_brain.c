/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * A bot in a match, one tick at a time: it reads itself, senses, fights or follows its task, and
 * presses the pad (mp_bot_mind.h). The three skills are sets of human limits: none of them sees
 * through walls, reacts faster than a good player or aims without error. */
#include <inttypes.h>
#include <math.h>
#include <string.h>

#include "mouse_cameras.h"
#include "mp_bot_mind.h"
#include "mp_log.h"
#include "mp_net_internal.h"
#include "mp_wide.h"
#include "openrac/game_host.h"
#include "rac3_version.h"

/* The pad's buttons. */
#define PAD_CROSS 0x4000u
#define PAD_TRIANGLE 0x1000u
#define PAD_CIRCLE 0x2000u
#define PAD_SQUARE 0x8000u
#define PAD_R1 0x0800u
#define PAD_R2 0x0200u
/* A stick's middle and its way to the side. */
#define STICK_REST 128.0f
#define STICK_WAY 127.0f

/* A hero's fields (seen in game code: hero_update_state). */
#define HERO_POSITION 0xA0u
#define HERO_HELD 0x478u
#define HERO_LOCAL 0x1A14u
#define HERO_TEAM 0x2548u
#define HERO_NET 0x2558u
/* The map screen's choice of the place to live again: the base, or -1, and the node, or -1 (seen in
 * game code: mp_map_move_selection). */
#define NET_SPAWN_BASE 0xC60u
#define NET_SPAWN_NODE 0xC64u
#define NET_DATA 0x4u
#define DATA_HEALTH 0x44u
#define DATA_AMMO 0x84u

/* The match's settings (mp_late.c). */
#define SETTINGS_MODE 0x180u
#define SETTINGS_TEAM_PLAY 0x19Du

/* The match's time in the network block, in milliseconds (mp_late.c). */
#define NET_TIME 0x128u

/* A jump is held this long: longer jumps higher; a second press in the air is the double jump. */
#define JUMP_TICKS 12
#define JUMP_GAP 6
/* A tap of the Charge Boots' button, and when the second one comes. */
#define TAP_TICKS 3
#define TAP_AGAIN 8
/* On the map screen the bot presses Cross once in so many ticks to live again. */
#define RESPAWN_EVERY 30
/* A dead body without a foe near fell or drowned: the way there is a bad one. */
#define FELL_AFTER 90
#define FELL_RADIUS 2.5f
#define SHOT_RADIUS 9.0f
/* Between two log lines of a bot. */
#define TELL_EVERY 120
/* How far ahead an edge is looked for, how deep a drop may be, and how often it looks. */
#define EDGE_AHEAD 1.7f
#define EDGE_FALL 14.0f
#define EDGE_EVERY 3
#define STAND_STILL 9.0f
/* A player whose height changes faster than this in a tick is in the air. */
#define FALLING 0.17f
/* Ticks between two notes of the floor under the hero. */
#define STOOD_EVERY 10

struct mind mind;

/* The three skills. Easy is a player's first evening, Normal a fair one, Hard one who has played
 * for years: 150 ms is a good hand's reaction, and still every shot can miss. */
static const struct mind_traits skills[MP_BOT_SKILLS] = {
    [MP_BOT_EASY] =
        {.reaction = 30,
         .delay = 14,
         .lead = 0.35f,
         .turn_fastest = 0.055f,
         .turn_build = 0.008f,
         .shake = 0.075f,
         .half_view = 0.7f,
         .hearing = 8.0f,
         .memory = 150,
         .dodge = 0.1f,
         .cycle = 0.0f,
         .boots = 0.15f,
         .hops = 0.15f,
         .flips = 0.0f,
         .weave = 2.6f,
         .careful = 0.12f,
         .burst = 22,
         .pause = 50},
    [MP_BOT_NORMAL] =
        {.reaction = 17,
         .delay = 9,
         .lead = 0.7f,
         .turn_fastest = 0.09f,
         .turn_build = 0.016f,
         .shake = 0.030f,
         .half_view = 0.85f,
         .hearing = 13.0f,
         .memory = 300,
         .dodge = 0.45f,
         .cycle = 0.35f,
         .boots = 0.6f,
         .hops = 0.4f,
         .flips = 0.2f,
         .weave = 1.5f,
         .careful = 0.3f,
         .burst = 36,
         .pause = 20},
    [MP_BOT_HARD] =
        {.reaction = 10,
         .delay = 6,
         .lead = 0.9f,
         .turn_fastest = 0.14f,
         .turn_build = 0.030f,
         .shake = 0.016f,
         .half_view = 0.95f,
         .hearing = 18.0f,
         .memory = 480,
         .dodge = 0.8f,
         .cycle = 0.8f,
         .boots = 0.95f,
         .hops = 0.7f,
         .flips = 0.45f,
         .weave = 0.9f,
         .careful = 0.38f,
         .burst = 48,
         .pause = 10},
};

/* What the brain keeps from tick to tick beside the mind. */
static struct {
    int map; /* The map it plays on, 0 for none. */
    int was_dead;
    unsigned dead_since;
    int spawn;            /* The node to live again at, or -1. */
    unsigned charge_from; /* The tick the boots were started. */
    int leaps;            /* It jumps over a gap of its way. */
    unsigned jump_from;   /* The tick a jump began, 0 for none. */
    float last_z;         /* Its height a tick ago. */
    float stood[3];       /* Where it last had a floor under it that does no harm. */
    float turn;           /* How far the feet turn aside from an edge, or STAND_STILL. */
    int32_t time;         /* The match's time of the last tick. */
    uint16_t buttons;     /* The pad of that tick. */
    uint8_t analog[4];
} brain;

/* ---- Small tools ---- */

float mind_chance(void) {
    /* The usual xorshift: the bots need no better dice. */
    mind.dice ^= mind.dice << 13;
    mind.dice ^= mind.dice >> 17;
    mind.dice ^= mind.dice << 5;

    return (float)(mind.dice >> 8) / (float)(1u << 24);
}

unsigned mind_ticks(float least, float most) {
    return (unsigned)((least + (most - least) * mind_chance()) * MIND_SECOND);
}

float mind_distance(const float a[3], const float b[3]) {
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];

    return sqrtf(x * x + y * y + z * z);
}

void mind_read_place(gaddr from, float out[3]) {
    memcpy(out, G(from), 3 * sizeof *out);
}

float mind_wrap(float angle) {
    return remainderf(angle, 2.0f * (float)M_PI);
}

void mind_new_nature(void) {
    static const uint8_t liked[] =
        {WEAPON_N60, WEAPON_BLITZ, WEAPON_FLUX, WEAPON_ROCKET, WEAPON_BOMB, WEAPON_LAVA};

    mind.daring = mind_chance();
    mind.favourite = liked[(unsigned)(mind_chance() * 1e4f) % sizeof liked];
    mind.whims = (uint32_t)(mind_chance() * 1e7f);
    mp_nav_taste((uint32_t)(mind_chance() * 1e7f));
}

float mind_whim(gaddr object) {
    uint32_t mix = (mind.whims ^ object) * 0x9E3779B1u;

    mix ^= mix >> 15;
    mix *= 0x2C1B3C6Du;
    mix ^= mix >> 13;

    return 0.5f + (float)(mix & 0xFFu) / 255.0f;
}

/* ---- The tick ---- */

/* Begins a match: a new nature, and nothing known. */
static void begin(int map) {
    memset(&mind, 0, sizeof mind);
    brain.map = map;
    brain.was_dead = 0;
    brain.jump_from = 0;
    brain.charge_from = 0;
    mind.dice = (uint32_t)mp_net_host_ms();

    /* The server drew the ticket, so no two bots and no two matches have the same dice. */
    for (const char* c = mp_bot_ticket(); *c != 0; c++) {
        mind.dice = (mind.dice ^ (uint8_t)*c) * 0x01000193u;
    }

    mind.dice |= 1u;
    mind.traits = &skills[mp_bot_skill()];
    mind.tick = MIND_SECOND;
    mind.hurt_by = -1;
    mind.grudge = -1;

    /* The first numbers of near seeds are alike. */
    for (int i = 0; i < 8; i++) {
        (void)mind_chance();
    }

    mp_nav_reset();
    mind_sense_reset();
    mind_goal_reset();
    mind_fight_reset();
    mind_new_nature();
}

/* Reads the bot's own hero. Returns 0 while it has none. */
static int read_self(void) {
    const gaddr settings = GREF(gaddr, RAC3_MADDR(0x00241640u));

    mind.hero = 0;

    /* The one hero of this console. */
    for (int i = 0; i < MIND_SLOTS && mind.hero == 0; i++) {
        const gaddr hero = rac3_mp_wide_hero(i);

        /* The hero this game plays is the bot's own. */
        if (hero != 0 && GREF(uint8_t, hero + HERO_LOCAL) != 0) {
            mind.hero = hero;
            mind.slot = i;
        }
    }

    const gaddr net = mind.hero != 0 ? GREF(gaddr, mind.hero + HERO_NET) : 0;
    const gaddr data = net != 0 ? GREF(gaddr, net + NET_DATA) : 0;

    /* Without the match's data there is nothing to think about. */
    if (data == 0 || settings == 0) {
        mind.hero = 0;
        return 0;
    }

    mind_read_place(mind.hero + HERO_POSITION, mind.at);
    mind.team = GREF(int32_t, mind.hero + HERO_TEAM);
    mind.mode = GREF(int32_t, settings + SETTINGS_MODE);
    mind.teams_play = mind.mode != 2 || GREF(uint8_t, settings + SETTINGS_TEAM_PLAY) != 0;
    mind.health_before = mind.health;
    mind.health = GREF(float, data + DATA_HEALTH);
    mind.ammo = GREF(uint16_t, data + DATA_AMMO);
    mind.held = GREF(int32_t, mind.hero + HERO_HELD);

    return 1;
}

/* Waits on the map screen and presses Cross to live again. */
static void stay_dead(uint16_t* buttons) {
    /* The moment of death is kept, so the bot does not come back at once. */
    if (!brain.was_dead) {
        brain.was_dead = 1;
        brain.dead_since = mind.tick;

        /* Nobody did it: the place itself did, or a turret that sees all around it. */
        if (mind.foe < 0) {
            const int fell = mind.tick - mind.hurt > FELL_AFTER;

            mp_nav_avoid(fell ? brain.stood : mind.at, fell ? FELL_RADIUS : SHOT_RADIUS);
        }

        /* It remembers who did it, as people do. */
        mind.grudge = mind.hurt_by;
        mind.hurt_by = -1;
        mind_sense_reset();
        mind_goal_reset();
        mind_fight_reset();
        /* Another life, another plan. */
        mind_new_nature();
        brain.spawn = mind_spawn_node();
    }

    /* The choice is made on the map, as with the direction buttons. */
    if (brain.spawn >= 0) {
        GREF(int32_t, GREF(gaddr, mind.hero + HERO_NET) + NET_SPAWN_BASE) = -1;
        GREF(int32_t, GREF(gaddr, mind.hero + HERO_NET) + NET_SPAWN_NODE) = brain.spawn;
    }

    /* A person looks at the map first. */
    if (mind.tick - brain.dead_since > (unsigned)mind.traits->reaction * 4
        && mind.tick % RESPAWN_EVERY < 4) {
        *buttons &= (uint16_t)~PAD_CROSS;
    }
}

/* Holds and presses Cross for a jump that goes up twice. */
static int jump_button(void) {
    /* A new wish starts the press. */
    if (mind.jump && brain.jump_from == 0) {
        brain.jump_from = mind.tick;
    }

    /* Nobody wants to jump. */
    if (brain.jump_from == 0) {
        return 0;
    }

    const unsigned since = mind.tick - brain.jump_from;

    /* The press is over, so the next wish can start one. */
    if (since >= 4 * JUMP_TICKS) {
        brain.jump_from = 0;
    }

    /* The second press only for a ledge; a dodge is one jump. */
    return since < JUMP_TICKS
           || (mind.foe < 0 && since >= JUMP_TICKS + JUMP_GAP && since < 2 * JUMP_TICKS + JUMP_GAP);
}

/* Returns 1 when the way `x`, `y` leads over a floor that does no harm. */
static int way_safe(float x, float y) {
    const float from[3] = {mind.at[0], mind.at[1], mind.at[2] + MIND_CHEST};
    const float to[3] = {from[0] + x * EDGE_AHEAD, from[1] + y * EDGE_AHEAD, from[2]};
    /* In a jump the floor is that much farther down. */
    const float over = fmaxf(0, mind.at[2] - brain.stood[2]);

    /* A wall ahead is no edge: only what is open and has no floor is. */
    return !mp_nav_clear(from, to) || mp_nav_step(from, to, EDGE_FALL + over);
}

/* Notes where the hero stands, to know the edge after a fall. */
static void note_floor(void) {
    const float body[3] = {mind.at[0], mind.at[1], mind.at[2] + MIND_CHEST};

    /* In the air there is nothing to note, and now and then is enough, as it costs a ray. */
    if (mind.tick % STOOD_EVERY == 0 && fabsf(mind.at[2] - brain.last_z) < FALLING
        && mp_nav_step(body, body, 2.0f * MIND_CHEST)) {
        memcpy(brain.stood, mind.at, sizeof brain.stood);
    }
}

/* Turns the feet aside before an edge with nothing good under it, as a person does who runs along
 * one and cuts the corner. In a dodge or a fight the feet turn in the air as well. */
static void keep_off_edges(void) {
    static const float turns[] = {0.5f, -0.5f, 1.0f, -1.0f, 1.6f, -1.6f, 2.4f, -2.4f, 3.1f};
    const float x = mind.move[0], y = mind.move[1];

    const int flies = fabsf(mind.at[2] - brain.last_z) > FALLING;

    /* A jump of the way goes over the gap on purpose, until the hero stands again. */
    if (mind.leap) {
        brain.leaps = 1;
    } else if (!flies && brain.jump_from == 0) {
        brain.leaps = 0;
    }

    /* Nothing to turn, or nothing to fear. */
    if ((x == 0 && y == 0) || brain.leaps) {
        brain.turn = 0;
        return;
    }

    /* The floor ahead is checked every few ticks, as it costs rays. */
    if (mind.tick % EDGE_EVERY == 0) {
        brain.turn = 0;

        /* The smallest turn that stays on the ground; with none, the feet stop. */
        if (!way_safe(x, y)) {
            brain.turn = STAND_STILL;

            /* The smallest turn comes first. */
            for (unsigned i = 0; i < sizeof turns / sizeof *turns; i++) {
                const float c = cosf(turns[i]), s = sinf(turns[i]);

                /* The first safe way is good enough. */
                if (way_safe(x * c - y * s, x * s + y * c)) {
                    brain.turn = turns[i];
                    break;
                }
            }
        }
    }

    const float c = brain.turn == STAND_STILL ? 0 : cosf(brain.turn);
    const float s = brain.turn == STAND_STILL ? 0 : sinf(brain.turn);

    mind.move[0] = x * c - y * s;
    mind.move[1] = x * s + y * c;
}

/* Writes a stick's axis: `value` from -1 to 1. */
static uint8_t stick(float value) {
    return (uint8_t)(STICK_REST + STICK_WAY * fmaxf(-1.0f, fminf(1.0f, value)));
}

/* Turns what the mind wants into the pad. */
static void press(uint16_t* buttons, uint8_t analog[4]) {
    const float ahead = cosf(mind.yaw), side = sinf(mind.yaw);

    /* The left stick is seen from the camera: up is ahead. */
    analog[2] = stick(mind.move[0] * side - mind.move[1] * ahead);
    analog[3] = stick(-(mind.move[0] * ahead + mind.move[1] * side));

    /* Cross jumps. */
    if (jump_button()) {
        *buttons &= (uint16_t)~PAD_CROSS;
    }

    /* Circle fires. */
    if (mind.fire) {
        *buttons &= (uint16_t)~PAD_CIRCLE;
    }

    /* Square swings the wrench. */
    if (mind.wrench) {
        *buttons &= (uint16_t)~PAD_SQUARE;
    }

    /* Triangle uses what the hero stands at. */
    if (mind.use) {
        *buttons &= (uint16_t)~PAD_TRIANGLE;
    }

    /* Two taps within half a second start the boots. */
    if (mind.charge) {
        brain.charge_from = mind.tick;
    }

    const unsigned since = mind.tick - brain.charge_from;

    /* The Charge Boots start on the second of two taps. */
    if (brain.charge_from != 0
        && (since < TAP_TICKS || (since >= TAP_AGAIN && since < TAP_AGAIN + TAP_TICKS))) {
        *buttons &= (uint16_t)~PAD_R2;
    }

    /* R2 held crouches. */
    if (mind.crouch) {
        *buttons &= (uint16_t)~PAD_R2;
    }
}

/* Tells what the bot is about, for the log of its player's game. */
static void tell(void) {
    /* Only a log reads this. */
    if (!mp_net_log() || mind.tick % TELL_EVERY != 0) {
        return;
    }

    rac3_mp_log(
        "[info] rac3: bot %d at %.1f %.1f %.1f hp %.0f task %d goal %.0f %.0f %.0f foe %d seen %d"
        " away %.0f held %d ammo %x hunt %d off %.2f yaw %.2f\n",
        mp_bot_number() + 1,
        (double)mind.at[0],
        (double)mind.at[1],
        (double)mind.at[2],
        (double)mind.health,
        (int)mind.task,
        (double)mind.goal[0],
        (double)mind.goal[1],
        (double)mind.goal[2],
        mind.foe,
        mind.foe >= 0 && mind.foes[mind.foe].visible,
        mind.foe >= 0 ? (double)mind.foes[mind.foe].distance : 0.0,
        mind.held,
        mind.ammo,
        (int)mind.hunt,
        (double)mind.off_target,
        (double)mind.yaw
    );
}

/* Thinks and acts for one tick of the game. */
static void play_tick(int map, uint16_t* buttons, uint8_t analog[4]) {
    /* Another map is another match. */
    if (map != brain.map) {
        begin(map);
    }

    mind.tick++;

    /* There is no hero yet. */
    if (!read_self()) {
        return;
    }

    /* A dead hero has other buttons to press. */
    if (openrac_rac3_mp_dead()) {
        stay_dead(buttons);
        return;
    }

    brain.was_dead = 0;
    mind.move[0] = 0;
    mind.move[1] = 0;
    mind.jump = 0;
    mind.leap = 0;
    mind.use = 0;
    mind.fire = 0;
    mind.wrench = 0;
    mind.crouch = 0;
    mind.charge = 0;
    mind.look_tense = 0;

    mp_nav_grow(mind.at);
    mind_sense();

    /* The task walks while the fight does not need the feet. */
    if (!mind_fight()) {
        mind_goal();
        mind_weave();
    }

    keep_off_edges();
    note_floor();
    brain.last_z = mind.at[2];
    press(buttons, analog);
    tell();
}

void mp_bot_play(int map, uint16_t* buttons, uint8_t analog[4]) {
    const int32_t time = GREF(int32_t, NET_BLOCK + NET_TIME);

    /* The game reads the pad more than once in a tick: each time it is the same. */
    if (time != brain.time || map != brain.map) {
        brain.time = time;
        play_tick(map, buttons, analog);
        brain.buttons = *buttons;
        memcpy(brain.analog, analog, sizeof brain.analog);
    }

    *buttons = brain.buttons;
    memcpy(analog, brain.analog, sizeof brain.analog);
}
