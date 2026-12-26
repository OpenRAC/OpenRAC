/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * How a bot fights: which weapon it takes for the distance, when it pulls the trigger, and what its
 * feet do meanwhile. These are the habits of good players: strafe and turn the strafe, jump away
 * from rockets, aim rockets at the ground beside a foe, change the weapon while one reloads, go
 * behind something when hurt, wait at a corner or throw a bomb over it, mine the way of a
 * pursuer. */
#include <math.h>
#include <string.h>

#include "mouse_cameras.h"
#include "mp_bot_mind.h"
#include "mp_ping.h"
#include "mp_ray.h"
#include "openrac/game_host.h"

/* The hero's wait until the held weapon fires again (seen in game code: hero_attack_input_mp). */
#define HERO_RELOAD 0x328u
#define MOBY_POSITION 0x10u
#define MOBY_VARIABLES 0x68u
#define TURRET_HEALTH 0x30u
/* A turret that lost no health for this long is not reached from here. */
#define NO_HARM_TICKS 240
/* Who runs for a flag passes the foes that are farther away than this. */
#define RAID_ROOM 7.0f
/* How far out of a turret's reach to stand: it stays awake, and its shots fall short after one step. */
#define TURRET_EDGE 0.7f
/* How far such a runner turns to each side of its way, in radians. */
#define WEAVE_ANGLE 0.7f

/* What a weapon is good for. Lengths in units, `speed` in units a tick and 0 for a shot that hits at
 * once (assumed from play, but for the reach, which is in the game's table). */
static const struct weapon_habit {
    float near, best, far;
    float speed;
    float worth;    /* How strong it is at its best distance. */
    uint8_t held;   /* 1 when the trigger stays down. */
    uint8_t ground; /* 1 when a shot at the feet does more. */
    float lob;      /* How far above the foe it is thrown, for each unit of distance. */
} habits[WEAPONS] = {
    [WEAPON_N60] = {0, 13, 34, 1.6f, 0.75f, 1, 0, 0},
    [WEAPON_BLITZ] = {0, 5, 12, 0, 1.6f, 0, 0, 0},
    [WEAPON_FLUX] = {12, 34, 90, 0, 1.4f, 0, 0, 0},
    [WEAPON_ROCKET] = {6, 18, 45, 0.7f, 1.4f, 0, 1, 0},
    [WEAPON_BOMB] = {7, 17, 32, 0.6f, 1.3f, 0, 1, 0.12f},
    [WEAPON_MINES] = {4, 8, 13, 0.4f, 0.5f, 0, 1, 0.1f},
    [WEAPON_LAVA] = {0, 6, 11, 0.8f, 1.3f, 1, 0, 0},
    [WEAPON_MORPH] = {0, 5, 8, 0, 0.7f, 1, 0, 0},
    [WEAPON_WRENCH] = {0, 1, 2.2f, 0, 0.4f, 0, 0, 0},
};

/* Ticks between two thoughts about the weapon, and the wait after a change. */
#define WEAPON_EVERY 24
#define WEAPON_KEPT 45
/* The held weapon and the favourite rank a little higher. */
#define HELD_BONUS 1.2f
#define FAVOURITE_BONUS 1.25f

/* A press of the trigger and the wait after it. */
#define PRESS_TICKS 4
#define RELEASE_TICKS 5
/* How long a crouch lasts before its jump, and one step of a peek. */
#define CROUCH_TICKS 6
#define PEEK_TICKS 22
/* The view may be this far off to fire: half a body's width, and what the game's own aim help
 * makes good (seen in game code: gun_aim_target_mp). */
#define BODY_WIDTH 0.7f
#define AIM_HELP 0.05f

/* The most a sideways step may fall, and how far ahead the feet look. */
#define SAFE_FALL 5.0f
#define FEET_AHEAD 2.4f
#define FEET_EVERY 5

static struct {
    unsigned weapon_since;
    unsigned press_until, rest_until;
    int side; /* Which way the strafe goes: 1 or -1. */
    unsigned side_until;
    unsigned hop_at;
    unsigned flip_at; /* The tick of a flip's jump, 0 for none. */
    float cover[3];
    unsigned cover_until; /* 0 while it is not hiding. */
    unsigned cover_again; /* No new hiding before this tick. */
    unsigned flee_until;  /* While it runs away. */
    unsigned mine_again;
    int blocked;  /* The strafe's side has no floor. */
    gaddr turret; /* The turret it shoots, its health and when that last fell. */
    float turret_health;
    unsigned turret_since;
    int weaves;     /* It runs on under fire (mind_weave). */
    int weave_safe; /* There is room beside the way. */
    int reloading;  /* 1 once the change of weapon for this reload was thought of. */
} fight;

void mind_fight_reset(void) {
    memset(&fight, 0, sizeof fight);
    fight.side = 1;
    mind.hunt = HUNT_NONE;
}

/* ---- The weapon ---- */

/* Returns 1 when the bot has weapon `id` with something to fire. */
static int loaded(int id) {
    return id == WEAPON_WRENCH || (mind.ammo & (1u << id)) != 0;
}

/* Returns how good weapon `id` is `away` units from a foe. */
static float weapon_worth(int id, float away) {
    const struct weapon_habit* h = &habits[id];

    /* A weapon that is empty or does not reach is worth nothing here. */
    if (h->worth == 0 || !loaded(id) || away > h->far) {
        return 0;
    }

    /* Best at its own distance, half as good at the ends; an explosion too near hurts its owner. */
    const float reach = away < h->best ? h->best - h->near + 1.0f : h->far - h->best + 1.0f;
    float worth = h->worth * (1.0f - 0.5f * fminf(1.0f, fabsf(away - h->best) / reach));

    /* Too close, the blast would hurt the bot too. */
    if (away < h->near) {
        worth *= 0.3f;
    }

    return worth * (id == mind.held ? HELD_BONUS : 1.0f)
           * (id == mind.favourite ? FAVOURITE_BONUS : 1.0f);
}

/* Takes the best weapon for the distance, without weapon `but`. */
static void take_weapon(float away, int but) {
    float most = 0;
    int best = WEAPON_NONE;

    /* The best weapon for this distance. */
    for (int id = 1; id < WEAPONS; id++) {
        const float worth = id == but ? 0 : weapon_worth(id, away);

        /* The best so far. */
        if (worth > most) {
            most = worth;
            best = id;
        }
    }

    /* Too far for all of them: the gun with the longest reach that is there. */
    if (best == WEAPON_NONE) {
        best = loaded(WEAPON_N60) ? WEAPON_N60 : mind.held;
    }

    /* A change of weapon starts its own wait. */
    if (best != mind.held && best != WEAPON_NONE && openrac_rac3_mp_equip(best)) {
        fight.weapon_since = mind.tick;
        fight.press_until = 0;
        fight.rest_until = mind.tick + RELEASE_TICKS;
    }
}

void mind_take_weapon(float away) {
    const unsigned since = mind.tick - fight.weapon_since;

    /* An empty weapon is changed at once, a good one now and then. */
    if (!loaded(mind.held) ? since > RELEASE_TICKS
                           : since > WEAPON_KEPT && mind.tick % WEAPON_EVERY == 0) {
        take_weapon(away, WEAPON_NONE);
    }
}

/* The good players' trick: a slow weapon has fired, so another one fires while it reloads. */
static void cycle_weapon(float away) {
    const int slow = GREF(float, mind.hero + HERO_RELOAD) > 0.25f && mind.held < WEAPONS
                     && !habits[mind.held].held;

    /* A weapon without a long reload stays in the hand. */
    if (!slow) {
        fight.reloading = 0;
        return;
    }

    /* One thought for each reload. */
    if (!fight.reloading && mind.tick - fight.weapon_since > RELEASE_TICKS) {
        fight.reloading = 1;

        /* Good players change the weapon instead of waiting for the reload. */
        if (mind_chance() < mind.traits->cycle) {
            take_weapon(away, mind.held);
        }
    }
}

/* ---- The trigger ---- */

/* Holds the trigger in bursts, or presses it once and lets go. */
static void pull_trigger(void) {
    const int id = mind.held < WEAPONS ? mind.held : WEAPON_NONE;

    /* The trigger is still held. */
    if (mind.tick < fight.press_until) {
        mind.fire = id != WEAPON_WRENCH;
        mind.wrench = id == WEAPON_WRENCH;
        return;
    }

    /* The press is over: let go for a while. */
    if (fight.press_until != 0) {
        fight.press_until = 0;
        fight.rest_until =
            mind.tick
            + (habits[id].held
                   ? (unsigned)((float)mind.traits->pause * (0.6f + 0.8f * mind_chance()))
                   : RELEASE_TICKS);
        return;
    }

    /* The rest between two bursts is over. */
    if (mind.tick >= fight.rest_until) {
        fight.press_until =
            mind.tick
            + (habits[id].held
                   ? (unsigned)((float)mind.traits->burst * (0.6f + 0.8f * mind_chance()))
                   : PRESS_TICKS);
    }
}

/* Returns 1 when a shot now has a fair chance on something `away` units away. */
static int on_target(float away) {
    const struct weapon_habit* h = &habits[mind.held < WEAPONS ? mind.held : 0];
    const float wide = h->ground ? 2.0f * BODY_WIDTH : BODY_WIDTH;

    return away < h->far && mind.off_target < atan2f(wide, away) + AIM_HELP;
}

void mind_shoot_at(const float place[3]) {
    const float away = mind_distance(mind.at, place);

    memcpy(mind.look, place, sizeof mind.look);
    mind.look_tense = 1;
    mind_take_weapon(away);

    /* A shot that would miss is not fired. */
    if (on_target(away)) {
        pull_trigger();
    }
}

/* Aims the held weapon at the chosen foe and fires. */
static void shoot(float away) {
    const struct weapon_habit* h = &habits[mind.held < WEAPONS ? mind.held : 0];

    mind_judge(mind.foe, h->speed > 0 ? away / h->speed : 0, mind.look);
    mind.look[2] += (h->ground ? 0.2f : MIND_CHEST) + h->lob * away;
    mind.look_tense = 1;

    /* A shot that would miss is not fired. */
    if (on_target(away)) {
        pull_trigger();
    }
}

/* ---- The feet ---- */

/* Returns 1 when a step `x`, `y` has a safe floor under it and no wall before it. */
static int step_safe(float x, float y) {
    const float from[3] = {mind.at[0], mind.at[1], mind.at[2] + MIND_CHEST};
    const float to[3] = {from[0] + x * FEET_AHEAD, from[1] + y * FEET_AHEAD, from[2]};

    return mp_nav_step(from, to, SAFE_FALL);
}

/* Jumps now and then, as one who jumps is hard to follow. With `flips` some are flips. */
static void hop(int flips) {
    /* The next jump is not due. */
    if (mind.tick < fight.hop_at) {
        return;
    }

    /* A flip is a jump out of a crouch. */
    if (flips && fight.hop_at != 0 && mind_chance() < mind.traits->flips) {
        fight.flip_at = mind.tick + CROUCH_TICKS;
    } else {
        mind.jump = fight.hop_at != 0;
    }

    fight.hop_at = mind.tick + mind_ticks(0.5f / mind.traits->hops, 1.5f / mind.traits->hops);
}

/* Returns the best distance to a foe for the held weapon and this bot's courage. */
static float right_distance(void) {
    const float best = mind.held < WEAPONS ? habits[mind.held].best : 10.0f;

    return best * (1.2f - 0.4f * mind.daring);
}

/* Strafes around the foe `away` units from here, at the distance `best`. */
static void strafe(const float foe[3], float away, float best) {
    const float x = (foe[0] - mind.at[0]) / fmaxf(away, 0.1f);
    const float y = (foe[1] - mind.at[1]) / fmaxf(away, 0.1f);

    /* Nearer or farther first, sideways the more the closer the distance is to right. */
    const float ahead = fmaxf(-1.0f, fminf(1.0f, (away - best) / 5));
    const float side = (float)fight.side * (1.0f - 0.6f * fabsf(ahead));
    const float step_x = x * ahead - y * side, step_y = y * ahead + x * side;
    const float length = fmaxf(1.0f, hypotf(step_x, step_y));

    /* The floor beside is checked every few ticks, as it costs rays. */
    if (mind.tick % FEET_EVERY == 0) {
        fight.blocked = !step_safe(step_x / length, step_y / length);
    }

    /* The turn comes at no steady pace, or at once before a wall or a pit. */
    if (mind.tick >= fight.side_until || fight.blocked) {
        fight.side = -fight.side;
        fight.side_until =
            mind.tick + mind_ticks(0.5f * mind.traits->weave, 1.5f * mind.traits->weave);
    }

    /* There is no floor that way, so the feet turn round. */
    if (fight.blocked) {
        fight.blocked = 0;
        return;
    }

    mind.move[0] = step_x / length;
    mind.move[1] = step_y / length;

    hop(1);
}

/* Crouches and jumps to the side, once a flip has begun. */
static void flip(void) {
    /* No flip is due. */
    if (fight.flip_at == 0) {
        return;
    }

    mind.crouch = 1;
    mind.jump = mind.tick >= fight.flip_at;

    /* The crouch is held a moment into the jump. */
    if (mind.tick >= fight.flip_at + PRESS_TICKS) {
        fight.flip_at = 0;
    }
}

/* Jumps out of the way of a shot. Returns 1 while it does. */
static int dodge(void) {
    /* Nothing comes, or it was not noticed. The body needs a moment, too. */
    const unsigned since = mind.tick - mind.danger;

    /* There is no shot to dodge, or it is too early or too late for this bot's reaction. */
    if (mind.danger == 0 || mind.danger_dodged || since < (unsigned)mind.traits->reaction / 2
        || since > (unsigned)mind.traits->reaction / 2 + 28) {
        return 0;
    }

    const float x = mind.at[0] - mind.danger_from[0], y = mind.at[1] - mind.danger_from[1];
    const float length = fmaxf(0.1f, hypotf(x, y));

    mind.move[0] = -y / length * (float)fight.side;
    mind.move[1] = x / length * (float)fight.side;
    mind.jump = since == (unsigned)mind.traits->reaction / 2 + 2;

    return 1;
}

/* Finds a place nearby that the foe cannot see. Returns 0 when there is none. */
static int find_cover(const float foe[3]) {
    const float eyes[3] = {foe[0], foe[1], foe[2] + MIND_EYES};
    const float from[3] = {mind.at[0], mind.at[1], mind.at[2] + MIND_CHEST};
    const float turn = mind_chance() * 2.0f * (float)M_PI;

    /* Eight ways around, each at a new distance. */
    for (int i = 0; i < 8; i++) {
        const float angle = turn + (float)i * (float)M_PI / 4.0f, far = 4.0f + 6.0f * mind_chance();
        const float to[3] = {from[0] + cosf(angle) * far, from[1] + sinf(angle) * far, from[2]};

        /* A place the bot can reach and the foe cannot see is cover. */
        if (mp_nav_clear(from, to) && !mp_nav_clear(eyes, to)
            && step_safe(cosf(angle), sinf(angle))) {
            memcpy(fight.cover, to, sizeof fight.cover);
            fight.cover[2] = mind.at[2];
            return 1;
        }
    }

    return 0;
}

/* Hides while hurt. Returns 1 while it does. */
static int hide(const float foe[3], float away) {
    const float least = mind.traits->careful * (1.3f - 0.6f * mind.daring) * 15.0f;

    /* The bot is on its way to the cover it chose. */
    if (mind.tick < fight.cover_until) {
        /* A pursuer runs into a mine. */
        if (away < 14 && loaded(WEAPON_MINES) && mind.tick > fight.mine_again
            && mind_chance() < mind.traits->cycle) {
            fight.mine_again = mind.tick + mind_ticks(6, 12);
            openrac_rac3_mp_equip(WEAPON_MINES);
            fight.weapon_since = mind.tick;
        }

        return !mind_walk(fight.cover, 1.0f) || mind.tick + MIND_SECOND < fight.cover_until;
    }

    /* A near foe would only shoot it in the back, and next to the flag it is too late to turn. */
    if (mind_commits() || mind.health > least || mind.tick < fight.cover_again || away < 5
        || mind.tick % WEAPON_EVERY != 0) {
        return 0;
    }

    fight.cover_again = mind.tick + mind_ticks(5, 9);

    /* No cover near: run, and shoot backwards while the foe is in sight. */
    if (!find_cover(foe)) {
        mind_flee(foe);
        fight.flee_until = mind.tick + mind_ticks(3, 5);
        return 0;
    }

    fight.cover_until = mind.tick + mind_ticks(1.5f, 3.5f);

    return 1;
}

/* ---- A foe out of sight ---- */

/* Chooses what to do about a foe that went behind something. */
static void choose_hunt(float away) {
    const float dice = mind_chance();

    const int bomb =
        loaded(WEAPON_BOMB) && away > habits[WEAPON_BOMB].near && away < habits[WEAPON_BOMB].far;

    /* A bomb goes over the wall the foe hides behind. */
    if (bomb && dice < 0.6f * mind.traits->cycle) {
        mind.hunt = HUNT_LOB;
        mind.hunt_until = mind.tick + mind_ticks(1.0f, 2.0f);
        openrac_rac3_mp_equip(WEAPON_BOMB);
        fight.weapon_since = mind.tick;
    } else if (dice < 0.45f + 0.4f * mind.daring) {
        mind.hunt = HUNT_PUSH;
        mind.hunt_until = mind.tick + mind_ticks(3, 6);
    } else if (dice < 0.9f) {
        mind.hunt = mind_chance() < mind.traits->cycle ? HUNT_PEEK : HUNT_HOLD;
        mind.hunt_until = mind.tick + mind_ticks(0.8f, 2.4f);
    } else {
        mind.hunt = HUNT_LEAVE;
        mind.hunt_until = mind.tick + mind_ticks(3, 5);
    }
}

/* Steps out from a corner and back again: a foe that waits there shoots too early. */
static void peek(const float foe[3]) {
    const float x = foe[0] - mind.at[0], y = foe[1] - mind.at[1];
    const float length = fmaxf(0.1f, hypotf(x, y));
    const float side = mind.tick / PEEK_TICKS % 2 ? (float)fight.side : -(float)fight.side;
    const float step_x = -y / length * side, step_y = x / length * side;

    /* The step aside has a floor under it. */
    if (step_safe(step_x, step_y)) {
        mind.move[0] = step_x;
        mind.move[1] = step_y;
    }
}

void mind_lay_mine(void) {
    /* Now and then, and only while nobody is about. */
    if (!loaded(WEAPON_MINES) || mind.tick < fight.mine_again || mind.foe >= 0) {
        return;
    }

    /* First the weapon, then one press at the ground it looks at. */
    if (mind.held != WEAPON_MINES) {
        openrac_rac3_mp_equip(WEAPON_MINES);
        fight.weapon_since = mind.tick;
        return;
    }

    /* The weapon in the hand is new, so it stays for a while. */
    if (mind.tick - fight.weapon_since < WEAPON_KEPT) {
        return;
    }

    mind.fire = 1;

    /* The mine had its time to leave the hand. */
    if (mind.tick - fight.weapon_since > WEAPON_KEPT + PRESS_TICKS) {
        fight.weapon_since = mind.tick;
        fight.mine_again = mind.tick + mind_ticks(4, 15 - 9 * mind.traits->cycle);
    }
}

/* Goes after the foe it remembers. Returns 1 when the feet are used. */
static int hunt(const struct mind_foe* f) {
    /* A lost foe is hunted in one of several ways. */
    if (mind.hunt == HUNT_NONE) {
        choose_hunt(f->distance);
    } else if (mind.tick > mind.hunt_until) {
        mind.hunt = HUNT_LEAVE;
        mind.hunt_until = mind.tick + mind_ticks(3, 5);
    }

    /* The eyes stay where it went. */
    if (mind.hunt != HUNT_LEAVE) {
        memcpy(mind.look, f->place, sizeof mind.look);
        mind.look[2] += MIND_CHEST;
        mind.look_tense = 1;
    }

    /* Each way to hunt moves the feet in its own way. */
    switch (mind.hunt) {
        case HUNT_PUSH:
            /* Nobody there: go on. */
            if (mind_walk(f->place, 2.0f)) {
                mind.hunt_until = mind.tick;
            }

            return 1;
        case HUNT_LOB:
            mind.look[2] += 0.25f * f->distance;

            /* The bomb flies when the view is on the wall. */
            if (mind.held == WEAPON_BOMB && mind.off_target < 2 * AIM_HELP) {
                pull_trigger();
            }

            return 1;
        case HUNT_PEEK:
            peek(f->place);
            return 1;
        case HUNT_HOLD:
            return 1;
        default:
            return 0;
    }
}

/* Fights the turret in sight: from far, on the move, and behind something when hurt. */
static int fight_turret(void) {
    float place[3];

    mind_turret_place(mind.turret, place);

    const float away = mind_distance(mind.at, place);
    const float health = GREF(float, GREF(gaddr, mind.turret + MOBY_VARIABLES) + TURRET_HEALTH);

    /* Shots that do no harm for this long hit something else. */
    if (mind.turret != fight.turret || health < fight.turret_health) {
        fight.turret = mind.turret;
        fight.turret_health = health;
        fight.turret_since = mind.tick;
    } else if (mind.tick - fight.turret_since > NO_HARM_TICKS) {
        mind.turret_left = mind.turret;
        mind.turret_left_until = mind.tick + mind_ticks(6, 10);
        mind.turret = 0;
        fight.turret = 0;
        return 0;
    }

    mind_take_weapon(away);
    mind_shoot_at(place);

    /* A Ranger is shot on the way: it is not worth a stop. Nor is a turret for whoever is after a
     * flag: only a runner gets past it alive. */
    if (mind_turret_walks(mind.turret) || mind.task == TASK_CARRY
        || (mind.mode == MODE_CTF && mind.task == TASK_FETCH)) {
        hop(0);
        fight.weaves = 1;
        return dodge();
    }

    /* Staying alive comes first. */
    if (dodge() || hide(place, away)) {
        return 1;
    }

    /* It runs from the turret, or on with the flag. */
    if (mind.tick < fight.flee_until) {
        return 0;
    }

    const float reach = mind_turret_reach(mind.turret);

    /* At the edge of its reach a step back is enough to get away. */
    strafe(place, away, reach > 0 ? reach + TURRET_EDGE : right_distance());

    return 1;
}

/* Returns 1 for one who runs for a flag past the foe `f`: a raid that stops for each foe never
 * gets there. */
static int runs_past(const struct mind_foe* f) {
    const int raids =
        mind.task == TASK_CARRY || (mind.task == TASK_FETCH && mind.daring > MIND_RAID);

    /* The thief of the own flag is worth a stop, and so is a foe right here. */
    return mind.mode == MODE_CTF && raids && GREF(gaddr, f->hero + HERO_FLAG) == 0
           && f->distance > RAID_ROOM;
}

/* Deals with a foe that is known but out of sight. */
static int fight_unseen(const struct mind_foe* f) {
    /* The flag matters more. */
    if (runs_past(f)) {
        return dodge();
    }

    const int hidden = hide(f->place, f->distance);

    return hidden || hunt(f) || dodge();
}

int mind_fight(void) {
    fight.weaves = 0;

    /* The boots need the eyes on the way, so nothing is shot. */
    if (mind_dashes()) {
        return dodge();
    }

    /* A turret shoots at everyone it sees, so it comes before a foe that is only remembered. */
    if (mind.turret != 0 && (mind.foe < 0 || !mind.foes[mind.foe].visible)) {
        return fight_turret();
    }

    /* Without a foe only a shot can be a danger. */
    if (mind.foe < 0) {
        return dodge();
    }

    const struct mind_foe* f = &mind.foes[mind.foe];

    /* A bot that flees does not hunt. */
    if (!f->visible && mind.tick < fight.flee_until) {
        return dodge();
    }

    /* The foe is out of sight. */
    if (!f->visible) {
        return fight_unseen(f);
    }

    mind.hunt = HUNT_NONE;
    mind_take_weapon(f->distance);
    cycle_weapon(f->distance);
    shoot(f->distance);

    /* Staying alive comes first. */
    if (dodge() || hide(f->place, f->distance)) {
        return 1;
    }

    /* One who has a flag or turns a crank does not stay to fight a far foe. */
    if (mind.task == TASK_CARRY || mind.tick < fight.flee_until
        || (mind.task == TASK_CRANK && f->distance > 25)) {
        return 0;
    }

    /* It shoots as it runs on. */
    if (runs_past(f)) {
        hop(0);
        fight.weaves = 1;
        return 0;
    }

    strafe(f->place, f->distance, right_distance());
    flip();

    return 1;
}

void mind_weave(void) {
    /* Only one who runs under fire does this, and a jump goes straight. */
    if (!fight.weaves || mind.jump) {
        return;
    }

    /* The other side comes at no steady pace. */
    if (mind.tick >= fight.side_until) {
        fight.side = -fight.side;
        fight.side_until =
            mind.tick + mind_ticks(0.5f * mind.traits->weave, 1.5f * mind.traits->weave);
    }

    const float c = cosf(WEAVE_ANGLE), s = (float)fight.side * sinf(WEAVE_ANGLE);
    const float x = mind.move[0] * c - mind.move[1] * s;
    const float y = mind.move[0] * s + mind.move[1] * c;

    /* The floor beside the way is checked every few ticks, as it costs rays. */
    if (mind.tick % FEET_EVERY == 0) {
        fight.weave_safe = step_safe(x, y);
    }

    /* Beside the way there is room. */
    if (fight.weave_safe) {
        mind.move[0] = x;
        mind.move[1] = y;
    }
}
