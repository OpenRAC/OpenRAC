/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * What a bot knows and wants, shared by the parts of its play: mp_bot_sense.c (what it sees, hears
 * and remembers), mp_bot_goal.c (where it goes and why), mp_bot_fight.c (its weapon, its shots and
 * its feet in a fight), mp_bot_aim.c (its view) and mp_bot_brain.c, which runs them each tick.
 *
 * A bot plays by a person's means: it reads only what a player could see, hear or feel, late by a
 * reaction time, and it acts only through the pad and the view. */
#ifndef OPENRAC_RAC3_MP_BOT_MIND_H
#define OPENRAC_RAC3_MP_BOT_MIND_H

#include <stdint.h>

#include "mp_bot.h"
#include "mp_bot_nav.h"

/* The room's most slots. */
#define MIND_SLOTS 24
/* The ticks of a second. */
#define MIND_SECOND 60
/* The places of a foe that are kept: a slow bot sees half a second late. */
#define MIND_TRAIL 40

/* The modes (seen in game code: mp_match_update). */
enum {
    MODE_SIEGE = 0,
    MODE_CTF = 1
};

/* The most turrets of a map that are kept. */
#define MIND_TURRETS 96
/* The height of a hero's chest and eyes over its place, in units (measured). */
#define MIND_CHEST 0.9f
#define MIND_EYES 1.5f

/* Who is bolder than this goes for the other team's flag, whoever is on the way. */
#define MIND_RAID 0.35f

/* The flag a hero carries, 0 for none (seen in game code: hero_attack_input_mp). */
#define HERO_FLAG 0x251Cu

/* The game's numbers of the weapons (seen in game code: hero_ammo_use_mp). */
enum mind_weapon {
    WEAPON_NONE = 0,
    WEAPON_N60 = 1,
    WEAPON_BLITZ = 2,
    WEAPON_FLUX = 3,
    WEAPON_ROCKET = 4,
    WEAPON_BOMB = 5,
    WEAPON_MINES = 6,
    WEAPON_LAVA = 7,
    WEAPON_MORPH = 9,
    WEAPON_WRENCH = 10,
    WEAPONS = 11
};

/* What sets the three skills apart. Times are ticks, angles radians, lengths units. */
struct mind_traits {
    int reaction;       /* From seeing a foe to acting on it. */
    int delay;          /* How old the place is that the eye follows. */
    float lead;         /* How well it allows for a foe's speed, 1 being perfect. */
    float turn_fastest; /* A tick's largest turn. */
    float turn_build;   /* How fast a turn starts and stops. */
    float shake;        /* The hand's error. */
    float half_view;    /* Half the angle it notices foes in. */
    float hearing;      /* How far it hears a running foe. */
    int memory;         /* How long it remembers where a foe was. */
    float dodge;        /* The chance to notice a shot in time. */
    float cycle;        /* The chance to change the weapon while one reloads. */
    float boots;        /* The chance to use the Charge Boots where they help. */
    float hops;         /* Jumps a second in a fight. */
    float flips;        /* The chance that such a jump is a flip to the side. */
    float weave;        /* Seconds between two turns of a strafe. */
    float careful;      /* The share of its health under which it looks for cover. */
    int burst, pause;   /* The N60's fire and rest. */
};

/* One other player, as this bot knows it. */
struct mind_foe {
    gaddr hero;    /* Null for an empty slot or a friend. */
    int friend_of; /* 1 for a player of the bot's own team. */
    int alive;
    int visible;                /* In view with nothing between. */
    unsigned seen_since;        /* The tick it came into view. */
    unsigned known;             /* The last tick its place was seen, heard or felt, 0 for never. */
    float place[3];             /* Where it was known to be last. */
    float speed[3];             /* Its speed then, a tick. */
    float trail[MIND_TRAIL][3]; /* Its last places, by tick. */
    unsigned here_since;        /* The tick the trail began. */
    float distance;             /* From the bot to its known place. */
};

/* What the bot is about. */
enum mind_task {
    TASK_ROAM,  /* Walk the map and look for foes. */
    TASK_CRANK, /* Take a Siege node. */
    TASK_CORE,  /* Shoot the other team's base. */
    TASK_GUARD, /* Stay around a place. */
    TASK_FETCH, /* Walk into something: a flag, ammunition. */
    TASK_CARRY  /* Bring the flag home. */
};

/* How it goes after a foe that it no longer sees. */
enum mind_hunt {
    HUNT_NONE,
    HUNT_HOLD, /* Aim at the corner and wait. */
    HUNT_PUSH, /* Go there. */
    HUNT_LOB,  /* A bomb over the corner. */
    HUNT_PEEK, /* Step out and back, to draw a shot. */
    HUNT_LEAVE /* Go on with the task. */
};

struct mind {
    const struct mind_traits* traits;
    uint32_t dice;
    unsigned tick;

    /* The bot itself. */
    gaddr hero;
    int slot, team, mode, teams_play;
    float at[3];
    float health, health_before;
    int held;
    uint16_t ammo;  /* A bit for each weapon with ammunition. */
    float daring;   /* 0 to 1, a bot's own nature: how early it attacks and how late it flees. */
    int favourite;  /* The weapon it likes best. */
    uint32_t whims; /* What it likes in this life (mind_whim). */

    struct mind_foe foes[MIND_SLOTS];
    int foe;       /* The slot it fights, -1 for none. */
    unsigned hurt; /* The last tick it lost health. */
    int hurt_by;   /* The slot of the player who hit it last, -1 for none. */
    int grudge;    /* The slot of the one who ended its last life, -1 for none. */

    /* The map's turrets and Rangers, and the other team's one that it can see and shoot, 0 for none. */
    gaddr turrets[MIND_TURRETS];
    int turret_count;
    gaddr turret;
    gaddr turret_left; /* One that no shot reached, left alone for a while. */
    unsigned turret_left_until;

    /* A shot that comes at it. */
    unsigned danger; /* The tick it was noticed, 0 for none. */
    float danger_from[3];
    int danger_dodged;

    enum mind_task task;
    float goal[3];
    gaddr object; /* The task's moby, 0 for none. */
    unsigned task_until;

    enum mind_hunt hunt;
    unsigned hunt_until;

    /* The view. */
    float yaw, pitch; /* Now. */
    float yaw_speed, pitch_speed;
    float shake_yaw, shake_pitch;
    float look[3];    /* The place it looks at. */
    int look_tense;   /* 1 while it aims, 0 while it looks around. */
    float off_target; /* The angle from the view to the place. */

    /* What the pad does this tick. */
    float move[2]; /* The way on the ground, its length 0 to 1. */
    int jump, fire, wrench, crouch;
    int leap;   /* The jump is a step of the way, over a gap or up a ledge. */
    int charge; /* 1 to start the Charge Boots. */
    int use;    /* 1 to press the button that uses a thing. */
};

/* The one bot of this game. */
extern struct mind mind;

/* ---- Small tools ---- */

/* Gives the bot a new nature: its daring, its favourite weapon and its ways. */
void mind_new_nature(void);

/* Returns how much the bot likes the object at `object` in this life, from 0.5 to 1.5. The same
 * object keeps its number until the bot dies, so it does not change its mind on the way. */
float mind_whim(gaddr object);

/* Returns a chance number from 0 to 1. */
float mind_chance(void);

/* Returns a chance number of ticks from `least` to `most` seconds. */
unsigned mind_ticks(float least, float most);

/* Returns the distance between two places. */
float mind_distance(const float a[3], const float b[3]);

/* Reads a place from the game's memory. */
void mind_read_place(gaddr from, float out[3]);

/* Returns 1 for a turret or a Ranger of the other team, or of nobody, that still stands. */
int mind_turret_hostile(gaddr turret);

/* Returns 1 for a Ranger. */
int mind_turret_walks(gaddr turret);
/* Returns how near a hero wakes a node's small turret, 0 for any other turret. */
float mind_turret_reach(gaddr turret);
/* Returns 1 for a node's small turret that sleeps: it takes no harm until somebody is near. */
int mind_turret_sleeps(gaddr turret);
/* Returns 1 for a node's small turret. */
int mind_turret_small(gaddr turret);

/* Writes where to aim at a turret or a Ranger. */
void mind_turret_place(gaddr turret, float out[3]);

/* Returns `angle` brought to -pi to pi. */
float mind_wrap(float angle);

/* ---- The parts ---- */

/* Forgets the match. */
void mind_sense_reset(void);
/* Looks, listens, and chooses the foe to fight. */
void mind_sense(void);
/* Returns where foe `slot` seems to be, `ahead` ticks from now, as the bot would judge it. */
void mind_judge(int slot, float ahead, float out[3]);

/* Forgets the way and the task. */
void mind_goal_reset(void);
/* Chooses the task and walks its way: sets the pad's `move` and `jump`. */
void mind_goal(void);
/* Makes a hurt bot run away from `from`, to health when some is near. */
void mind_flee(const float from[3]);
/* Goes to `place` by the known floors. Returns 1 when it is there. */
int mind_walk(const float place[3], float near_enough);

/* Forgets the fight. */
void mind_fight_reset(void);

/* Returns the number of the node where a dead bot wants to live again, or -1 for its base. */
int mind_spawn_node(void);

/* Returns 1 for a bold bot near the other team's flag: it takes it or dies there. */
int mind_commits(void);

/* Lays a mine where the bot looks, when it has one and nobody is about. */
void mind_lay_mine(void);
/* Fights the chosen foe. Returns 1 when the feet are the fight's, 0 when the task may walk. */
int mind_fight(void);
/* Returns 1 for a bot with Charge Boots that rushes in to the flag, or out with it. */
int mind_dashes(void);

/* Turns the step of one who runs past a foe from side to side, as it is hard to hit then. */
void mind_weave(void);
/* Shoots at a place that does not move, such as a base. */
void mind_shoot_at(const float place[3]);
/* Takes the best weapon for a foe `distance` away. */
void mind_take_weapon(float distance);

#endif /* OPENRAC_RAC3_MP_BOT_MIND_H */
