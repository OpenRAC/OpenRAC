/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * What a bot notices. It sees a foe inside its angle of view when a ray finds nothing between, hears
 * one that runs nearby, and feels from where it was hit. All it knows of a foe is the place of a
 * moment ago, and out of sight it is what it remembers, which fades. */
#include <math.h>
#include <string.h>

#include "mp_bot_mind.h"
#include "mp_map_tables.h"
#include "mp_wide.h"
#include "openrac/game_host.h"

/* A hero's fields (seen in game code: hero_update_state and hero_shape_knockback_mp). */
#define HERO_UID 0x0u
#define HERO_POSITION 0xA0u
#define HERO_ATTACKER 0x24CCu
#define HERO_TEAM 0x2548u
#define HERO_NET 0x2558u
/* What a net player says of itself (mp_fairplay.c). */
#define NET_DATA 0x4u
#define DATA_HEALTH 0x44u

/* A foe is looked at every fourth tick; the rays of a full room are spread over them. */
#define LOOK_EVERY 4
/* The farthest a foe is noticed (assumed). */
#define SIGHT 110.0f
/* A foe slower than this makes no noise, in units a tick. */
#define NOISY 0.04f
/* Being hit tells the side the shot came from, this much off for each unit of distance. */
#define FEELING_ERROR 0.25f
/* A foe that is seen is kept until another is this much better. */
#define GRUDGE 6.0f
#define HELP 8.0f
/* A friend this near to a foe fights it. */
#define FRIEND_FIGHTS 14.0f
/* The foe it fights already ranks this much better. */
#define LOYALTY 8.0f
/* What a foe out of sight ranks behind a visible one, in units. */
#define UNSEEN_COST 30.0f

/* The classes of the shots one can jump away from, and what of them is read (seen in game code:
 * rocket_spawn_mp, bomb_spawn_mp). */
#define ROCKET_CLASS 0x108C
#define BOMB_CLASS 0x108E
#define MOBY_POSITION 0x10u
#define MOBY_STATE 0x20u
#define MOBY_CLASS 0xAAu
#define STATE_GONE 0xFD
/* The table of mobys is searched for shots every sixth tick, up to this distance. */
#define DANGER_EVERY 6
#define DANGER_NEAR 16.0f
/* Ticks until the same alarm can come again. */
#define DANGER_AGAIN 45

/* A turret's state once it is down, and its variables: its health, and its team, which the gatling
 * turret keeps elsewhere (seen in game code: node_turret_update, gatling_turret_update). */
#define GATLING_CLASS 0x1AD6
#define MOBY_VARIABLES 0x68u
#define TURRET_DOWN 7
#define TURRET_HEALTH 0x30u
#define TURRET_TEAM 0x22Cu
#define GATLING_TEAM 0x27Cu
/* A node's turret, and its state until a foe is near: folded away, nothing hits it then (seen in
 * game code: node_turret_update). */
#define NODE_TURRET_CLASS 0x1A63
#define NODE_TURRET_ASLEEP 1
/* Its reach, and the share of it that wakes it (seen in game code: node_turret_update). */
#define NODE_TURRET_REACH 0x250u
#define NODE_TURRET_SHARE 0.75f
/* A Ranger that guards a node has its team in another place, and two states without a life (seen in
 * game code: ranger_legs_update). */
#define RANGER_CLASS 0x109F
#define RANGER_TEAM 0x2B8u
#define RANGER_DEAD 0x25
#define RANGER_STOPPED 0x26
#define TURRETS_EVERY 12
#define TURRET_NEAR 38.0f

/* Where the shots were at the last search, to tell which come nearer. */
static struct {
    gaddr moby;
    float away;
} shots[8];

void mind_sense_reset(void) {
    memset(mind.foes, 0, sizeof mind.foes);
    memset(shots, 0, sizeof shots);
    mind.foe = -1;
    mind.danger = 0;
}

/* Returns 1 when `place` is inside the bot's angle of view. */
static int in_view(const float place[3]) {
    const float x = place[0] - mind.at[0], y = place[1] - mind.at[1];

    return fabsf(mind_wrap(atan2f(y, x) - mind.yaw)) < mind.traits->half_view;
}

/* Notes that foe `f` is at `place` now. */
static void learn(struct mind_foe* f, const float place[3]) {
    memcpy(f->place, place, sizeof f->place);
    f->known = mind.tick;
}

/* Follows the foe's place and speed. */
static void follow(struct mind_foe* f, const float now[3]) {
    const unsigned last = (mind.tick - 1) % MIND_TRAIL;

    /* A jump in the place is a new life: the old trail would lead the aim astray. */
    if (f->here_since == 0 || mind_distance(f->trail[last], now) > 4.0f) {
        f->here_since = mind.tick;
        f->visible = 0;

        /* A new hero has no past, so all of it is this place. */
        for (int i = 0; i < MIND_TRAIL; i++) {
            memcpy(f->trail[i], now, sizeof f->trail[i]);
        }
    }

    memcpy(f->trail[mind.tick % MIND_TRAIL], now, sizeof f->trail[0]);
}

/* Reads the place `ticks` ago from a foe's trail. */
static const float* trail_at(const struct mind_foe* f, unsigned ticks) {
    return f->trail[(mind.tick + MIND_TRAIL - ticks) % MIND_TRAIL];
}

/* Looks for foe `f`, which is at `now`. */
static void look_for(struct mind_foe* f, const float now[3]) {
    const float eyes[3] = {mind.at[0], mind.at[1], mind.at[2] + MIND_EYES};
    const float chest[3] = {now[0], now[1], now[2] + MIND_CHEST};
    const float away = mind_distance(mind.at, now);
    const int seen = away < SIGHT && in_view(now) && mp_nav_clear(eyes, chest);

    /* The reaction time starts when the foe comes into view. */
    if (seen && !f->visible) {
        f->seen_since = mind.tick;
    }

    f->visible = seen;

    /* Steps nearby are heard through walls and from behind. */
    if (!seen && away < mind.traits->hearing
        && mind_distance(now, trail_at(f, LOOK_EVERY)) > NOISY * LOOK_EVERY) {
        learn(f, now);
    }
}

/* Learns where the hit came from that this tick took health. */
static void feel(void) {
    const int32_t by = GREF(int32_t, mind.hero + HERO_ATTACKER);

    mind.hurt = mind.tick;

    /* The attacker is one of the others, if it is a player at all. */
    for (int i = 0; i < MIND_SLOTS; i++) {
        struct mind_foe* f = &mind.foes[i];

        /* Only the foe that did it counts. */
        if (f->hero == 0 || f->friend_of || GREF(int32_t, f->hero + HERO_UID) != by) {
            continue;
        }

        mind.hurt_by = i;

        float place[3];
        const float wrong = mind_distance(mind.at, trail_at(f, 0)) * FEELING_ERROR;

        memcpy(place, trail_at(f, 0), sizeof place);
        place[0] += (mind_chance() - 0.5f) * wrong;
        place[1] += (mind_chance() - 0.5f) * wrong;

        /* A visible foe is known better by the eye. */
        if (!f->visible) {
            learn(f, place);
        }
    }
}

/* Reads player `slot` for this tick. */
static void notice(int slot) {
    struct mind_foe* f = &mind.foes[slot];
    const gaddr hero = slot == mind.slot ? 0 : rac3_mp_wide_hero(slot);
    const gaddr net = hero != 0 ? GREF(gaddr, hero + HERO_NET) : 0;
    const gaddr data = net != 0 ? GREF(gaddr, net + NET_DATA) : 0;

    /* An empty slot, or a player whose console has not said a word yet. */
    if (data == 0) {
        memset(f, 0, sizeof *f);
        return;
    }

    float now[3];

    mind_read_place(hero + HERO_POSITION, now);
    f->hero = hero;
    f->friend_of = mind.teams_play && GREF(int32_t, hero + HERO_TEAM) == mind.team;
    f->alive = GREF(float, data + DATA_HEALTH) > 0.0f;
    follow(f, now);

    /* The dead are no foes, and nobody remembers where they were. */
    if (!f->alive) {
        f->visible = 0;
        f->known = 0;
        f->here_since = 0;
        return;
    }

    /* Each foe has its own tick to be looked for, so the rays are spread out. */
    if (!f->friend_of && (mind.tick + (unsigned)slot) % LOOK_EVERY == 0) {
        look_for(f, now);
    }

    /* What is seen is known, as late as this bot's eye is. */
    if (f->visible) {
        const unsigned late = (unsigned)mind.traits->delay;
        const float* place = trail_at(f, late);
        const float* before = trail_at(f, late + LOOK_EVERY);

        /* The speed comes from two places a few ticks apart. */
        for (int i = 0; i < 3; i++) {
            f->speed[i] = (place[i] - before[i]) / LOOK_EVERY;
        }

        learn(f, place);
    }

    f->distance = mind_distance(mind.at, f->place);
}

/* Returns 1 when a living friend is near `place`. */
static int friend_near(const float place[3]) {
    /* A friend who fights near that place needs help. */
    for (int i = 0; i < MIND_SLOTS; i++) {
        const struct mind_foe* f = &mind.foes[i];

        /* This one is alive and near. */
        if (f->hero != 0 && f->friend_of && f->alive
            && mind_distance(trail_at(f, 0), place) < FRIEND_FIGHTS) {
            return 1;
        }
    }

    return 0;
}

/* Returns how good a target foe `slot` is: lower is better, infinite for none. */
static float rank_of(int slot) {
    const struct mind_foe* f = &mind.foes[slot];

    /* A foe that is not known, or not any more. */
    if (f->hero == 0 || f->friend_of || !f->alive || f->known == 0
        || mind.tick - f->known > (unsigned)mind.traits->memory) {
        return INFINITY;
    }

    /* It takes a moment to notice what the eye sees. */
    if (f->visible && mind.tick - f->seen_since < (unsigned)mind.traits->reaction) {
        return INFINITY;
    }

    float rank = f->distance + (f->visible ? 0.0f : UNSEEN_COST);

    /* The bot stays with the foe it already fights. */
    if (slot == mind.foe) {
        rank -= LOYALTY;
    }

    /* Whoever ended its last life comes first, a little. */
    if (slot == mind.grudge) {
        rank -= GRUDGE;
    }

    /* Two on one: a foe that a friend fights is the better target. */
    if (friend_near(f->place)) {
        rank -= HELP;
    }

    /* The one with the flag is everybody's target. */
    if (f->hero != 0 && GREF(gaddr, f->hero + HERO_FLAG) != 0) {
        rank *= 0.5f;
    }

    return rank;
}

/* Looks for a shot that comes nearer. A bot notices some of them, by its skill. */
static void watch_shots(void) {
    const int map = openrac_game_loaded_overlay();
    int found = 0;
    gaddr moby;

    /* Every object of the map, for shots that fly. */
    for (unsigned i = 0; (moby = mp_map_moby(map, i, 0)) != 0 && found < 8; i++) {
        const int kind = GREF(uint16_t, moby + MOBY_CLASS);

        /* Only rockets and bombs can be dodged. */
        if ((kind != ROCKET_CLASS && kind != BOMB_CLASS)
            || GREF(uint8_t, moby + MOBY_STATE) >= STATE_GONE) {
            continue;
        }

        float place[3];

        mind_read_place(moby + MOBY_POSITION, place);

        const float away = mind_distance(place, mind.at);

        /* It is too far to matter. */
        if (away > DANGER_NEAR) {
            continue;
        }

        /* One that was farther away a moment ago comes this way. */
        for (int k = 0; k < 8; k++) {
            /* The same shot is nearer than last time, so it comes here. */
            if (shots[k].moby == moby && shots[k].away > away + 1.0f
                && mind.tick - mind.danger > DANGER_AGAIN) {
                mind.danger = mind.tick;
                mind.danger_dodged = mind_chance() > mind.traits->dodge;
                memcpy(mind.danger_from, place, sizeof place);
            }
        }

        shots[found].moby = moby;
        shots[found++].away = away;
    }
}

int mind_turret_hostile(gaddr turret) {
    const int kind = GREF(uint16_t, turret + MOBY_CLASS),
              state = GREF(uint8_t, turret + MOBY_STATE);
    const gaddr vars = GREF(gaddr, turret + MOBY_VARIABLES);

    /* This turret does not shoot. */
    if (vars == 0 || state == TURRET_DOWN || state >= STATE_GONE) {
        return 0;
    }

    /* This Ranger does not shoot. */
    if (kind == RANGER_CLASS && (state == RANGER_DEAD || state == RANGER_STOPPED)) {
        return 0;
    }

    const unsigned team = kind == RANGER_CLASS    ? RANGER_TEAM
                          : kind == GATLING_CLASS ? GATLING_TEAM
                                                  : TURRET_TEAM;

    return GREF(int32_t, vars + team) != mind.team && GREF(float, vars + TURRET_HEALTH) > 0;
}

int mind_turret_walks(gaddr turret) {
    return GREF(uint16_t, turret + MOBY_CLASS) == RANGER_CLASS;
}

float mind_turret_reach(gaddr turret) {
    const gaddr vars = GREF(gaddr, turret + MOBY_VARIABLES);

    return vars != 0 && GREF(uint16_t, turret + MOBY_CLASS) == NODE_TURRET_CLASS
               ? NODE_TURRET_SHARE * GREF(float, vars + NODE_TURRET_REACH)
               : 0;
}

int mind_turret_sleeps(gaddr turret) {
    return GREF(uint16_t, turret + MOBY_CLASS) == NODE_TURRET_CLASS
           && GREF(uint8_t, turret + MOBY_STATE) == NODE_TURRET_ASLEEP;
}

void mind_turret_place(gaddr turret, float out[3]) {
    mind_read_place(turret + MOBY_POSITION, out);
    out[2] += mind_turret_walks(turret) ? MIND_CHEST : MIND_EYES;
}

/* Looks for the nearest hostile turret in reach that nothing hides. */
static void watch_turrets(void) {
    /* From the gun, which is lower than the eyes: what hides the shot counts. */
    const float gun[3] = {mind.at[0], mind.at[1], mind.at[2] + MIND_CHEST};
    float least = TURRET_NEAR;

    mind.turret = 0;

    /* A turret near that place makes it a bad one. */
    for (int i = 0; i < mind.turret_count; i++) {
        float place[3];

        mind_turret_place(mind.turrets[i], place);

        const float away = mind_distance(mind.at, place);

        /* The ray, the dearest of the three, comes last. */
        if (away < least && !mind_turret_sleeps(mind.turrets[i])
            && mind_turret_hostile(mind.turrets[i])
            && (mind.turrets[i] != mind.turret_left || mind.tick > mind.turret_left_until)
            && mp_nav_clear(gun, place)) {
            least = away;
            mind.turret = mind.turrets[i];
        }
    }
}

void mind_sense(void) {
    /* Every hero of the match. */
    for (int i = 0; i < MIND_SLOTS; i++) {
        notice(i);
    }

    /* Something hurt the bot. */
    if (mind.health < mind.health_before) {
        feel();
    }

    /* Shots are looked for every few ticks. */
    if (mind.tick % DANGER_EVERY == 0) {
        watch_shots();
    }

    /* Turrets do not move, so they are looked at rarely. */
    if (mind.tick % TURRETS_EVERY == 0) {
        watch_turrets();
    }

    float least = INFINITY;
    int best = -1;

    /* The foe that matters most. */
    for (int i = 0; i < MIND_SLOTS; i++) {
        const float rank = rank_of(i);

        /* The best so far. */
        if (rank < least) {
            least = rank;
            best = i;
        }
    }

    /* Another foe starts another fight. */
    if (best != mind.foe) {
        mind.hunt = HUNT_NONE;
    }

    mind.foe = best;
}

void mind_judge(int slot, float ahead, float out[3]) {
    const struct mind_foe* f = &mind.foes[slot];
    const float time = f->visible ? ((float)mind.traits->delay + ahead) * mind.traits->lead : 0.0f;

    /* Where the foe will be, if it goes on like this. */
    for (int i = 0; i < 3; i++) {
        out[i] = f->place[i] + f->speed[i] * time;
    }

    /* A jump goes up and comes down again: its height is not carried on. */
    out[2] = f->place[2] + f->speed[2] * fminf(time, (float)mind.traits->delay);
}
