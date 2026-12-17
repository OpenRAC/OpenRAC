/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's multiplayer maps: stock bugs of the game's own code, fixed in C around it.
 * Each is a stock bug, also worked around by the Horizon Private Server project (its UYA patch,
 * read for reference only, CREDITS.md); the fixes here are the port's own. Each map carries its
 * own copy of the engine (mp/maps.py), so each map's copy of each function is wrapped: mp/fixes.py
 * writes the rows (mp/libraries.tsv) and host/mp_fixes.h, one MP_FIX line a map with each
 * function's place in it, which the end of this file expands.
 *
 * - A gadget moby whose class the map never loaded: the hero's gadget equip creates the gadget's
 *   mobys, and CreateMoby gives one with no class (+0x24 zero) when the map's class table lacks
 *   it; the moby's update then reads through that class and the game crashes (Marcadia Palace,
 *   equipping weapons). Inside the equip, such a moby is deleted and none returned, which the
 *   equip already takes as "not yet"; the class is not tried again on this map.
 * - Kill stealing: a hit on a player already dead (no hit points left) still credited the player
 *   who hit; inside the hit, the credit is skipped for a dead target.
 * - Dead shooting: a dead player's weapon update still read its pad and fired; it reads nothing.
 * - Dead jumping: a dead local player could still jump and crouch; its no-input timer is held.
 * - The flux rifle's muzzle light: each shot creates a red point light and keeps its id for the
 *   light's life, over the id of a light still lit, which nothing then deletes: two shots within a
 *   light's life left one on the ground for good. The light still lit is deleted first.
 * - Wall sniping: a remote player's sniper shot with a declared target ran its collision line
 *   without the flag that lets it through the thin walls the shooter's own client let it through,
 *   so the victim's client stopped the shot at a wall the shooter shot through.
 * - Metropolis's base: the flag that keeps a player in the base below the death height from
 *   dying followed the base's triggers only, so a player falling off the map could keep it and
 *   be teleported into a base; it follows the player's height against the death height.
 * - Turrets waited for a remote player's state to be younger than 126 ms of net time, which a
 *   relayed peer's net time is not: the state is taken as recent.
 * - A remote player whose last state is older than 7.2 s of net time was dropped as lagging; on
 *   a relay a late packet is a slow one, not a lost player: it is kept.
 * - The local player stalled ("waiting for response", no input) when the host had been silent
 *   for 3 s of net time: the stall is left out, the room's own drop handles a host that left.
 * - Game time: in some states of the map's main loop (a jump table on the game state word, its
 *   values 3, 5, 6 and 16) the loop updates the pads but never the net (NWUpdate), so the net time
 *   and the room's messages stand still while the others' run on; when the net time has not moved
 *   since the last frame in such a state, the net is updated before the pads.
 * - A remote gadget event (a shot; the local ones come with no message) arrives with the net time
 *   it should run at, which on a relay is in the future or the past of this client's clock: it
 *   runs now.
 * - Input lag: the console's own players' pads reach the game 5 ticks late (2 with three or four
 *   players on the console); they reach it at once (game fix fix_mp_input_delay).
 * - The camera's slow ease-in: a right-stick turn takes 15 ticks to reach full tilt's speed; its
 *   steps are three times as large (game fix fix_mp_camera_ease).
 * - The camera's settings: a new profile starts in third person with its up/down and left/right
 *   movement inverted, and a change made in a match's pause menu lasted that match only. A new
 *   profile starts in lock-strafe with both normal, and a change made in a match is kept in the
 *   player's profile (game fix fix_mp_camera_profile).
 *
 * OPENRAC_RAC3_MP_STOCK=1 runs the game's own code with none of these; OPENRAC_RAC3_MP_FIXES_LOG=1
 * logs each fix the first times it acts. The last three are also the player's game fixes
 * (port/game/rac3/differences.json): on by default, and the launcher can turn each off. */
#include <stdint.h>
#include <stdio.h>

#include "mouse_cameras.h"
#include "mp/game_protos.h"
#include "mp_log.h"
#include "mp_wide.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/host_env.h"
#include "rac3_version.h"

/* The game's net state block (mp_net.c's NET_BLOCK): its net time, in milliseconds, and the
 * time the host was last heard from; the players in the game, and the word that has the game never
 * wait on the host (the stall below needs it zero and two players or more). */
#ifdef RAC3_PAL
#define NET_BLOCK 0x001A5CD0u
#else
#define NET_BLOCK 0x001A5E50u
#endif
#define METROPOLIS_DEATH_HEIGHT RAC3_MADDR(0x00248130u) /* map 44's death height (a float) */
#define NET_TIME (NET_BLOCK + 0x128u)
#define NET_PLAYERS (NET_BLOCK + 0x12Cu)
#define NET_NO_WAIT (NET_BLOCK + 0x170u) /* nonzero: the game never waits on the host */
#define NET_HOST_HEARD (NET_BLOCK + 0x7D0u)

/* The executable's net update (NWUpdate) and the game state word the maps' main loop switches on. */
#define NET_UPDATE RAC3_MADDR(0x001959F8u)
#define GAME_STATE RAC3_MADDR(0x00241128u)

/* The game's times, in milliseconds of net time (the stock code's own constants). */
#define LAG_OUT_TIME 7200
#define HOST_SILENT_TIME 3000

/* A player (the hero's struct, one per player). */
#define PLAYER_Z 0xA8u            /* its position's height (a float) */
#define PLAYER_NO_INPUT 0x320u    /* frames left with no input (a short) */
#define PLAYER_IS_LOCAL 0x1A14u   /* a byte: this console's player */
#define PLAYER_IN_BASE 0x1A15u    /* a byte: below the death height but in a base, not dying */
#define PLAYER_MOBY 0x2524u       /* its moby */
#define PLAYER_PAD 0x2534u        /* its pad */
#define PLAYER_NET 0x2558u        /* its net player (tNW_Player) */
#define NET_PLAYER_DATA 0x4u      /* the net player's replicated data (tNW_PlayerData) */
#define NET_DATA_HIT_POINTS 0x44u /* a float */
#define NET_DATA_RECEIVED 0x4Cu   /* the net time its last state was stamped with */
#define DEAD_NO_INPUT 10          /* the no-input frames a dead local player is held at */

/* A moby. */
#define MOBY_CLASS 0x24u /* its class, 0 when the map has none of its kind */
#define MOBY_VARS 0x68u  /* its variables */

/* A sniper shot's moby variables and the flux rifle's. */
#define SHOT_SHOOTER 0x3Cu     /* the player who fired */
#define SHOT_TARGET 0x4Cu      /* the moby the shooter's client said it hit, or 0 */
#define FLUX_LIGHT 0x10u       /* the muzzle light's id, -1 when none */
#define FLUX_LIGHT_TIMER 0x14u /* the muzzle light's frames left, 0 when out */
#define POINT_LIGHTS 8         /* the point light slots */
#define COLL_THROUGH_WALLS 1   /* the collision line's flag that lets a shot past thin walls */

/* A gadget event message (tNW_GadgetEventMessage): the net time it runs at. */
#define GADGET_EVENT_TIME 0x4u

/* The classes a gadget equip found missing on the map loaded now. */
#define MISSING_CLASSES_MAX 16

/* Metropolis's map: on PAL 44 (NTSC-U's 54 is a build of it). */
#define MAP_IS_METROPOLIS(m) ((m) == 44 || (m) == 54)

/* The fixes, one a stock bug, by which the log names each. */
enum fix_kind {
    FIX_GADGET_CLASS,
    FIX_KILL_STEALING,
    FIX_DEAD_SHOOTING,
    FIX_DEAD_JUMPING,
    FIX_FLUX_LIGHT,
    FIX_WALL_SNIPING,
    FIX_METROPOLIS_BASE,
    FIX_TURRET_DELAY,
    FIX_LAG_OUT,
    FIX_HOST_STALL,
    FIX_GADGET_EVENT_TIME,
    FIX_GAME_TIME,
    FIX_HEAD_POINT,
    FIX_INPUT_DELAY,
    FIX_CAMERA_EASE,
    FIX_CAMERA_PROFILE,
    FIX_KINDS
};

/* Each fix's name in the log. */
static const char* const FIX_NAMES[FIX_KINDS] = {
    "gadget moby with no class",
    "credit for hitting a dead player",
    "dead player firing",
    "dead player moving",
    "flux muzzle light still lit",
    "remote sniper shot through a thin wall",
    "Metropolis base flag",
    "turret waiting on a remote state",
    "remote player lagged out",
    "stall on a silent host",
    "remote gadget event time",
    "net updated in a state that skips it",
    "camera head point from an empty camera matrix",
    "a local player's input delay",
    "the camera's slow ease-in",
    "a camera setting kept in the player's profile",
};

/* Returns 0 when OPENRAC_RAC3_MP_STOCK asks for the game's own code, 1 otherwise. */
static int fixes_on(void) {
    static int on = -1;

    /* The setting is read once, on the first call. */
    if (on < 0) {
        const char* v = openrac_env_string("OPENRAC_RAC3_MP_STOCK");

        on = !(v != NULL && *v != 0 && *v != '0');
    }

    return on;
}

/* Logs a fix's first few acts. */
static void fixed(enum fix_kind kind, int map) {
    static int log = -1;
    static int count[FIX_KINDS];

    /* The setting is read once, on the first fix. */
    if (log < 0) {
        const char* v = openrac_env_string("OPENRAC_RAC3_MP_FIXES_LOG");

        log = v != NULL && *v != 0 && *v != '0';
    }

    /* Each kind is logged 8 times at most, so a fix that acts every frame does not flood the log.
     */
    if (log && count[kind] < 8) {
        count[kind]++;
        rac3_mp_log("[info] rac3: map %d: stock bug fixed: %s\n", map, FIX_NAMES[kind]);
    }
}

/* A player's hit points as the net data has them, or 1 when it has none (alive). */
static float hit_points(gaddr player) {
    /* No player has no net data, so it counts as alive. */
    if (player == 0) {
        return 1.0f;
    }

    const gaddr net = GREF(gaddr, player + PLAYER_NET);
    const gaddr data = net != 0 ? GREF(gaddr, net + NET_PLAYER_DATA) : 0;

    return data != 0 ? GREF(float, data + NET_DATA_HIT_POINTS) : 1.0f;
}

/* Returns nonzero when the player's net data has no hit points left. */
static int is_dead(gaddr player) {
    return hit_points(player) <= 0.0f;
}

/* ---- The gadget moby with no class ----
 * Stock bug, also worked around by the Horizon Private Server project; the port's own fix. */

/* How deep the hero's gadget equip runs; nonzero while CreateMoby runs inside it. */
static int g_equip_depth;
/* The map the missing classes were found on, -1 for none yet. */
static int g_missing_map = -1;
/* How many classes g_missing holds. */
static int g_missing_count;
/* The classes the map's class table lacks, which are not tried again. */
static int16_t g_missing[MISSING_CLASSES_MAX];

/* Runs the hero's gadget equip with CreateMoby's check on, the missing classes forgotten when the
 * map changes. */
static int fix_equip(int map, int hero, int (*game)(int)) {
    /* Another map has another class table, so its missing classes are found afresh. */
    if (map != g_missing_map) {
        g_missing_map = map;
        g_missing_count = 0;
    }

    g_equip_depth++;
    const int result = game(hero);

    g_equip_depth--;

    return result;
}

/* Runs CreateMoby; inside the gadget equip, a moby with no class is deleted and 0 returned, which
 * the equip takes as not yet. */
static int fix_create_moby(
    int map, int oclass, int vars_size, int (*game)(int, int), int (*delete_moby)(int)
) {
    /* Outside the gadget equip, or with the fixes off, CreateMoby runs as it is. */
    if (g_equip_depth == 0 || !fixes_on()) {
        return game(oclass, vars_size);
    }

    /* A class found missing before is not tried again on this map. */
    for (int i = 0; i < g_missing_count; i++) {
        /* A class already known to be missing. */
        if (g_missing[i] == (int16_t)oclass) {
            return 0;
        }
    }

    const int moby = game(oclass, vars_size);

    /* A moby with a class, or no moby at all, is the game's to handle. */
    if (moby == 0 || GREF(gaddr, (gaddr)moby + MOBY_CLASS) != 0) {
        return moby;
    }

    delete_moby(moby);

    /* The class is remembered while there is room; past that it is tried again each time. */
    if (g_missing_count < MISSING_CLASSES_MAX) {
        g_missing[g_missing_count++] = (int16_t)oclass;
    }

    fixed(FIX_GADGET_CLASS, map);

    return 0;
}

/* ---- Kill stealing ----
 * Stock bug, also worked around by the Horizon Private Server project; the port's own fix. */

/* How deep the player hit routine runs; the credit is skipped only inside it. */
static int g_hit_depth;

/* Runs the player hit routine, marking that a hit is being handled. */
static int fix_player_hit(int player, int source, int (*game)(int, int)) {
    g_hit_depth++;
    const int result = game(player, source);

    g_hit_depth--;
    return result;
}

/* Credits `source` with the hit on `target`, unless inside a hit the target is already dead. */
static int fix_who_hit_me(int map, int target, int source, int a2, int (*game)(int, int, int)) {
    /* Inside a hit, a dead target credits no one. */
    if (g_hit_depth > 0 && fixes_on() && is_dead((gaddr)target)) {
        fixed(FIX_KILL_STEALING, map);
        return 0;
    }

    return game(target, source, a2);
}

/* ---- Dead shooting and dead jumping ----
 * Stock bug, also worked around by the Horizon Private Server project; the port's own fix. */

/* The pad of the dead player whose weapon update runs now, 0 for none; it reads as nothing pressed.
 */
static gaddr g_dead_pad;

/* Runs a player's weapon update; a dead player's pad reads as nothing pressed meanwhile. */
static int fix_weapon_update(int player, int slot, int (*game)(int, int)) {
    const gaddr outer = g_dead_pad;

    /* A dead player's pad is marked for the length of its weapon update. */
    if (fixes_on() && player != 0 && is_dead((gaddr)player)) {
        g_dead_pad = GREF(gaddr, (gaddr)player + PLAYER_PAD);
    }

    const int result = game(player, slot);

    g_dead_pad = outer;

    return result;
}

/* Returns the presses on `pad`, none for the pad a dead player's weapon update reads. */
static int fix_pad_pressed(int map, int pad, int (*game)(int)) {
    /* The dead player's pad reads as nothing pressed. */
    if (pad != 0 && (gaddr)pad == g_dead_pad) {
        fixed(FIX_DEAD_SHOOTING, map);
        return 0;
    }

    return game(pad);
}

/* The on-screen pad's player (touch.c): the first local player whose update ran, and how many
 * times its update ran; the pad lets go of it when the count stops (the match ended). */
static gaddr g_touch_player;
static uint32_t g_touch_updates;
#define TOUCH_IDLE_FRAMES 30 /* frames with no update before the pad lets go of the player */

/* Returns the local player the on-screen pad follows, or 0 when none has updated for a while.
 * Asked once a frame (touch.c). */
gaddr rac3_mp_touch_player(void);

gaddr rac3_mp_touch_player(void) {
    static uint32_t s_last_updates;
    static int s_idle;

    /* A player whose update stopped running is gone: the next local one is taken. */
    if (g_touch_updates != s_last_updates) {
        s_last_updates = g_touch_updates;
        s_idle = 0;
    } else if (++s_idle > TOUCH_IDLE_FRAMES) {
        g_touch_player = 0;
    }

    return g_touch_player;
}

/* Returns nonzero when multiplayer player `player` has no hit points left (touch.c). */
int rac3_mp_player_dead(gaddr player);

int rac3_mp_player_dead(gaddr player) {
    return is_dead(player);
}

/* Notes local player `p`'s update for the on-screen pad. */
static void touch_player_update(gaddr p) {
    /* The first local player is kept until its updates stop. */
    if (g_touch_player == 0) {
        g_touch_player = p;
    }

    /* Only the kept player's updates count. */
    if (g_touch_player == p) {
        ++g_touch_updates;
    }
}

/* Each player's update: the dead local player's input held, Metropolis's base flag.
 * Stock bugs, also worked around by the Horizon Private Server project; the port's own fixes. */
static int fix_player_update(int map, int player, int (*game)(int)) {
    const gaddr p = (gaddr)player;

    /* The on-screen pad follows a local player, with or without the fixes. */
    if (p != 0 && GREF(uint8_t, p + PLAYER_IS_LOCAL) != 0) {
        touch_player_update(p);
    }

    /* Both fixes act on this console's own player only. */
    if (fixes_on() && p != 0 && GREF(uint8_t, p + PLAYER_IS_LOCAL) != 0) {
        /* A dead player's no-input timer is held, so it cannot jump or crouch. */
        if (is_dead(p)) {
            /* Logged only when the timer was not held already. */
            if (GREF(int16_t, p + PLAYER_NO_INPUT) < DEAD_NO_INPUT) {
                fixed(FIX_DEAD_JUMPING, map);
            }

            GREF(int16_t, p + PLAYER_NO_INPUT) = DEAD_NO_INPUT;
        }

        /* Only on Metropolis. */
        if (MAP_IS_METROPOLIS(map)) {
            const float death = GREF(float, METROPOLIS_DEATH_HEIGHT);
            const float z = GREF(float, p + PLAYER_Z);
            const uint8_t in_base = GREF(uint8_t, p + PLAYER_IN_BASE);

            /* The flag follows the height: cleared above the death height, set below it. */
            if (in_base != 0 && z > death) {
                GREF(uint8_t, p + PLAYER_IN_BASE) = 0;
                fixed(FIX_METROPOLIS_BASE, map);
            } else if (in_base == 0 && z < death) {
                GREF(uint8_t, p + PLAYER_IN_BASE) = 1;
                fixed(FIX_METROPOLIS_BASE, map);
            }
        }
    }

    return game(player);
}

/* ---- The flux rifle's muzzle light ----
 * Stock bug, also worked around by the Horizon Private Server project; the port's own fix. */

/* Fires the flux rifle, deleting its muzzle light first while one is still lit. */
static int fix_flux_fire(
    int map,
    int moby,
    int a1,
    int a2,
    int a3,
    int a4,
    int (*game)(int, int, int, int, int),
    int (*delete_light)(int)
) {
    const gaddr vars = moby != 0 ? GREF(gaddr, (gaddr)moby + MOBY_VARS) : 0;

    /* A light still lit would lose its id to the new shot's light, and nothing would delete it. */
    if (fixes_on() && vars != 0 && GREF(int32_t, vars + FLUX_LIGHT_TIMER) != 0) {
        const int32_t light = GREF(int32_t, vars + FLUX_LIGHT);

        /* Only an id that names a point light slot is deleted. */
        if (light >= 0 && light < POINT_LIGHTS) {
            delete_light(light);
            GREF(int32_t, vars + FLUX_LIGHT) = -1;
            fixed(FIX_FLUX_LIGHT, map);
        }
    }

    return game(moby, a1, a2, a3, a4);
}

/* ---- Wall sniping ----
 * Stock bug, also worked around by the Horizon Private Server project; the port's own fix. */

/* The start of a remote shot's collision line, 0 while none with a declared target runs. */
static gaddr g_remote_shot_from;
/* The remote shooter's moby, which that collision line is given. */
static gaddr g_remote_shot_moby;

/* Runs a sniper shot's collision; a remote shot with a declared target is marked to pass thin
 * walls. */
static int fix_shot_collision(int moby, int from, int (*game)(int, int)) {
    const gaddr outer_from = g_remote_shot_from;
    const gaddr outer_moby = g_remote_shot_moby;
    const gaddr vars = moby != 0 ? GREF(gaddr, (gaddr)moby + MOBY_VARS) : 0;
    const gaddr shooter = vars != 0 ? GREF(gaddr, vars + SHOT_SHOOTER) : 0;

    /* A remote shot that declared a target passed thin walls on the shooter's client. */
    if (fixes_on() && shooter != 0 && GREF(uint8_t, shooter + PLAYER_IS_LOCAL) == 0
        && GREF(gaddr, vars + SHOT_TARGET) != 0) {
        g_remote_shot_from = (gaddr)from;
        g_remote_shot_moby = GREF(gaddr, shooter + PLAYER_MOBY);
    }

    const int result = game(moby, from);

    g_remote_shot_from = outer_from;
    g_remote_shot_moby = outer_moby;

    return result;
}

/* The flags the collision line runs with, asked by mp_maps.c's wrap of each map's copy. */
int rac3_mp_fix_coll_flags(int map, int from, int flags, int moby) {
    /* The marked line, run with no flags of its own, gets the through-walls flag. */
    if (g_remote_shot_from != 0 && (gaddr)from == g_remote_shot_from
        && (gaddr)moby == g_remote_shot_moby && flags == 0) {
        fixed(FIX_WALL_SNIPING, map);
        return COLL_THROUGH_WALLS;
    }

    return flags;
}

/* ---- The net clock's stalls ----
 * Stock bug, also worked around by the Horizon Private Server project; the port's own fix. */

/* Returns 1: a remote player's state is taken as recent, whatever its net time says. */
static int fix_state_fresh(int map, int player, int (*game)(int)) {
    /* With the fixes off the game's own test decides. */
    if (!fixes_on()) {
        return game(player);
    }

    /* Logged only when the game's own test would have said stale. */
    if (!game(player)) {
        fixed(FIX_TURRET_DELAY, map);
    }

    return 1;
}

/* Applies a remote player's state, its stamp held to the lag-out time at most so it is not dropped.
 */
static int fix_net_apply(int map, int player, int (*game)(int)) {
    const gaddr net = player != 0 ? GREF(gaddr, (gaddr)player + PLAYER_NET) : 0;
    const gaddr data = net != 0 ? GREF(gaddr, net + NET_PLAYER_DATA) : 0;

    /* Only with the fixes on and net data to read. */
    if (fixes_on() && data != 0) {
        const int32_t oldest = GREF(int32_t, NET_TIME) - LAG_OUT_TIME;

        /* A stamp older than the lag-out time is moved up to it. */
        if (GREF(int32_t, data + NET_DATA_RECEIVED) < oldest) {
            GREF(int32_t, data + NET_DATA_RECEIVED) = oldest;
            fixed(FIX_LAG_OUT, map);
        }
    }

    return game(player);
}

/* Runs the local player's update with the host taken as heard 3 s ago at most, so it does not
 * stall. */
static float fix_local_update(int map, int player, float (*game)(int)) {
    /* With the fixes off the game's own code runs. */
    if (!fixes_on()) {
        return game(player);
    }

    const int32_t heard = GREF(int32_t, NET_HOST_HEARD);
    const int32_t oldest = GREF(int32_t, NET_TIME) - HOST_SILENT_TIME;

    const int silent =
        heard < oldest && GREF(int32_t, NET_NO_WAIT) == 0 && GREF(int32_t, NET_PLAYERS) >= 2;

    /* The host's last-heard time is moved up for the update's test only. */
    if (silent) {
        GREF(int32_t, NET_HOST_HEARD) = oldest;
    }

    const float result = game(player);

    /* Put back, unless the update heard from the host meanwhile. */
    if (silent && GREF(int32_t, NET_HOST_HEARD) == oldest) {
        GREF(int32_t, NET_HOST_HEARD) = heard;
        fixed(FIX_HOST_STALL, map);
    }

    return result;
}

/* Runs a gadget event; a remote one's net time is moved to now, so it runs at once. */
static float fix_gadget_event(
    int map,
    int player,
    int type,
    int time,
    int gadget,
    int kind,
    int message,
    float (*game)(int, int, int, int, int, int)
) {
    /* Only a remote event comes with a message. */
    if (message != 0 && fixes_on()) {
        const int32_t now = GREF(int32_t, NET_TIME);

        /* An event stamped for later runs now; one from the past runs a millisecond before now. */
        if (time != now) {
            time = time > now ? now : now - 1;
            GREF(int32_t, (gaddr)message + GADGET_EVENT_TIME) = time;
            fixed(FIX_GADGET_EVENT_TIME, map);
        }
    }

    return game(player, type, time, gadget, kind, message);
}

/* The main loop's states that update the pads with no net update. */
static int state_skips_net(int32_t state) {
    return state == 3 || state == 5 || state == 6 || state == 16;
}

/* The net time at the last pad update, to see whether the net has moved since. */
static int g_last_net_time;

/* Updates the pads, first updating the net in a state that skips it when the net time has not
 * moved. */
static int fix_pad_update(int map, int (*game)(void)) {
    /* Only with the fixes on and both places known for this release. */
    if (fixes_on() && NET_UPDATE != 0 && GAME_STATE != 0) {
        const int32_t now = GREF(int32_t, NET_TIME);

        /* In a state that skips the net, a net time that has not moved means the net needs its
         * update. */
        if (state_skips_net(GREF(int32_t, GAME_STATE)) && now == g_last_net_time) {
            GFN(int (*)(void), NET_UPDATE)();
            fixed(FIX_GAME_TIME, map);
        }

        g_last_net_time = GREF(int32_t, NET_TIME);
    }

    return game();
}

/* ---- The end of a match in a room of more than 8 players ----
 * Each map's end routine (level 39's 0x00670D90) fills the results block for the game's eight
 * slots and names the winner among them; in a wide room the port's wrap then fills slots 8 and up
 * (host/mp_wide.c, from the port's companions of the settings and the game-mode struct) and names
 * the winner again over every slot. A room of 8 is the game's own. */
static int fix_end_results(int reason, int (*game)(int), int (*profile_reset)(int)) {
    const int result = game(reason);

    rac3_mp_wide_end_results(reason, profile_reset);
    return result;
}

/* One map's wraps, in mp/fixes.py FIXED's order. */
/* ---- The camera's first frame: the head point from an empty camera matrix ----
 * The spawn (0x005271F0 in map 48) computes the head point the camera follows, player +0x1180 =
 * position + up * height (0x0050C348, level 39's 0x00646B98), with up the third row of the matrix
 * that +0x1288 names. A local player's is its camera matrix (+0x1100), which only the player's
 * camera update (0x0050A4B8) fills, and that does not run before the match starts: up is zero and
 * the head point is the feet. On the first gameplay frame the focus body starts from it, the
 * camera is placed there, and in Aquatos Sewers (48) the feet are under a puddle's surface: the
 * camera's underwater flag is set and never cleared, the picture stays blue. While the camera
 * matrix is still empty, the head point is taken from the moby's own matrix (+0x20), as the game
 * does for a player without a camera. */
#define PLAYER_HEAD_MATRIX 0x1288u /* the matrix whose third row is up (+0x20 or +0x1100) */
#define PLAYER_CAMERA_MATRIX 0x1100u
#define PLAYER_MOBY_MATRIX 0x20u

/* Works out the head point; while the camera matrix is still empty, from the moby's matrix instead.
 */
static float fix_head_point(int map, int player, float (*game)(int)) {
    const gaddr p = (gaddr)player;

    /* Only a player whose head point follows its camera matrix needs the fix. */
    if (!fixes_on() || p == 0 || GREF(gaddr, p + PLAYER_HEAD_MATRIX) != p + PLAYER_CAMERA_MATRIX) {
        return game(player);
    }

    const gaddr up = p + PLAYER_CAMERA_MATRIX + 0x20u;

    /* A camera matrix with an up row is filled already. */
    if (GREF(uint32_t, up) != 0 || GREF(uint32_t, up + 4u) != 0 || GREF(uint32_t, up + 8u) != 0) {
        return game(player);
    }

    GREF(gaddr, p + PLAYER_HEAD_MATRIX) = p + PLAYER_MOBY_MATRIX;
    const float result = game(player);

    GREF(gaddr, p + PLAYER_HEAD_MATRIX) = p + PLAYER_CAMERA_MATRIX;
    fixed(FIX_HEAD_POINT, map);

    return result;
}

/* A game fix the player can turn off (port/game/rac3/differences.json), on only with the others. */
static int game_fix_on(const unsigned char** flag, const char* key) {
    /* The switch is looked up on first use. */
    if (*flag == NULL) {
        *flag = openrac_game_fix(key);
    }

    return fixes_on() && **flag != 0;
}

/* ---- Input lag: a local player's pad delay ----
 * The pad's reader (level 39's 0x005C34A8) keeps the last seven samples of the pad (a ring at
 * pad +0x34C, its analog values +0x38C) and hands the game the one pad +0x568 ticks old: every
 * button and both sticks. The local player's constructor (0x00661A40) sets that delay through
 * 0x005C2FA8: 2 with three or four players on the console, else the word the map's start
 * (0x0061C118) sets to 5 (0x001D5A50): 100 ms on PAL. A local gadget event (a shot) is stamped
 * with the net time it runs at, now + the delay * 20 ms (0x00672DD8), so the other consoles run
 * it when the shooter's own does; on the port a remote event runs as it arrives (above). The delay
 * is set to none: the sample read is this tick's, the event's time now. */
static int fix_pad_delay(int map, int pad, int delay, int (*game)(int, int)) {
    static const unsigned char* fix;

    /* Any delay at all, with the fix on, is made none. */
    if (delay > 0 && game_fix_on(&fix, "fix_mp_input_delay")) {
        delay = 0;
        fixed(FIX_INPUT_DELAY, map);
    }

    return game(pad, delay);
}

/* ---- The camera's slow ease-in ----
 * The camera's steer by the right stick (level 39's 0x00595C18, a + 0x11A0 its body) moves the
 * yaw rate (+0x44) toward the stick's target a step a tick and drops it at once when the stick
 * goes back: at full tilt (|x| > 0.99) toward +0x48 (7.2 degrees a tick) by +0x50, below it toward
 * +0x4C * x|x| by +0x54 * |x|, the pitch rate toward +0x68 * y|y| by +0x6C; the steps and tops
 * both times the camera speed setting's scale. Full tilt reaches its speed in 15 ticks (0.3 s on
 * PAL), the rest in about 11, the pitch in 20. The body's init (level 1's 0x00412E70) sets these
 * once; around each steer the three steps are three times as large, put back after it. */
#define CAMERA_YAW_STEP_FULL 0x50u /* a float: the yaw rate's step at full tilt */
#define CAMERA_YAW_STEP 0x54u      /* a float: below full tilt, times |x| */
#define CAMERA_PITCH_STEP 0x6Cu    /* a float: the pitch rate's step, times |y| */
#define CAMERA_EASE 3.0f

/* The steer with its three steps made three times as large, put back after it. */
static int fix_camera_steer(
    int map,
    int body,
    int pad,
    int pos,
    int target,
    int up,
    int mode,
    float dt,
    int (*game)(int, int, int, int, int, int, float)
) {
    static const unsigned char* fix;
    const gaddr b = (gaddr)body;

    /* The first local player's camera (its pad, the keyboard and mouse's): the mouse turns it
     * first, as in single player (mouse_cameras.h). */
    if (b != 0 && g_touch_player != 0 && (gaddr)pad == GREF(gaddr, g_touch_player + PLAYER_PAD)) {
        openrac_rac3_mp_steer(b, mode);
    }

    /* No body, or the fix off: the game's own steer. */
    if (b == 0 || !game_fix_on(&fix, "fix_mp_camera_ease")) {
        return game(body, pad, pos, target, up, mode, dt);
    }

    const float yaw_full = GREF(float, b + CAMERA_YAW_STEP_FULL);
    const float yaw = GREF(float, b + CAMERA_YAW_STEP);
    const float pitch = GREF(float, b + CAMERA_PITCH_STEP);

    GREF(float, b + CAMERA_YAW_STEP_FULL) = yaw_full * CAMERA_EASE;
    GREF(float, b + CAMERA_YAW_STEP) = yaw * CAMERA_EASE;
    GREF(float, b + CAMERA_PITCH_STEP) = pitch * CAMERA_EASE;
    const int result = game(body, pad, pos, target, up, mode, dt);

    GREF(float, b + CAMERA_YAW_STEP_FULL) = yaw_full;
    GREF(float, b + CAMERA_YAW_STEP) = yaw;
    GREF(float, b + CAMERA_PITCH_STEP) = pitch;
    fixed(FIX_CAMERA_EASE, map);

    return result;
}

/* The follow camera of third person (a map's copy of level 39's 0x0056DF80, the stick read, which
 * puts its two values at `x` and `y`; seen in game code: the steer does not run in that mode).
 * Each local screen's camera has an entry (0x460 bytes; level 39's global, each map's own copy)
 * with the axis its arm turns about at +0x20 and the pad it reads at +0x224, the camera its screen
 * at +0x94. The first local player's camera goes to the mouse's hook (mouse_cameras.h). */
#define CAMERA_ENTRIES RAC3_LADDR(39, 0x0024DEE0u)
#define CAMERA_ENTRY_SIZE 0x460u
#define CAMERA_ENTRY_AXIS 0x20u
#define CAMERA_ENTRY_PAD 0x224u
#define CAMERA_SCREEN 0x94u
#define CAMERA_SCREENS 4 /* a local screen a local player */

static void follow_mouse(gaddr camera, gaddr x, gaddr y) {
    const uint32_t screen = GREF(uint32_t, camera + CAMERA_SCREEN);

    /* No local player yet, or no screen of this console: the stick turns it alone. */
    if (g_touch_player == 0 || screen >= CAMERA_SCREENS) {
        return;
    }

    const gaddr entry = OPENRAC_LDATA(39, CAMERA_ENTRIES) + screen * CAMERA_ENTRY_SIZE;

    /* Another local player's camera: that player's own pad turns it. */
    if (GREF(gaddr, entry + CAMERA_ENTRY_PAD) != GREF(gaddr, g_touch_player + PLAYER_PAD)) {
        return;
    }

    openrac_rac3_mp_follow(camera, x, y, entry + CAMERA_ENTRY_AXIS);
}

/* ---- The camera's settings: a new profile's, and a match's kept in the profile ----
 * A multiplayer profile (0x001FC6B0, eight of 0x1F0 bytes) holds the camera mode at +0x1C (0 third
 * person, 1 lock-strafe, 2 first person) and, for each mode m, the left/right movement's byte at
 * +4 + 8m, the up/down movement's at +5 + 8m and the rotation speed (0 to 100) at +8 + 8m. A
 * profile given to a local player k (level 39's 0x0059A660, before each match) is copied into the
 * camera settings (0x001A5810: words [mode][k] at +0x14 up/down, +0x44 left/right, +0x74 speed),
 * where 1 is INVERTED in the pause menu and the profile editor alike; lock-strafe's and first
 * person's left/right byte is stored the other way round (1 is normal there). The spawn takes the
 * mode from the profile and the rest from the settings.
 *
 * The game's new profile (0x006B6C48) is in third person with every movement inverted but
 * lock-strafe's and first person's left/right; the online profiles' reset (0x00195010, mp_net.c)
 * the same in lock-strafe. Both are made lock-strafe with every movement normal, the speed the
 * game's. A change in a match's pause menu lasted that match: the next one copied the profile
 * again. The camera page's update (0x005E9B28, each frame it is open) writes a local player's
 * settings that changed into the player's profile; its mode row only chooses, and the page's
 * close commits the mode (0x005EAE70: the player's slot's mode when the page's choice,
 * D_0024C890, is not the mode it opened on, D_0024C880: each map's copy, OPENRAC_LDATA), which
 * goes into the profile then. A local player with no profile (a guest: the local setup, level
 * 39's 0x006AE3D8, copies none) keeps the match's own. The profile reaches the memory card the
 * next time the game saves the profiles (the profile editor's save). */
#define PROFILES RAC3_MADDR(0x001FC6B0u)
#define PROFILE_SIZE 0x1F0u
#define PROFILE_COUNT 8
#define PROFILE_MODE 0x1Cu  /* a byte: the camera mode */
#define PROFILE_CAMERA 0x4u /* each mode's 8 bytes: left/right, up/down, -, the speed word */
#define CAMERA_MODES 3      /* third person, lock-strafe, first person */
#define CAMERA_LOCK_STRAFE 1
#define CAMERA_SETTINGS RAC3_LADDR(39, 0x001A5810u)
#define CAMERA_UP_DOWN 0x14u    /* words [mode][local player], 1 inverted */
#define CAMERA_LEFT_RIGHT 0x44u /* words [mode][local player], 1 inverted */
#define CAMERA_SPEED 0x74u      /* words [mode][local player] */
/* Level 39's words [local player] of the camera page (the pause menu's), each map's own copy. */
#define CAMERA_PAGE_MODE RAC3_LADDR(39, 0x0024C890u)
#define CAMERA_PAGE_MODE_OPENED RAC3_LADDR(39, 0x0024C880u)
#define LOCAL_PLAYERS 4

/* Each local player's profile (-1: none), and whether the camera page's mode row has moved. */
static int g_local_profile[LOCAL_PLAYERS] = {-1, -1, -1, -1};
static int g_mode_chosen[LOCAL_PLAYERS];

/* Whether the profile keeps the camera: the fix on, the profiles' and settings' places known. */
static int camera_profile_on(void) {
    static const unsigned char* fix;

    return PROFILES != 0 && CAMERA_SETTINGS != 0 && game_fix_on(&fix, "fix_mp_camera_profile");
}

/* The settings' word `field` of mode `mode` for local player `local`. */
static gaddr camera_setting(gaddr field, int mode, int local) {
    return CAMERA_SETTINGS + field + 0x10u * (gaddr)mode + 4u * (gaddr)local;
}

/* A camera page word of local player `local` in the loaded map's copy of level 39's globals. */
static int32_t camera_page_word(gaddr word, int local) {
    return GREF(int32_t, OPENRAC_LDATA(39, word) + 4u * (gaddr)local);
}

/* The profile a new or reset record starts as: lock-strafe, every movement normal. */
void rac3_mp_profile_camera_defaults(gaddr record) {
    /* No record, or the fix off: the game's own profile. */
    if (record == 0 || !camera_profile_on()) {
        return;
    }

    GREF(uint8_t, record + PROFILE_MODE) = CAMERA_LOCK_STRAFE;

    /* Each mode's left/right and up/down bytes, made normal. */
    for (int m = 0; m < CAMERA_MODES; m++) {
        const gaddr e = record + PROFILE_CAMERA + 8u * (gaddr)m;

        GREF(uint8_t, e) = m != 0; /* left/right: normal is 1 outside third person */
        GREF(uint8_t, e + 1u) = 0; /* up/down */
    }
}

/* Local player `local`'s camera settings, every mode's, into the player's profile. */
static void camera_to_profile(int map, int local) {
    const int profile = g_local_profile[local];

    /* A guest has no profile to keep the settings in. */
    if (profile < 0) {
        return;
    }

    const gaddr record = PROFILES + PROFILE_SIZE * (gaddr)profile;

    /* Each mode's three settings, the left/right byte the profile's way round. */
    for (int m = 0; m < CAMERA_MODES; m++) {
        const gaddr e = record + PROFILE_CAMERA + 8u * (gaddr)m;
        const int left_right = GREF(int32_t, camera_setting(CAMERA_LEFT_RIGHT, m, local)) != 0;

        GREF(uint8_t, e) = (uint8_t)(left_right ^ (m != 0));
        GREF(uint8_t, e + 1u) = GREF(int32_t, camera_setting(CAMERA_UP_DOWN, m, local)) != 0;
        GREF(int32_t, e + 4u) = GREF(int32_t, camera_setting(CAMERA_SPEED, m, local));
    }

    fixed(FIX_CAMERA_PROFILE, map);
}

/* The camera page's update, then each local player's changed settings into the profile and a
 * moved mode row noted as a choice. */
static int fix_camera_page(int map, int page, int (*game)(int)) {
    /* The fix off, or a map with no camera page: the game's page alone. */
    if (!camera_profile_on() || CAMERA_PAGE_MODE == 0) {
        return game(page);
    }

    int32_t before[LOCAL_PLAYERS][3 * CAMERA_MODES], chosen[LOCAL_PLAYERS];
    static const gaddr fields[3] = {CAMERA_UP_DOWN, CAMERA_LEFT_RIGHT, CAMERA_SPEED};

    /* Each local player's chosen mode and settings before the page's update. */
    for (int k = 0; k < LOCAL_PLAYERS; k++) {
        chosen[k] = camera_page_word(CAMERA_PAGE_MODE, k);

        /* Up/down, left/right and the speed. */
        for (int f = 0; f < 3; f++) {
            /* Each mode's word of that setting is copied. */
            for (int m = 0; m < CAMERA_MODES; m++) {
                before[k][f * CAMERA_MODES + m] = GREF(int32_t, camera_setting(fields[f], m, k));
            }
        }
    }

    const int result = game(page);

    /* After the update, each local player whose page changed something. */
    for (int k = 0; k < LOCAL_PLAYERS; k++) {
        /* A mode row that moved is a choice, committed when the page closes. */
        if (camera_page_word(CAMERA_PAGE_MODE, k) != chosen[k]) {
            g_mode_chosen[k] = 1;
        }

        int changed = 0;

        /* Whether any setting changed. */
        for (int f = 0; f < 3 && !changed; f++) {
            /* The three settings, until one has changed. */
            for (int m = 0; m < CAMERA_MODES; m++) {
                /* Each mode's word against its copy. */
                if (GREF(int32_t, camera_setting(fields[f], m, k))
                    != before[k][f * CAMERA_MODES + m]) {
                    changed = 1;
                    break;
                }
            }
        }

        /* A changed setting goes into the player's profile. */
        if (changed) {
            camera_to_profile(map, k);
        }
    }

    return result;
}

/* The camera page's close, then each local player's chosen mode into the profile. */
static int fix_camera_commit(int map, int (*game)(void)) {
    const int result = game();

    /* The fix off, or a map with no camera page: nothing to commit. */
    if (!camera_profile_on() || CAMERA_PAGE_MODE == 0 || CAMERA_PAGE_MODE_OPENED == 0) {
        return result;
    }

    /* Each local player's page, as it closes. */
    for (int k = 0; k < LOCAL_PLAYERS; k++) {
        const int32_t mode = camera_page_word(CAMERA_PAGE_MODE, k);
        const int32_t opened = camera_page_word(CAMERA_PAGE_MODE_OPENED, k);

        /* No choice made, the mode it opened on, or a mode out of range: nothing to commit. */
        if (!g_mode_chosen[k] || mode == opened || mode < 0 || mode >= CAMERA_MODES) {
            continue;
        }

        g_mode_chosen[k] = 0;

        /* A guest has no profile to keep the mode in. */
        if (g_local_profile[k] >= 0) {
            const gaddr record = PROFILES + PROFILE_SIZE * (gaddr)g_local_profile[k];

            GREF(uint8_t, record + PROFILE_MODE) = (uint8_t)mode;
            fixed(FIX_CAMERA_PROFILE, map);
        }
    }

    return result;
}

/* Level 39's: a new profile (the profile editor's new record), the profile given to a local
 * player, and the local setup's update (each frame: it gives those with a profile theirs). */
int mp_func_L39_006B6C48(int record) {
    const int result = mp_func_L39_006B6C48__game(record);

    rac3_mp_profile_camera_defaults((gaddr)record);
    return result;
}

/* The profile given to a local player, kept as the player's (none when out of range). */
int mp_func_L39_0059A660(int profile, int local) {
    const int result = mp_func_L39_0059A660__game(profile, local);

    /* A local player in range: the profile given, or none, and no mode chosen yet. */
    if (local >= 0 && local < LOCAL_PLAYERS) {
        g_local_profile[local] = profile >= 0 && profile < PROFILE_COUNT ? profile : -1;
        g_mode_chosen[local] = 0;
    }

    return result;
}

/* The local setup's update: every local player without a profile until it gives them theirs. */
int mp_func_L39_006AE3D8(int screen) {
    /* The local setup gives the profiles again: each local player starts with none. */
    for (int k = 0; k < LOCAL_PLAYERS; k++) {
        g_local_profile[k] = -1;
    }

    return mp_func_L39_006AE3D8__game(screen);
}

#define MP_FIX(                                                                                    \
    m,                                                                                             \
    equip,                                                                                         \
    create_moby,                                                                                   \
    delete_moby,                                                                                   \
    player_hit,                                                                                    \
    who_hit_me,                                                                                    \
    weapon_update,                                                                                 \
    pad_pressed,                                                                                   \
    flux_fire,                                                                                     \
    delete_light,                                                                                  \
    shot_collision,                                                                                \
    state_fresh,                                                                                   \
    net_apply,                                                                                     \
    local_update,                                                                                  \
    player_update,                                                                                 \
    gadget_event,                                                                                  \
    pad_update,                                                                                    \
    head_point,                                                                                    \
    end_results,                                                                                   \
    profile_reset,                                                                                 \
    pad_delay,                                                                                     \
    camera_steer,                                                                                  \
    camera_page,                                                                                   \
    camera_commit,                                                                                 \
    gadget_equip,                                                                                  \
    camera_stick                                                                                   \
)                                                                                                  \
    int mp_func_L##m##_##equip(int a0) {                                                           \
        return fix_equip(m, a0, mp_func_L##m##_##equip##__game);                                   \
    }                                                                                              \
    int mp_func_L##m##_##create_moby(int a0, int a1) {                                             \
        return fix_create_moby(                                                                    \
            m, a0, a1, mp_func_L##m##_##create_moby##__game, mp_func_L##m##_##delete_moby          \
        );                                                                                         \
    }                                                                                              \
    int mp_func_L##m##_##player_hit(int a0, int a1) {                                              \
        return fix_player_hit(a0, a1, mp_func_L##m##_##player_hit##__game);                        \
    }                                                                                              \
    int mp_func_L##m##_##who_hit_me(int a0, int a1, int a2) {                                      \
        return fix_who_hit_me(m, a0, a1, a2, mp_func_L##m##_##who_hit_me##__game);                 \
    }                                                                                              \
    int mp_func_L##m##_##weapon_update(int a0, int a1) {                                           \
        return fix_weapon_update(a0, a1, mp_func_L##m##_##weapon_update##__game);                  \
    }                                                                                              \
    int mp_func_L##m##_##pad_pressed(int a0) {                                                     \
        return fix_pad_pressed(m, a0, mp_func_L##m##_##pad_pressed##__game);                       \
    }                                                                                              \
    int mp_func_L##m##_##flux_fire(int a0, int a1, int a2, int a3, int a4) {                       \
        return fix_flux_fire(                                                                      \
            m,                                                                                     \
            a0,                                                                                    \
            a1,                                                                                    \
            a2,                                                                                    \
            a3,                                                                                    \
            a4,                                                                                    \
            mp_func_L##m##_##flux_fire##__game,                                                    \
            mp_func_L##m##_##delete_light                                                          \
        );                                                                                         \
    }                                                                                              \
    int mp_func_L##m##_##shot_collision(int a0, int a1) {                                          \
        return fix_shot_collision(a0, a1, mp_func_L##m##_##shot_collision##__game);                \
    }                                                                                              \
    int mp_func_L##m##_##state_fresh(int a0) {                                                     \
        return fix_state_fresh(m, a0, mp_func_L##m##_##state_fresh##__game);                       \
    }                                                                                              \
    int mp_func_L##m##_##net_apply(int a0) {                                                       \
        return fix_net_apply(m, a0, mp_func_L##m##_##net_apply##__game);                           \
    }                                                                                              \
    float mp_func_L##m##_##local_update(int a0) {                                                  \
        return fix_local_update(m, a0, mp_func_L##m##_##local_update##__game);                     \
    }                                                                                              \
    int mp_func_L##m##_##player_update(int a0) {                                                   \
        return fix_player_update(m, a0, mp_func_L##m##_##player_update##__game);                   \
    }                                                                                              \
    float mp_func_L##m##_##gadget_event(int a0, int a1, int a2, int a3, int a4, int a5) {          \
        return fix_gadget_event(m, a0, a1, a2, a3, a4, a5, mp_func_L##m##_##gadget_event##__game); \
    }                                                                                              \
    int mp_func_L##m##_##pad_update(void) {                                                        \
        return fix_pad_update(m, mp_func_L##m##_##pad_update##__game);                             \
    }                                                                                              \
    float mp_func_L##m##_##head_point(int a0) {                                                    \
        return fix_head_point(m, a0, mp_func_L##m##_##head_point##__game);                         \
    }                                                                                              \
    int mp_func_L##m##_##end_results(int a0) {                                                     \
        return fix_end_results(                                                                    \
            a0, mp_func_L##m##_##end_results##__game, mp_func_L##m##_##profile_reset               \
        );                                                                                         \
    }                                                                                              \
    int mp_func_L##m##_##pad_delay(int a0, int a1) {                                               \
        return fix_pad_delay(m, a0, a1, mp_func_L##m##_##pad_delay##__game);                       \
    }                                                                                              \
    int mp_func_L##m##_##camera_steer(int a0, int a1, int a2, int a3, int a4, int a5, float a6) {  \
        return fix_camera_steer(                                                                   \
            m, a0, a1, a2, a3, a4, a5, a6, mp_func_L##m##_##camera_steer##__game                   \
        );                                                                                         \
    }                                                                                              \
    int mp_func_L##m##_##camera_page(int a0) {                                                     \
        return fix_camera_page(m, a0, mp_func_L##m##_##camera_page##__game);                       \
    }                                                                                              \
    int mp_func_L##m##_##camera_commit(void) {                                                     \
        return fix_camera_commit(m, mp_func_L##m##_##camera_commit##__game);                       \
    }                                                                                              \
    void mp_func_L##m##_##camera_stick(int a0, int a1, int a2) {                                   \
        mp_func_L##m##_##camera_stick##__game(a0, a1, a2);                                         \
        follow_mouse((gaddr)a0, (gaddr)a1, (gaddr)a2);                                             \
    }

#include "mp_fixes.h"

/* ---- The keyboard's weapon keys (mouse_cameras.h) ----
 * A player's gadget equip by id (level 39's 0x00673A80, a player + 0x1A40 its gadget box) equips
 * the gadget only when the player owns it and says whether it did; Horizon's playerEquipWeapon
 * calls it the same way (online play keeps working). Each map's copy, by the map's number. */
#define PLAYER_GADGET_BOX 0x1A40u /* the player's gadget box */
#define PLAYER_HELD 0x18D0u       /* the gadget in the player's hand, 0 for none (Horizon's) */
#define FIRST_FIX_MAP 40
#define LAST_FIX_MAP 55

#undef MP_FIX
#define MP_FIX(                                                                                    \
    m, a, b, c, d, e, f, g, h, i, j, k, l, n, o, p, q, r, s, t, u, v, w, x, gadget_equip, y        \
)                                                                                                  \
    [(m) - FIRST_FIX_MAP] = mp_func_L##m##_##gadget_equip,

static int (*const k_gadget_equip[LAST_FIX_MAP - FIRST_FIX_MAP + 1])(int, int) = {
#include "mp_fixes.h"
};

int openrac_rac3_mp_equip(int gadget) {
    const int map = openrac_game_loaded_overlay();

    /* No local player, or no map with the equip: nothing is equipped. */
    if (g_touch_player == 0 || map < FIRST_FIX_MAP || map > LAST_FIX_MAP
        || k_gadget_equip[map - FIRST_FIX_MAP] == NULL) {
        return 0;
    }

    return k_gadget_equip[map - FIRST_FIX_MAP]((int)(g_touch_player + PLAYER_GADGET_BOX), gadget);
}

int openrac_rac3_mp_held(void) {
    return g_touch_player != 0 ? GREF(int32_t, g_touch_player + PLAYER_HELD) : 0;
}
