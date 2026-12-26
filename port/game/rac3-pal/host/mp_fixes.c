/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's multiplayer maps: the port's fixes to the game's own functions, made in C
 * around them. Most are stock bugs of the retail game that show in online play (the Horizon
 * Private Server project's UYA patch works around many of them; read for reference only,
 * CREDITS.md; the fixes here are the port's own). Two are player game fixes and two serve the
 * keyboard and mouse.
 *
 * Each map carries its own copy of the engine (mp/maps.py), so each map's copy of each function is
 * wrapped. mp/fixes.py writes the rows (mp/libraries.tsv) and mp_fixes.h, one MP_FIX line a map
 * with each function's place in it, in FIXED then NETWORK order. The end of this file expands it.
 * A wrap calls the game's copy (`mp_func_L<map>_<place>__game`) before, after or around its code.
 * Functions of level 39 (the menus) are wrapped by name, at the end of the camera section.
 *
 * The sections, one a fix: the gadget moby with no class, kill stealing, dead shooting and dead
 * jumping, the flux rifle's muzzle light, collision flags, the net clock (turret targets, lagging
 * out, a silent host), unit spawns and movement, gadget event times, the end of a match in a wide
 * room, the camera's first frame, input lag, the camera's ease-in, the camera's settings, mines
 * that land somewhere else, and the Morph-o-Ray's end sound. Each says which game function it
 * wraps (rac3-decomp's name, source file and level 39's address), what that function does, what
 * the fix changes, and whether it can make one client's world differ from another's.
 *
 * Every wrap runs on every client, for local and remote players alike, unless its section says it
 * acts on this console's players only. The fixes keep their state in this file, and the translated
 * game runs on one thread (assumed), so none is locked. The wrappers also pass read-only
 * observations to mp_fairplay.c after the game's work and any temporary restoration.
 *
 * OPENRAC_RAC3_MP_STOCK=1 runs the game's own code with none of these; OPENRAC_RAC3_MP_FIXES_LOG=1
 * logs each fix the first times it acts. The ease-in and the camera's settings are also the player's
 * game fixes (port/game/rac3/differences.json): on by default, and the launcher can turn each off. */
#include <rac3_version.h>
#include <stdint.h>
#include <stdio.h>

#include "mouse_cameras.h"
#include "mp/game_protos.h"
#include "mp_fairplay.h"
#include "mp_front_local.h"
#include "mp_hits.h"
#include "mp_log.h"
#include "mp_net_internal.h"
#include "mp_ping.h"
#include "mp_playback.h"
#include "mp_probe.h"
#include "mp_wide.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/host_env.h"

/* ---- The game's net state ---- */

/* Members of the Session, as offsets from NET_BLOCK (seen in game code: src/mp_core/net/update.c). */
#define NET_ME (NET_BLOCK + 0x8u)           /* this console's client index */
#define NET_TIME (NET_BLOCK + 0x128u)       /* `time`: the net time in milliseconds */
#define NET_PLAYERS (NET_BLOCK + 0x12Cu)    /* `clientCount`: the players in the game */
#define NET_NO_WAIT (NET_BLOCK + 0x170u)    /* `offline`: nonzero, never wait on the host */
#define NET_HOST_HEARD (NET_BLOCK + 0x7D0u) /* `lastStream`: the net time of the last arrival */

/* func_L39_00575CC8 leaves modes 3, 5, 6 and 16 at a pad poll (func_L01_00461818).
 * In func_L01_003F08C8 these are pause, vendor, scene playback and return to play.
 * Multiplayer has no such world ticks. Mode 3 follows a menu transition (L39_00598E80),
 * 6 also covers the scene loop (L39_0060B948.c), which calls NWUpdate itself. Do not hook
 * the poll. Messages stay queued until the game's next NWUpdate reads the server clock
 * (func_0014B008) and drains the DME inbox (func_0014B118), even on the first frame. */

/* Map 44's (Metropolis's) death height: a player below it dies (a float) (seen in game code: the
 * hero's update, func_L39_00656F28). */
#define METROPOLIS_DEATH_HEIGHT RAC3_MADDR(0x00248130u)

/* ---- The hero's struct ---- */

/* A player is the game's hero struct, one per player (seen in game code: the hero's update,
 * func_L39_00656F28, and the gadget equip, func_L39_0063FDA8). Offsets from its address. */
#define PLAYER_Z 0xA8u            /* its position's height (a float) */
#define PLAYER_NO_INPUT 0x320u    /* frames left with no input (a short) */
#define PLAYER_HAND_STATE 0x474u  /* 2 equipped, 3 leaving, 0 empty */
#define PLAYER_FIRE_LAYER 0x748u  /* the upper-body firing animation */
#define PLAYER_LAYER_FADE 0x754u
#define PLAYER_FIRE_LOOP 0x1A05u
#define PLAYER_FIRING 0x1A07u
#define PLAYER_FIRE_SEQUENCE 0x2448u
#define PLAYER_IS_LOCAL 0x1A14u   /* a byte: this console's player */
#define PLAYER_IN_BASE 0x1A15u    /* a byte: below the death height but in a base, not dying */
#define PLAYER_ATTACKER 0x24CCu   /* last damaging player's id */
#define PLAYER_WEAPON 0x24D0u     /* weapon kind credited for that damage */
#define PLAYER_PAD 0x2534u        /* its pad */
#define PLAYER_SLOT 0x2544u       /* this hero's settings slot */
#define PLAYER_NET 0x2558u        /* its net player (tNW_Player) */
#define NET_PLAYER_DATA 0x4u      /* the net player's replicated data (tNW_PlayerData) */
#define NET_DATA_HIT_POINTS 0x44u /* a float */
#define NET_DATA_RECEIVED 0x4Cu   /* the net time its last state was stamped with */

/* A moby's variables (CreateMoby, func_003C24B0). */
#define MOBY_VARS 0x68u

/* The flux rifle's moby variables (func_L39_0054F4E0). */
#define FLUX_LIGHT 0x10u       /* the muzzle light's id, -1 when none */
#define FLUX_LIGHT_TIMER 0x14u /* the muzzle light's frames left, 0 when out */
#define POINT_LIGHTS 8         /* the point light slots */

/* func_L39_00672DD8's gadget box, list of events and pad. The queued message follows next. */
#define GADGET_COUNT 0x360u
#define GADGET_HEAD 0x364u
#define GADGET_PLAYER 0x368u
#define GADGET_CAPACITY 10
#define GADGET_EVENT_TIME 0x4u
#define GADGET_NEXT 0x20u
#define GADGET_MESSAGE 0x24u
#define SHOT_EARLY_MS 50 /* before its stamp, as the shooter's body is seen that much sooner too */
#define PAD_DELAY 0x568u
#define LOCAL_PLAYERS 4

/* Metropolis's map: on PAL 44 (NTSC-U's 54 is a build of it). */
#define MAP_IS_METROPOLIS(m) ((m) == 44 || (m) == 54)

/* ---- The fixes' log ---- */

/* The fixes, by which the log names each. */
enum fix_kind {
    FIX_GADGET_CLASS,
    FIX_KILL_STEALING,
    FIX_DEAD_SHOOTING,
    FIX_DEAD_JUMPING,
    FIX_FLUX_LIGHT,
    FIX_METROPOLIS_BASE,
    FIX_TURRET_DELAY,
    FIX_LAG_OUT,
    FIX_HOST_STALL,
    FIX_GADGET_EVENT_TIME,
    FIX_HEAD_POINT,
    FIX_INPUT_DELAY,
    FIX_CAMERA_EASE,
    FIX_CAMERA_PROFILE,
    FIX_DROID_HANDOVER,
    FIX_MINE_LANDING,
    FIX_MORPH_SOUND,
    FIX_TURRET_HITS,
    FIX_FLAG_HAND,
    FIX_KINDS
};

/* Each fix's name in the log. */
static const char* const FIX_NAMES[FIX_KINDS] = {
    "gadget moby with no class",
    "credit for hitting a dead player",
    "dead player firing",
    "dead player moving",
    "flux muzzle light still lit",
    "Metropolis base flag",
    "turret waiting on a remote state",
    "remote player lagged out",
    "stall on a silent host",
    "remote gadget event time",
    "camera head point from an empty camera matrix",
    "a local player's input delay",
    "the camera's slow ease-in",
    "a camera setting kept in the player's profile",
    "Shock Droid handed to its target's console on one console only",
    "a mine that landed somewhere else on this console",
    "the Morph-o-Ray's end sound started again every tick",
    "a hit on a node turret another console is in charge of",
    "the wrench in the hand of a remote player with a flag",
};

/* Returns 0 when OPENRAC_RAC3_MP_STOCK asks for the game's own code, 1 otherwise. The setting is
 * read on the first call and kept. */
static int fixes_on(void) {
    static int on = -1;

    /* The setting is read once, on the first call. */
    if (on < 0) {
        const char* v = openrac_env_string("OPENRAC_RAC3_MP_STOCK");

        on = !(v != NULL && *v != 0 && *v != '0');
    }

    return on;
}

/* The switches all players must share, as the server compares them and ends the match if they differ.
 * Bit 2 was the setting for the input delay, which is always off now. */
int rac3_mp_fix_flags(void) {
    return fixes_on() ? 1 | 2 : 0;
}

/* Logs a fix's first few acts, when OPENRAC_RAC3_MP_FIXES_LOG asks for it. */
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

/* ---- Reading a player's hit points ---- */

/* Returns a player's hit points as its net data has them, or 1 when it has none (alive).
 *
 * A local player's net data is its own; a remote player's is the last state this client received
 * from it, so two clients can see the same remote player dead at different times (assumed: the
 * game's func_L39_00666160 copies the net data's fields into the remote hero). */
static float hit_points(gaddr player) {
    /* No player has no net data, so it counts as alive. */
    if (player == 0) {
        return 1.0f;
    }

    const gaddr net = GREF(gaddr, player + PLAYER_NET);
    const gaddr data = net != 0 ? GREF(gaddr, net + NET_PLAYER_DATA) : 0;

    return data != 0 ? GREF(float, data + NET_DATA_HIT_POINTS) : 1.0f;
}

/* Returns nonzero when the player's net data has no hit points left (see hit_points). */
static int is_dead(gaddr player) {
    return hit_points(player) <= 0.0f;
}

/* ---- The gadget moby with no class ----
 * func_L39_0063FDA8 tries to equip on each hero's update. Returning zero leaves that gadget
 * unset for a later retry. Creating a moby with no class crashes its update, and deleting it
 * after allocation still ties up the slot for two frames (func_003C2880). The high half of
 * moby +0xAC and the level index in unit creates both come from positions in the moby array.
 * Check the live class table first so a failed equip doesn't affect anyone's slot selection. */

/* func_003C25D8 (39:005AA268) reads these arrays in the same block as the default poses
 * (trig.c). Level 39's pointers, reverse ids and class indices are at 271B40, 2723B0 and
 * 272590. Both discs keep these offsets from the poses in every map. */
#define CLASS_POSES OPENRAC_LDATA(39, (gaddr)RAC3_LADDR(39, 0x00271500u))
#define CLASS_POINTERS 0x640u
#define CLASS_IDS 0xEB0u
#define CLASS_INDICES 0x1090u
#define CLASS_SLOTS 240u
#define CLASS_COUNT 0x2000u

/* The hero currently in func_L39_0063FDA8, zero outside its calls to CreateMoby. */
static gaddr g_equip_player;

static int fix_equip(int hero, int (*game)(int)) {
    const gaddr outer = g_equip_player;
    g_equip_player = (gaddr)hero;
    const int result = game(hero);
    g_equip_player = outer;
    return result;
}

/* func_003C25D8 sets moby +0x24 only for a matching reverse id. A class whose data was
 * omitted can share an index with a different loaded class (func_00399D68). */
static int gadget_class_loaded(int oclass) {
    if ((unsigned)oclass >= CLASS_COUNT) {
        return 0;
    }

    const gaddr poses = CLASS_POSES;
    const unsigned slot = GREF(uint8_t, poses + CLASS_INDICES + (unsigned)oclass);

    return slot < CLASS_SLOTS && GREF(int16_t, poses + CLASS_IDS + slot * 2) == oclass
           && GREF(gaddr, poses + CLASS_POINTERS + slot * 4);
}

/* Report each missing class once per map. This bitset controls logging only. Even on the
 * same map, a later successful class registration must take effect immediately. */
static void log_missing_gadget(int map, int oclass) {
    static int last_map = -1;
    static uint8_t seen[CLASS_COUNT / 8 + 1];
    const unsigned id = (unsigned)oclass < CLASS_COUNT ? (unsigned)oclass : CLASS_COUNT;
    const unsigned bit = 1u << (id & 7);

    if (last_map != map) {
        memset(seen, 0, sizeof seen);
        last_map = map;
    }

    if (!(seen[id / 8] & bit)) {
        const gaddr net = GREF(gaddr, g_equip_player + PLAYER_NET);
        seen[id / 8] |= bit;
        rac3_mp_log(
            "[warning] rac3: gadget_moby_drop map=%d slot=%d client=%d type=%04x reason=class\n",
            map,
            GREF(int32_t, g_equip_player + PLAYER_SLOT),
            net ? GREF(int32_t, net) : -1,
            (unsigned)oclass
        );
    }
}

/* Only the gadget equip needs a loaded class. Other callers of func_003C24B0 can use the
 * game's classless mobys, including ones that have collision but no model. */
static int fix_create_moby(int map, int oclass, int vars_size, int (*game)(int, int)) {
    if (!g_equip_player || !fixes_on() || gadget_class_loaded(oclass)) {
        return game(oclass, vars_size);
    }

    if (mp_net_log()) {
        log_missing_gadget(map, oclass);
    }

    fixed(FIX_GADGET_CLASS, map);
    return 0;
}

/* ---- Kill credit ----
 * func_L39_00626D38 (L39_00626D38.c) consults func_L39_00626998 to identify the attacker.
 * Forcing that call to fail rejects the whole hit. The rest of the hit also uses the new weapon
 * and attacker to decide damage and effects. Let it finish with both intact. If the victim was
 * already dead on entry, restore only its previous kill credit, even on a remote hero whose HP
 * might be out of date. A killing blow on a living hero still earns credit. */
static int fix_player_hit(int map, int player, int source, int (*game)(int, int)) {
    const gaddr p = (gaddr)player;

    /* Most hits can keep whatever credit the game assigns. */
    if (!fixes_on() || !is_dead(p)) {
        return game(player, source);
    }

    const int32_t attacker = GREF(int32_t, p + PLAYER_ATTACKER);
    const int32_t weapon = GREF(int32_t, p + PLAYER_WEAPON);
    const int result = game(player, source);

    GREF(int32_t, p + PLAYER_ATTACKER) = attacker;
    GREF(int32_t, p + PLAYER_WEAPON) = weapon;
    fixed(FIX_KILL_STEALING, map);
    return result;
}

/* ---- Dead shooting ----
 * Stock bug, also worked around by the Horizon Private Server project; the port's own fix.
 *
 * Game: a player's weapon update (func_L39_006606E0, src/levels/shared/hero/hero_attack_input_mp.c,
 * 39:006606E0) reads the player's pad (func_L39_005C2F50, 39:005C2F50: the newest of the pad's
 * seven samples) against the gadget's button mask. A press starts the gadget (it queues a gadget
 * event of type 1 through func_L39_00672DD8), and a release or no press stops it (type 2). Other
 * states hold fire (no-input frames at +0x320, a death state), but a player with no hit points
 * left still reached the press test (seen in game code).
 *
 * Fix: during a dead player's weapon update, that player's pad reads as nothing pressed, so the
 * update takes its stop branch. The pad is marked in g_dead_pad for the length of the update.
 *
 * Clients: a gadget event goes to the other clients and starts a shot there (the event of a local
 * shot is sent in func_L39_00672DD8), so a dead player's shot appeared on other clients as a shot
 * the shooter's own client did not fire. The fix stops those events at their source. The test is
 * the player's own hit points, so it differs between clients only by the net data's age. */

/* The pad of the dead player whose weapon update runs now, 0 for none; it reads as nothing pressed.
 */
static gaddr g_dead_pad;

/* Runs a player's weapon update for gadget slot `slot`; a dead player's pad reads as nothing
 * pressed meanwhile. */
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

/* Returns the presses on `pad` (the game's func_L39_005C2F50), none for the pad a dead player's
 * weapon update reads. */
static int fix_pad_pressed(int map, int pad, int (*game)(int)) {
    /* The dead player's pad reads as nothing pressed. */
    if (pad != 0 && (gaddr)pad == g_dead_pad) {
        fixed(FIX_DEAD_SHOOTING, map);
        return 0;
    }

    return game(pad);
}

/* ---- The on-screen pad's player ---- */

/* The player the on-screen pad (touch.c), the keyboard and the mouse follow: the first local
 * player whose update ran. 0 for none. */
static gaddr g_touch_player;

/* How many times that player's update ran; the pad lets go of the player when the count stops (the
 * match ended). */
static uint32_t g_touch_updates;

/* The frames with no update before the pad lets go of the player. */
#define TOUCH_IDLE_FRAMES 30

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

/* Returns nonzero when multiplayer player `player` has no hit points left (asked by touch.c). */
int rac3_mp_player_dead(gaddr player);

int rac3_mp_player_dead(gaddr player) {
    return is_dead(player);
}

/* ---- The d-pad in play ----
 * The game reads the d-pad in a match as a second left stick (walking, flips, vehicles), in the
 * weapon quick select and on the respawn map. The port's d-pad shortcuts (chat.cpp) take it only
 * while a local player is in plain play: the match running, not paused, not dead, not choosing
 * where to respawn and with the quick select closed. The game gets no d-pad then. */
#ifdef RAC3_PAL
#define LOCAL_HEROES 0x002FB000u /* mp_local_heroes, the local players in order */
#define MAP_CHOOSING 0x0024C3F8u /* mp_map_choosing: a byte per local player picking a respawn */
#define HUD_WIDGETS 0x00498B10u  /* mp_hud_item_table: 13 widgets */
#else
#define LOCAL_HEROES 0x002FB100u
#define MAP_CHOOSING 0x0024C4F8u
#define HUD_WIDGETS 0x00498BD0u
#endif
#define LOCAL_HERO_SIZE 0x4500u
#define PLAYER_PAUSED 0x2518u /* a byte: its pause menu is up */
#define HUD_WIDGET_SIZE 0x90u
#define HUD_WIDGET_UPDATE 0x34u             /* the update it was given; 0 once it is removed */
#define QUICK_SELECT_WIDGET 8u              /* local player k's quick select is widget 8 + k */
#define MATCH_STATE RAC3_MADDR(0x00241128u) /* the maps' main loop state: 0 while playing */

gaddr rac3_mp_paused_pad(int local) {
    const int overlay = openrac_game_loaded_overlay();

    /* Only a match has the heroes there. */
    if (local < 0 || local >= LOCAL_PLAYERS || overlay < 40 || overlay > 55) {
        return 0;
    }

    const gaddr p = OPENRAC_LDATA(39, LOCAL_HEROES) + (gaddr)local * LOCAL_HERO_SIZE;

    return GREF(uint8_t, p + PLAYER_IS_LOCAL) != 0 && GREF(uint8_t, p + PLAYER_PAUSED) != 0
               ? GREF(gaddr, p + PLAYER_PAD)
               : 0;
}

void rac3_mp_dpad_update(void);

/* Called once a frame (mp_dme.c): sets bit k of openrac_online.dpad for each local player k in
 * plain play. */
void rac3_mp_dpad_update(void) {
    const int overlay = openrac_game_loaded_overlay();
    unsigned free = 0;

    /* Only an online match on a map, while it runs. */
    if (openrac_online.active && openrac_online.match && overlay >= 40 && overlay <= 55
        && GREF(int32_t, MATCH_STATE) == 0) {
        const gaddr heroes = OPENRAC_LDATA(39, LOCAL_HEROES);
        const gaddr widgets = OPENRAC_LDATA(39, HUD_WIDGETS);
        const gaddr choosing = OPENRAC_LDATA(39, MAP_CHOOSING);
        const int locals = mp_net_local_players();

        for (int k = 0; k < locals && k < 2; k++) {
            const gaddr p = heroes + (gaddr)k * LOCAL_HERO_SIZE;
            const gaddr ring = widgets + (QUICK_SELECT_WIDGET + (gaddr)k) * HUD_WIDGET_SIZE;

            /* Any of these needs the d-pad itself. */
            if (GREF(uint8_t, p + PLAYER_IS_LOCAL) != 0 && GREF(uint8_t, p + PLAYER_PAUSED) == 0
                && !is_dead(p) && GREF(uint8_t, choosing + (gaddr)k) == 0
                && GREF(uint32_t, ring + HUD_WIDGET_UPDATE) == 0) {
                free |= 1u << k;
            }
        }
    }

    /* Logged as it changes, with the net log on. */
    if (free != openrac_online.dpad && mp_net_log()) {
        rac3_mp_log("[info] rac3: d-pad in play: %u\n", free);
    }
    openrac_online.dpad = free;
}

/* Notes local player `p`'s update for the on-screen pad: the first local player is kept until its
 * updates stop. */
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

/* ---- Dead jumping and Metropolis's base ----
 * Stock bugs, also worked around by the Horizon Private Server project; the port's own fixes.
 *
 * Game: the hero's update (func_L39_00656F28, src/levels/shared/hero/hero_l39_update_state_mp.c, 39:00656F28, 24,952
 * bytes) is each player's state machine, run every frame. A hero below the map's death height
 * (a global, 0x00248130 on Metropolis) with its base flag (+0x1A15) clear enters the falling
 * death state (0x76). That flag is set for a local player by the base's triggers, and for a
 * remote player copied from its replicated state (func_L39_00666160). The no-input frames (+0x320)
 * hold a player's pad off while they count down (seen in game code).
 *
 * Fixes, for a local player only: a dead one with no input lock gets one just for this
 * call, so it cannot jump or crouch. A longer lock set by the game counts down normally. On
 * Metropolis, the base flag follows the player's height against the death height instead
 * of the base's triggers alone, so a player who falls off the map dies, not teleports into a base.
 *
 * Clients: both change this console's player only, which the other clients learn through the
 * player's own state as always, never from a rule they apply themselves. A remote hero is
 * untouched. The flag reaches the other clients in the state the local player sends (assumed). */
static int fix_player_update(int map, int player, int (*game)(int)) {
    const gaddr p = (gaddr)player;
    int block_input = 0;

    /* The on-screen pad follows a local player, with or without the fixes. */
    if (p != 0 && GREF(uint8_t, p + PLAYER_IS_LOCAL) != 0) {
        touch_player_update(p);
    }

    /* On a switch, 00640738 calls 00622288 to stop the shot. It leaves sequence 0x32
     * running while its layer exists, even after the hand leaves. When the stick eases
     * off, 0065F1A8 can then start state 0x22 with no item. Finish the ordinary stop
     * before that test, leaving the layer to fade in 0062C6A0. */
    if (fixes_on() && p != 0 && GREF(uint8_t, p + PLAYER_FIRING)
        && GREF(int32_t, p + PLAYER_HAND_STATE) != 2
        && GREF(int32_t, p + PLAYER_FIRE_SEQUENCE) == 0x32 && GREF(gaddr, p + PLAYER_FIRE_LAYER)) {
        GREF(uint8_t, p + PLAYER_FIRING) = 0;
        GREF(uint8_t, p + PLAYER_FIRE_LOOP) = 0;
        GREF(int32_t, p + PLAYER_LAYER_FADE) = 1;
    }

    /* The dead player's input lock and the base fix act on this console's own player only. */
    if (fixes_on() && p != 0 && GREF(uint8_t, p + PLAYER_IS_LOCAL) != 0) {
        /* The jump and crouch tests read this as a boolean. Do not extend a real timer. */
        if (is_dead(p) && GREF(int16_t, p + PLAYER_NO_INPUT) == 0) {
            GREF(int16_t, p + PLAYER_NO_INPUT) = 1;
            block_input = 1;
            fixed(FIX_DEAD_JUMPING, map);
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

    const int result = game(player);

    /* A respawn can happen inside the update. Leave any new game-imposed lock alone. */
    if (block_input && GREF(int16_t, p + PLAYER_NO_INPUT) == 1) {
        GREF(int16_t, p + PLAYER_NO_INPUT) = 0;
    }

    return result;
}

/* ---- The flux rifle's muzzle light ----
 * Stock bug, also worked around by the Horizon Private Server project; the port's own fix.
 *
 * Game: the flux rifle's shot (func_L39_0054F4E0, src/levels/shared/weapons/shot_tracer_spawn_mp.c, 39:0054F4E0)
 * adds a red point light at the muzzle (func_L39_0059EA90) and keeps its id at +0x10 of the gadget
 * moby's variables, with a timer of 25 frames at +0x14; the light's expiry deletes it by that id
 * (light_remove, func_L01_00424D88, 39:0059ECB8). A second shot inside the 25 frames overwrote
 * the id of the light still lit, which nothing then deleted (seen in game code).
 *
 * Fix: while the timer is nonzero, the light still lit is deleted and the id cleared before the
 * game's shot runs.
 *
 * Clients: a point light is a lighting effect that no rule reads; it does not change what spawns
 * or simulates. The shot runs on the remote clients too, from the gadget event. */

/* Fires the flux rifle from the gadget moby `moby` (`a1` to `a4` are the game's own arguments),
 * deleting its muzzle light first while one is still lit. */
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

/* ---- The net clock and the room ---- */

/* func_L39_0061CF78 checks Session.clients, including widened slots. The net player's first
 * word is its DME client, shared by split-screen heroes. A departing client can disappear from
 * either list first, so a remote hero needs both membership and a registered game client. */
static int player_present(int map, gaddr player, gaddr net, int (*in_session)(int)) {
    const int client = GREF(int32_t, net);

    if (client < 0 || client >= rac3_mp_wide_slots() || client >= RAC3_ROOM_MAX) {
        return 0;
    }

    const int in_room = rac3_room_player_of(client) != NULL;
    const int session = in_session(client) != 0;

    /* A turret can ask many times per tick. Log the first observation and each membership
     * change seen by gameplay, including which list noticed a departure first. */
    if (mp_net_log()) {
        static struct {
            int map;
            int room;
            int session;
        } last[RAC3_ROOM_MAX];

        if (last[client].map != map || last[client].room != in_room
            || last[client].session != session) {
            last[client].map = map;
            last[client].room = in_room;
            last[client].session = session;
            rac3_mp_log(
                "[info] rac3: hero_membership map=%d client=%d slot=%d room=%d session=%d now=%d\n",
                map,
                client,
                GREF(int32_t, player + PLAYER_SLOT),
                in_room,
                session,
                GREF(int32_t, NET_TIME)
            );
        }
    }

    return in_room && session;
}

/* func_L39_006481F8 (L39_00647A20.c) filters turret, homing and lock-on targets. An empty seat
 * or departed client never qualifies. Keep its local and offline rules. For a remote hero give
 * channel 9 half a second to arrive over the relay. The game reads Session.lastState through
 * slotByClient (both widened by mp_wide.c), independently of PlayerData's lag-out stamp. */
static int fix_state_fresh(int map, int player, int (*game)(int), int (*in_session)(int)) {
    const gaddr p = (gaddr)player;

    if (!fixes_on()) {
        return game(player);
    }

    /* Check the seat even offline, where the game would accept a null pointer. */
    if (p == 0) {
        return 0;
    }

    if (GREF(uint8_t, p + PLAYER_IS_LOCAL) || GREF(int32_t, NET_NO_WAIT)) {
        return 1;
    }

    const gaddr net = GREF(gaddr, p + PLAYER_NET);

    if (!net || !GREF(gaddr, net + NET_PLAYER_DATA) || !player_present(map, p, net, in_session)) {
        return 0;
    }

    if (game(player)) {
        return 1;
    }

    /* This leaf only reads the clock. Shift its cutoff for one comparison and restore it before
     * returning to the caller. That keeps the game's client-to-slot lookup on both discs. */
    const uint32_t now = GREF(uint32_t, NET_TIME);

    GREF(uint32_t, NET_TIME) = now - (MP_RELAY_FRESH_MS - MP_STOCK_FRESH_MS);
    const int fresh = game(player);
    GREF(uint32_t, NET_TIME) = now;

    if (fresh) {
        fixed(FIX_TURRET_DELAY, map);
    }

    return fresh;
}

/* func_L39_00666160 (L39_00665C18.c) applies a remote hero's replicated state. After 30 s
 * a stamp over 7.2 s old sets the lag-out bit at +0x4D84, which stops a turret with that rider.
 * Tolerate a delayed member only while the room and game still list it. Restore the real stamp
 * after the test so a departure can take the game's lag-out path immediately. */
static int fix_net_apply(int map, int player, int (*game)(int), int (*in_session)(int)) {
    if (!fixes_on()) {
        return game(player);
    }

    const gaddr net = player ? GREF(gaddr, (gaddr)player + PLAYER_NET) : 0;

    /* A partially detached hero has no net player for the game's first dereference. */
    if (!net) {
        return 0;
    }

    const gaddr data = GREF(gaddr, net + NET_PLAYER_DATA);
    const int32_t oldest = GREF(int32_t, NET_TIME) - MP_LAG_OUT_MS;

    if (!data || GREF(int32_t, data + NET_DATA_RECEIVED) >= oldest || GREF(int32_t, NET_NO_WAIT)
        || !player_present(map, (gaddr)player, net, in_session)) {
        return game(player);
    }

    const int32_t stamp = GREF(int32_t, data + NET_DATA_RECEIVED);
    GREF(int32_t, data + NET_DATA_RECEIVED) = oldest;
    const int result = game(player);

    /* Keep a newer stamp if the game supplied one. */
    if (GREF(int32_t, data + NET_DATA_RECEIVED) == oldest) {
        GREF(int32_t, data + NET_DATA_RECEIVED) = stamp;
    }

    fixed(FIX_LAG_OUT, map);
    return result;
}

/* Stalling on a silent host.
 *
 * Game: the local player's update (func_L39_0065F4B8, src/levels/shared/hero/hero_attack_input_mp.c,
 * 39:0065F4B8) also sends the player's state to the others (the DME message at D_L39_002405CC).
 * With two players or more, no `offline` mode, more than 25 s into the match and the host not
 * heard for 3 s (Session.lastStream, NET_HOST_HEARD), it stalls the player: no input
 * (+0x320 set to 2), the "waiting for response" message (0x18D2) shown, and the game's own host
 * handling expected to drop a host that left (seen in game code).
 *
 * Fix: for the length of the update, the host's last-heard time is held at 3 s of net time ago at
 * most, so the stall test fails, and put back after it unless the update itself moved it.
 *
 * Clients: this changes this console's player only. The others see a player that keeps sending
 * its state, which is the stock behaviour for a player that is not stalled. */

static void droid_handovers_due(int map);
static int removed_delay(gaddr pad);

/* Runs the local player's update with the host taken as heard 3 s ago at most, so it does not
 * stall. `player` is the local hero struct; the result is the game's. */
static float fix_local_update(int map, int player, float (*game)(int)) {
    /* The test-only probe (OPENRAC_RAC3_MP_PROBE) looks at the net's state before the update. */
    rac3_mp_probe_tick(map, player);

    /* Before the frame's unit updates (func_L39_0061CC70 runs the players first). */
    droid_handovers_due(map);

    /* With the fixes off the game's own code runs. */
    if (!fixes_on()) {
        return game(player);
    }

    const int32_t heard = GREF(int32_t, NET_HOST_HEARD);
    const int32_t oldest = GREF(int32_t, NET_TIME) - MP_HOST_SILENT_MS;

    const int silent =
        heard < oldest && GREF(int32_t, NET_NO_WAIT) == 0 && GREF(int32_t, NET_PLAYERS) >= 2;

    /* The host's last-heard time is moved up for the update's test only. */
    if (silent) {
        GREF(int32_t, NET_HOST_HEARD) = oldest;
    }

    rac3_mp_playback_own_begin((gaddr)player, removed_delay(GREF(gaddr, player + PLAYER_PAD)));
    const float result = game(player);
    rac3_mp_playback_own_end();

    /* Put back, unless the update heard from the host meanwhile. */
    if (silent && GREF(int32_t, NET_HOST_HEARD) == oldest) {
        GREF(int32_t, NET_HOST_HEARD) = heard;
        fixed(FIX_HOST_STALL, map);
    }

    return result;
}

/* ---- Channel 7 units ----
 * func_L39_0066C110 (L39_0066C038.c) runs on local sends too. The first six words of each
 * receive node are the message header. func_L39_0066B700 initializes two pools of 100 nodes
 * and clears the pending head on every map load. The head's address varies by map and disc. */
#define FIRST_FIX_MAP 40
#define LAST_FIX_MAP 55
#define UNIT_NODES 100
#define UNIT_SENDER 0x04u
#define UNIT_TYPE 0x08u
#define UNIT_UID 0x0Cu
#define UNIT_TIME 0x10u
#define UNIT_CLASS 0x14u
#define UNIT_NEXT 0x84u
#define UNIT_REGISTRATION_MS 5000 /* one Ranger respawn interval */
#define MOBY_UNIT 0x90u
#define MOBY_OCLASS 0xAAu
#define UNIT_ACTIVE 0x31u
#define UNIT_OWNER 0x3Cu

/* Only func_L39_0066C110 calls func_L39_0066C370. Capture its actual list argument on a
 * successful allocation. This avoids copying overlay addresses or maintaining a second queue. */
static gaddr g_receive_head;
static gaddr g_pending_heads[LAST_FIX_MAP - FIRST_FIX_MAP + 1];

/* A zero return means the receive pool is exhausted and the message was not linked. */
static int fix_unit_allocate(int head, int (*game)(int)) {
    const int node = game(head);

    g_receive_head = node ? (gaddr)head : 0;
    return node;
}

/* Count drops at the game's receive pool separately from drops at the relay. */
static void log_unit_drop(int map, gaddr msg, const char* reason) {
    if (mp_net_log()) {
        rac3_mp_log(
            "[warning] rac3: unit_drop map=%d uid=%08x kind=%d type=%04x owner=%d "
            "stamp=%d now=%d reason=%s\n",
            map,
            GREF(uint32_t, msg + UNIT_UID),
            GREF(int32_t, msg + UNIT_TYPE),
            GREF(uint32_t, msg + UNIT_CLASS),
            GREF(int32_t, msg + UNIT_SENDER),
            GREF(int32_t, msg + UNIT_TIME),
            GREF(int32_t, NET_TIME),
            reason
        );
    }
}

/* ---- The Shock Droid's hand-over to its target ----
 *
 * Game: a Shock Droid's update (func_L40_003F4080, src/levels/shared/vehicles/water_plane_draw.c) applies its
 * owner's type-1 message with sub-state 1 (attack; data word 0 the target's UID) on every console
 * at the message's time. It looks for the target among this console's local players
 * (func_L39_0061BF38(i) for i < 4, the hero structs D_L39_002FB000 that func_L39_0061CC70 updates
 * as local) and, when one matches, takes the droid: kind byte (+0x30) set, owner (+0x3C) this
 * client, claim time (+0x40) the message's (func_L40_0053F038). The branch after that loop that
 * tells every other console the new owner (func_L40_0053F068 with the target's client, the same
 * call the Ranger and the Ball Bot make for their type-5 hand-over) tests `i == 8` after a loop
 * that ends at 4, so it never runs. The target's console then owns the droid while every other
 * console, its old owner included, keeps the old owner: two consoles run its think and send its
 * updates and its destroy, and the probe saw owner 3 on one console and 0 on the others for up to
 * 175 s. After a departure the others' claims (func_L39_0066C5B0) and the double destroy follow
 * from the same split.
 *
 * Fix: on every console but the target's, the unreachable branch is done at the message's time:
 * kind byte 0, owner the target's client, claim time the message's (func_L40_0053F068's writes).
 * The target's console still takes the droid through the game's own code. Messages are seen as
 * they arrive (func_L39_0066C110, the sender's own included) and applied before the frame's unit
 * updates once due, as the droid's update applies its message.
 *
 * Clients: every console ends with the same single owner, the attacked player's console. */
#define SHOCK_DROID_CLASS 0x1A1B
#define DROID_ATTACK 1         /* a type-1 message's sub-state: attack, data word 0 the target */
#define UNIT_DATA 0x18u        /* a message's first data word */
#define UNIT_KIND 0x30u        /* a unit entry's kind byte: this console runs its think */
#define UNIT_CLAIM_TIME 0x40u  /* a unit entry's claim time */
#define UNIT_MOBY 0x1Cu        /* a unit entry's moby */
#define HERO_UID 0x0u          /* a hero struct's UID */
#define NET_PLAYER_CLIENT 0x0u /* a NetPlayer's DME client */
#define HANDOVER_MAX 16
#define HANDOVER_SLOTS 24 /* settings slots looked through for the target (RAC3_ROOM_MAX) */

/* Hand-overs seen and not yet due: the unit entry, its UID, the new owner and the time. */
static struct {
    gaddr unit;
    int32_t uid, client, time;
    int map;
} g_handovers[HANDOVER_MAX];

static int g_handover_count;

/* Notes the hand-over a Shock Droid attack message makes on this console (see above). */
static void droid_handover_seen(int map, gaddr msg, int (*find_unit)(int)) {
    if (!fixes_on() || GREF(int32_t, msg + UNIT_TYPE) != 1
        || GREF(int32_t, msg + UNIT_CLASS) != DROID_ATTACK) {
        return;
    }
    const int32_t uid = GREF(int32_t, msg + UNIT_UID);
    const gaddr unit = (gaddr)find_unit(uid);
    const gaddr moby = unit ? GREF(gaddr, unit + UNIT_MOBY) : 0;
    const int32_t target = GREF(int32_t, msg + UNIT_DATA);
    if (!moby || GREF(uint16_t, moby + MOBY_OCLASS) != SHOCK_DROID_CLASS || target == -1) {
        return;
    }
    for (int slot = 0; slot < HANDOVER_SLOTS; slot++) {
        const gaddr hero = rac3_mp_wide_hero(slot);
        if (!hero || GREF(int32_t, hero + HERO_UID) != target) {
            continue;
        }
        const gaddr net = GREF(gaddr, hero + PLAYER_NET);
        /* The target's own console takes the droid in the game's code. */
        if (!net || GREF(uint8_t, hero + PLAYER_IS_LOCAL)) {
            return;
        }
        if (g_handover_count < HANDOVER_MAX) {
            g_handovers[g_handover_count].unit = unit;
            g_handovers[g_handover_count].uid = uid;
            g_handovers[g_handover_count].client = GREF(int32_t, net + NET_PLAYER_CLIENT);
            g_handovers[g_handover_count].time = GREF(int32_t, msg + UNIT_TIME);
            g_handovers[g_handover_count].map = map;
            g_handover_count++;
        }
        return;
    }
}

/* Applies the hand-overs that are due: func_L40_0053F068's writes, for a unit still the same. */
static void droid_handovers_due(int map) {
    const int32_t now = GREF(int32_t, NET_TIME);
    int kept = 0;
    for (int i = 0; i < g_handover_count; i++) {
        const gaddr unit = g_handovers[i].unit;
        if (g_handovers[i].map != map) {
            continue; /* another map's: dropped */
        }
        if (g_handovers[i].time > now) {
            g_handovers[kept++] = g_handovers[i];
            continue;
        }
        if (GREF(int32_t, unit) == g_handovers[i].uid && GREF(uint8_t, unit + UNIT_ACTIVE) == 1) {
            GREF(int32_t, unit + UNIT_CLAIM_TIME) = g_handovers[i].time;
            GREF(int32_t, unit + UNIT_OWNER) = g_handovers[i].client;
            GREF(uint8_t, unit + UNIT_KIND) = 0;
            fixed(FIX_DROID_HANDOVER, map);
        }
    }
    g_handover_count = kept;
}

/* func_L39_0066C110 allocates on the pending list for creates of unknown units. A duplicate
 * for a known uid goes to its private inbox instead. Remember only the former list's address. */
static int fix_unit_receive(
    int map,
    int a0,
    int a1,
    int a2,
    int message,
    int (*game)(int, int, int, int),
    int (*find_unit)(int),
    int (*find_class)(int)
) {
    const gaddr msg = (gaddr)message;
    const int type = GREF(int32_t, msg + UNIT_TYPE);
    g_receive_head = 0;
    const int result = game(a0, a1, a2, message);

    droid_handover_seen(map, msg, find_unit);

    if (type == 0 && g_receive_head && !find_unit(GREF(int32_t, msg + UNIT_UID))) {
        g_pending_heads[map - FIRST_FIX_MAP] = g_receive_head;

        /* Log once on receipt, not every frame while registration is pending. */
        if (mp_net_log() && find_class(GREF(int32_t, msg + UNIT_CLASS)) < 0) {
            rac3_mp_log(
                "[info] rac3: unit_wait map=%d uid=%08x type=%04x owner=%d stamp=%d now=%d\n",
                map,
                GREF(uint32_t, msg + UNIT_UID),
                GREF(uint32_t, msg + UNIT_CLASS),
                GREF(int32_t, msg + UNIT_SENDER),
                GREF(int32_t, msg + UNIT_TIME),
                GREF(int32_t, NET_TIME)
            );
        }
    }

    /* Claims run immediately. A destroy without a unit cancels a pending create. */
    if (!g_receive_head && mp_net_log() && type != 6) {
        if (type == 0 || type == 3 || find_unit(GREF(int32_t, msg + UNIT_UID))) {
            log_unit_drop(map, msg, "pool");
        } else if (type != 2) {
            log_unit_drop(map, msg, "unknown_unit");
        }
    }

    return result;
}

/* func_L39_0066BBB8 (L39_0066BB58.c) retries the same node forever on a failed class
 * lookup. Spawners register on their first update, so let a late one catch up. Give only
 * those due creates the switch's skip case for this pass. Restore them before returning so
 * func_L39_0066BB58 can still cancel them. A disabled class cannot hold pool space forever.
 * func_L39_0066C3C8 unlinks an expired node, recycles it and returns the original successor. */
static int fix_unit_pending(
    int map, int (*game)(void), int (*find_class)(int), int (*release)(int, int)
) {
    const gaddr head = g_pending_heads[map - FIRST_FIX_MAP];

    if (!fixes_on() || !head || !GREF(gaddr, head)) {
        return game();
    }

    const int now = GREF(int32_t, NET_TIME);
    gaddr deferred[UNIT_NODES];
    int count = 0;
    gaddr node = GREF(gaddr, head);

    while (node) {
        const int stamp = GREF(int32_t, node + UNIT_TIME);
        const int type = GREF(int32_t, node + UNIT_CLASS);

        /* Class zero matches unused table entries, which have no create callback. */
        if (GREF(int32_t, node + UNIT_TYPE) == 0 && stamp <= now
            && (!type || find_class(type) < 0)) {
            if ((int64_t)now - stamp >= UNIT_REGISTRATION_MS || !type) {
                log_unit_drop(map, node, "unregistered");
                node = (gaddr)release((int)node, (int)head);
                continue;
            }

            deferred[count++] = node;
            GREF(int32_t, node + UNIT_TYPE) = -1;
        }

        node = GREF(gaddr, node + UNIT_NEXT);
    }

    const int result = game();

    while (count) {
        GREF(int32_t, deferred[--count] + UNIT_TYPE) = 0;
    }

    return result;
}

/* func_L39_0066BBB8 unlinks the create only after the callback, so the diagnostic can
 * report the sender's scheduled time alongside the local attach time. */
static int create_stamp(int map, int uid) {
    const gaddr head = g_pending_heads[map - FIRST_FIX_MAP];
    gaddr node = head ? GREF(gaddr, head) : 0;

    while (node) {
        if (!GREF(int32_t, node + UNIT_TYPE) && GREF(int32_t, node + UNIT_UID) == uid) {
            return GREF(int32_t, node + UNIT_TIME);
        }

        node = GREF(gaddr, node + UNIT_NEXT);
    }

    return -1;
}

/* ---- Shared unit movement ----
 * func_L39_0066BE40 runs think on the owner and update on every console. The Ranger's
 * path choices and the Shock Droid spawner's offsets come from think. Replica draws for
 * idle animations (0040CEF8, 003EFD50), beam offsets (00421C08, 003F47B0 state 4) and
 * particles can stay local. The droid's hover and the Ball Bot's state timers affect play. */
#define SHOCK_DROID 0x1A1B
#define BALL_BOT 0x109A
#define DROID_PHASE 0x234u
#define UNIT_COUNT 50u
#define UNIT_STRIDE 0x44u

struct unit_random {
    uint32_t seed;
    int phase_pending;
};

/* func_L40_0053F570 allocates from one contiguous array of 50 GuberUnits. Dividing by the
 * stride and reducing modulo 50 gives each live entry a distinct local storage slot, even
 * when the base differs by map. Neither the slot nor any local address enters the seed. */
static struct unit_random* unit_random_for(gaddr moby) {
    static struct unit_random draws[UNIT_COUNT];
    const gaddr unit = GREF(gaddr, moby + MOBY_UNIT);

    return &draws[(unit / UNIT_STRIDE) % UNIT_COUNT];
}

/* func_0019D510's 15-bit draw on a private stream. Gameplay still consumes each stock random
 * draw, so these choices neither reseed the console nor depend on other units' update order. */
static int unit_draw(struct unit_random* random) {
    random->seed = random->seed * 0x343FDu + 0x269EC3u;
    return (int)((random->seed >> 16) & 0x7FFFu);
}

/* func_L40_003F47B0 state 0 initializes the phase with func_L39_005B44C8. Replace it just
 * before func_L40_003F52E0 advances it and computes vertical velocity (+0x2B8) for the first
 * time. The game's angle distribution, movement step, collisions and later ticks are intact. */
static void fix_droid_motion(int map, gaddr moby, void (*game)(gaddr)) {
    if (!fixes_on() || GREF(int32_t, NET_NO_WAIT)) {
        game(moby);
        return;
    }

    struct unit_random* random = unit_random_for(moby);

    if (random->phase_pending) {
        const gaddr vars = GREF(gaddr, moby + MOBY_VARS);
        const int draw = unit_draw(random);

        random->phase_pending = 0;
        GREF(float, vars + DROID_PHASE) = (float)(draw - 0x4000) * 3.1415927f * 0.00006103515625f;

        if (mp_net_log()) {
            const gaddr unit = GREF(gaddr, moby + MOBY_UNIT);

            rac3_mp_log(
                "[info] rac3: droid_phase map=%d uid=%08x draw=%d now=%d\n",
                map,
                GREF(uint32_t, unit),
                draw,
                GREF(int32_t, NET_TIME)
            );
        }
    }

    game(moby);
}

/* The Ball Bot whose timer is being reset, or zero outside its online update. */
static gaddr g_ball_bot;

/* func_L40_003EC320 calls func_L39_005B43C8 only for the two state timer resets. Limit the
 * override to this unit's update so other users of the range helper keep their own draws. */
static void fix_ball_update(gaddr moby, void (*game)(gaddr)) {
    const gaddr outer = g_ball_bot;

    g_ball_bot = fixes_on() && !GREF(int32_t, NET_NO_WAIT) ? moby : 0;
    game(moby);
    g_ball_bot = outer;
}

/* func_L39_005B43C8 draws an inclusive range. The PAL60 patches align the 300-frame test
 * with NTSC-U but leave the integer (n * 5 + 2) / 6 store at Ball Bot variables +0x250. Supply
 * its inverse on PAL so both builds store the drawn 60 Hz ticks before the same decrement. */
static int fix_ball_timer(int map, int low, int high, int (*game)(int, int)) {
    const int local = game(low, high);

    if (!g_ball_bot || high != 600 || (low != 480 && low != 580)) {
        return local;
    }

    const int ticks = low + unit_draw(unit_random_for(g_ball_bot)) % (high - low + 1);

    if (mp_net_log()) {
        const gaddr unit = GREF(gaddr, g_ball_bot + MOBY_UNIT);

        rac3_mp_log(
            "[info] rac3: ball_timer map=%d uid=%08x low=%d ticks=%d now=%d\n",
            map,
            GREF(uint32_t, unit),
            low,
            ticks,
            GREF(int32_t, NET_TIME)
        );
    }

#ifdef RAC3_PAL
    return (ticks * 6 + 2) / 5;
#else
    return ticks;
#endif
}

/* func_L40_0053F570 receives the decoded index from each class's create callback. The index
 * sits at different message offsets for Rangers, Ball Bots and 0x109D. Log the requested
 * class and the actual moby's +0xAA here so mixed discs can compare successful attachments. */
static gaddr fix_unit_attach(
    int map,
    int type,
    int uid,
    int owner,
    int local,
    gaddr index,
    gaddr (*game)(int, int, int, int, gaddr)
) {
    const gaddr moby = game(type, uid, owner, local, index);

    const int synced = moby && (type == SHOCK_DROID || type == BALL_BOT) && fixes_on()
                       && !GREF(int32_t, NET_NO_WAIT);
    const int stamp = synced || mp_net_log() ? create_stamp(map, uid) : -1;

    /* The uid includes the creating client. Fold the high bits down before the first draw
     * and use the shared create time, never the local frame of attachment. Reuse resets it. */
    if (synced) {
        struct unit_random* random = unit_random_for(moby);
        const uint32_t seed = (uint32_t)uid ^ (uint32_t)stamp;

        random->seed = seed ^ (seed >> 16) ^ ((uint32_t)type << 8);
        random->phase_pending = type == SHOCK_DROID;
        unit_draw(random); /* mix adjacent uids before using the first value */
    }

    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: %s map=%d index=%d type=%04x actual=%04x uid=%08x owner=%d stamp=%d "
            "now=%d\n",
            moby ? "unit_spawn" : "unit_drop reason=attach",
            map,
            (int)index,
            (unsigned)type,
            moby ? GREF(uint16_t, moby + MOBY_OCLASS) : 0,
            (unsigned)uid,
            owner,
            stamp,
            GREF(int32_t, NET_TIME)
        );
    }

    return moby;
}

/* func_L40_0053F6E0 can fail to get a send node and return with the unit still active.
 * Log a destroy only when the game actually retires the entry. */
static void fix_unit_destroy(int map, gaddr moby, void (*game)(gaddr)) {
    const gaddr unit = mp_net_log() ? GREF(gaddr, moby + MOBY_UNIT) : 0;
    const int active = unit && GREF(uint8_t, unit + UNIT_ACTIVE);

    game(moby);

    if (active) {
        rac3_mp_log(
            "[info] rac3: %s map=%d uid=%08x owner=%d now=%d\n",
            GREF(uint8_t, unit + UNIT_ACTIVE) ? "unit_drop reason=destroy_pool" : "unit_destroy",
            map,
            GREF(uint32_t, unit),
            GREF(int32_t, unit + UNIT_OWNER),
            GREF(int32_t, NET_TIME)
        );
    }
}

/* ---- Gadget event enqueue ---- */

/* func_L39_00661A40 sets the delay once per local pad at construction. Remember the requested
 * delays even though the sample reader uses the current tick. Keep the most
 * recent four calls, newest first, so reusing a pad next match replaces its old delay. */
static struct {
    gaddr pad;
    int ticks;
    int removed; /* the ticks taken away: all or none */
} g_pad_delays[LOCAL_PLAYERS];

/* The constructor's lead goes into the stamp of an online shot's message. func_L39_00672DD8 does its
 * own frame-to-ms conversion and weapon callback. */
static int event_delay(gaddr pad) {
    for (int i = 0; i < LOCAL_PLAYERS; i++) {
        if (g_pad_delays[i].pad == pad) {
            return g_pad_delays[i].ticks;
        }
    }

    return 0;
}

/* The ticks of input delay taken away from a local pad. */
static int removed_delay(gaddr pad) {
    for (int i = 0; i < LOCAL_PLAYERS; i++) {
        if (g_pad_delays[i].pad == pad) {
            return g_pad_delays[i].removed;
        }
    }

    return 0;
}

/* func_L39_00672DD8 overwrites the predecessor's next pointer without linking the old tail.
 * Tied or out-of-order stamps can orphan entries forever, exhausting the ten slots. Splice the
 * new node into the intact old list, keeping arrival order for ties (start before stop). */
static void insert_gadget_event(gaddr box, gaddr event) {
    const int32_t stamp = GREF(int32_t, event + GADGET_EVENT_TIME);
    gaddr link = box + GADGET_HEAD;
    gaddr next = GREF(gaddr, link);

    while (next && GREF(int32_t, next + GADGET_EVENT_TIME) <= stamp) {
        link = next + GADGET_NEXT;
        next = GREF(gaddr, link);
    }

    GREF(gaddr, event + GADGET_NEXT) = next;
    GREF(gaddr, link) = event;
}

/* func_L39_00672DD8 (L39_00672828.c) stamps local events with net time plus the pad delay.
 * func_L39_00677A20 passes the sender's stamp back here on the other consoles. They already
 * share DME's server clock. Preserve even late stamps for ordering and func_L39_00672C30's
 * expiry check, only a little sooner in the queue. Only a remote -1 (the local sentinel) or an implausible future stamp could
 * block playback. Keep the incoming message intact and correct just the queued copy. */
static float fix_gadget_event(
    int map,
    int gadgets,
    int type,
    int time,
    int gadget,
    int slot,
    int message,
    float (*game)(int, int, int, int, int, int)
) {
    const gaddr box = (gaddr)gadgets;
    const gaddr player = GREF(gaddr, box + GADGET_PLAYER);
    const int32_t now = GREF(int32_t, NET_TIME);
    const int logging = mp_net_log();
    const gaddr net = logging && player ? GREF(gaddr, player + PLAYER_NET) : 0;
    const int client = net ? GREF(int32_t, net) : -1;

    /* The native queue drops a full-box event before the local send or remote copy. */
    if (GREF(uint8_t, box + GADGET_COUNT) >= GADGET_CAPACITY) {
        if (logging) {
            rac3_mp_log(
                "[warning] rac3: gadget_drop map=%d client=%d slot=%d gadget=%d type=%d "
                "stamp=%d now=%d reason=full\n",
                map,
                client,
                player ? GREF(int32_t, player + PLAYER_SLOT) : -1,
                gadget,
                type,
                time,
                now
            );
        }

        return game(gadgets, type, time, gadget, slot, message);
    }

    if (!fixes_on()) {
        const float result = game(gadgets, type, time, gadget, slot, message);
        if (message && type == 8) {
            mp_fairplay_fire(player, gadget, (uint32_t)time);
        }
        return result;
    }

    if (message && (time == -1 || (int64_t)time - now > MP_MAX_EVENT_LEAD_MS)) {
        if (logging) {
            rac3_mp_log(
                "[warning] rac3: gadget_clamp map=%d client=%d slot=%d type=%d stamp=%d now=%d\n",
                map,
                client,
                GREF(int32_t, player + PLAYER_SLOT),
                type,
                time,
                now
            );
        }

        time = now;
        fixed(FIX_GADGET_EVENT_TIME, map);
    }

    const gaddr pad = !message && time == -1 && !GREF(int32_t, NET_NO_WAIT)
                          ? GREF(gaddr, player + PLAYER_PAD)
                          : 0;
    const int lead = pad && !GREF(int32_t, pad + PAD_DELAY) ? event_delay(pad) : 0;

    if (lead > 0) {
        GREF(int32_t, pad + PAD_DELAY) = lead;
    }

    /* Allocation scans the ten slot bytes, independent of the list. Give the game an empty
     * head so its insert yields exactly the new node, with the final weapon-specific stamp. */
    const gaddr head = GREF(gaddr, box + GADGET_HEAD);
    GREF(gaddr, box + GADGET_HEAD) = 0;
    const float result = game(gadgets, type, time, gadget, slot, message);
    const gaddr event = GREF(gaddr, box + GADGET_HEAD);
    GREF(gaddr, box + GADGET_HEAD) = head;

    if (lead > 0) {
        GREF(int32_t, pad + PAD_DELAY) = 0;
    }

    if (event) {
        if (message) {
            /* The stamp is five ticks after the press, but the others see the press after about two
             * on a good line. A shot that waited for its stamp would leave a body that moved on. */
            GREF(int32_t, event + GADGET_MESSAGE + GADGET_EVENT_TIME) = time;
            GREF(int32_t, event + GADGET_EVENT_TIME) = time - SHOT_EARLY_MS;
        } else if (lead > 0 && GREF(int32_t, event + GADGET_EVENT_TIME) > now) {
            /* The player's own weapon acts at the press. The message keeps the stamp it was sent
             * with, so the other consoles still play the shot in step with this player's body. */
            GREF(int32_t, event + GADGET_EVENT_TIME) = now;
        }

        insert_gadget_event(box, event);
        if (message && type == 8) {
            mp_fairplay_fire(
                player, GREF(int16_t, event), GREF(uint32_t, event + GADGET_EVENT_TIME)
            );
        }

        /* Compare the final stamp after the weapon callback with each replica's copy. */
        if (logging && !GREF(int32_t, NET_NO_WAIT)) {
            rac3_mp_log(
                "[info] rac3: gadget_enqueue map=%d client=%d slot=%d gadget=%d type=%d "
                "remote=%d stamp=%d now=%d\n",
                map,
                client,
                GREF(int32_t, player + PLAYER_SLOT),
                GREF(int16_t, event),
                type,
                message != 0,
                GREF(int32_t, event + GADGET_MESSAGE + GADGET_EVENT_TIME),
                now
            );
        }
    }

    return result;
}

/* ---- The end of a match in a room of more than 8 players ----
 * Game: each map's end routine (func_L39_00670D90, src/levels/shared/network/mp_kill_feed_add.c, 39:00670D90)
 * is given the reason the match ended. It clears the results block (D_001FD7E8, 0x82C bytes) and
 * fills it for the game's eight slots: the names, the teams, each player's scores, the match time
 * and the winner (seen in game code).
 *
 * Fix: in a wide room the port's wrap then fills slots 8 and up (host/mp_wide.c, from the port's
 * companions of the settings and the game-mode struct) and names the winner again over every
 * slot. A room of 8 is the game's own.
 *
 * Clients: the block is local to each client and is read by the results screen only. */
static int fix_end_results(int reason, int (*game)(int), int (*profile_reset)(int)) {
    const int result = game(reason);

    rac3_mp_wide_end_results(reason, profile_reset);
    return result;
}

/* ---- The camera's first frame: the head point from an empty camera matrix ----
 * Game: the head point's update (func_L39_00646B98, src/levels/shared/hero/hero_eye_height_set_mp.c, 39:00646B98;
 * map 48's copy is 0x0050C348) is called by the spawn (0x005271F0 in map 48) and computes the head
 * point the camera follows, player +0x1180 = position + up * height, with up the third row of the
 * matrix that +0x1288 names (seen in game code).
 *
 * A local player's matrix is its camera matrix (+0x1100), which only the player's camera update
 * (0x0050A4B8) fills, and that does not run before the match starts: up is zero and the head point
 * is the feet. On the first gameplay frame the focus body starts from it, the camera is placed
 * there, and in Aquatos Sewers (48) the feet are under a puddle's surface: the camera's underwater
 * flag is set and never cleared, the picture stays blue.
 *
 * Fix: while the camera matrix is still empty, the head point is taken from the moby's own matrix
 * (+0x20), as the game does for a player without a camera.
 *
 * Clients: it changes this console's player only, and only for the frames before its camera matrix
 * is filled. A remote player's head point already follows its moby's matrix, so the test
 * leaves it alone. Who else reads the head point is unknown (assumed: the camera). */

/* The pointer to the matrix whose third row is up: the moby's (+0x20) or the camera's (+0x1100). */
#define PLAYER_HEAD_MATRIX 0x1288u

/* The camera matrix and the moby's matrix, in the player's struct. */
#define PLAYER_CAMERA_MATRIX 0x1100u
#define PLAYER_MOBY_MATRIX 0x20u

/* Works out the head point of the player `player`; while the camera matrix is still empty, from the
 * moby's matrix instead. */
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

/* Returns nonzero when the game fix `key` (port/game/rac3/differences.json) is on, which needs the
 * fixes on too. `flag` caches the switch's address, looked up on the first call. */
static int game_fix_on(const unsigned char** flag, const char* key) {
    /* The switch is looked up on first use. */
    if (*flag == NULL) {
        *flag = openrac_game_fix(key);
    }

    return fixes_on() && **flag != 0;
}

/* func_L39_005C2FA8 (L39_005C2F48.c) sets pad +0x568 to five samples, or two with three
 * or four local heroes. Zero hands the game each pad sample at once.
 * Save the original for online event scheduling, which uses the same word. */
static int fix_pad_delay(int map, int pad, int delay, int (*game)(int, int)) {
    for (int i = LOCAL_PLAYERS - 1; i > 0; i--) {
        g_pad_delays[i] = g_pad_delays[i - 1];
    }

    g_pad_delays[0].pad = (gaddr)pad;
    g_pad_delays[0].ticks = delay;
    g_pad_delays[0].removed = 0;

    if (delay > 0 && fixes_on()) {
        g_pad_delays[0].removed = delay;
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
 * once; around each steer the three steps are three times as large, put back after it.
 *
 * Game: the steer is func_L39_00595C18 (src/levels/shared/camera/fps_cam_update_mp.c, 39:00595C18). The fix
 * is the player's own game fix (fix_mp_camera_ease), for every local camera alike.
 *
 * Clients: this console's own camera. What the player aims at follows from the camera, and the
 * player's own state carries that to the others as it always did. */
#define CAMERA_YAW_STEP_FULL 0x50u /* a float: the yaw rate's step at full tilt */
#define CAMERA_YAW_STEP 0x54u      /* a float: below full tilt, times |x| */
#define CAMERA_PITCH_STEP 0x6Cu    /* a float: the pitch rate's step, times |y| */

#define CAMERA_FLAGS 0xE0u   /* the body's flags, 16 bits */
#define CAMERA_NO_PULL 0x20u /* no pull towards the target while a stick is moved */

/* How many times larger the three steps are made: the ease-in takes a third of the ticks. */
#define CAMERA_EASE 3.0f

/* Puts the body's own no-pull flag, from its `flags` before the steer, back into the body `b`. */
static void restore_pull(gaddr b, uint16_t flags) {
    const uint16_t now = GREF(uint16_t, b + CAMERA_FLAGS);

    GREF(uint16_t, b + CAMERA_FLAGS) =
        (uint16_t)((now & ~CAMERA_NO_PULL) | (flags & CAMERA_NO_PULL));
}

/* Runs the camera's steer by the right stick (`body` is the camera's body, `pad` the player's pad,
 * `mode` the camera mode, `dt` the frame's scale) with its three steps made three times as large,
 * put back after it. Before the steer, the first local player's camera is offered to the mouse's
 * hook (mouse_cameras.h). While that player aims with the mouse, the steer leaves out the pull that
 * keeps a walking player's view on a target: it would move the view against the hand. */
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

    /* No body: the game's own steer. */
    if (b == 0) {
        return game(body, pad, pos, target, up, mode, dt);
    }

    const uint16_t flags = GREF(uint16_t, b + CAMERA_FLAGS);

    /* The first local player's camera (its pad, the keyboard and mouse's): the mouse turns it
     * first, as in single player (mouse_cameras.h). */
    if (g_touch_player != 0 && (gaddr)pad == GREF(gaddr, g_touch_player + PLAYER_PAD)
        && openrac_rac3_mp_steer(b, mode)) {
        GREF(uint16_t, b + CAMERA_FLAGS) = flags | CAMERA_NO_PULL;
    }

    /* The fix off: the game's own steps. */
    if (!game_fix_on(&fix, "fix_mp_camera_ease")) {
        const int result = game(body, pad, pos, target, up, mode, dt);

        restore_pull(b, flags);
        return result;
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
    restore_pull(b, flags);
    fixed(FIX_CAMERA_EASE, map);

    return result;
}

/* ---- The mouse in third person ----
 * Game: the follow camera of third person reads the right stick in a map's copy of
 * func_L39_0056DF80 (src/levels/shared/camera/camera_read_look_input_mp.c, 39:0056DF80), which puts the two values (the
 * turn and the tilt) at `x` and `y`, flipped by the player's inverted settings. The camera's steer
 * does not run in that mode (seen in game code).
 *
 * Hook: after the game's read, the first local player's camera goes to the mouse's hook
 * (mouse_cameras.h), which overwrites the two values. Each local screen's camera has an entry
 * (0x460 bytes; level 39's global, each map's own copy) with the axis its arm turns about at +0x20,
 * the pad it reads at +0x224 and, in the camera, its screen at +0x94.
 *
 * Clients: this console's camera only. */
#define CAMERA_ENTRIES RAC3_LADDR(39, 0x0024DEE0u)
#define CAMERA_ENTRY_SIZE 0x460u
#define CAMERA_ENTRY_AXIS 0x20u
#define CAMERA_ENTRY_PAD 0x224u
#define CAMERA_SCREEN 0x94u
#define CAMERA_SCREENS 4 /* a local screen a local player */

/* Hands the follow camera `camera`, whose stick values are at `x` and `y`, to the mouse when it is
 * the first local player's. */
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
 * next time the game saves the profiles (the profile editor's save).
 *
 * Game: the functions are func_L39_006B6C48 (src/levels/39_multiplayer_menu/network/mp_private_message_set_title.c, the
 * new profile), func_L39_0059A660 (L39_0059A5F8.c, the profile given to a local player),
 * func_L39_006AE3D8 (L39_006AE3D8.c, the local setup),
 * func_L39_005E9B28 (src/levels/shared/camera/camera_options_screen_update.c, the camera page's update) and
 * func_L39_005EAE70 (src/levels/shared/camera/camera_options_handle_input.c, its commit) (seen in game code). The fix
 * is the player's own game fix (fix_mp_camera_profile).
 *
 * Clients: this console's profiles and camera settings only; no rule of the match reads them. */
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

/* Each local player's profile index, -1 for none (a guest). */
static int g_local_profile[LOCAL_PLAYERS] = {-1, -1, -1, -1};

/* Whether each local player's camera page's mode row has moved since the page opened. */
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

/* ---- Mines that land somewhere else ----
 * Stock bug: a mine explodes, or is never seen, on every console but its thrower's.
 *
 * Game: each console flies its own copy of a thrown mine (func_L39_00539398,
 * src/levels/shared/weapons/mine_thrown_update_mp.c). When the thrower's lands it tells the others
 * where (event 0x40). They handle it in func_L39_0053BED0 (mine_aim_marker_draw.c): a copy more
 * than 3.9 units away, which also means one still in the air, is blown up, and its explosion tells
 * every console, the thrower's too, to blow up theirs (event 0x10). A nearer copy stays where it
 * is, up to 3.9 units off, though a mine's blast reaches 2. An event for a mine not thrown here
 * yet is noted in a list that nothing reads, so that mine never gets its place, or stays after it
 * exploded everywhere else. A copy that has not landed in 100 ticks, say because it missed the
 * ledge the thrower's lies on, explodes too (seen in game code, not measured in a match).
 *
 * Fix: the copy goes where the thrower's landed, at rest, and the game's own flight settles it
 * there on its next ticks. An event that comes before its mine is kept until the mine is thrown.
 * Another console's copy flies until the thrower's console says where it landed or exploded, and
 * its explosion far from where the mine lies here is not taken. A copy still in the air explodes
 * where the first one did, or a player hit from close by would not be hurt.
 *
 * Clients: every copy lies in the thrower's place, which is what the event is for. */
#define MINE_PLAYERS 8
#define MINE_EVENT_TYPE 0x10u  /* a mine event's kind; its position is at +0 */
#define MINE_EVENT_QUIET 0x14u /* of an explosion: 1 for a mine only taken away */
#define MINE_EVENT_KEY 0x18u   /* the thrower's slot << 16 | the shot's id */
#define MINE_EXPLODED 0x10
#define MINE_LANDED 0x40
#define MOBY_POSITION 0x10u
#define MOBY_STATE 0x20u
#define MOBY_UPDATE_RANGE 0x30u /* 0xFF: updated at any distance */
#define MOBY_EXPLODE 0xBCu      /* a mine's byte: explodes on its next update */
#define MINE_FLYING 1
#define MINE_SETTLED 4
#define MINE_HOMING 0x10
#define MINE_ARM_TIMER 0x34u /* a short: ticks left to land in */
#define MINE_ARM_TICKS 100
#define MINE_FLIGHT_HELD 2     /* short of the tick that ends the flight */
#define MINE_CARRIER 0x4Cu     /* the moving moby it lies on */
#define MINE_LAUNCH_TICK 0x5Cu /* below 0: removed, -1 without telling the others */
#define MINE_REMOVE_QUIETLY (-1)
#define MINE_OWNER 0x7Cu  /* a u16: the thrower's slot */
#define MINE_ASTRAY 15.0f /* the game's own limit, squared: this far off is another place */
#define MINE_CLOSE 0.5f   /* a settled copy this near is left alone */
#define EARLY_MINE_EVENTS 32
#define EARLY_MINE_MS 5000

/* Mine events that came before their mine was thrown here. */
struct early_mine_event {
    uint32_t key;
    int32_t type, quiet, time;
    float position[3];
    int used;
};

static struct early_mine_event g_early_mines[EARLY_MINE_EVENTS];

/* Keeps an event for a mine not found here, in place of an older one for the same mine. */
static void keep_mine_event(gaddr event) {
    const uint32_t key = GREF(uint32_t, event + MINE_EVENT_KEY);

    struct early_mine_event* slot = &g_early_mines[0];

    /* The same mine's entry, or else a free one, or else the oldest. */
    for (int i = 0; i < EARLY_MINE_EVENTS; i++) {
        struct early_mine_event* e = &g_early_mines[i];

        if (e->used && e->key == key) {
            slot = e;
            break;
        }

        if (slot->used && (!e->used || e->time < slot->time)) {
            slot = e;
        }
    }

    slot->used = 1;
    slot->key = key;
    slot->type = GREF(int32_t, event + MINE_EVENT_TYPE);
    slot->quiet = GREF(int32_t, event + MINE_EVENT_QUIET);
    slot->time = GREF(int32_t, NET_TIME);

    /* Where it landed or exploded. */
    for (int i = 0; i < 3; i++) {
        slot->position[i] = GREF(float, event + 4u * (gaddr)i);
    }
}

/* The squared distance from a mine to a place. */
static float mine_distance(gaddr moby, const float position[3]) {
    float distance = 0.0f;

    /* Each axis. */
    for (int i = 0; i < 3; i++) {
        const float d = GREF(float, moby + MOBY_POSITION + 4u * (gaddr)i) - position[i];

        distance += d * d;
    }

    return distance;
}

/* Whether the message handled now came from the thrower's console, or nobody can tell. */
static int mine_event_from_thrower(int slot) {
    const gaddr hero = rac3_mp_wide_player(slot);
    const gaddr net = hero != 0 ? GREF(gaddr, hero + PLAYER_NET) : 0;

    return dme.sender < 0 || net == 0 || GREF(int32_t, net + NET_PLAYER_CLIENT) == dme.sender;
}

/* Moves a mine to a place, without speed (the velocity is its variables' first vector). */
static void place_mine(gaddr moby, const float position[3]) {
    const gaddr vars = GREF(gaddr, moby + MOBY_VARS);

    for (int i = 0; i < 3; i++) {
        GREF(float, moby + MOBY_POSITION + 4u * (gaddr)i) = position[i];
        GREF(float, vars + 4u * (gaddr)i) = 0.0f;
    }
}

/* Puts this console's copy of a mine where its thrower's landed. */
static void land_mine(int map, gaddr moby, const float position[3]) {
    const gaddr vars = GREF(gaddr, moby + MOBY_VARS);
    const int state = GREF(uint8_t, moby + MOBY_STATE);

    /* A mine after a target, exploding or being removed no longer lies where it landed, one on a
     * moving moby went on with it, and one at rest close by is right. */
    if ((state & MINE_HOMING) != 0 || GREF(uint8_t, moby + MOBY_EXPLODE) != 0
        || GREF(int32_t, vars + MINE_LAUNCH_TICK) < 0
        || ((state & MINE_SETTLED) != 0
            && (GREF(gaddr, vars + MINE_CARRIER) != 0
                || mine_distance(moby, position) <= MINE_CLOSE * MINE_CLOSE))) {
        return;
    }

    place_mine(moby, position);
    GREF(uint8_t, moby + MOBY_STATE) = MINE_FLYING;
    GREF(uint8_t, moby + MOBY_UPDATE_RANGE) = 0xFF;
    GREF(int16_t, vars + MINE_ARM_TIMER) = MINE_ARM_TICKS;
    fixed(FIX_MINE_LANDING, map);
}

/* Applies a mine's net event: the game's own code, but a landing moves the copy and an event
 * whose mine is not here yet is kept. */
static void fix_mine_event(int map, gaddr event, void (*game)(gaddr), gaddr (*find)(int, int)) {
    const uint32_t key = GREF(uint32_t, event + MINE_EVENT_KEY);
    const int type = GREF(int32_t, event + MINE_EVENT_TYPE);

    /* The other events (a mine's new target), and a slot out of range, stay the game's. */
    if (!fixes_on() || key >> 16 >= MINE_PLAYERS
        || (type != MINE_LANDED && type != MINE_EXPLODED)) {
        game(event);
        return;
    }

    const gaddr moby = find((int)(key >> 16), (int)(key & 0xFFFFu));

    if (moby == 0) {
        keep_mine_event(event);
        return;
    }

    const float position[3] =
        {GREF(float, event), GREF(float, event + 4u), GREF(float, event + 8u)};
    const int state = GREF(uint8_t, moby + MOBY_STATE);

    if (type == MINE_LANDED) {
        land_mine(map, moby, position);
    } else if ((state & MINE_SETTLED) != 0 && (state & MINE_HOMING) == 0
               && mine_distance(moby, position) > MINE_ASTRAY
               && !mine_event_from_thrower((int)(key >> 16))) {
        /* That console's copy had gone astray, the mine still lies here. */
        fixed(FIX_MINE_LANDING, map);
    } else {
        /* A copy still in the air is behind the others. The blast is where the mine hit. */
        if ((state & MINE_SETTLED) == 0 && GREF(int32_t, event + MINE_EVENT_QUIET) == 0) {
            place_mine(moby, position);
        }

        game(event);
    }
}

/* Runs a thrown mine's update. Another player's mine never runs out of time in the air: the
 * console it was thrown on always tells how the flight ended. */
static void fix_mine_flight(int map, gaddr moby, void (*game)(gaddr)) {
    const gaddr vars = GREF(gaddr, moby + MOBY_VARS);
    const int state = GREF(uint8_t, moby + MOBY_STATE);
    const gaddr thrower = rac3_mp_wide_player(GREF(uint16_t, vars + MINE_OWNER));

    /* State 0 is a mine still in the hand. */
    if (fixes_on() && thrower != 0 && GREF(uint8_t, thrower + PLAYER_IS_LOCAL) == 0 && state != 0
        && (state & MINE_SETTLED) == 0 && GREF(int16_t, vars + MINE_ARM_TIMER) < MINE_FLIGHT_HELD) {
        GREF(int16_t, vars + MINE_ARM_TIMER) = MINE_FLIGHT_HELD;
        fixed(FIX_MINE_LANDING, map);
    }

    game(moby);
}

/* Applies the kept events whose mine has been thrown since, and drops those too old. */
static void early_mines_due(int map, gaddr (*find)(int, int)) {
    const int32_t now = GREF(int32_t, NET_TIME);

    /* Each kept event. */
    for (int i = 0; i < EARLY_MINE_EVENTS; i++) {
        struct early_mine_event* e = &g_early_mines[i];

        if (!e->used) {
            continue;
        }

        /* The clock starts again with each match. */
        if (now < e->time || now - e->time > EARLY_MINE_MS) {
            e->used = 0;
            continue;
        }

        const gaddr moby = find((int)(e->key >> 16), (int)(e->key & 0xFFFFu));

        if (moby == 0) {
            continue;
        }

        e->used = 0;

        if (e->type == MINE_LANDED) {
            land_mine(map, moby, e->position);
            continue;
        }

        /* It explodes here too, in the same place: only this console hurts its own player, whom a
         * mine from close by may have hit at once. */
        if (e->quiet) {
            GREF(int32_t, GREF(gaddr, moby + MOBY_VARS) + MINE_LAUNCH_TICK) = MINE_REMOVE_QUIETLY;
        } else {
            place_mine(moby, e->position);
            GREF(uint8_t, moby + MOBY_EXPLODE) = 1;
        }

        GREF(uint8_t, moby + MOBY_UPDATE_RANGE) = 0xFF;
        fixed(FIX_MINE_LANDING, map);
    }
}

/* ---- The Morph-o-Ray's end sound ----
 * Stock bug: the sound of a finished morph stutters, started again on every tick.
 *
 * Game: the ray's update (func_L39_00525690, src/levels/shared/network/mp_is_valid_target.c)
 * drains its target and, at zero, plays sound 3 of its class. It then lets go of a target that is
 * not a player. A player it holds until that player is seen morphed, which for a remote player is
 * a round trip later, and a player who cannot be morphed is never let go. The sound starts again
 * on each of those ticks (seen in game code, not heard in a match).
 *
 * Fix: the sound plays on the tick the drain ends, once a target.
 *
 * Clients: sound only. */
#define MORPH_TARGET 0x10u /* the ray's variables: the moby it drains */
#define MORPH_LEFT 0x18u   /* a float: what is left to drain */
#define MORPH_END_SOUND 3

/* The ray whose update runs now with a target drained on an earlier tick, and that target. */
static gaddr g_morph_ray, g_morph_drained;

/* Runs the ray's update, noting a target that was already drained before it. */
static void fix_morph_ray(gaddr ray, void (*game)(gaddr)) {
    const gaddr vars = GREF(gaddr, ray + MOBY_VARS);

    /* In state 0 the variables are not set yet. */
    if (fixes_on() && GREF(uint8_t, ray + MOBY_STATE) != 0 && GREF(gaddr, vars + MORPH_TARGET) != 0
        && GREF(float, vars + MORPH_LEFT) <= 0.0f) {
        g_morph_ray = ray;
        g_morph_drained = GREF(gaddr, vars + MORPH_TARGET);
    }

    game(ray);
    g_morph_ray = 0;
}

/* Plays a sound of a moby's class, except the ray's end sound for a target that had it. */
static int fix_moby_sound(int map, int sound, int flags, gaddr moby, int (*game)(int, int, gaddr)) {
    if (g_morph_ray != 0 && moby == g_morph_ray && sound == MORPH_END_SOUND
        && GREF(gaddr, GREF(gaddr, moby + MOBY_VARS) + MORPH_TARGET) == g_morph_drained) {
        fixed(FIX_MORPH_SOUND, map);
        return -1; /* no sound slot */
    }

    return game(sound, flags, moby);
}

/* ---- Remote players' playback (mp_playback.c) ---- */
#define PLAYER_HELD 0x478u          /* the gadget in the player's hand, the wrench too */
#define PLAYER_FLAG 0x251Cu         /* the flag it carries, or 0 */
#define PLAYER_WANTS_WRENCH 0x1A0Eu /* a byte: the wrench is to be taken out */
#define NET_PLAYER_DATA 0x4u        /* what its own console told about it */
#define DATA_HELD 0x48u             /* the gadget in its hand there */
#define GADGET_WRENCH 10
#define GADGET_HYPERSHOT 11

static void play_remote(int map, gaddr player, void (*game)(gaddr), void (*apply_pad)(gaddr)) {
    if (!GREF(int32_t, NET_NO_WAIT)) {
        rac3_mp_playback_update(map, player, game, apply_pad);
    } else {
        game(player);
    }
}

/* A flag is held with the wrench, and each console takes the carrier's wrench out by itself. Packets
 * sent before that still name the old weapon. The game then empties the hand for good, and the flag
 * stays on the ground there while the carrier runs. So the carrier's old weapon does not count. */
static void fix_remote_update(
    int map, gaddr player, void (*game)(gaddr), void (*apply_pad)(gaddr)
) {
    const gaddr net = GREF(gaddr, player + PLAYER_NET);
    const gaddr data = net != 0 ? GREF(gaddr, net + NET_PLAYER_DATA) : 0;

    if (!fixes_on()) {
        game(player);
        return;
    }

    if (GREF(gaddr, player + PLAYER_FLAG) == 0 || data == 0
        || GREF(int32_t, data + DATA_HELD) == GADGET_HYPERSHOT) {
        play_remote(map, player, game, apply_pad);
        return;
    }

    const int32_t held = GREF(int32_t, player + PLAYER_HELD);
    const int32_t told = GREF(int32_t, data + DATA_HELD);

    if (held != GADGET_WRENCH && held != GADGET_HYPERSHOT) {
        fixed(FIX_FLAG_HAND, map);
        GREF(uint8_t, player + PLAYER_WANTS_WRENCH) = 1;
    }

    GREF(int32_t, data + DATA_HELD) = held;
    play_remote(map, player, game, apply_pad);
    GREF(int32_t, data + DATA_HELD) = told;
}

/* ---- Direct hits (mp_hits.c) ---- */

/* func_L39_005B60C8 takes the same hit in pieces. As a record for func_L39_005B5FD0. */
static void fix_damage_add(
    const struct mp_hits_map* hits,
    gaddr moby,
    gaddr source,
    int flags,
    gaddr position,
    gaddr push,
    float damage,
    void (*game)(gaddr, gaddr, int, gaddr, gaddr, float)
) {
    if (!fixes_on() || rac3_mp_hits_add(hits, moby, source, flags, push, damage)) {
        game(moby, source, flags, position, push, damage);
    }
}

/* ---- Vehicles ----
 * Game: func_L39_0066A690 (vehicle_update_motion) sends the vehicle this console drives when it has
 * left the path the others guess for it, and not again within 67 ms (+0x2E0 is the last send). The
 * others show the wrong path until then.
 *
 * Fix: 34 ms, so a turn shows two frames sooner. A vehicle on its path still sends nothing.
 *
 * Clients: every console takes any rate. */
#define VEHICLE_SENT 0x2E0u
#define VEHICLE_SEND_MS 67
#define VEHICLE_SEND_SOONER_MS 33

static void fix_vehicle_motion(gaddr vehicle, int now, void (*game)(gaddr, int)) {
    int32_t* const sent = &GREF(int32_t, vehicle + VEHICLE_SENT);
    const int32_t before = *sent;

    if (!fixes_on() || GREF(int32_t, NET_NO_WAIT) || now - before >= VEHICLE_SEND_MS) {
        game(vehicle, now);
        return;
    }

    *sent = before - VEHICLE_SEND_SOONER_MS;
    game(vehicle, now);

    /* The game wrote the time of a new send, or none was due. */
    if (*sent == before - VEHICLE_SEND_SOONER_MS) {
        *sent = before;
    }
}

/* ---- Node turrets ----
 * Game: only the console in charge of a node turret (func_L39_0055E2E0, node_turret_think) counts
 * the hits on it, and it tells nobody. When another console takes charge, because its player is
 * nearer now, the turret has its full health again (seen in game code).
 *
 * Fix: the others count the hits too, with the game's own think, but never destroy the turret: that
 * stays with the console in charge.
 *
 * Clients: each counts for itself. */
#define TURRET_HEALTH 0x30u /* float */
#define TURRET_DEAD 0x204u
#define TURRET_NEXT_LOOK 0x224u /* the frame of the next look for a target */
#define TURRET_SPARE 1024.0f    /* keeps the think from destroying it */
#define TURRET_LEAST 1.0f
#define GUBER_IN_CHARGE 0x4u /* a client's index, -1 for none */

static void fix_turret_update(
    int map, gaddr turret, void (*game)(gaddr), int (*think)(gaddr, int), gaddr (*guber_of)(gaddr)
) {
    game(turret);

    if (!fixes_on() || GREF(int32_t, NET_NO_WAIT) || GREF(uint8_t, turret + MOBY_STATE) == 0) {
        return;
    }

    const gaddr vars = GREF(gaddr, turret + MOBY_VARS), guber = guber_of(turret);

    if (!guber || GREF(int32_t, guber + GUBER_IN_CHARGE) == GREF(int32_t, NET_ME)
        || GREF(int32_t, vars + TURRET_DEAD) != 0) {
        return;
    }

    float* const health = &GREF(float, vars + TURRET_HEALTH);
    int32_t* const next_look = &GREF(int32_t, vars + TURRET_NEXT_LOOK);
    const float before = *health;
    const int32_t look = *next_look;

    if (before <= 0) {
        return;
    }

    *health = before + TURRET_SPARE;
    *next_look = INT32_MAX;
    think(turret, 0);
    *next_look = look;
    *health -= TURRET_SPARE;

    if (*health >= before) {
        *health = before;
        return;
    }

    fixed(FIX_TURRET_HITS, map);

    if (*health < TURRET_LEAST) {
        *health = before < TURRET_LEAST ? before : TURRET_LEAST;
    }
}

/* ---- Level 39's wraps ---- */

/* Fills a new profile record (the profile editor's new record) as the game does, then gives it the
 * camera defaults. */
void mp_func_L39_006B6C48(gaddr record) {
    mp_func_L39_006B6C48__game(record);

    rac3_mp_profile_camera_defaults(record);
}

/* Gives profile `profile` to local player `local` as the game does (before each match), and keeps
 * which profile it is (none when out of range). */
void mp_func_L39_0059A660(int profile, int local) {
    mp_func_L39_0059A660__game(profile, local);

    /* A local player in range: the profile given, or none, and no mode chosen yet. */
    if (local >= 0 && local < LOCAL_PLAYERS) {
        g_local_profile[local] = profile >= 0 && profile < PROFILE_COUNT ? profile : -1;
        g_mode_chosen[local] = 0;
    }
}

/* Runs the local setup's update (each frame: it gives each local player with a profile theirs),
 * with every local player without a profile until it does. */
void mp_func_L39_006AE3D8(gaddr screen) {
    rac3_front_local_pads_take(screen);
    rac3_mp_ui_hold_second_player(screen);

    /* The local setup gives the profiles again: each local player starts with none. */
    for (int k = 0; k < LOCAL_PLAYERS; k++) {
        g_local_profile[k] = -1;
    }

    mp_func_L39_006AE3D8__game(screen);
    rac3_front_local_pads_give();
}

/* ---- The maps' wraps ---- */

/* The last argument of MP_FIX is present only on maps with Shock Droids. */
#define DROID_WRAP(m, motion)                                                                      \
    void mp_func_L##m##_##motion(gaddr a0) {                                                       \
        fix_droid_motion(m, a0, mp_func_L##m##_##motion##__game);                                  \
    }

/* Writes one map's wraps: the functions mp/fixes.py lists for map `m` (the parameters name
 * them in FIXED then NETWORK order). mp_fixes.h supplies the places in each map. Each wrap's
 * name in mp/libraries.tsv is mp_func_L<m>_<place>. The rows marked "ref" are called directly.
 * Keep gadget_equip first for the keyboard table below. */
#define MP_FIX(                                                                                    \
    m,                                                                                             \
    gadget_equip,                                                                                  \
    equip,                                                                                         \
    create_moby,                                                                                   \
    player_hit,                                                                                    \
    weapon_update,                                                                                 \
    pad_pressed,                                                                                   \
    flux_fire,                                                                                     \
    delete_light,                                                                                  \
    state_fresh,                                                                                   \
    net_apply,                                                                                     \
    local_update,                                                                                  \
    player_update,                                                                                 \
    gadget_event,                                                                                  \
    head_point,                                                                                    \
    end_results,                                                                                   \
    profile_reset,                                                                                 \
    pad_delay,                                                                                     \
    camera_steer,                                                                                  \
    camera_page,                                                                                   \
    camera_commit,                                                                                 \
    camera_stick,                                                                                  \
    in_session,                                                                                    \
    unit_receive,                                                                                  \
    unit_allocate,                                                                                 \
    find_unit,                                                                                     \
    unit_pending,                                                                                  \
    find_class,                                                                                    \
    release_node,                                                                                  \
    unit_attach,                                                                                   \
    unit_destroy,                                                                                  \
    ball_update,                                                                                   \
    random_range,                                                                                  \
    mine_event,                                                                                    \
    find_mine,                                                                                     \
    mine_flight,                                                                                   \
    morph_ray,                                                                                     \
    moby_sound,                                                                                    \
    remote_update,                                                                                 \
    remote_pad,                                                                                    \
    damage_queue,                                                                                  \
    damage_add,                                                                                    \
    hit_attacker,                                                                                  \
    vehicle_motion,                                                                                \
    turret_update,                                                                                 \
    turret_think,                                                                                  \
    moby_guber,                                                                                    \
    weapon_give,                                                                                   \
    ...                                                                                            \
)                                                                                                  \
    int mp_func_L##m##_##equip(int a0) {                                                           \
        return fix_equip(a0, mp_func_L##m##_##equip##__game);                                      \
    }                                                                                              \
    int mp_func_L##m##_##create_moby(int a0, int a1) {                                             \
        return fix_create_moby(m, a0, a1, mp_func_L##m##_##create_moby##__game);                   \
    }                                                                                              \
    int mp_func_L##m##_##player_hit(int a0, int a1) {                                              \
        const float before = hit_points((gaddr)a0);                                                \
        const int result = fix_player_hit(m, a0, a1, mp_func_L##m##_##player_hit##__game);         \
        mp_fairplay_hit((gaddr)a0, before);                                                        \
        return result;                                                                             \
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
    int mp_func_L##m##_##state_fresh(int a0) {                                                     \
        return fix_state_fresh(                                                                    \
            m, a0, mp_func_L##m##_##state_fresh##__game, mp_func_L##m##_##in_session               \
        );                                                                                         \
    }                                                                                              \
    int mp_func_L##m##_##net_apply(int a0) {                                                       \
        const int pending = mp_fairplay_placement((gaddr)a0);                                      \
        const int result =                                                                         \
            fix_net_apply(m, a0, mp_func_L##m##_##net_apply##__game, mp_func_L##m##_##in_session); \
        mp_fairplay_remote(m, (gaddr)a0, pending);                                                 \
        return result;                                                                             \
    }                                                                                              \
    float mp_func_L##m##_##local_update(int a0) {                                                  \
        early_mines_due(m, mp_func_L##m##_##find_mine);                                            \
        const float result = fix_local_update(m, a0, mp_func_L##m##_##local_update##__game);       \
        mp_fairplay_local((gaddr)a0);                                                              \
        return result;                                                                             \
    }                                                                                              \
    static const struct mp_hits_map k_hits_L##m =                                                  \
        {mp_func_L##m##_##damage_queue##__game, mp_func_L##m##_##hit_attacker##__game};            \
    void mp_func_L##m##_##damage_queue(gaddr a0, gaddr a1) {                                       \
        if (!fixes_on() || rac3_mp_hits_queue(&k_hits_L##m, a0, a1)) {                             \
            mp_func_L##m##_##damage_queue##__game(a0, a1);                                         \
        }                                                                                          \
    }                                                                                              \
    void mp_func_L##m##_##damage_add(gaddr a0, gaddr a1, int a2, gaddr a3, gaddr a4, float a5) {   \
        fix_damage_add(&k_hits_L##m, a0, a1, a2, a3, a4, a5, mp_func_L##m##_##damage_add##__game); \
    }                                                                                              \
    int mp_func_L##m##_##hit_attacker(int a0, int a1, int a2) {                                    \
        const int result = mp_func_L##m##_##hit_attacker##__game(a0, a1, a2);                      \
        rac3_mp_hits_credit((gaddr)a0, (gaddr)a1);                                                 \
        return result;                                                                             \
    }                                                                                              \
    void mp_func_L##m##_##turret_update(gaddr a0) {                                                \
        fix_turret_update(                                                                         \
            m,                                                                                     \
            a0,                                                                                    \
            mp_func_L##m##_##turret_update##__game,                                                \
            mp_func_L##m##_##turret_think,                                                         \
            mp_func_L##m##_##moby_guber                                                            \
        );                                                                                         \
    }                                                                                              \
    void mp_func_L##m##_##vehicle_motion(gaddr a0, int a1) {                                       \
        fix_vehicle_motion(a0, a1, mp_func_L##m##_##vehicle_motion##__game);                       \
    }                                                                                              \
    int mp_func_L##m##_##player_update(int a0) {                                                   \
        rac3_mp_hits_update(&k_hits_L##m, (gaddr)a0);                                              \
        rac3_mp_probe_arm((gaddr)a0, mp_func_L##m##_##weapon_give, mp_func_L##m##_##gadget_equip); \
        rac3_mp_probe_flags(m, (gaddr)a0, mp_func_L##m##_##damage_add##__game);                    \
        return fix_player_update(m, a0, mp_func_L##m##_##player_update##__game);                   \
    }                                                                                              \
    float mp_func_L##m##_##gadget_event(int a0, int a1, int a2, int a3, int a4, int a5) {          \
        return fix_gadget_event(m, a0, a1, a2, a3, a4, a5, mp_func_L##m##_##gadget_event##__game); \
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
    int mp_func_L##m##_##unit_receive(int a0, int a1, int a2, int a3) {                            \
        return fix_unit_receive(                                                                   \
            m,                                                                                     \
            a0,                                                                                    \
            a1,                                                                                    \
            a2,                                                                                    \
            a3,                                                                                    \
            mp_func_L##m##_##unit_receive##__game,                                                 \
            mp_func_L##m##_##find_unit,                                                            \
            mp_func_L##m##_##find_class                                                            \
        );                                                                                         \
    }                                                                                              \
    int mp_func_L##m##_##unit_allocate(int a0) {                                                   \
        return fix_unit_allocate(a0, mp_func_L##m##_##unit_allocate##__game);                      \
    }                                                                                              \
    int mp_func_L##m##_##unit_pending(void) {                                                      \
        return fix_unit_pending(                                                                   \
            m,                                                                                     \
            mp_func_L##m##_##unit_pending##__game,                                                 \
            mp_func_L##m##_##find_class,                                                           \
            mp_func_L##m##_##release_node                                                          \
        );                                                                                         \
    }                                                                                              \
    gaddr mp_func_L##m##_##unit_attach(int a0, int a1, int a2, int a3, gaddr a4) {                 \
        return fix_unit_attach(m, a0, a1, a2, a3, a4, mp_func_L##m##_##unit_attach##__game);       \
    }                                                                                              \
    void mp_func_L##m##_##unit_destroy(gaddr a0) {                                                 \
        fix_unit_destroy(m, a0, mp_func_L##m##_##unit_destroy##__game);                            \
    }                                                                                              \
    void mp_func_L##m##_##ball_update(gaddr a0) {                                                  \
        fix_ball_update(a0, mp_func_L##m##_##ball_update##__game);                                 \
    }                                                                                              \
    int mp_func_L##m##_##random_range(int a0, int a1) {                                            \
        return fix_ball_timer(m, a0, a1, mp_func_L##m##_##random_range##__game);                   \
    }                                                                                              \
    void mp_func_L##m##_##mine_event(gaddr a0) {                                                   \
        fix_mine_event(m, a0, mp_func_L##m##_##mine_event##__game, mp_func_L##m##_##find_mine);    \
    }                                                                                              \
    void mp_func_L##m##_##mine_flight(gaddr a0) {                                                  \
        rac3_mp_probe_mine(a0);                                                                    \
        fix_mine_flight(m, a0, mp_func_L##m##_##mine_flight##__game);                              \
    }                                                                                              \
    void mp_func_L##m##_##morph_ray(gaddr a0) {                                                    \
        fix_morph_ray(a0, mp_func_L##m##_##morph_ray##__game);                                     \
    }                                                                                              \
    int mp_func_L##m##_##moby_sound(int a0, int a1, gaddr a2) {                                    \
        return fix_moby_sound(m, a0, a1, a2, mp_func_L##m##_##moby_sound##__game);                 \
    }                                                                                              \
    void mp_func_L##m##_##remote_update(gaddr a0) {                                                \
        fix_remote_update(                                                                         \
            m, a0, mp_func_L##m##_##remote_update##__game, mp_func_L##m##_##remote_pad##__game     \
        );                                                                                         \
    }                                                                                              \
    void mp_func_L##m##_##remote_pad(gaddr a0) {                                                   \
        rac3_mp_playback_pad(a0, mp_func_L##m##_##remote_pad##__game);                             \
    }                                                                                              \
    __VA_OPT__(DROID_WRAP(m, __VA_ARGS__))                                                         \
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

#define PLAYER_LAST_WEAPON 0x18D0u /* the weapon held last, 0 for none (Horizon's) */
#define PLAYER_CAMERA 0x2530u      /* the player's camera entry */
#define CAMERA_FOV 0x424u          /* a camera entry's field of view, in radians */
#define FULL_FOV 1.11002934f       /* the field of view the game's sticks count as no zoom */

/* Collects each map's copy of the gadget equip by id, indexed by the map's number. */
#undef MP_FIX
#define MP_FIX(m, gadget_equip, ...) [(m) - FIRST_FIX_MAP] = mp_func_L##m##_##gadget_equip,

static int (*const k_gadget_equip[LAST_FIX_MAP - FIRST_FIX_MAP + 1])(int, int) = {
#include "mp_fixes.h"
};

/* Equips gadget number `gadget` on the first local player (the keyboard's weapon keys), through
 * the loaded map's copy of the game's equip by id (func_L39_00673A80, src/levels/shared/
 * L39_00672828.c). That function tests the gadget's bit in the player's owned gadgets and, when it
 * is set, runs the equip and returns 1. Returns 0 when there is no local player or no such map. */
int openrac_rac3_mp_equip(int gadget) {
    const int map = openrac_game_loaded_overlay();

    /* No local player, or no map with the equip: nothing is equipped. */
    if (g_touch_player == 0 || map < FIRST_FIX_MAP || map > LAST_FIX_MAP
        || k_gadget_equip[map - FIRST_FIX_MAP] == NULL) {
        return 0;
    }

    return k_gadget_equip[map - FIRST_FIX_MAP]((int)(g_touch_player + PLAYER_GADGET_BOX), gadget);
}

/* Returns the gadget the first local player holds, 0 for none or when there is no local player. */
int openrac_rac3_mp_held(void) {
    /* No local player. */
    if (g_touch_player == 0) {
        return 0;
    }

    const int held = GREF(int32_t, g_touch_player + PLAYER_HELD);

    /* Between two weapons the hand is empty: the last one stands for it. */
    return held > 0 ? held : openrac_rac3_mp_last_weapon();
}

int openrac_rac3_mp_last_weapon(void) {
    return g_touch_player != 0 ? GREF(int32_t, g_touch_player + PLAYER_LAST_WEAPON) : 0;
}

float openrac_rac3_mp_zoom(void) {
    const gaddr camera = g_touch_player != 0 ? GREF(gaddr, g_touch_player + PLAYER_CAMERA) : 0;

    /* No local player, or no camera yet. */
    if (camera == 0) {
        return 1.0f;
    }

    const float zoom = GREF(float, camera + CAMERA_FOV) / FULL_FOV;

    /* Only a view zoomed in slows the mouse; a value out of range is no field of view. */
    return zoom > 0.05f && zoom < 1.0f ? zoom : 1.0f;
}

/* Level 39's bytes [local player], set while that player is dead: the map screen's and the
 * scoreboard's, whichever the match shows then (func_L39_005DC248 and func_L39_005DEF78). A fall
 * leaves the hit points as they were. */
#define DEAD_ON_MAP RAC3_LADDR(39, 0x0024C410u)
#define DEAD_ON_SCORES RAC3_LADDR(39, 0x0024C4E8u)

int openrac_rac3_mp_dead(void) {
    return g_touch_player != 0
           && (GREF(uint8_t, OPENRAC_LDATA(39, DEAD_ON_MAP)) != 0
               || GREF(uint8_t, OPENRAC_LDATA(39, DEAD_ON_SCORES)) != 0);
}
