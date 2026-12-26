/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Where a bot goes and why. It reads the map's objects as a player reads the map screen: the nodes
 * and their owners, the bases, the flags, the ammunition. The bots of a team share the work by
 * looking at who is nearer, not by orders. Then it walks there by the floors of mp_bot_nav.c. */
#include <math.h>
#include <string.h>

#include "mouse_cameras.h"
#include "mp_bot_mind.h"
#include "mp_map_tables.h"
#include "mp_wide.h"
#include "openrac/game_host.h"
#include "rac3_version.h"

/* The classes of the objects (seen in game code: node_net_event_capture, crank_net_event,
 * ctf_flag_update, base_core_net_event, ammo_pickup_net_event). */
#define NODE_CLASS 0x1A47
#define FLAG_OF_TEAM_1 0x1C2F
#define FLAG_OF_TEAM_0 0x1C31

/* A moby's fields and those classes' variables. */
#define MOBY_POSITION 0x10u
#define MOBY_STATE 0x20u
#define MOBY_VARIABLES 0x68u
#define MOBY_CLASS 0xAAu
#define NODE_INDEX 0x2Cu
#define NODE_CRANK 0x3Cu
#define CRANK_PROGRESS 0x0u
#define CRANK_HOLDER 0x50u
#define FLAG_CARRIER 0x10u
#define FLAG_TEAM 0x14u
#define FLAG_HOME 0x0u
#define CORE_HEALTH 0x30u
#define AMMO_TAKEN 3
/* The boxes of the map: closed until shot, then open until somebody stands in it for a second (seen
 * in game code: pickup_update). The pack is what a dead player drops (weapon_pickup_handle_event). */
#define HEALTH_CLASS 0x1AF2
#define PACK_CLASS 0x1AFC
#define PACK_TAKEN 3
#define BOX_CLOSED 1
#define BOX_OPENS 3
#define BOX_OPEN 4
#define BOX_GIVES 5
#define BOX_ITEM 0x7Cu
#define BOX_SHOT 12.0f
#define FULL_HEALTH 15.0f
/* The bits of the ammunition that are weapons: 1 to 7 and 9. */
#define WEAPON_BITS 0x2FEu
/* A jump pad and where it aims: a box of the level's list or a moby (seen in game code:
 * moby_link_position_get, swing_anchor_update_mp). */
#define LEAP_CLASS 0x10C4
#define LEAP_BOX 0x0u
#define LEAP_TARGET 0x4u
#define LEVEL_BOXES RAC3_LADDR(39, 0x0024C000u)
#define BOX_BYTES 0x80u
#define BOX_PLACE 0x30u
/* How near to its place a leap ends. */
#define LEAP_RING 5.0f
/* A teleporter: the other one, and the base whose team may use it, with the base's team and whether
 * everybody may (seen in game code: vehicle_pad_update, vehicle_pad_net_event). */
#define TELEPORT_CLASS 0x10C3
#define TELEPORT_TARGET 0x0u
#define TELEPORT_BASE 0x1Cu
#define CORE_TEAM 0x1Cu
#define CORE_OPEN 0x40u
/* How near to a pad's middle to stand, and how often its button is pressed. */
#define PAD_NEAR 0.5f
#define PAD_EVERY 30
#define STATE_GONE 0xFD

/* The match's teams (seen in game code: mp_match_update). */
#define MATCH_TEAMS 0x20Cu
#define TEAMS_BASE 0x40u
#define TEAMS_BASE_TEAM 0x88u
#define TEAMS_OWNERS 0xA8u
#define NODES 8
#define BASES 2

/* The objects of the map, found again now and then. */
#define NODES_MOST 8
#define THINGS_MOST 96

/* Ticks between two looks at the objects, between two thoughts about the task, and how long a way
 * is kept. */
#define OBJECTS_EVERY 240
#define THINK_EVERY 45
#define WAY_KEPT 150

/* The crank: how near to stand, how near a foe stops it (seen in game code: crank_update), and how
 * long the wrench's button is up and down. */
#define CRANK_NEAR 1.9f
#define CRANK_FOE 4.5f
#define CRANK_PRESS 3
#define CRANK_EVERY 40

/* How often a bot with nothing to do goes where the radar shows a foe, and how wrong it reads it. */
#define RADAR_CHANCE 0.8f
#define RADAR_ERROR 14.0f

/* How a friend nearer to an object weighs, in units. */
#define FRIEND_COST 35.0f
/* A bot stands this far from a base that it shoots. */
#define CORE_NEAR 16.0f

/* How many things it remembers not to go for again. */
#define GIVEN_UP 4
/* How far a hurt bot runs. */
#define FLEE_FAR 35.0f
/* The Charge Boots' number, their box and the word of the hero that holds what it wears (seen in game
 * code: hero_attack_input_mp), how many cells of the way have to be straight and even
 * for them, and how straight and even. */
#define BOOTS 15
#define BOOTS_CLASS 0x1B09
#define HERO_BOOTS 0x18D4u
#define BOOTS_POINTS 16
/* The cells for a dash through the other base, and how good a bot is that thinks of it. */
#define DASH_POINTS 6
#define DASH_SKILL 0.5f
#define BOOTS_SLOPE 0.6f
#define BOOTS_ANGLE 0.22f
/* The longest jump of a way. */
#define JUMP_REACH 7.0f
/* The way has to end this near to its place. */
#define WAY_MISSES 5.0f

/* A bot that moved less than this in the time is stuck. */
#define STUCK_TICKS 40
#define STUCK_LENGTH 0.8f
/* How far a bot next to death walks for health. */
#define HEALTH_WORTH 110.0f
/* How soon a wound is worth that whole way, and the share of health that is enough for a raid. */
#define HEALTH_HASTE 1.6f
#define RAID_HEALTH 0.75f
/* And how far one goes that has the first gun only. */
#define FIRST_WEAPON_WORTH 150.0f
/* A turret this near to a thing guards it, and what that costs in units of the way. */
#define GUARD_LENGTH 12.0f
#define GUARD_COST 25.0f
/* A bot this near to a thing does not turn away when its time is over. */
#define NEARLY_THERE 25.0f
/* The longest detour for a node on the way to the flag. */
#define NODE_DETOUR 45.0f
/* This near to the other team's flag nothing else matters. */
#define COMMIT_LENGTH 60.0f
/* The share of a thing's distance that counts even when it lies on the way. */
#define ON_THE_WAY 0.4f
/* How far a player runs in a second (measured). */
#define WALK_SPEED 7.0f
/* One that walks but stays this near to a place for the time runs in circles: what is ahead of it is
 * no way. */
#define CIRCLE_SECONDS 5
#define CIRCLE_LENGTH 9.0f
#define CIRCLE_RADIUS 2.0f

static struct {
    gaddr nodes[NODES_MOST], flags[2], things[THINGS_MOST];
    int node_count, thing_count;
    gaddr pads[MP_NAV_LINKS]; /* Jump pads and teleporters. */
    int pad_count;
    unsigned closed_until[NODES_MOST]; /* A node no way led to is left alone until then. */
    unsigned looked;

    struct mp_nav_point way[MP_NAV_POINTS];
    int length, at;
    float to[3];
    unsigned made;

    float stuck_at[3];
    unsigned stuck_since;
    int stuck; /* How often in a row. */
    float circle_at[3];
    unsigned circle_since;

    unsigned boots_at;        /* No boots before this tick. */
    int lost;                 /* No floor leads to the place. */
    gaddr given_up[GIVEN_UP]; /* The last things it went for, or could not reach. */
    unsigned given_next;
    gaddr extended; /* The thing that got more time. */

    float post[3]; /* Where a guard stands, and until when. */
    unsigned post_until;
    unsigned guard_again; /* No guarding before this tick. */
    unsigned glance_at, glance_until;
    float glance;
} go;

void mind_goal_reset(void) {
    memset(&go, 0, sizeof go);
    mind.task = TASK_ROAM;
    mind.task_until = 0;
    mind.object = 0;
}

static gaddr variables(gaddr moby) {
    return GREF(gaddr, moby + MOBY_VARIABLES);
}

/* Returns 1 for a class of ammunition (seen in game code: ammo_pickup_update). */
static int is_ammo(int kind) {
    return (kind >= 0x189C && kind <= 0x189F) || (kind >= 0x1B02 && kind <= 0x1B05);
}

/* Returns 1 for a box of the map: a weapon or health (seen in game code: pickup_update). */
static int is_box(int kind) {
    return (kind >= 0x1ABA && kind <= 0x1AC1) || kind == HEALTH_CLASS || kind == 0x1B09
           || kind == 0x1B0A || kind == 0x1B0B || kind == 0x1F1E;
}

/* Returns 1 for a thing worth a walk. */
static int is_thing(int kind) {
    return is_ammo(kind) || is_box(kind) || kind == PACK_CLASS;
}

/* Returns 1 for a class of turret (seen in game code: node_turret_update, gatling_turret_update). */
static int is_turret(int kind) {
    return kind == 0x1A63 || kind == 0x1BBD || kind == 0x16FE || kind == 0x1AD6 || kind == 0x109F;
}

/* Finds the map's objects. */
static void find_objects(void) {
    const int map = openrac_game_loaded_overlay();
    gaddr moby;

    go.node_count = 0;
    go.thing_count = 0;
    go.pad_count = 0;
    mind.turret_count = 0;
    mind.turret = 0;
    go.flags[0] = 0;
    go.flags[1] = 0;
    go.looked = mind.tick;

    /* Every object of the map is looked at once. */
    for (unsigned i = 0; (moby = mp_map_moby(map, i, 0)) != 0; i++) {
        const int kind = GREF(uint16_t, moby + MOBY_CLASS);

        /* An object that is gone, or has no data, has no use. */
        if (GREF(uint8_t, moby + MOBY_STATE) >= STATE_GONE || variables(moby) == 0) {
            continue;
        }

        /* Each class goes to its own list. */
        if (kind == NODE_CLASS && go.node_count < NODES_MOST) {
            go.nodes[go.node_count++] = moby;
        } else if (kind == FLAG_OF_TEAM_0 || kind == FLAG_OF_TEAM_1) {
            go.flags[kind == FLAG_OF_TEAM_1] = moby;
        } else if (is_turret(kind) && mind.turret_count < MIND_TURRETS) {
            mind.turrets[mind.turret_count++] = moby;
        } else if ((kind == LEAP_CLASS || kind == TELEPORT_CLASS) && go.pad_count < MP_NAV_LINKS) {
            go.pads[go.pad_count++] = moby;
        } else if (is_thing(kind) && go.thing_count < THINGS_MOST) {
            go.things[go.thing_count++] = moby;
        }
    }
}

/* Tells the graph which ground the small turrets of other teams watch. */
static void watch_ground(void) {
    struct mp_nav_watcher watchers[MIND_TURRETS];
    int count = 0;

    /* A Ranger walks on, and a base's gun sees everything, so neither can be walked around. */
    for (int i = 0; i < mind.turret_count; i++) {
        const float reach = mind_turret_reach(mind.turrets[i]);

        /* One of those that sleep until somebody is near. */
        if (reach > 0 && mind_turret_hostile(mind.turrets[i])) {
            mind_read_place(mind.turrets[i] + MOBY_POSITION, watchers[count].at);
            watchers[count++].reach = reach;
        }
    }

    mp_nav_watch(watchers, count);
}

/* ---- The pads ---- */

/* Returns where jump pad `moby` throws a player (seen in game code: moby_link_position_get). */
static void leap_end(gaddr moby, float out[3]) {
    const int box = GREF(int32_t, variables(moby) + LEAP_BOX);
    const int target = GREF(int32_t, variables(moby) + LEAP_TARGET);
    const gaddr aim =
        target >= 0 ? mp_map_moby(openrac_game_loaded_overlay(), (unsigned)target, 0) : 0;
    const gaddr boxes = GREF(gaddr, OPENRAC_LDATA(39, LEVEL_BOXES));

    mind_read_place(
        aim != 0 ? aim + MOBY_POSITION : boxes + (unsigned)box * BOX_BYTES + BOX_PLACE, out
    );
    out[2] = fmaxf(out[2], GREF(float, moby + MOBY_POSITION + 8)) + 1.0f;
}

/* Returns the teleporter that `moby` leads to, or 0 for one that is not the bot's to use (seen in
 * game code: vehicle_pad_update). */
static gaddr teleport_end(gaddr moby) {
    const int map = openrac_game_loaded_overlay();
    const int target = GREF(int32_t, variables(moby) + TELEPORT_TARGET);
    const int base = GREF(int32_t, variables(moby) + TELEPORT_BASE);
    const gaddr core = base >= 0 ? mp_map_moby(map, (unsigned)base, 0) : 0;

    /* Nobody carries a flag through one. */
    if (target < 0 || GREF(gaddr, mind.hero + HERO_FLAG) != 0) {
        return 0;
    }

    /* A base's own teleporter serves its team, but in Deathmatch everybody. */
    if (core != 0 && variables(core) != 0 && (mind.mode == MODE_CTF || mind.mode == MODE_SIEGE)) {
        const gaddr teams = GREF(gaddr, rac3_mp_wide_mode() + MATCH_TEAMS);
        const int number = GREF(int32_t, variables(core) + CORE_TEAM);
        const int open = mind.mode == MODE_SIEGE && GREF(int32_t, variables(core) + CORE_OPEN) != 0;

        /* A closed teleporter works only for the team that holds its base. */
        if (!open
            && (teams == 0 || number < 0 || number >= BASES
                || GREF(int32_t, teams + TEAMS_BASE_TEAM + 4u * (unsigned)number) != mind.team)) {
            return 0;
        }
    }

    return mp_map_moby(map, (unsigned)target, TELEPORT_CLASS);
}

/* Tells the graph which pads the bot can use now. */
static void offer_pads(void) {
    struct mp_nav_link links[MP_NAV_LINKS];
    int count = 0;

    memset(links, 0, sizeof links);

    /* Each pad becomes a way of the graph. */
    for (int i = 0; i < go.pad_count; i++) {
        const gaddr moby = go.pads[i];
        struct mp_nav_link* link = &links[count];

        mind_read_place(moby + MOBY_POSITION, link->from);

        /* A jump pad throws the hero, and a teleporter needs its end to exist. */
        if (GREF(uint16_t, moby + MOBY_CLASS) == LEAP_CLASS) {
            leap_end(moby, link->to);
            link->step = MP_NAV_LEAP;
            count++;
            continue;
        }

        const gaddr end = teleport_end(moby);

        /* The place is a little above the end, so that the floor under it is found. */
        if (end != 0) {
            mind_read_place(end + MOBY_POSITION, link->to);
            link->to[2] += 1.0f;
            link->step = MP_NAV_TELEPORT;
            count++;
        }
    }

    /* A list with an unused, half-written last row would look new each time. */
    memset(&links[count < MP_NAV_LINKS ? count : 0], 0, count < MP_NAV_LINKS ? sizeof *links : 0);
    mp_nav_links(links, count);
}

/* Stands on the pad of the way's next point and uses it. */
static void use_pad(const struct mp_nav_point* point) {
    const float x = point->pad[0] - mind.at[0], y = point->pad[1] - mind.at[1];
    const float away = hypotf(x, y);

    /* In the air of the leap the pad does the rest. */
    if (fabsf(mind.at[2] - point->pad[2]) > 1.5f) {
        go.stuck_since = mind.tick;
        return;
    }

    /* The bot walks to the middle of the pad first. */
    if (away > PAD_NEAR) {
        mind.move[0] = x / away;
        mind.move[1] = y / away;
        return;
    }

    /* Jump, or press the teleporter's button, again and again until it takes. */
    if (point->step == MP_NAV_LEAP) {
        mind.jump = 1;
        mind.leap = 1;
    } else {
        mind.use = mind.tick % PAD_EVERY < CRANK_PRESS;
    }
}

/* ---- The way ---- */

/* Notices that the feet get nowhere: first a jump, then another way. */
static void watch_feet(void) {
    /* The bot moved, so it is not stuck. */
    if (mind_distance(mind.at, go.stuck_at) > STUCK_LENGTH) {
        memcpy(go.stuck_at, mind.at, sizeof go.stuck_at);
        go.stuck_since = mind.tick;
        go.stuck = 0;
        return;
    }

    /* A short stop is normal. */
    if (mind.tick - go.stuck_since < STUCK_TICKS) {
        return;
    }

    go.stuck_since = mind.tick;
    go.stuck++;
    mind.jump = 1;

    /* The jump did not help: this place is no way. */
    if (go.stuck >= 2 && go.at < go.length) {
        mp_nav_avoid(go.way[go.at].at, 1.0f);
        go.length = 0;
    }

    /* Nothing helps: another task. */
    if (go.stuck >= 5) {
        mind.task_until = 0;
        go.stuck = 0;
    }
}

/* Notices a bot that runs to and fro before what it cannot pass. */
static void watch_circles(void) {
    /* Whoever got away from the place, or has a fight there, does not. */
    if (mind_distance(mind.at, go.circle_at) > CIRCLE_LENGTH || mind.look_tense) {
        memcpy(go.circle_at, mind.at, sizeof go.circle_at);
        go.circle_since = mind.tick;
        return;
    }

    /* Enough time passed to tell a walk from a circle. */
    if (mind.tick - go.circle_since < CIRCLE_SECONDS * MIND_SECOND || go.at >= go.length) {
        return;
    }

    mp_nav_avoid(go.way[go.at].at, CIRCLE_RADIUS);
    go.circle_since = mind.tick;
    go.length = 0;
}

/* Returns 1 when the bot wears the Charge Boots. */
static int has_boots(void) {
    return GREF(int32_t, mind.hero + HERO_BOOTS) == BOOTS;
}

int mind_dashes(void) {
    return has_boots() && mind.traits->boots > DASH_SKILL
           && (mind.task == TASK_CARRY || mind_commits());
}

/* Starts the Charge Boots on a long straight piece of the way, as good players cross a map. */
static void use_boots(void) {
    /* In the other base even a short dash is worth it. */
    const int points = mind_dashes() ? DASH_POINTS : BOOTS_POINTS;
    float place[3];

    /* The boots are for a long, calm way. */
    if (mind.tick < go.boots_at || !has_boots() || mind.look_tense) {
        return;
    }

    memcpy(place, mind.at, sizeof place);

    /* The boots run where the body looks, and past no corner. */
    for (int i = go.at; i < go.at + points; i++) {
        /* A turn, a jump or a slope ahead would end the charge badly. */
        if (i >= go.length || go.way[i].step != MP_NAV_WALK
            || fabsf(go.way[i].at[2] - place[2]) > BOOTS_SLOPE
            || fabsf(mind_wrap(
                   atan2f(go.way[i].at[1] - mind.at[1], go.way[i].at[0] - mind.at[0]) - mind.yaw
               )) > BOOTS_ANGLE) {
            return;
        }

        memcpy(place, go.way[i].at, sizeof place);
    }

    go.boots_at = mind.tick + mind_ticks(1.2f, 2.0f);
    mind.charge = mind_chance() < mind.traits->boots;
}

/* Finds the way to a place when it is due, and passes the points the bot has reached. */
static void follow_way(const float place[3]) {
    /* A new way for a new place, and now and then, as the map grows. The bots of one machine search
     * at different ticks. */
    const int old =
        mind_distance(go.to, place) > 3.0f || go.at >= go.length || mind.tick - go.made > WAY_KEPT;

    /* An old way is searched again, but not every tick. */
    if (old && mind.tick - go.made > 12) {
        offer_pads();
        go.length = mp_nav_way(mind.at, place, go.way);
        go.at = 0;
        go.made = mind.tick;
        memcpy(go.to, place, sizeof go.to);

        /* A whole way that ends elsewhere: the place is on no floor one can walk to. */
        go.lost = mp_nav_grown() && go.length > 0 && go.length < MP_NAV_POINTS
                  && mind_distance(go.way[go.length - 1].at, place) > WAY_MISSES;
    }

    /* A leap ends somewhere around its place. */
    if (go.at < go.length && go.way[go.at].step == MP_NAV_LEAP
        && mind_distance(go.way[go.at].at, mind.at) < LEAP_RING) {
        go.at++;
    }

    /* A point is passed when it is near, or when the next one is nearer than it is. */
    while (go.at < go.length) {
        const float* p = go.way[go.at].at;
        const float left = hypotf(p[0] - mind.at[0], p[1] - mind.at[1]);

        /* This point is not reached yet. */
        if (left > 1.1f || p[2] - mind.at[2] > 1.2f) {
            break;
        }

        go.at++;
    }
}

int mind_walk(const float place[3], float near_enough) {
    const float away = hypotf(place[0] - mind.at[0], place[1] - mind.at[1]);

    /* The bot is there. */
    if (away < near_enough && fabsf(place[2] - mind.at[2]) < 3.0f) {
        go.length = 0;
        go.stuck_since = mind.tick;
        go.circle_since = mind.tick;
        return 1;
    }

    /* It is under or over the bot, and no way led to its floor. */
    if (away < near_enough && go.length == 0) {
        go.lost = 1;
    }

    follow_way(place);

    const float* next = go.at < go.length ? go.way[go.at].at : place;
    const float x = next[0] - mind.at[0], y = next[1] - mind.at[1];
    const float length = fmaxf(0.01f, hypotf(x, y));

    mind.move[0] = x / length;
    mind.move[1] = y / length;

    /* The next step is a pad, which has its own way to be used. */
    if (go.at < go.length && go.way[go.at].step >= MP_NAV_LEAP) {
        mind.move[0] = 0;
        mind.move[1] = 0;
        use_pad(&go.way[go.at]);
        watch_circles();
        return 0;
    }

    /* The foot of a ledge, or the edge of a gap. */
    if (go.at < go.length && go.way[go.at].step == MP_NAV_JUMP && length < JUMP_REACH) {
        mind.jump = 1;
        mind.leap = 1;
    }

    use_boots();
    watch_feet();
    watch_circles();

    return 0;
}

/* Looks along the way, with a glance to the side or back now and then. */
static void look_ahead(void) {
    const int far = go.at + 4 < go.length ? go.at + 4 : go.length - 1;

    /* A foe that is watched has the eyes. */
    if (mind.look_tense) {
        return;
    }

    /* A player looks around now and then. */
    if (mind.tick > go.glance_at) {
        go.glance = (mind_chance() - 0.5f) * 1.4f * (float)M_PI;
        go.glance_until = mind.tick + mind_ticks(0.3f, 0.8f);
        go.glance_at = go.glance_until + mind_ticks(2, 6);
    }

    float angle = atan2f(mind.move[1], mind.move[0]);
    float down = 0;

    /* The view goes along the way, not to its next point. */
    if (far >= 0 && go.at < go.length) {
        const float* p = go.way[far].at;

        angle = atan2f(p[1] - mind.at[1], p[0] - mind.at[0]);
        down = p[2] - mind.at[2];
    }

    /* The glance goes on for a moment. */
    if (mind.tick < go.glance_until) {
        angle += go.glance;
        down = 0;
    }

    mind.look[0] = mind.at[0] + cosf(angle) * 12.0f;
    mind.look[1] = mind.at[1] + sinf(angle) * 12.0f;
    mind.look[2] = mind.at[2] + MIND_EYES + fmaxf(-4.0f, fminf(4.0f, down));
}

/* ---- The task ---- */

/* Sets the task for the next `least` to `most` seconds. */
static void set_task(
    enum mind_task task, gaddr object, const float place[3], float least, float most
) {
    mind.task = task;
    mind.object = object;
    memcpy(mind.goal, place, sizeof mind.goal);
    mind.task_until = mind.tick + mind_ticks(least, most);
}

/* Returns what the friends nearer to `place` than the bot weigh. */
static float friends_there(const float place[3]) {
    const float away = mind_distance(mind.at, place);
    float cost = 0;

    /* Each friend near that place makes it less needed. */
    for (int i = 0; i < MIND_SLOTS; i++) {
        const struct mind_foe* f = &mind.foes[i];

        /* This one is alive and near. */
        if (f->hero != 0 && f->friend_of && f->alive
            && mind_distance(f->trail[mind.tick % MIND_TRAIL], place) < away) {
            cost += FRIEND_COST;
        }
    }

    return cost;
}

/* Returns the owner of node `moby`, or -1 for nobody. */
static int node_owner(gaddr moby) {
    const gaddr teams = GREF(gaddr, rac3_mp_wide_mode() + MATCH_TEAMS);
    const int node = GREF(int32_t, variables(moby) + NODE_INDEX);

    return teams != 0 && node >= 0 && node < NODES
               ? GREF(int32_t, teams + TEAMS_OWNERS + 4u * (unsigned)node)
               : -1;
}

/* Returns the crank of node `moby`, or 0. */
static gaddr node_crank(gaddr moby) {
    const int index = GREF(int32_t, variables(moby) + NODE_CRANK);

    return index >= 0 ? mp_map_moby(openrac_game_loaded_overlay(), (unsigned)index, 0) : 0;
}

/* Returns the core of the other team's base, or 0 for none that stands. */
static gaddr other_core(void) {
    const gaddr teams = GREF(gaddr, rac3_mp_wide_mode() + MATCH_TEAMS);

    /* The base of the other team. */
    for (unsigned i = 0; teams != 0 && i < BASES; i++) {
        const int index = GREF(int32_t, teams + TEAMS_BASE + 4 * i);
        const int team = GREF(int32_t, teams + TEAMS_BASE_TEAM + 4 * i);

        const gaddr moby =
            index >= 0 ? mp_map_moby(openrac_game_loaded_overlay(), (unsigned)index, 0) : 0;

        /* Its core still stands. */
        if (moby != 0 && team != mind.team && variables(moby) != 0
            && GREF(float, variables(moby) + CORE_HEALTH) > 0) {
            return moby;
        }
    }

    return 0;
}

/* Stays at a node of its team for a while, or returns 0. */
static int guard_node(gaddr node) {
    float place[3];

    /* A careful bot does this: a team that leaves all its nodes loses them. */
    if (node == 0 || mind.daring >= 0.3f || mind.tick <= go.guard_again) {
        return 0;
    }

    mind_read_place(node + MOBY_POSITION, place);

    /* One guard at a node is enough. */
    if (friends_there(place) >= FRIEND_COST) {
        return 0;
    }

    set_task(TASK_GUARD, node, place, 10, 20);
    go.guard_again = mind.task_until + mind_ticks(30, 60);

    return 1;
}

/* Returns the wheel of node `i` when the bot can take that node now, or 0. */
static gaddr free_crank(int i) {
    const gaddr crank = node_crank(go.nodes[i]);

    return node_owner(go.nodes[i]) != mind.team && mind.tick >= go.closed_until[i] ? crank : 0;
}

/* Siege: the nearest node that is not the team's and has no friend nearer; then the base. */
static int think_siege(void) {
    float least = INFINITY, place[3];
    gaddr best = 0, own = 0;
    int ours = 0;

    /* Each node is a goal or a thing to guard. */
    for (int i = 0; i < go.node_count; i++) {
        const gaddr crank = free_crank(i);

        /* The bot's team has this one. */
        if (node_owner(go.nodes[i]) == mind.team) {
            ours++;
            own = go.nodes[i];
            continue;
        }

        /* One without a wheel now, or that no way led to. */
        if (crank == 0) {
            continue;
        }

        mind_read_place(crank + MOBY_POSITION, place);

        const float cost = mind_distance(mind.at, place) * mind_whim(crank) + friends_there(place)
                           + (crank == mind.object ? -20.0f : 0.0f);

        /* The cheapest one so far. */
        if (cost < least) {
            least = cost;
            best = crank;
        }
    }

    /* The node has its guard for now, and it is this bot. */
    if (guard_node(own)) {
        return 1;
    }

    const gaddr core = other_core();

    /* With half of the nodes the bold ones go for the base; with all of them everybody. */
    if (core != 0 && ours > 0 && (best == 0 || (2 * ours >= go.node_count && mind.daring > 0.6f))) {
        mind_read_place(core + MOBY_POSITION, place);
        set_task(TASK_CORE, core, place, 8, 16);
        return 1;
    }

    /* Every node is held, or none can be reached. */
    if (best == 0) {
        return 0;
    }

    mind_read_place(best + MOBY_POSITION, place);
    set_task(TASK_CRANK, best, place, 6, 12);

    return 1;
}

/* Capture the Flag: takes a node on the way to the flag at `flag`, so the team comes back to life
 * there. */
static int think_node(const float flag[3]) {
    const float straight = mind_distance(mind.at, flag);
    float least = NODE_DETOUR, goal[3];
    gaddr best = 0;

    /* The one that costs the shortest detour. */
    for (int i = 0; i < go.node_count; i++) {
        const gaddr crank = free_crank(i);
        float place[3];

        /* It is the team's, or has no wheel now. */
        if (crank == 0) {
            continue;
        }

        mind_read_place(crank + MOBY_POSITION, place);

        const float detour = mind_distance(mind.at, place) + mind_distance(place, flag) - straight;
        const float cost = detour * mind_whim(crank) + friends_there(place)
                           + (crank == mind.object ? -20.0f : 0.0f);

        /* The best so far. */
        if (cost < least) {
            least = cost;
            best = crank;
            memcpy(goal, place, sizeof goal);
        }
    }

    /* None is worth it. */
    if (best == 0) {
        return 0;
    }

    set_task(TASK_CRANK, best, goal, 6, 12);

    return 1;
}

int mind_spawn_node(void) {
    float least = INFINITY, aim[3];
    int best = -1;

    find_objects();

    const gaddr target = mind.mode == MODE_CTF     ? go.flags[mind.team != 1]
                         : mind.mode == MODE_SIEGE ? other_core()
                                                   : 0;

    /* The careful ones start at home. */
    if (target == 0 || mind.daring <= MIND_RAID) {
        return -1;
    }

    mind_read_place(target + MOBY_POSITION, aim);

    /* The team's node nearest to the target. */
    for (int i = 0; i < go.node_count; i++) {
        float place[3];

        mind_read_place(go.nodes[i] + MOBY_POSITION, place);

        /* The nearest so far. */
        if (node_owner(go.nodes[i]) == mind.team && mind_distance(place, aim) < least) {
            least = mind_distance(place, aim);
            best = GREF(int32_t, variables(go.nodes[i]) + NODE_INDEX);
        }
    }

    return best;
}

/* Capture the flag: carry, bring back, steal, or stay with the own flag. */
static int think_flags(void) {
    const gaddr own = go.flags[mind.team == 1], other = go.flags[mind.team != 1];
    float place[3];

    /* The mode has no flags yet. */
    if (own == 0 || other == 0) {
        return 0;
    }

    const int thief = GREF(int32_t, variables(own) + FLAG_CARRIER);

    float home[3], lies[3];

    mind_read_place(variables(own) + FLAG_HOME, home);
    mind_read_place(own + MOBY_POSITION, lies);

    /* A bot with the flag goes home. */
    if (GREF(gaddr, mind.hero + HERO_FLAG) != 0) {
        set_task(TASK_CARRY, other, home, 2, 3);
        return 1;
    }

    /* The own flag lies on the way: whoever is near brings it back; one in a hand is chased. The
     * map screen shows both. */
    if (mind_distance(home, lies) > 2.0f && (mind.daring < 0.7f || thief < 0)
        && friends_there(lies) < 2 * FRIEND_COST) {
        mind_read_place(variables(other) + FLAG_HOME, place);

        /* A thief has to come home: whoever is nearer to that place waits for them there. */
        if (thief >= 0 && mind_distance(mind.at, place) < mind_distance(lies, place)) {
            set_task(TASK_GUARD, own, place, 1, 2);
            return 1;
        }

        set_task(TASK_FETCH, own, lies, 1, 2);
        return 1;
    }

    mind_read_place(other + MOBY_POSITION, place);

    /* The careful ones stay at home for a while, but nobody turns back halfway for it. */
    if (mind.daring < 0.35f && mind.tick > go.guard_again && friends_there(home) < FRIEND_COST
        && mind_distance(mind.at, home) < 0.5f * mind_distance(mind.at, place)) {
        set_task(TASK_GUARD, own, home, 10, 25);
        go.guard_again = mind.task_until + mind_ticks(30, 60);
        return 1;
    }

    /* A node on the way is worth a stop. */
    if (!mind_commits() && think_node(place)) {
        return 1;
    }

    set_task(TASK_FETCH, other, place, 1, 3);

    return 1;
}

/* Returns how many of its weapons have ammunition. */
static int weapons_loaded(void) {
    return __builtin_popcount(mind.ammo & WEAPON_BITS);
}

/* Returns how far the bot would walk for `thing`, 0 for one it does not want. */
static float thing_worth(gaddr thing) {
    const int kind = GREF(uint16_t, thing + MOBY_CLASS);
    const int state = GREF(uint8_t, thing + MOBY_STATE);
    const float hurt = 1.0f - mind.health / FULL_HEALTH;
    const int armed = weapons_loaded();
    const float poor = armed < 3 ? 1.0f : 0.3f;

    /* A pack gives health and ammo. */
    if (kind == PACK_CLASS) {
        return state < PACK_TAKEN ? 30.0f : 0;
    }

    /* Ammo is worth more when there is little of it. */
    if (is_ammo(kind)) {
        return state != AMMO_TAKEN ? 40.0f * poor : 0;
    }

    /* A box is there while it is closed or open. */
    if (state != BOX_CLOSED && state != BOX_OPEN) {
        return 0;
    }

    /* Good players heal before the next fight, not after it. */
    if (kind == HEALTH_CLASS) {
        return hurt > 1 - RAID_HEALTH ? HEALTH_WORTH * fminf(1.0f, HEALTH_HASTE * hurt) : 0;
    }

    /* One pair of boots is enough. */
    if (kind == BOOTS_CLASS) {
        return has_boots() ? 0 : 60.0f;
    }

    const int item = GREF(int32_t, variables(thing) + BOX_ITEM);

    /* A weapon it has not. */
    return item > 0 && item < WEAPONS && !(mind.ammo & (1u << item))
               ? (armed < 2 ? FIRST_WEAPON_WORTH : 80.0f * poor)
               : 0;
}

/* Returns 1 for one of the last things it went for. */
static int given_up(gaddr thing) {
    /* A thing no way leads to is left alone for a while. */
    for (int i = 0; i < GIVEN_UP; i++) {
        /* It is on the list. */
        if (go.given_up[i] == thing) {
            return 1;
        }
    }

    return 0;
}

/* Returns how much the turrets of others around `place` make it worse. */
static float guards_there(const float place[3]) {
    float cost = 0;

    /* A Ranger walks away, so only what stands there counts. */
    for (int i = 0; i < mind.turret_count; i++) {
        float turret[3];

        mind_turret_place(mind.turrets[i], turret);

        /* It would shoot at whoever comes for the thing. */
        if (mind_distance(turret, place) < GUARD_LENGTH && !mind_turret_walks(mind.turrets[i])
            && mind_turret_hostile(mind.turrets[i])) {
            cost += GUARD_COST;
        }
    }

    return cost;
}

/* Returns what the way to a thing at `place` costs. In Capture the Flag a thing on the way to the
 * flag is nearly free, and one behind the bot costs its way back too. */
static float way_cost(const float place[3]) {
    const float away = mind_distance(mind.at, place);
    const gaddr flag = go.flags[mind.team != 1];
    float aim[3];

    /* Without a flag to fetch only the thing itself counts. */
    if (mind.mode != MODE_CTF || flag == 0) {
        return away;
    }

    mind_read_place(flag + MOBY_POSITION, aim);

    return ON_THE_WAY * away
           + (1 - ON_THE_WAY) * (away + mind_distance(place, aim) - mind_distance(mind.at, aim));
}

int mind_commits(void) {
    const gaddr flag = go.flags[mind.team != 1];
    float place[3];

    /* Only a bold one, and only where there is a flag to take. */
    if (mind.mode != MODE_CTF || flag == 0 || mind.daring <= MIND_RAID) {
        return 0;
    }

    mind_read_place(flag + MOBY_POSITION, place);

    return mind_distance(mind.at, place) < COMMIT_LENGTH;
}

/* Goes for a weapon, ammunition or health that is worth the way. */
static int think_things(void) {
    float most = 0, best[3];
    gaddr found = 0;

    const int commits = mind_commits();

    /* The other team's base is no place to shop. */
    if (commits && mind.health >= RAID_HEALTH * FULL_HEALTH) {
        return 0;
    }

    /* The best thing is worth much and lies near. */
    for (int i = 0; i < go.thing_count; i++) {
        float place[3];

        /* One that could not be reached is left for a while. */
        if (given_up(go.things[i])) {
            continue;
        }

        /* A hurt raider only looks for health: the guns of the base need a whole life. */
        if (commits && GREF(uint16_t, go.things[i] + MOBY_CLASS) != HEALTH_CLASS) {
            continue;
        }

        mind_read_place(go.things[i] + MOBY_POSITION, place);

        /* A way up or down is longer than it looks. */
        const float worth = thing_worth(go.things[i]);

        /* Whoever has the first gun only takes what is near, whatever it likes. */
        const float whim = mind_whim(go.things[i]);
        const float left = worth * (worth == FIRST_WEAPON_WORTH ? 0.75f + 0.25f * whim : whim)
                           - way_cost(place) - 2.0f * fabsf(place[2] - mind.at[2])
                           - 0.3f * friends_there(place) - guards_there(place);

        /* The best so far. */
        if (left > most) {
            most = left;
            found = go.things[i];
            memcpy(best, place, sizeof best);
        }
    }

    /* Nothing is worth the way. */
    if (found == 0) {
        return 0;
    }

    /* Time enough to get there, by a way that is longer than the straight line. */
    const float walk = mind_distance(mind.at, best) / WALK_SPEED;

    set_task(TASK_FETCH, found, best, 6 + 1.5f * walk, 8 + 2.0f * walk);
    go.given_up[go.given_next++ % GIVEN_UP] = found;

    return 1;
}

void mind_flee(const float from[3]) {
    const float x = mind.at[0] - from[0], y = mind.at[1] - from[1];
    const float length = fmaxf(0.1f, hypotf(x, y));
    const float turn = (mind_chance() - 0.5f) * 1.6f;
    const float ahead = cosf(turn) * FLEE_FAR / length, side = sinf(turn) * FLEE_FAR / length;

    const float to[3] =
        {mind.at[0] + x * ahead - y * side, mind.at[1] + y * ahead + x * side, mind.at[2]};

    /* Health on the way is the better place. */
    if (think_things()) {
        return;
    }

    set_task(TASK_ROAM, 0, to, 3, 5);
}

/* Reads the radar and the map as a player does: about where the nearest foe is. Returns 0 when no
 * foe lives. */
static int radar(float out[3]) {
    float least = INFINITY;

    /* The nearest foe. */
    for (int i = 0; i < MIND_SLOTS; i++) {
        const struct mind_foe* f = &mind.foes[i];

        /* Friends and dead foes do not count. */
        if (f->hero == 0 || f->friend_of || !f->alive) {
            continue;
        }

        const float* now = f->trail[mind.tick % MIND_TRAIL];
        const float away = mind_distance(mind.at, now);

        /* The nearest so far. */
        if (away < least) {
            least = away;
            memcpy(out, now, 3 * sizeof *out);
        }
    }

    /* A blip is a side to go to, not a place to aim at. */
    out[0] += (mind_chance() - 0.5f) * 2.0f * RADAR_ERROR;
    out[1] += (mind_chance() - 0.5f) * 2.0f * RADAR_ERROR;

    return least < INFINITY;
}

/* Chooses what to do next. */
static void think(void) {
    /* Objects do not move, so they are looked up rarely. */
    if (mind.tick - go.looked > OBJECTS_EVERY || go.looked == 0) {
        find_objects();
        watch_ground();
    }

    const int carries = GREF(gaddr, mind.hero + HERO_FLAG) != 0;

    /* A flag in the hand comes first, then things to pick up, then the goal of the mode. */
    if ((carries && think_flags()) || think_things() || (mind.mode == MODE_CTF && think_flags())
        || (mind.mode == MODE_SIEGE && think_siege())) {
        return;
    }

    float place[3];

    /* A player looks at the radar and goes where the foes are. */
    if (mind_chance() < RADAR_CHANCE && radar(place)) {
        set_task(TASK_ROAM, 0, place, 5, 10);
        return;
    }

    /* Deathmatch, or nothing else to do: any place of the map, the nearest foe's side of it when
     * one is remembered. */
    if (mp_nav_random((unsigned)(mind_chance() * 1e6f), place)) {
        set_task(TASK_ROAM, 0, place, 8, 20);
    }
}

/* ---- What a task does ---- */

/* Takes a node: to the crank, the wrench out, a press, and the stick held while it turns. */
static void turn_crank(void) {
    const gaddr vars = variables(mind.object);
    const int holder = vars != 0 ? GREF(int32_t, vars + CRANK_HOLDER) : -1;

    /* The bot has it: any steady stick turns the wheel. */
    if (holder == mind.slot) {
        mind.move[0] = cosf(mind.yaw);
        mind.move[1] = sinf(mind.yaw);
        mind.fire = 0;
        go.stuck_since = mind.tick;
        mind.task_until = mind.tick + MIND_SECOND;
        return;
    }

    /* The bot is still on its way to the wheel. */
    if (!mind_walk(mind.goal, CRANK_NEAR)) {
        return;
    }

    /* It has to face the wheel with the wrench in its hand, and no foe near. The first press takes
     * the wrench out, the next one takes the wheel. */
    memcpy(mind.look, mind.goal, sizeof mind.look);
    mind.look_tense = 1;
    mind.fire = 0;

    mind.wrench = mind.tick % CRANK_EVERY < CRANK_PRESS;

    /* A small push turns the body to the wheel. */
    const float x = mind.goal[0] - mind.at[0], y = mind.goal[1] - mind.at[1];
    const float length = fmaxf(0.01f, hypotf(x, y));

    /* The wheel turns while the hero stands at it, so a small step keeps the hero there. */
    if (mind.tick % CRANK_EVERY > CRANK_EVERY - 8) {
        mind.move[0] = 0.5f * x / length;
        mind.move[1] = 0.5f * y / length;
    }
}

/* Shoots the other base from where it can be seen. */
static void shoot_core(void) {
    const float eyes[3] = {mind.at[0], mind.at[1], mind.at[2] + MIND_EYES};
    const float core[3] = {mind.goal[0], mind.goal[1], mind.goal[2] + 1.5f};

    /* The core is still too far to be hit. */
    if (mind_distance(mind.at, core) > CORE_NEAR && !mind_walk(mind.goal, CORE_NEAR)) {
        return;
    }

    mind_shoot_at(core);

    /* Something of the base is before the core: walk on. */
    if (mind.tick % 8 == 0 && !mp_nav_clear(eyes, core)) {
        mind_walk(mind.goal, 3.0f);
    }
}

/* Walks to a thing; a closed box is shot open on the way. */
static void fetch(void) {
    const int box = mind.object != 0 && is_box(GREF(uint16_t, mind.object + MOBY_CLASS));
    const int state = mind.object != 0 ? GREF(uint8_t, mind.object + MOBY_STATE) : 0;
    const float there[3] = {mind.goal[0], mind.goal[1], mind.goal[2] + 0.5f};
    const int closed = box && state == BOX_CLOSED;

    /* Somebody else was faster. */
    if (box && state != BOX_CLOSED && state != BOX_OPEN && state != BOX_OPENS
        && state != BOX_GIVES) {
        mind.task_until = 0;
        return;
    }

    /* The place is reached, and there is no box to break. */
    if (mind_walk(mind.goal, closed ? 3.0f : 0.4f) && !box) {
        mind.task_until = 0;
    }

    /* A closed box opens with a shot. */
    if (closed && mind_distance(mind.at, there) < BOX_SHOT) {
        mind_shoot_at(there);
    }
}

/* Stays around a place and looks where foes come from. */
static void guard(void) {
    /* A post is a few steps from the flag, another one every few seconds. */
    if (mind.tick > go.post_until) {
        const float angle = mind_chance() * 2.0f * (float)M_PI, far = 3.0f + 7.0f * mind_chance();

        go.post[0] = mind.goal[0] + cosf(angle) * far;
        go.post[1] = mind.goal[1] + sinf(angle) * far;
        go.post[2] = mind.goal[2];
        go.post_until = mind.tick + mind_ticks(3, 8);
    }

    /* A guard looks around. */
    if (mind_walk(go.post, 1.5f) && mind.tick > go.glance_at) {
        go.glance = mind_chance() * 2.0f * (float)M_PI;
        go.glance_at = mind.tick + mind_ticks(1, 3);
        mind.look[0] = mind.at[0] + cosf(go.glance) * 12.0f;
        mind.look[1] = mind.at[1] + sinf(go.glance) * 12.0f;
        mind.look[2] = mind.at[2] + MIND_EYES;
    }

    /* The flag's ways are mined, which only the better players think of. */
    if (mind.traits->cycle > 0) {
        mind_lay_mine();
    }
}

/* Returns 1 when the thing the bot walks to is so near that it gets more time, once. */
static int nearly_there(void) {
    /* Only for a thing, and only when a way leads there. */
    if (mind.task != TASK_FETCH || !given_up(mind.object) || mind.object == go.extended
        || mind_distance(mind.at, mind.goal) > NEARLY_THERE) {
        return 0;
    }

    go.extended = mind.object;
    mind.task_until = mind.tick + mind_ticks(4, 7);

    return 1;
}

/* Ends the walk to a thing when the flag is near. */
static void drop_errand(void) {
    /* Next to the flag a healthy raider forgets what else it came for. */
    if (mind.task == TASK_FETCH && mind.object != go.flags[0] && mind.object != go.flags[1]
        && mind.health >= RAID_HEALTH * FULL_HEALTH && mind_commits()) {
        mind.task_until = 0;
    }
}

void mind_goal(void) {
    const int due = (mind.tick + 7u * (unsigned)mp_bot_number()) % THINK_EVERY == 0;

    /* A thing or a random place out of reach is not worth a second try. */
    if (go.lost && (mind.task == TASK_FETCH || mind.task == TASK_ROAM)) {
        go.lost = 0;
        mind.task_until = 0;
    }

    /* A node out of reach is tried again later: the graph may know more by then. */
    if (go.lost && mind.task == TASK_CRANK) {
        /* The node this wheel belongs to. */
        for (int i = 0; i < go.node_count; i++) {
            /* The node the wheel belongs to. */
            if (node_crank(go.nodes[i]) == mind.object) {
                go.closed_until[i] = mind.tick + mind_ticks(40, 80);
            }
        }

        go.lost = 0;
        mind.task_until = 0;
    }

    drop_errand();

    /* The task is over, so a new one is chosen. */
    if (due && mind.tick >= mind.task_until && !nearly_there()) {
        think();
    }

    /* Each task has its own work. */
    switch (mind.task) {
        case TASK_CRANK:
            turn_crank();
            break;
        case TASK_CORE:
            shoot_core();
            break;
        case TASK_GUARD:
            guard();
            break;
        case TASK_FETCH:
            fetch();
            break;
        case TASK_ROAM:
        case TASK_CARRY:
            /* The place is reached, so the task is over. */
            if (mind_walk(mind.goal, mind.task == TASK_ROAM ? 3.0f : 0.4f)) {
                mind.task_until = 0;
            }

            break;
    }

    /* A bot that walks looks where it goes. */
    if (hypotf(mind.move[0], mind.move[1]) > 0.1f) {
        look_ahead();
    }
}
