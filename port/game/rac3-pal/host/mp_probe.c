/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The multiplayer probe: TEST ONLY, off unless OPENRAC_RAC3_MP_PROBE=<seconds> is set. It writes
 * lines to the client's log that say what THIS console sees of every player and of every networked
 * object, so the harness (harness/probe.py) can line the clients' views up and find a player or an
 * enemy that is missing, in another place, owned by another client or in another state on some
 * client. It reads the game's own tables and never writes the game's memory, except the one
 * hero-position write of OPENRAC_RAC3_MP_PROBE_WARP below.
 *
 * Called once a frame from the local player's update wrap (mp_fixes.c, fix_local_update). Every
 * <seconds> of net time it writes a full snapshot, and each frame it writes a line (ev=1) for
 * what changed since the frame before (a hero, unit or turret that appears, goes, changes owner,
 * state or target). A line is `probe <kind> ms=<epoch ms> nt=<net time ms> me=<this client> ...`
 * with key=value words:
 *
 *   probe meta ...   map, slots, heroes present, clients, the game state word
 *   probe hero ...   slot, uid, client, local, attached, active, team, state, position
 *                    (x y z)
 *   probe unit ...   a unit-table entry (Rangers 0x109F, Ball Bots, Shock Droids and their
 *                    spawners): uid, class, owner (the creator's client), state, target, position
 *   probe guber ...  a type-7 guber (turrets, node columns): the same, owner is guber +4
 *   probe veh ...    a vehicle: id, type, its driver's slot, position
 *   probe corr ...   with OPENRAC_RAC3_MP_PROBE=SECONDS,corr, every frame for every remote hero: its
 *                    position-stream playback (state, frame in it, queue depth, the received
 *                    position) and the game's own correction of it (error, frames left, state)
 *   probe see ...    with the same switch, every frame for every hero here, local or not: position,
 *                    hit points, held item. netlab.py compares the owner's lines with the others'
 *   probe mine ...   with the same switch, every update of a thrown mine: its thrower, the shot,
 *                    whether it was thrown here, its state and position
 *   probe flag ...   with the same switch, ten times a second for each flag of Capture the Flag: its
 *                    team, state (1 lies, 2 is carried), the carrier's slot, position, whether it is
 *                    at home, and both teams' captures
 *
 * The game's memory, all from rac3-decomp (src/levels/shared, include/structs/guber.h) and
 * docs/MP_NAMES.md; level 39's name and the addresses in each map (derived from each map's own
 * copy of the function, harness/probe_addrs.py):
 *   hero (struct MpPlayer, one per settings slot, the players array, mp_wide.c): +0x00 uid,
 *     +0xA0 position, +0x1A14 local byte, +0x2524 moby, +0x2528 vehicle, +0x2548 team,
 *     +0x2558 NetPlayer (D_0022F3D0[slot], 0xC70 each: +0 client, +0x1A2 active, +0x1A6 attached; the
 *     PlayerData at +4 reads as zeros here, so it is not logged)
 *   unit table (guber_find_unit, D_L39_0033ABA0): 50 x 0x44: +0 uid, +0x1C moby, +0x30 kind
 *     ("mine"), +0x31 active, +0x3C sender (the owner client)
 *   guber used lists (D_L39_0024CE40, 8 heads by type; next at +0xC): type 7 is a level moby's
 *     (guber_type7_create): +0 uid, +4 owner, +8 state, +0x18 moby
 *   vehicles (D_L39_00337700, 0x340 each, count D_L39_002461F8): +0 id, +0x2D0 moby, +0x2FC type
 *   moby: +0x10 position, +0x20 state, +0x68 pvars, +0xAA class
 *   pvars: +0x30 health (float); node and anti-vehicle turrets +0x200 target UID (-1 none),
 *     gatling turrets +0x220 (target_of), +0x24C link, +0x22C team, +0x250 and +0x25C the scan
 *     ranges r0 and r1 (node_turret_scan_players); Rangers +0x368 the applied target UID, +0x2B8
 *     team, +0x2C0 aggro range; node columns +0x1C and +0x2C (the node's index in the game
 *     mode's team table)
 *
 * OPENRAC_RAC3_MP_PROBE_WARP=SLOT:X,Y,Z@SECONDS[+...] (SLOT may be * for the local hero; test only, with the probe on): once, at
 * SECONDS after the match started on this console (every hero present), the LOCAL hero of settings
 * slot SLOT is put at X,Y,Z the way the game's own respawn does (func_L39_00637EC8: the hero's
 * +0xA0 and its moby's +0x10, here also +0x260 and the sent-position copy at +0x2538), so the
 * scripted player stands by a turret or a trooper.
 *
 * OPENRAC_RAC3_MP_PROBE_ARM=ID,ID,.../SECONDS (test only, with the probe on): gives the local hero
 * each weapon in turn, for SECONDS, and turns the match's unlimited ammo on (settings +0x19B).
 * OPENRAC_RAC3_MP_PROBE_DUEL=DISTANCE: once a second puts the local hero DISTANCE behind the first
 * remote one, looking at it, so a scripted shot can hit.
 * OPENRAC_RAC3_MP_PROBE_RIDE=1: puts the map's vehicles in play, as a taken node does, and once a
 * second puts a local hero on foot at the first empty one, so a scripted triangle gets in. 2 only
 * puts the vehicles in play, for the other consoles.
 * OPENRAC_RAC3_MP_PROBE_FLAGS=STEP@SECONDS[+...]: what the local hero does in Capture the Flag from
 * that second of the match to the next step. Once a second, until it is done: `take` puts the hero at
 * the other team's flag, `home` brings that flag to the hero's base (and takes it first, if need be),
 * `die` kills the hero while it carries the flag, by the game's own damage, and `back` puts it at its
 * own team's flag when that lies away from home. `home` works on map 40 only. Nothing else is written.
 *
 * Maps: one row of addresses a map for each disc (harness/probe_addrs.py reads them from the
 * maps' own copies of the functions named above). Game names stay in this .c file. */
#include "mp_probe.h"

#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include "mp_log.h"
#include "mp_wide.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/host_env.h"
#include "rac3_version.h"

#ifdef RAC3_PAL
#define NET_BLOCK 0x001A5CD0u
#else
#define NET_BLOCK 0x001A5E50u
#endif
#define NET_CLIENT_ME (NET_BLOCK + 0x8u) /* the console's cached client index (net +8) */
#define NET_TIME (NET_BLOCK + 0x128u)    /* the net time in milliseconds */
#define NET_CLIENTS (NET_BLOCK + 0x12Cu) /* the clients in the game */
#define GAME_STATE RAC3_MADDR(0x00241128u)
#define GS_POINTER RAC3_MADDR(0x00241640u)
#define GS_CLIENT 0x0E0u /* its client of each slot, a short */

/* The hero struct. */
#define HERO_UID 0x0u
#define HERO_ITEM 0x478u
#define HERO_POS 0xA0u
#define HERO_POS_COPY 0x260u
#define HERO_LOCAL 0x1A14u
#define HERO_MOBY 0x2524u
#define HERO_VEHICLE 0x2528u
#define HERO_MORPHED 0x2458u    /* the creature it is */
#define HERO_HIT_POINTS 0x2476u /* encoded, right for the console's own heroes */
#define HERO_SENT_POS 0x2538u
#define HERO_SLOT 0x2544u
#define HERO_TEAM 0x2548u
#define HERO_NET 0x2558u
/* The NetPlayer. */
#define NP_CLIENT 0x0u
#define NP_ACTIVE 0x1A2u
#define NP_ATTACHED 0x1A6u
/* A moby. */
#define MOBY_POS 0x10u
#define MOBY_STATE 0x20u
#define MOBY_PVARS 0x68u
#define MOBY_CLASS 0xAAu
#define MOBY_ACTION 0xBCu

#define UNIT_COUNT 50
#define UNIT_SIZE 0x44u
#define GUBER_TYPES 8
#define GUBER_TYPE7 7
#define GUBER_MAX 256
#define VEHICLE_SIZE 0x340u
#define VEHICLE_MOBY 0x2D0u
#define VEHICLE_DRIVER 0x2D8u
#define VEHICLE_WAITS 0x2F0u /* frames until it is back */
#define VEHICLE_FLAGS 0x2F8u
#define VEHICLE_HIT_POINTS 0x308u
#define EVENTS_PER_FRAME 60

/* A flag of Capture the Flag (func_L40_00430928): on map 40 one of each class lies in a base. */
#define FLAG_CLASS_RED 0x1C2F  /* team 1's */
#define FLAG_CLASS_BLUE 0x1C31 /* team 0's */
#define FLAG_LIES 1
#define FLAG_CARRIED 2
/* Its variables. */
#define FLAG_HOME 0x00u
#define FLAG_CARRIER 0x10u /* a slot, -1 for none */
#define FLAG_TEAM 0x14u
#define FLAG_BASE 0x18u /* the cuboid it has to be brought to */
#define FLAG_AT_HOME 2.0f
#define CUBOID_SIZE 0x80u
#define CUBOID_POS 0x30u
#define SETTINGS_MODE 0x180u
#define MODE_CTF 1
/* Map 40's: the pointer to its cuboids, and the pointer to the teams' scores (red's captures are its
 * word 3 and blue's word 2, func_L40_004301D8). */
#define FLAG_MAP 40
#ifdef RAC3_PAL
#define FLAG_CUBOIDS 0x00248500u
#define FLAG_SCORES (0x00357260u + 0x210u)
#else
#define FLAG_CUBOIDS 0x00248680u
#define FLAG_SCORES (0x003573E0u + 0x210u)
#endif
#define SLOTS_MAX 24

/* A game address that may be read (the guest's RAM below 32 MB, past the zero page). */
static int readable(gaddr a) {
    return a >= 0x00100000u && a < 0x01FFFF00u;
}

static int32_t rd32(gaddr a) {
    int32_t v = 0;

    if (readable(a)) {
        memcpy(&v, G(a), sizeof v);
    }

    return v;
}

static int rd16(gaddr a) {
    int16_t v = 0;

    if (readable(a)) {
        memcpy(&v, G(a), sizeof v);
    }

    return v;
}

static int rd8(gaddr a) {
    return readable(a) ? *(const uint8_t*)G(a) : 0;
}

static float rdf(gaddr a) {
    float v = 0.0f;

    if (readable(a)) {
        memcpy(&v, G(a), sizeof v);
    }

    return v;
}

static void wrf(gaddr a, float v) {
    if (readable(a)) {
        memcpy(G(a), &v, sizeof v);
    }
}

/* ---- The maps' addresses (PAL's; harness/probe_addrs.py writes the rows) ---- */

struct probe_map {
    int map;
    gaddr units;    /* the unit table */
    gaddr lists;    /* the guber used lists, 8 heads */
    gaddr vehicles; /* the vehicle table */
    gaddr vcount;   /* the vehicle count (a word) */
};

#ifdef RAC3_PAL
/* map, unit table, guber used lists, vehicle table, vehicle count: PAL, one row a map, written by
 * the harness' probe_addrs.py from each map's own copy of the functions named above. */
/* clang-format off */
static const struct probe_map probe_maps[] = {
    {40, 0x0033F2E0u, 0x00249350u, 0x0033BE40u, 0x002461F8u},
    {41, 0x0033F420u, 0x00249550u, 0x0033BF80u, 0x002461F8u},
    {42, 0x00337320u, 0x00249440u, 0x00333E80u, 0x002461F8u},
    {43, 0x003371A0u, 0x002492C0u, 0x00333D00u, 0x002461F8u},
    {44, 0x003371E0u, 0x00249340u, 0x00333D40u, 0x002461F8u},
    {45, 0x003371A0u, 0x002492C0u, 0x00333D00u, 0x002461F8u},
    {46, 0x00347D60u, 0x00248EC0u, 0x003448C0u, 0x002461F8u},
    {47, 0x00347EA0u, 0x00248FC0u, 0x00344A00u, 0x002461F8u},
    {48, 0x00347EE0u, 0x00248FC0u, 0x00344A40u, 0x002461F8u},
    {49, 0x00347E60u, 0x00248FC0u, 0x003449C0u, 0x002461F8u},
    {50, 0x003502E0u, 0x00249350u, 0x0034CE40u, 0x002461F8u},
    {51, 0x00350420u, 0x00249550u, 0x0034CF80u, 0x002461F8u},
    {52, 0x00348320u, 0x00249440u, 0x00344E80u, 0x002461F8u},
    {53, 0x003481A0u, 0x002492C0u, 0x00344D00u, 0x002461F8u},
};
/* clang-format on */
#else
/* NTSC-U's rows: the same functions' NTSC-U copies (paired by their catalogue fingerprint, twins by
 * their order in level 39) in rac3-ntsc's generated maps. */
/* clang-format off */
static const struct probe_map probe_maps[] = {
    {40, 0x0033F460u, 0x002494D0u, 0x0033BFC0u, 0x00246378u},
    {41, 0x0033F5A0u, 0x002496D0u, 0x0033C100u, 0x00246378u},
    {42, 0x003374A0u, 0x002495C0u, 0x00334000u, 0x00246378u},
    {43, 0x00337320u, 0x00249440u, 0x00333E80u, 0x00246378u},
    {44, 0x00337360u, 0x002494C0u, 0x00333EC0u, 0x00246378u},
    {45, 0x00337320u, 0x00249440u, 0x00333E80u, 0x00246378u},
    {46, 0x00347EE0u, 0x00249040u, 0x00344A40u, 0x00246378u},
    {47, 0x00348020u, 0x00249140u, 0x00344B80u, 0x00246378u},
    {48, 0x00348060u, 0x00249140u, 0x00344BC0u, 0x00246378u},
    {49, 0x00347FE0u, 0x00249140u, 0x00344B40u, 0x00246378u},
    {50, 0x00350460u, 0x002494D0u, 0x0034CFC0u, 0x00246378u},
    {51, 0x003505A0u, 0x002496D0u, 0x0034D100u, 0x00246378u},
    {52, 0x003484A0u, 0x002495C0u, 0x00345000u, 0x00246378u},
    {53, 0x00348320u, 0x00249440u, 0x00344E80u, 0x00246378u},
    {54, 0x00348360u, 0x002494C0u, 0x00344EC0u, 0x00246378u},
    {55, 0x00348320u, 0x00249440u, 0x00344E80u, 0x00246378u},
};
/* clang-format on */
#endif

/* Returns the row of map `map`, NULL for a map with none. */
static const struct probe_map* map_row(int map) {
    for (size_t i = 0; i < sizeof probe_maps / sizeof probe_maps[0]; i++) {
        if (probe_maps[i].map == map && probe_maps[i].units != 0) {
            return &probe_maps[i];
        }
    }

    return NULL;
}

/* ---- Names ---- */

static const struct {
    int cls;
    const char* name;
} class_names[] = {
    {0x109F, "ranger_legs"},  /* the Siege trooper (4255) */
    {0x109E, "ranger_torso"}, /* (4254) */
    {0x109A, "ball_bot"},
    {0x19F6, "ball_bot_spawner"},
    {0x1A1B, "shock_droid"},
    {0x1A91, "droid_spawner"},
    {0x1A63, "node_turret"},
    {0x1BBD, "av_turret"},
    {0x1AD6, "gatling_turret"},
    {0x1A47, "node_column"},
    {0x0CBE, "base_light"},
    {FLAG_CLASS_RED, "flag_red"},
    {FLAG_CLASS_BLUE, "flag_blue"},
};

static const char* class_name(int cls) {
    for (size_t i = 0; i < sizeof class_names / sizeof class_names[0]; i++) {
        if (class_names[i].cls == cls) {
            return class_names[i].name;
        }
    }

    return "?";
}

static int is_turret(int cls) {
    return cls == 0x1A63 || cls == 0x1BBD || cls == 0x1AD6;
}

static int is_flag(int cls) {
    return cls == FLAG_CLASS_RED || cls == FLAG_CLASS_BLUE;
}

static int is_unit_class(int cls) {
    return cls == 0x109F || cls == 0x109E || cls == 0x109A || cls == 0x1A1B;
}

/* ---- The clock and the settings ---- */

/* The wall clock in milliseconds since 1970, for lining the clients' lines up. */
static int64_t epoch_ms(void) {
#ifdef _WIN32
    FILETIME ft;
    ULARGE_INTEGER u;

    GetSystemTimeAsFileTime(&ft);
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return (int64_t)(u.QuadPart / 10000ull) - 11644473600000ll;
#else
    struct timespec now;

    clock_gettime(CLOCK_REALTIME, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
#endif
}

struct warp {
    int slot;
    float x, y, z;
    int at; /* seconds after the match started */
    int done;
};

enum {
    FLAG_TAKE,
    FLAG_BRING,
    FLAG_DIE,
    FLAG_BACK,
    FLAG_WORDS
};

static const char* const flag_words[FLAG_WORDS] = {"take", "home", "die", "back"};

struct flag_step {
    int what, at; /* seconds after the match started */
};

#define WARP_MAX 32
#define ARMS_MAX 32
#define FLAG_STEPS_MAX 16

static struct {
    int read;   /* the environment has been read */
    int period; /* seconds between snapshots, 0 off */
    struct warp warps[WARP_MAX];
    int warp_count;
    int corr; /* OPENRAC_RAC3_MP_PROBE=SECONDS,corr: a `probe corr` line a frame for every remote hero */
    int arms[ARMS_MAX];
    int arm_count, arm_seconds;
    float duel; /* the distance, 0 off */
    int ride;
    struct flag_step flag_steps[FLAG_STEPS_MAX];
    int flag_step_count;
} cfg;

/* Reads the switches once. */
static void config_read(void) {
    if (cfg.read) {
        return;
    }

    cfg.read = 1;

    const char* v = openrac_env_string("OPENRAC_RAC3_MP_PROBE");
    int period = v != NULL ? atoi(v) : 0;

    cfg.period = period > 0 ? period : 0;

    /* SECONDS,corr also writes a `probe corr` line a frame for every remote hero. */
    cfg.corr = cfg.period > 0 && strstr(v, ",corr") != NULL;

    const char* arm = openrac_env_string("OPENRAC_RAC3_MP_PROBE_ARM");

    while (cfg.period > 0 && arm != NULL && *arm != 0 && cfg.arm_count < ARMS_MAX) {
        char* end;
        const int id = (int)strtol(arm, &end, 10);

        if (end == arm) {
            break;
        }

        cfg.arms[cfg.arm_count++] = id;
        cfg.arm_seconds = *end == '/' ? atoi(end + 1) : 0;
        arm = *end == ',' ? end + 1 : "";
    }

    const char* duel = openrac_env_string("OPENRAC_RAC3_MP_PROBE_DUEL");

    cfg.duel = cfg.period > 0 && duel != NULL ? (float)atof(duel) : 0;

    const char* ride = openrac_env_string("OPENRAC_RAC3_MP_PROBE_RIDE");

    cfg.ride = cfg.period > 0 && ride != NULL ? atoi(ride) : 0;

    const char* flags = openrac_env_string("OPENRAC_RAC3_MP_PROBE_FLAGS");

    while (cfg.period > 0 && flags != NULL && *flags != 0 && cfg.flag_step_count < FLAG_STEPS_MAX) {
        char word[8];
        int at = 0, used = 0, what = 0;

        if (sscanf(flags, "%7[a-z]@%d%n", word, &at, &used) < 2) {
            break;
        }

        while (what < FLAG_WORDS && strcmp(word, flag_words[what]) != 0) {
            what++;
        }

        if (what == FLAG_WORDS) {
            break;
        }

        cfg.flag_steps[cfg.flag_step_count++] = (struct flag_step){what, at};
        flags += used;
        flags += *flags == '+';
    }

    const char* w = openrac_env_string("OPENRAC_RAC3_MP_PROBE_WARP");

    /* Each entry of SLOT:X,Y,Z@SECONDS, separated by ';' or '+'; SLOT is a settings slot, or '*'
     * for the first local hero (the harness does not know its player's slot). */
    while (cfg.period > 0 && w != NULL && *w != 0 && cfg.warp_count < WARP_MAX) {
        struct warp e = {0};
        int used = 0;
        int ok = 0;

        if (*w == '*') {
            e.slot = -1;
            ok = sscanf(w, "*:%f,%f,%f@%d%n", &e.x, &e.y, &e.z, &e.at, &used) >= 4;
        } else {
            ok = sscanf(w, "%d:%f,%f,%f@%d%n", &e.slot, &e.x, &e.y, &e.z, &e.at, &used) >= 5;
        }

        if (!ok) {
            break;
        }

        cfg.warps[cfg.warp_count++] = e;
        w += used;

        while (*w == ';' || *w == '+' || *w == ' ') {
            w++;
        }
    }
}

/* ---- What changed since the last frame ---- */

struct hero_seen {
    gaddr hero;
    int attached, client, moby;
};

struct unit_seen {
    int active;
    uint32_t uid;
    int owner, state;
    uint32_t tuid;
};

struct guber_seen {
    uint32_t uid;
    int owner, state;
    uint32_t tuid;
};

static struct {
    int started;      /* the match has started on this console */
    int32_t first_nt; /* net time of the first tick with a hero here */
    int seen;         /* first_nt is set */
    int32_t start_nt; /* net time at the start */
    int32_t next_nt;  /* net time of the next snapshot */
    int events_left;  /* event lines left this frame */
    int32_t last_nt;
    int32_t gs;
    struct hero_seen heroes[SLOTS_MAX];
    struct unit_seen units[UNIT_COUNT];
    struct guber_seen gubers[GUBER_MAX];
    int guber_count;
    int meta_logged;
} st;

/* The slot of the hero with `uid`, -1 for none (a target's name on every client). */
static int slot_of_uid(uint32_t uid, int slots) {
    for (int s = 0; s < slots; s++) {
        const gaddr h = rac3_mp_wide_hero(s);

        if (h != 0 && (uint32_t)rd32(h + HERO_UID) == uid && uid != 0xFFFFFFFFu) {
            return s;
        }
    }

    return -1;
}

/* The settings slot whose hero has `moby`, -1 for none. */
static int slot_of_vehicle(gaddr vehicle, int slots) {
    for (int s = 0; s < slots; s++) {
        const gaddr h = rac3_mp_wide_hero(s);

        if (h != 0 && vehicle != 0 && (gaddr)rd32(h + HERO_VEHICLE) == vehicle) {
            return s;
        }
    }

    return -1;
}

/* The start of every line. */
static void head(const char* kind, int ev, int me, int32_t nt, int64_t ms) {
    rac3_mp_log("probe %s ms=%" PRId64 " nt=%d me=%d ev=%d", kind, ms, (int)nt, me, ev);
}

/* Writes a moby's class, state and position, the end of a line. */
static void moby_tail(gaddr moby) {
    rac3_mp_log(
        " cls=0x%X name=%s st=%d x=%.2f y=%.2f z=%.2f\n",
        rd16(moby + MOBY_CLASS) & 0xFFFF,
        class_name(rd16(moby + MOBY_CLASS) & 0xFFFF),
        (int8_t)rd8(moby + MOBY_STATE),
        rdf(moby + MOBY_POS),
        rdf(moby + MOBY_POS + 4),
        rdf(moby + MOBY_POS + 8)
    );
}

/* The target UID of a unit or turret (0xFFFFFFFF for none), as every console has it: the UID the
 * owner's message carried, which names the same player or vehicle on every console (a hero's UID
 * is its slot << 28 | 1 everywhere). Never a local pointer or position:
 *   node and anti-vehicle turrets: pvars +0x200, the UID their message receive
 *     (func_L39_0055DCE0) copies in; +0x220 is the target's moby there, a local pointer;
 *   gatling turrets: pvars +0x220, the UID their receive (func_L40_004250A0) copies in; +0x200 is
 *     the aim point (the target moby's position, floats) and +0x230 the target's moby;
 *   Rangers: pvars +0x368, the target their update (func_L40_0040B1D0, type 1 sub-state 0) applies
 *     on every console at the message's time; +0x2B4 is the owner's think's own choice, never set
 *     on the other consoles. */
static uint32_t target_of(int cls, gaddr moby) {
    const gaddr pv = (gaddr)rd32(moby + MOBY_PVARS);

    if (!readable(pv)) {
        return 0xFFFFFFFFu;
    }

    if (cls == 0x1AD6) {
        return (uint32_t)rd32(pv + 0x220);
    }

    if (is_turret(cls)) {
        return (uint32_t)rd32(pv + 0x200);
    }

    if (cls == 0x109F) {
        return (uint32_t)rd32(pv + 0x368);
    }

    return 0xFFFFFFFFu;
}

/* Writes the target of a unit or turret: its UID, and the slot of the player it names. */
static void target_words(uint32_t tuid, int slots) {
    rac3_mp_log(" tuid=0x%08X tslot=%d", tuid, slot_of_uid(tuid, slots));
}

/* ---- One hero ---- */

static void hero_line(int slot, int ev, int me, int32_t nt, int64_t ms) {
    const gaddr h = rac3_mp_wide_hero(slot);
    const gaddr np = rac3_mp_wide_net_player(slot);
    const gaddr gs = (gaddr)rd32(GS_POINTER);
    const gaddr moby = (gaddr)rd32(h + HERO_MOBY);
    const gaddr cl = rac3_mp_wide_settings(GS_CLIENT, slot);

    head("hero", ev, me, nt, ms);
    rac3_mp_log(
        " slot=%d uid=0x%08X cl=%d local=%d att=%d act=%d team=%d veh=0x%X",
        slot,
        (uint32_t)rd32(h + HERO_UID),
        gs != 0 && cl != 0 ? rd16(cl) : -9,
        rd8(h + HERO_LOCAL),
        readable(np) ? rd16(np + NP_ATTACHED) : -1,
        readable(np) ? rd16(np + NP_ACTIVE) : -1,
        rd32(h + HERO_TEAM),
        (uint32_t)rd32(h + HERO_VEHICLE)
    );
    rac3_mp_log(
        " mob=%d st=%d x=%.2f y=%.2f z=%.2f\n",
        moby != 0,
        moby != 0 ? (int8_t)rd8(moby + MOBY_STATE) : -99,
        rdf(h + HERO_POS),
        rdf(h + HERO_POS + 4),
        rdf(h + HERO_POS + 8)
    );
}

/* ---- A remote hero's playback and correction state (OPENRAC_RAC3_MP_PROBE=SECONDS,corr) ----
 *
 * The receiving side of the position stream, all from rac3-decomp src/levels/shared:
 * func_L39_00662C90 (L39_00662C90.c) and func_L39_00664760 (L39_00663950.c) play a remote hero's
 * channel 9 states four frames each. NetPlayer +0xC44 the state being played (its sequence +0x16,
 * its quantized position u16 +0x10/+0x12/+0x14 in 1/64 units, flag 0x1000000 of +0x14 for the
 * extended block, the next queued state at +0x98), +0xC31 the frame in it (0..3). Hero: +0x4D30
 * the received position, +0x4D40 the hero's position at frame 2, +0x4D50 the error, +0x4D20
 * armed, +0x4D23 the correction frames left, +0x4D88 the sequence frame 2 saw, +0x15A0 and +0x4D90
 * the correction velocities; +0x19E4 / +0x19E6 the (obfuscated) state words the corrections test. */
static uint32_t state_decode(int map, gaddr p) {
    /* The copy of D_L39_004997E0 in maps 40 and 41 (PAL's from each map's func_L39_00664760, NTSC-U's
     * from rac3-decomp's config/us/levels/names.tsv); other maps are not decoded (-1). */
    gaddr table = 0;

#ifdef RAC3_PAL
    if (map == 40) {
        table = 0x003BFE20u;
    } else if (map == 41) {
        table = 0x003BF460u;
    }
#else
    if (map == 40) {
        table = 0x003BFF60u;
    } else if (map == 41) {
        table = 0x003BF5A0u;
    }
#endif

    uint8_t b[8];
    uint32_t w0, w1;
    const int n = rd8(p);

    if (table == 0) {
        return 0xFFFFFFFFu;
    }

    if (n == 0) {
        return 0;
    }

    const int k = (int)((p - (gaddr)n) & 7u);

    for (int i = 0, j = 0; i < 40; i += 5, j++) {
        b[j] = (uint8_t)rd8(table + (gaddr)(n + 1) + (gaddr)(((k + i) & 7) * 255));
    }

    memcpy(&w0, b, 4);
    memcpy(&w1, b + 4, 4);
    w0 ^= (uint32_t)p;
    w1 ^= w0;
    return w1;
}

static float hit_points(int map, gaddr hero) {
    const uint32_t bits = state_decode(map, hero + HERO_HIT_POINTS);
    float v;

    memcpy(&v, &bits, sizeof v);
    return v;
}

/* Of a console's own hero. */
static int is_dead(int map, gaddr hero) {
    return hit_points(map, hero) <= 0;
}

/* What this console shows of a hero this frame. */
static void see_line(int map, int slot, int me, int32_t nt, int64_t ms) {
    const gaddr h = rac3_mp_wide_hero(slot);

    head("see", 1, me, nt, ms);
    rac3_mp_log(
        " slot=%d own=%d x=%.3f y=%.3f z=%.3f hp=%.1f item=%d veh=%d morph=%d\n",
        slot,
        rd8(h + HERO_LOCAL) != 0,
        rdf(h + HERO_POS),
        rdf(h + HERO_POS + 4),
        rdf(h + HERO_POS + 8),
        (double)hit_points(map, h),
        rd32(h + HERO_ITEM),
        rd32(h + HERO_VEHICLE) != 0,
        rd32(h + HERO_MORPHED) != 0
    );
}

/* A mine's variables: its thrower's slot and the shot's id, the same on every console. */
#define MINE_OWNER 0x7Cu
#define MINE_SHOT 0x7Eu

void rac3_mp_probe_mine(gaddr moby) {
    const gaddr vars = (gaddr)rd32(moby + MOBY_PVARS);
    const int slot = readable(vars) ? rd16(vars + MINE_OWNER) & 0xFFFF : SLOTS_MAX;

    if (!cfg.corr || !st.started || slot >= SLOTS_MAX) {
        return;
    }

    const gaddr thrower = rac3_mp_wide_player(slot);

    rac3_mp_log(
        "probe mine ms=%" PRId64 " slot=%d shot=%d own=%d st=%d x=%.2f y=%.2f z=%.2f\n",
        epoch_ms(),
        slot,
        rd16(vars + MINE_SHOT) & 0xFFFF,
        thrower != 0 && rd8(thrower + HERO_LOCAL) != 0,
        rd8(moby + MOBY_STATE),
        rdf(moby + MOBY_POS),
        rdf(moby + MOBY_POS + 4),
        rdf(moby + MOBY_POS + 8)
    );
}

static void corr_line(int map, int slot, int me, int32_t nt, int64_t ms) {
    const gaddr h = rac3_mp_wide_hero(slot);
    const gaddr np = rac3_mp_wide_net_player(slot);
    const gaddr t = readable(np) ? (gaddr)rd32(np + 0xC44) : 0;
    const gaddr r = readable(t) ? (gaddr)rd32(t + 0x98) : 0;
    int depth = 0;

    for (gaddr q = t; readable(q) && depth < 32; q = (gaddr)rd32(q + 0x98)) {
        depth++;
    }

    head("corr", 1, me, nt, ms);
    rac3_mp_log(
        " slot=%d idx=%d q=%d seq=%d nseq=%d ext=%d tx=%.2f ty=%.2f tz=%.2f c42=%d c3c=%d c41=%d",
        slot,
        readable(np) ? rd8(np + 0xC31) : -1,
        depth,
        readable(t) ? rd8(t + 0x16) : -1,
        readable(r) ? rd8(r + 0x16) : -1,
        readable(t) ? ((uint32_t)rd32(t + 0x14) & 0x1000000u) != 0 : -1,
        readable(t) ? (rd16(t + 0x10) & 0xFFFF) / 64.0f : 0.0f,
        readable(t) ? (rd16(t + 0x12) & 0xFFFF) / 64.0f : 0.0f,
        readable(t) ? (rd16(t + 0x14) & 0xFFFF) / 64.0f : 0.0f,
        readable(np) ? rd8(np + 0xC42) : -1,
        readable(np) ? rd32(np + 0xC3C) : 0,
        readable(np) ? (int8_t)rd8(np + 0xC41) : 0
    );
    rac3_mp_log(
        " x=%.3f y=%.3f z=%.3f r=%.3f,%.3f,%.3f p2=%.3f,%.3f,%.3f e=%.3f,%.3f,%.3f",
        rdf(h + HERO_POS),
        rdf(h + HERO_POS + 4),
        rdf(h + HERO_POS + 8),
        rdf(h + 0x4D30),
        rdf(h + 0x4D34),
        rdf(h + 0x4D38),
        rdf(h + 0x4D40),
        rdf(h + 0x4D44),
        rdf(h + 0x4D48),
        rdf(h + 0x4D50),
        rdf(h + 0x4D54),
        rdf(h + 0x4D58)
    );
    rac3_mp_log(
        " arm=%d n22=%d left=%d s88=%d st=0x%X st6=0x%X v15a0=%.3f,%.3f,%.3f v4d90=%.3f,%.3f,%.3f "
        "v120=%.3f,%.3f,%.3f\n",
        rd8(h + 0x4D20),
        rd8(h + 0x4D22),
        rd8(h + 0x4D23),
        rd32(h + 0x4D88),
        state_decode(map, h + 0x19E4),
        state_decode(map, h + 0x19E6),
        rdf(h + 0x15A0),
        rdf(h + 0x15A4),
        rdf(h + 0x15A8),
        rdf(h + 0x4D90),
        rdf(h + 0x4D94),
        rdf(h + 0x4D98),
        rdf(h + 0x120),
        rdf(h + 0x124),
        rdf(h + 0x128)
    );
}

/* ---- One unit, guber, vehicle ---- */

static void unit_line(
    const struct probe_map* pm, int i, int ev, int me, int32_t nt, int64_t ms, int slots
) {
    const gaddr e = pm->units + UNIT_SIZE * (gaddr)i;
    const gaddr moby = (gaddr)rd32(e + 0x1C);
    const int cls = readable(moby) ? rd16(moby + MOBY_CLASS) & 0xFFFF : 0;

    head("unit", ev, me, nt, ms);
    rac3_mp_log(
        " idx=%d uid=0x%08X own=%d mine=%d act=%d",
        i,
        (uint32_t)rd32(e),
        rd32(e + 0x3C),
        rd8(e + 0x30),
        rd8(e + 0x31)
    );

    if (readable(moby)) {
        const gaddr pv = (gaddr)rd32(moby + MOBY_PVARS);

        target_words(target_of(cls, moby), slots);
        rac3_mp_log(
            " hp=%.1f team=%d rng=%.1f",
            readable(pv) && is_unit_class(cls) ? rdf(pv + 0x30) : -1.0f,
            readable(pv) && cls == 0x109F ? rd32(pv + 0x2B8) : -9,
            readable(pv) && cls == 0x109F ? rdf(pv + 0x2C0) : 0.0f
        );
        moby_tail(moby);
    } else {
        rac3_mp_log(" cls=0x0 name=none\n");
    }
}

static void guber_line(gaddr g, int ev, int me, int32_t nt, int64_t ms, int slots) {
    const gaddr moby = (gaddr)rd32(g + 0x18);
    const int cls = readable(moby) ? rd16(moby + MOBY_CLASS) & 0xFFFF : 0;

    head("guber", ev, me, nt, ms);
    rac3_mp_log(" uid=0x%08X own=%d gst=%d", (uint32_t)rd32(g), rd32(g + 4), rd32(g + 8));

    if (readable(moby)) {
        const gaddr pv = (gaddr)rd32(moby + MOBY_PVARS);

        target_words(target_of(cls, moby), slots);
        rac3_mp_log(
            " hp=%.1f link=%d n1=%d n2=%d tteam=%d r0=%.1f r1=%.1f",
            readable(pv) && !is_flag(cls) ? rdf(pv + 0x30) : -1.0f,
            readable(pv) && is_turret(cls) ? rd32(pv + 0x24C) : -1,
            readable(pv) && cls == 0x1A47 ? rd32(pv + 0x1C) : -1,
            readable(pv) && cls == 0x1A47 ? rd32(pv + 0x2C) : -1,
            readable(pv) && is_turret(cls) ? rd32(pv + 0x22C) : -9,
            readable(pv) && is_turret(cls) ? rdf(pv + 0x250) : 0.0f,
            readable(pv) && is_turret(cls) ? rdf(pv + 0x25C) : 0.0f
        );
        moby_tail(moby);
    } else {
        rac3_mp_log(" cls=0x0 name=none\n");
    }
}

static void vehicle_lines(const struct probe_map* pm, int me, int32_t nt, int64_t ms) {
    const int count = rd32(pm->vcount);

    for (int i = 0; i < count && i < 64; i++) {
        const gaddr v = pm->vehicles + VEHICLE_SIZE * (gaddr)i;
        const gaddr moby = (gaddr)rd32(v + 0x2D0);

        head("veh", 0, me, nt, ms);
        rac3_mp_log(
            " idx=%d id=0x%08X type=%d drv=%d flags=0x%X hp=%.1f",
            i,
            (uint32_t)rd32(v),
            rd16(v + 0x2FC),
            slot_of_vehicle(v, SLOTS_MAX),
            (uint32_t)rd32(v + VEHICLE_FLAGS),
            (double)rdf(v + VEHICLE_HIT_POINTS)
        );

        if (readable(moby)) {
            moby_tail(moby);
        } else {
            rac3_mp_log(" cls=0x0 name=none\n");
        }
    }
}

/* ---- The tick ---- */

/* Makes the list of the type-7 gubers in the used list, in the list's order; returns how many. */
static int type7_list(const struct probe_map* pm, gaddr* out, int cap) {
    int n = 0;
    gaddr g = (gaddr)rd32(pm->lists + 4u * GUBER_TYPE7);

    while (readable(g) && n < cap) {
        out[n++] = g;
        g = (gaddr)rd32(g + 0xC);
    }

    return n;
}

/* Puts the hero of `slot` (a local one) at (x, y, z) as the game's respawn does. */
static void warp_hero(gaddr h, float x, float y, float z) {
    const gaddr moby = (gaddr)rd32(h + HERO_MOBY);
    const float v[3] = {x, y, z};

    for (int k = 0; k < 3; k++) {
        wrf(h + HERO_POS + 4u * (unsigned)k, v[k]);
        wrf(h + HERO_POS_COPY + 4u * (unsigned)k, v[k]);
        wrf(h + HERO_SENT_POS + 4u * (unsigned)k, v[k]);

        if (readable(moby)) {
            wrf(moby + MOBY_POS + 4u * (unsigned)k, v[k]);
        }
    }
}

#define DUEL_LIFT 0.2f
#define WRENCH 10
#define WRENCH_REACH 1.5f
#define VEHICLE_SIDE 3.5f
#define VEHICLE_COMES_BACK 7
#define VEHICLE_OUT_OF_PLAY 8

/* linked_vehicle_flags_update does this when a node is taken. */
static void vehicles_in_play(const struct probe_map* pm) {
    const int count = pm != NULL ? rd32(pm->vcount) : 0;

    for (int i = 0; i < count; i++) {
        const gaddr v = pm->vehicles + (unsigned)i * VEHICLE_SIZE;
        const gaddr moby = (gaddr)rd32(v + VEHICLE_MOBY);

        if (readable(moby) && rd8(moby + MOBY_ACTION) == VEHICLE_OUT_OF_PLAY) {
            GREF(uint8_t, moby + MOBY_ACTION) = VEHICLE_COMES_BACK;
            GREF(int32_t, v + VEHICLE_WAITS) = 1;
        }
    }
}

/* Puts a hero on foot at the first vehicle with nobody in it in play. */
static void to_vehicle(const struct probe_map* pm, gaddr player) {
    const int count = pm != NULL && rd32(player + HERO_VEHICLE) == 0 ? rd32(pm->vcount) : 0;

    for (int i = 0; i < count; i++) {
        const gaddr v = pm->vehicles + (unsigned)i * VEHICLE_SIZE;
        const gaddr moby = (gaddr)rd32(v + VEHICLE_MOBY);

        if (readable(moby) && rd32(v + VEHICLE_DRIVER) == 0
            && rd8(moby + MOBY_ACTION) < VEHICLE_COMES_BACK) {
            warp_hero(
                player,
                rdf(moby + MOBY_POS) + VEHICLE_SIDE,
                rdf(moby + MOBY_POS + 4),
                rdf(moby + MOBY_POS + 8) + DUEL_LIFT
            );
            return;
        }
    }
}

#define HERO_GADGET_BOX 0x1A40u
#define MOBY_YAW 0xF8u
#define SETTINGS_ENDLESS_AMMO 0x19Bu

void rac3_mp_probe_arm(gaddr player, void (*give)(gaddr, int, int), int (*equip)(int, int)) {
    static int armed = -1;
    static int32_t placed;
    const gaddr settings = GREF(gaddr, GS_POINTER), moby = (gaddr)rd32(player + HERO_MOBY);

    if (!st.started || !settings || rd8(player + HERO_LOCAL) == 0 || !readable(moby)) {
        return;
    }

    /* A dead hero waits for its respawn. */
    if (is_dead(openrac_game_loaded_overlay(), player)) {
        return;
    }

    const int32_t now = GREF(int32_t, NET_TIME);

    if (cfg.arm_count > 0 && cfg.arm_seconds > 0) {
        const int turn = (now - st.start_nt) / (cfg.arm_seconds * 1000) % cfg.arm_count;
        const int id = cfg.arms[turn];

        GREF(uint8_t, settings + SETTINGS_ENDLESS_AMMO) = 1;

        /* A hero that died has lost its weapons. */
        if (turn != armed || (now - placed >= 1000 && rd32(player + HERO_ITEM) != id)) {
            give(player + HERO_GADGET_BOX, id, 1);
            equip((int)(player + HERO_GADGET_BOX), id);
        }

        if (turn != armed) {
            armed = turn;
            rac3_mp_log("probe arm nt=%d ms=%" PRId64 " gadget=%d\n", (int)now, epoch_ms(), id);
        }
    }

    if (now - placed < 1000) {
        return;
    }

    placed = now;

    if (cfg.ride) {
        vehicles_in_play(map_row(openrac_game_loaded_overlay()));
    }

    if (cfg.ride == 1) {
        to_vehicle(map_row(openrac_game_loaded_overlay()), player);
    }

    for (int s = 0; cfg.duel > 0 && s < SLOTS_MAX; s++) {
        const gaddr other = rac3_mp_wide_hero(s);

        if (other != 0 && rd8(other + HERO_LOCAL) == 0) {
            const float yaw = GREF(float, moby + MOBY_YAW);

            const float away =
                rd32(player + HERO_ITEM) == WRENCH ? fminf(cfg.duel, WRENCH_REACH) : cfg.duel;

            warp_hero(
                player,
                GREF(float, other + HERO_POS) - away * cosf(yaw),
                GREF(float, other + HERO_POS + 4) - away * sinf(yaw),
                GREF(float, other + HERO_POS + 8) + DUEL_LIFT
            );
            break;
        }
    }
}

/* ---- The flags of Capture the Flag ---- */

static int flag_at_home(gaddr moby, gaddr vars) {
    const float x = rdf(moby + MOBY_POS) - rdf(vars + FLAG_HOME);
    const float y = rdf(moby + MOBY_POS + 4) - rdf(vars + FLAG_HOME + 4);
    const float z = rdf(moby + MOBY_POS + 8) - rdf(vars + FLAG_HOME + 8);

    return rd32(vars + FLAG_CARRIER) == -1 && x * x + y * y + z * z < FLAG_AT_HOME * FLAG_AT_HOME;
}

/* The mobys of the flags in play, at most two. Returns how many. */
static int find_flags(const struct probe_map* pm, gaddr* out) {
    const gaddr settings = GREF(gaddr, GS_POINTER);
    gaddr list[GUBER_MAX];
    int n = 0;

    /* The settings lie below what readable() lets through. */
    if (pm == NULL || settings == 0 || GREF(int32_t, settings + SETTINGS_MODE) != MODE_CTF) {
        return 0;
    }

    const int count = type7_list(pm, list, GUBER_MAX);

    for (int i = 0; i < count && n < 2; i++) {
        const gaddr moby = (gaddr)rd32(list[i] + 0x18);

        if (readable(moby) && is_flag(rd16(moby + MOBY_CLASS) & 0xFFFF)
            && readable((gaddr)rd32(moby + MOBY_PVARS))) {
            out[n++] = moby;
        }
    }

    return n;
}

static void flag_lines(const struct probe_map* pm, int me, int32_t nt, int64_t ms) {
    const gaddr scores = pm->map == FLAG_MAP ? (gaddr)rd32(FLAG_SCORES) : 0;
    gaddr flags[2];
    const int count = find_flags(pm, flags);

    for (int i = 0; i < count; i++) {
        const gaddr moby = flags[i], vars = (gaddr)rd32(moby + MOBY_PVARS);

        head("flag", 1, me, nt, ms);
        rac3_mp_log(
            " team=%d st=%d by=%d x=%.2f y=%.2f z=%.2f home=%d blue=%d red=%d\n",
            rd16(vars + FLAG_TEAM),
            rd8(moby + MOBY_STATE),
            rd32(vars + FLAG_CARRIER),
            rdf(moby + MOBY_POS),
            rdf(moby + MOBY_POS + 4),
            rdf(moby + MOBY_POS + 8),
            flag_at_home(moby, vars),
            readable(scores) ? rd32(scores + 8) : -1,
            readable(scores) ? rd32(scores + 12) : -1
        );
    }
}

#define FLAG_LINES_MS 100
#define DAMAGE_CRUSH 8 /* a vehicle that runs a player over, func_L39_00624658 */
#define DAMAGE_DEADLY 20.0f
#define HERO_CRUSH_POINT 0x1D0u

/* Damages the hero as a vehicle that runs it over does, from the first remote player if there is one. */
static void kill_hero(
    gaddr player,
    void (*hurt)(gaddr moby, gaddr from, int flags, gaddr at, gaddr push, float damage)
) {
    const gaddr push = GUEST_SCRATCHPAD + GUEST_SCRATCHPAD_SIZE - 16u;
    uint8_t saved[16];
    gaddr from = 0;

    for (int s = 0; s < SLOTS_MAX && from == 0; s++) {
        const gaddr other = rac3_mp_wide_hero(s);

        from = other != 0 && rd8(other + HERO_LOCAL) == 0 ? (gaddr)rd32(other + HERO_MOBY) : 0;
    }

    memcpy(saved, G(push), sizeof saved);
    memset(G(push), 0, sizeof saved);
    hurt(
        (gaddr)rd32(player + HERO_MOBY),
        from,
        DAMAGE_CRUSH,
        player + HERO_CRUSH_POINT,
        push,
        DAMAGE_DEADLY
    );
    memcpy(G(push), saved, sizeof saved);
}

static void warp_to(gaddr player, gaddr place) {
    warp_hero(player, rdf(place), rdf(place + 4), rdf(place + 8) + DUEL_LIFT);
}

void rac3_mp_probe_flags(
    int map,
    gaddr player,
    void (*hurt)(gaddr moby, gaddr from, int flags, gaddr at, gaddr push, float damage)
) {
    static int step = -1, done, carried;
    static int32_t acted;

    if (!st.started || cfg.flag_step_count == 0 || rd8(player + HERO_LOCAL) == 0
        || !readable((gaddr)rd32(player + HERO_MOBY)) || is_dead(map, player)) {
        return;
    }

    const int32_t now = GREF(int32_t, NET_TIME);
    int due = -1;

    for (int i = 0; i < cfg.flag_step_count; i++) {
        if (now - st.start_nt >= cfg.flag_steps[i].at * 1000) {
            due = i;
        }
    }

    if (due < 0) {
        return;
    }

    if (due != step) {
        step = due;
        done = carried = 0;
        acted = now - 1000;
    }

    if (done || now - acted < 1000) {
        return;
    }

    acted = now;

    const int what = cfg.flag_steps[step].what;
    const int team = rd32(player + HERO_TEAM);
    gaddr flags[2], flag = 0;
    const int count = find_flags(map_row(map), flags);

    for (int i = 0; i < count; i++) {
        const int own = rd16((gaddr)rd32(flags[i] + MOBY_PVARS) + FLAG_TEAM) == team;

        flag = own == (what == FLAG_BACK) ? flags[i] : flag;
    }

    if (flag == 0) {
        return;
    }

    const gaddr vars = (gaddr)rd32(flag + MOBY_PVARS);
    const int state = rd8(flag + MOBY_STATE);
    const int mine = state == FLAG_CARRIED && rd32(vars + FLAG_CARRIER) == rd32(player + HERO_SLOT);

    if (what == FLAG_DIE) {
        if (mine) {
            kill_hero(player, hurt);
        } else {
            done = 1;
        }
    } else if (what == FLAG_BRING && mine) {
        const gaddr cuboids = map == FLAG_MAP ? (gaddr)rd32(FLAG_CUBOIDS) : 0;

        carried = 1;

        if (readable(cuboids)) {
            warp_to(player, cuboids + CUBOID_SIZE * (gaddr)rd32(vars + FLAG_BASE) + CUBOID_POS);
        }
    } else if (what == FLAG_TAKE    ? mine
               : what == FLAG_BRING ? carried && flag_at_home(flag, vars)
                                    : flag_at_home(flag, vars)) {
        done = 1;
    } else if (state == FLAG_LIES) {
        warp_to(player, flag + MOBY_POS);
    }

    rac3_mp_log(
        "probe step ms=%" PRId64 " %s done=%d mine=%d st=%d x=%.2f y=%.2f z=%.2f\n",
        epoch_ms(),
        flag_words[what],
        done,
        mine,
        state,
        rdf(player + HERO_POS),
        rdf(player + HERO_POS + 4),
        rdf(player + HERO_POS + 8)
    );
}

void rac3_mp_probe_tick(int map, int player) {
    (void)player;
    config_read();

    if (cfg.period <= 0 || GREF(int32_t, GS_POINTER) == 0) {
        return;
    }

    const int32_t nt = GREF(int32_t, NET_TIME);

    /* One evaluation a frame, though each local player's update calls this. */
    if (st.started && nt == st.last_nt) {
        return;
    }

    st.last_nt = nt;

    const int me = GREF(int32_t, NET_CLIENT_ME);
    const int slots = rac3_mp_wide_slots() < SLOTS_MAX ? rac3_mp_wide_slots() : SLOTS_MAX;
    int present = 0;

    for (int s = 0; s < slots; s++) {
        present += rac3_mp_wide_hero(s) != 0;
    }

    if (!st.seen) {
        st.seen = 1;
        st.first_nt = nt;
    }

    /* The match has started once every hero the settings name is here and has its moby; or 90 s
     * after the first tick, so a client that never gets a hero shows that in its lines. */
    if (!st.started) {
        int ready = present > 0 && present >= GREF(int32_t, NET_CLIENTS);

        for (int s = 0; ready && s < slots; s++) {
            const gaddr h = rac3_mp_wide_hero(s);

            ready = h == 0 || rd32(h + HERO_MOBY) != 0;
        }

        if (!ready && nt - st.first_nt < 90000) {
            return;
        }

        st.started = 1;
        st.start_nt = nt;
        st.next_nt = nt;
        memset(st.heroes, 0, sizeof st.heroes);
    }

    const int64_t ms = epoch_ms();
    const int snapshot = nt >= st.next_nt;
    const struct probe_map* pm = map_row(map);

    st.events_left = EVENTS_PER_FRAME;

    /* The warps: the local hero of the slot (or the first local hero), once, at its time. */
    for (int i = 0; i < cfg.warp_count; i++) {
        struct warp* w = &cfg.warps[i];
        gaddr h = 0;
        int slot = w->slot;

        for (int k = 0; !w->done && k < slots; k++) {
            const gaddr c = rac3_mp_wide_hero(k);

            if ((w->slot < 0 || w->slot == k) && c != 0 && rd8(c + HERO_LOCAL) != 0) {
                h = c;
                slot = k;
                break;
            }
        }

        if (h != 0 && !is_dead(map, h) && nt - st.start_nt >= w->at * 1000) {
            warp_hero(h, w->x, w->y, w->z);
            w->done = 1;
            rac3_mp_log(
                "probe warp ms=%" PRId64 " nt=%d me=%d slot=%d x=%.2f y=%.2f z=%.2f\n",
                ms,
                (int)nt,
                me,
                slot,
                w->x,
                w->y,
                w->z
            );
        }
    }

    if (snapshot) {
        st.next_nt = nt + cfg.period * 1000;
        head("meta", 0, me, nt, ms);
        rac3_mp_log(
            " map=%d slots=%d heroes=%d clients=%d gs=%d t=%d tables=%d\n",
            map,
            slots,
            present,
            GREF(int32_t, NET_CLIENTS),
            GREF(int32_t, GAME_STATE),
            (nt - st.start_nt) / 1000,
            pm != NULL
        );
    }

    /* Heroes. */
    for (int s = 0; s < slots; s++) {
        const gaddr h = rac3_mp_wide_hero(s);
        const gaddr np = rac3_mp_wide_net_player(s);
        struct hero_seen now =
            {h,
             readable(np) ? rd16(np + NP_ATTACHED) : -1,
             readable(np) ? rd32(np + NP_CLIENT) : -1,
             h != 0 ? rd32(h + HERO_MOBY) != 0 : 0};
        const int changed = memcmp(&now, &st.heroes[s], sizeof now) != 0;

        if (h != 0 && (snapshot || (changed && st.events_left > 0))) {
            hero_line(s, !snapshot, me, nt, ms);
            st.events_left -= !snapshot;
        } else if (h == 0 && st.heroes[s].hero != 0 && st.events_left > 0) {
            head("hero", 1, me, nt, ms);
            rac3_mp_log(" slot=%d gone=1\n", s);
            st.events_left--;
        }

        st.heroes[s] = now;

        if (cfg.corr && h != 0) {
            see_line(map, s, me, nt, ms);

            if (rd8(h + HERO_LOCAL) == 0) {
                corr_line(map, s, me, nt, ms);
            }
        }
    }

    if (pm == NULL) {
        if (snapshot && !st.meta_logged) {
            st.meta_logged = 1;
            rac3_mp_log("probe note map=%d has no address table: heroes only\n", map);
        }

        return;
    }

    static int32_t flags_nt;

    if (cfg.corr && (nt - flags_nt >= FLAG_LINES_MS || nt < flags_nt)) {
        flags_nt = nt;
        flag_lines(pm, me, nt, ms);
    }

    /* The unit table. */
    for (int i = 0; i < UNIT_COUNT; i++) {
        const gaddr e = pm->units + UNIT_SIZE * (gaddr)i;
        const gaddr moby = (gaddr)rd32(e + 0x1C);
        const int cls = readable(moby) ? rd16(moby + MOBY_CLASS) & 0xFFFF : 0;
        struct unit_seen now =
            {rd8(e + 0x31) == 1,
             (uint32_t)rd32(e),
             rd32(e + 0x3C),
             readable(moby) ? (int8_t)rd8(moby + MOBY_STATE) : -99,
             readable(moby) ? target_of(cls, moby) : 0xFFFFFFFFu};
        const int changed = memcmp(&now, &st.units[i], sizeof now) != 0;

        if (now.active && (snapshot || (changed && st.events_left > 0))) {
            unit_line(pm, i, !snapshot, me, nt, ms, slots);
            st.events_left -= !snapshot;
        } else if (!now.active && st.units[i].active && st.events_left > 0) {
            head("unit", 1, me, nt, ms);
            rac3_mp_log(" idx=%d uid=0x%08X gone=1\n", i, st.units[i].uid);
            st.events_left--;
        }

        st.units[i] = now;
    }

    /* The type-7 gubers: turrets and node columns. */
    {
        gaddr list[GUBER_MAX];
        const int n = type7_list(pm, list, GUBER_MAX);
        struct guber_seen next[GUBER_MAX];

        for (int i = 0; i < n; i++) {
            const gaddr g = list[i];
            const gaddr moby = (gaddr)rd32(g + 0x18);
            const int cls = readable(moby) ? rd16(moby + MOBY_CLASS) & 0xFFFF : 0;

            next[i] = (struct guber_seen){(uint32_t)rd32(g),
                                          rd32(g + 4),
                                          readable(moby) ? (int8_t)rd8(moby + MOBY_STATE) : -99,
                                          readable(moby) ? target_of(cls, moby) : 0xFFFFFFFFu};

            const struct guber_seen* before = NULL;

            for (int k = 0; k < st.guber_count; k++) {
                if (st.gubers[k].uid == next[i].uid) {
                    before = &st.gubers[k];
                    break;
                }
            }

            const int changed = before == NULL || before->owner != next[i].owner
                                || before->state != next[i].state || before->tuid != next[i].tuid;

            if (snapshot || (changed && st.events_left > 0)) {
                guber_line(g, !snapshot, me, nt, ms, slots);
                st.events_left -= !snapshot;
            }
        }

        for (int k = 0; k < st.guber_count; k++) {
            int still = 0;

            for (int i = 0; i < n; i++) {
                still |= next[i].uid == st.gubers[k].uid;
            }

            if (!still && st.events_left > 0) {
                head("guber", 1, me, nt, ms);
                rac3_mp_log(" uid=0x%08X gone=1\n", st.gubers[k].uid);
                st.events_left--;
            }
        }

        memcpy(st.gubers, next, sizeof(struct guber_seen) * (size_t)n);
        st.guber_count = n;
    }

    if (snapshot) {
        vehicle_lines(pm, me, nt, ms);
    }
}
