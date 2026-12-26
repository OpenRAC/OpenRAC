/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Net objects, DME's replicated records (the game settings, the slots, the players' state), kept by
 * the port instead of DME: a store of up to OBJ_MAX objects, what is sent when one changes, and
 * what is applied when the room sends one. Also the game's nwobj functions it stands in for.
 *
 * Owns the store (`objs`, `obj_type`), the wide game settings object (`gs_wide`, mp_wide.c) and the
 * ids it hands out. The room's packets that carry them are RELAY_OBJECT* (mp_protocol.h). */

#include "mp_hits.h"
#include "mp_late.h"
#include "mp_net_internal.h"
#include "openrac/game_host.h"

/* Table ordinals from mp/wide.json, shared with the translated loads in func_00199A60
 * and func_L39_00575CC8. The map globals differ between overlays and regions. */
uint32_t rac3_mp_wide_address(uint32_t address, int table);
#define NET_PLAYERS_TABLE 8
#define MAP_PLAYERS_TABLE 19
#define PLAYER_SLOT 0x54
#define PLAYER_BYTES 0x90
#define SETTINGS RAC3_MADDR(0x00241640u)
#define ATTACH_CALLBACK (SETTINGS - 0xFF0u) /* D_00240650, US D_002407D0 */

static const gaddr map_players[] = {
    RAC3_LADDR(40, 0x00249330u),
    RAC3_LADDR(41, 0x00249530u),
    RAC3_LADDR(42, 0x00249420u),
    RAC3_LADDR(43, 0x002492A0u),
    RAC3_LADDR(44, 0x00249320u),
    RAC3_LADDR(45, 0x002492A0u),
    RAC3_LADDR(46, 0x00248EA0u),
    RAC3_LADDR(47, 0x00248FA0u),
    RAC3_LADDR(48, 0x00248FA0u),
    RAC3_LADDR(49, 0x00248FA0u),
    RAC3_LADDR(50, 0x00249330u),
    RAC3_LADDR(51, 0x00249530u),
    RAC3_LADDR(52, 0x00249420u),
    RAC3_LADDR(53, 0x002492A0u),
#ifdef RAC3_NTSC
    /* NTSC-U levels 54 and 55 have their own programs. Their player
     * arrays share the data addresses of 44 and 45. Their free lists
     * at +0x140 are read by 005420B8 and 0053F820 respectively. */
    RAC3_LADDR(44, 0x00249320u),
    RAC3_LADDR(45, 0x002492A0u),
#endif
};

/* The same base locates the map's unit inbox free list at +0x140. */
gaddr mp_net_map_players(void) {
    const int map = openrac_game_loaded_overlay();
    if (map < 40 || (size_t)(map - 40) >= sizeof map_players / sizeof map_players[0]) {
        return 0;
    }
    return map_players[map - 40];
}

gaddr mp_net_map_player(int slot) {
    const gaddr players = mp_net_map_players();

    if (!players || slot < 0 || slot >= GAME_CLIENTS) {
        return 0;
    }

    return GREF(gaddr, rac3_mp_wide_address(players + 4u * (unsigned)slot, MAP_PLAYERS_TABLE));
}

/* The object callbacks index the NetPlayer array by gameplay slot. */
static gaddr net_player(int slot) {
    return rac3_mp_wide_address(RAC3_MADDR(0x0022F3D0u) + 0xC70u * slot, NET_PLAYERS_TABLE);
}

/* The native store reproduces the lookup record of func_0016FD68. The
 * elected host publishes settings, and each client publishes its PlayerData.
 * Full wire records become field updates before entering the game. */
#define OBJ_MAX 64
#define OBJ_TYPES 16

static struct {
    int32_t size, on_create, on_update, on_destroy;
} obj_type[OBJ_TYPES];

/* func_0016FD68 allocates 0x44 bytes plus aligned data, shadow, peer copies and field times.
 * Both registered types fit 0x200 bytes. Reuse the backing memory across rooms. */
#define OBJ_BYTES 0x200u
#define OBJ_DATA 0x50u
#define OBJ_ACKS (OBJ_DATA + 2 * OBJ_BYTES)
#define OBJ_TIMES (OBJ_ACKS + ROOM_MAX * 4)
#define OBJ_STORAGE (OBJ_TIMES + 32 * 4)

static struct {
    int32_t id, type, owner, creator, state, session;
    uint32_t generation, revision;
    gaddr record, data;
    uint8_t* sent; /* the data as last sent, for the owner's change check */
} objs[OBJ_MAX];

static int obj_count, obj_next = 1;

/* OBJECT_GAME_SETTINGS_WIDE (host/mp_wide.c): slots 8-23 of the settings object's arrays, kept
 * beside the game's object of that type ("tNW_GameSettings") and sent with it, first, in a room of
 * more than 8. One a console, as the game has one settings object. */
static struct {
    int32_t type; /* the settings object's type, -1 until the game registers it */
    gaddr data;
    uint8_t* sent;
} gs_wide = {-1, 0, NULL};

/* Older rooms send wide slots immediately before the ordinary object. Never expose
 * either half until the base arrives from the same publisher. */
static struct {
    int32_t from, id;
    uint32_t revision, generation;
    uint8_t data[DME_PACKET_MAX];
} pending_wide;

/* Makes the settings object's wide part on first use, then clears it and marks it as sent. */
static void gs_wide_make(void) {
    /* The guest memory and the sent copy are made once and kept. */
    if (gs_wide.data == 0) {
        gs_wide.data = openrac_guest_static(rac3_mp_wide_object_size());
        gs_wide.sent = calloc(1, rac3_mp_wide_object_size());
    }

    rac3_mp_wide_object_clear(gs_wide.data);
    memcpy(gs_wide.sent, G(gs_wide.data), rac3_mp_wide_object_size());
    rac3_mp_wide_object(gs_wide.data);
}

/* Returns nonzero when object `i` is the settings object and the room is wider than 8, so its wide
 * part goes with it. */
static int gs_wide_sends(int i) {
    return objs[i].type == gs_wide.type && gs_wide.data != 0 && rac3_mp_wide_slots() > 8;
}

/* Returns the index in objs of the object with id `id`, or -1. */
static int obj_find(int32_t id) {
    /* The object table is small, so it is searched in order. */
    for (int i = 0; i < obj_count; i++) {
        /* The net object's id is its key. */
        if (objs[i].id == id && objs[i].generation == dme.generation) {
            return i;
        }
    }

    return -1;
}

/* Adds object `id` of a registered `type` with its record and data in the game's memory; returns
 * its index, or -1. */
static int obj_new(int32_t id, int32_t type, int32_t owner, int32_t creator, int state) {
    /* A full table, or a type the game has not registered, gets no object. */
    const member* m = mp_net_room_member_at(creator);
    if (!m || obj_count == OBJ_MAX || type < 0 || type >= OBJ_TYPES || obj_type[type].size <= 0
        || obj_type[type].size > (int)OBJ_BYTES) {
        return -1;
    }

    const int i = obj_count++;
    const gaddr record = objs[i].record ? objs[i].record : openrac_guest_static(OBJ_STORAGE);
    memset(G(record), 0, OBJ_STORAGE);
    objs[i].generation = dme.generation;
    objs[i].session = m->id;
    objs[i].state = state;
    objs[i].id = id;
    objs[i].type = type;
    objs[i].owner = owner;
    objs[i].creator = creator;
    objs[i].record = record;
    objs[i].data = record + OBJ_DATA;
    objs[i].sent = G(objs[i].data + OBJ_BYTES);
    GREF(uint8_t, record) = (uint8_t)type;
    GREF(uint8_t, record + 2) = (uint8_t)state;
    GREF(int32_t, record + 4) = owner;
    GREF(int32_t, record + 8) = creator;
    GREF(gaddr, record + 0x1C) = objs[i].data;
    GREF(gaddr, record + 0x20) = objs[i].data + OBJ_BYTES;
    GREF(gaddr, record + 0x38) = record + OBJ_ACKS;
    GREF(gaddr, record + 0x3C) = record + OBJ_TIMES;

    /* The settings object gets its wide part beside it. */
    if (type == gs_wide.type) {
        gs_wide_make();
    }

    return i;
}

static void gs_log(const char* who);

/* func_00171B78 leaves an unowned object with its creator. Only the elected host
 * replicates GameSettings, including the map barrier after func_00199A20. */
static int publisher(int i, int32_t session) {
    const int client = mp_net_room_index_of(session);
    const int authority = objs[i].owner < 0 ? objs[i].creator : objs[i].owner;
    return client >= 0 && client == authority && objs[i].generation == dme.generation
           && (objs[i].type != gs_wide.type || room.host == session);
}

/* func_00170AE0 advances the shared shadow on broadcast only. A revision on both
 * records keeps the old wire prefix readable while making a split snapshot atomic. */
static int obj_send(int i, int32_t target) {
    const int32_t size = obj_type[objs[i].type].size;
    const uint32_t wide = gs_wide_sends(i) ? rac3_mp_wide_object_size() : 0;
    if (!room.in || !publisher(i, srv.session) || (target && !mp_net_room_member(target))) {
        return 8;
    }
    if (!mp_net_srv_room(wide + (size_t)size + 64)) {
        mp_net_drop(srv.session, RELAY_OBJECT, -1, "object-send");
        return 12;
    }
    const int settings = objs[i].type == gs_wide.type;
    if (settings) {
        /* The game sends the settings from inside its join handler, still with the values that let
         * a late player in. */
        mp_late_end();
        mp_net_party_frame();
    }
    const uint32_t revision = ++objs[i].revision;
    if (wide) {
        mp_net_srv_begin(PACKET_RELAY, -1);
        mp_net_srv_i32(target);
        mp_net_srv_u8(RELAY_OBJECT_WIDE);
        mp_net_srv_i32(objs[i].id);
        mp_net_srv_bytes(G(gs_wide.data), wide);
        mp_net_srv_i32((int32_t)revision);
        mp_net_srv_end();
    }
    mp_net_srv_begin(PACKET_RELAY, -1);
    mp_net_srv_i32(target);
    mp_net_srv_u8(RELAY_OBJECT);
    mp_net_srv_i32(objs[i].id);
    mp_net_srv_i32(objs[i].type);
    mp_net_srv_i32(objs[i].owner);
    mp_net_srv_i32(objs[i].creator);
    mp_net_srv_bytes(G(objs[i].data), (size_t)size);
    if (settings) {
        mp_net_srv_i32((int32_t)revision);
        /* A join may straddle a 2^30 ms boundary. Use the host's original epoch. */
        mp_net_srv_i32((int32_t)(room.origin >> 30));
    }
    mp_net_srv_end();
    if (srv.stream == NULL) {
        mp_net_drop(srv.session, RELAY_OBJECT, -1, "object-link");
        return 12;
    }
    const int32_t now = GREF(int32_t, NET_BLOCK + 0x128);
    if (target) {
        const int client = mp_net_room_index_of(target);
        GREF(int32_t, objs[i].record + OBJ_ACKS + 4 * client) = now;
    } else {
        GREF(int32_t, objs[i].record + 0x34) = now;
        memcpy(objs[i].sent, G(objs[i].data), (size_t)size);
        if (wide) {
            memcpy(gs_wide.sent, G(gs_wide.data), wide);
        }
    }
    if (mp_net_log() && settings) {
        rac3_mp_log(
            "[info] rac3: settings send session=%d target=%d id=%08x rev=%u\n",
            srv.session,
            target,
            (unsigned)objs[i].id,
            revision
        );
        gs_log("sent");
    }
    return 0;
}

/* DME's update sends what changed in the objects this console owns, every frame (the game edits
 * them in place: slot states, ready, start times). The port's update does the same, whole. */
void mp_net_obj_send_changes(void) {
    for (int i = 0; i < obj_count; i++) {
        if (publisher(i, srv.session)
            && (memcmp(objs[i].sent, G(objs[i].data), (size_t)obj_type[objs[i].type].size) != 0
                || (gs_wide_sends(i)
                    && memcmp(gs_wide.sent, G(gs_wide.data), rac3_mp_wide_object_size()) != 0))) {
            obj_send(i, 0);
        }
    }
}

/* The type's callbacks take the creator's client index and the object id; on_update's field is -1
 * for the whole object (-2 is "the owner changed", which the game's callbacks ignore). */
static void obj_callback(int32_t fn, int32_t creator, int32_t id, int32_t field, int with_field) {
    /* The game may leave a callback unset, and an unset one is skipped. */
    if (fn == 0) {
        return;
    }

    /* on_update takes the field as a third argument; on_create and on_destroy do not. */
    if (with_field) {
        GFN(void (*)(int, int, int), (gaddr)fn)(creator, id, field);
    } else {
        GFN(void (*)(int, int), (gaddr)fn)(creator, id);
    }
}

/* func_0016F378 passes creator and ID to both registered destructors
 * while the object is still available for lookup. */
static void obj_destroy(int i) {
    const int type = objs[i].type;
    const int32_t fn = obj_type[type].on_destroy;
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: object destroy gen=%u session=%d client=%d id=%08x state=%d\n",
            dme.generation,
            objs[i].session,
            objs[i].creator,
            (unsigned)objs[i].id,
            objs[i].state
        );
    }
    obj_callback(fn, objs[i].creator, objs[i].id, 0, 0);
    if (dme.player_object[objs[i].creator] == objs[i].id) {
        dme.player_object[objs[i].creator] = 0;
    }
    const gaddr record = objs[i].record;
    objs[i] = objs[--obj_count];
    memset(&objs[obj_count], 0, sizeof objs[0]);
    objs[obj_count].record = record;
    memset(G(record), 0, OBJ_STORAGE);
}

/* func_0016F700. Keep settings available to the player removal callbacks until the end.
 * The core's removal pass is func_00199D28 on NTSC-U (config/us/map.tsv). */
static void obj_finish_removals(void) {
    if (GREF(int32_t, RAC3_MADDR(0x00241640u) + 4)) {
#ifdef RAC3_PAL
        GFN(void (*)(void), 0x00199BE8u)();
#else
        GFN(void (*)(void), 0x00199D28u)();
#endif
    }
}

/* The match is over and the room goes on: every hero's object goes, as it would with the game left.
 * The settings object stays. */
void mp_net_obj_end_match(void) {
    for (int i = obj_count - 1; i >= 0; i--) {
        if (objs[i].type != gs_wide.type) {
            obj_destroy(i);
        }
    }
    obj_finish_removals();
}

/* A generation has ended. Keep only the type registrations and reusable guest storage. */
void mp_net_obj_reset(void) {
    for (int i = obj_count - 1; i >= 0; i--) {
        if (objs[i].type != gs_wide.type) {
            obj_destroy(i);
        }
    }
    if (obj_count || dme.joined) {
        obj_finish_removals();
    }
    while (obj_count) {
        obj_destroy(obj_count - 1);
    }
    obj_next = 1;
    memset(&pending_wide, 0, sizeof pending_wide);
    if (gs_wide.data) {
        rac3_mp_wide_object_clear(gs_wide.data);
        memset(gs_wide.sent, 0, rac3_mp_wide_object_size());
        rac3_mp_wide_object(0);
    }
}

/* func_001725C0 runs after the client callback removed this client from GameSettings.
 * State 2 belongs to the departing player. States 3 and 4 follow the elected host. */
void mp_net_obj_depart(int client, int32_t session) {
    const int host = mp_net_room_index_of(room.host);
    for (int i = obj_count - 1; i >= 0; i--) {
        if (objs[i].session == session && objs[i].state == 2) {
            obj_destroy(i);
        }
    }
    dme.player_object[client] = 0;
    /* func_00199B78 defers the map callback. Finish that pass before
     * releasing the owner's remaining records or admitting a replacement. */
    obj_finish_removals();
    for (int i = obj_count - 1; i >= 0; i--) {
        const gaddr record = objs[i].record;
        GREF(int32_t, record + OBJ_ACKS + 4 * client) = 0;
        if (objs[i].session == session) {
            if (objs[i].state != 3 && objs[i].state != 4) {
                obj_destroy(i);
                continue;
            }
            /* GameSettings follows the explicit HOST_CHANGED transaction, which
             * can be on either side of LEFT. */
            if (host >= 0 && objs[i].type != gs_wide.type) {
                objs[i].session = room.host;
                objs[i].creator = host;
                GREF(int32_t, record + 8) = host;
            }
        }
        if (objs[i].owner == client) {
            objs[i].owner = -1;
            GREF(int32_t, record + 4) = -1;
            obj_callback(obj_type[objs[i].type].on_update, -1, objs[i].id, -2, 1);
        }
    }
}

/* func_00199A60 binds only the first PlayerData in a slot. Recheck the actual record,
 * including its creating session, before letting map code attach that player. */
static int player_bound(int slot, const member* m, gaddr p) {
    const gaddr data = GREF(gaddr, p + 4);
    if (!data || GREF(int32_t, p) != m->index || !GREF(int16_t, p + 0x1A2)) {
        return 0;
    }
    for (int i = 0; i < obj_count; i++) {
        if (objs[i].data == data && objs[i].session == m->id && objs[i].state == 2
            && objs[i].generation == dme.generation) {
            return GREF(int32_t, data + PLAYER_SLOT) == slot;
        }
    }
    return 0;
}

/* Repeat the state-17 sweep while func_L39_0061C118's constructor is installed. The map
 * itself still runs func_L39_0066B7C8 exactly once when the actual hero count agrees. */
int mp_net_obj_reconcile(void) {
    const gaddr gs = GREF(gaddr, SETTINGS);
    const gaddr players = mp_net_map_players();
    if (!dme.joined || !gs || !players || !GREF(gaddr, ATTACH_CALLBACK)) {
        if (dme.heroes_ready) {
            rac3_mp_hits_reset();
        }

        dme.heroes_ready = 0;
        dme.playing = 0;
        return 0;
    }

    const int me = mp_net_room_index_of(srv.session);
    const int64_t now = mp_net_host_ms();
    int count = 0, attached = 0, locals = 0, extra = 0, loading = 0;
    for (int slot = 0; slot < GAME_CLIENTS; slot++) {
        const int client = GREF(int16_t, rac3_mp_wide_settings(0xE0, slot));
        const gaddr entry = rac3_mp_wide_address(players + 4u * slot, MAP_PLAYERS_TABLE);
        if (client < 0) {
            extra += GREF(gaddr, entry) != 0;
            continue;
        }
        count++;
        member* m = mp_net_room_member_at(client);
        const gaddr p = net_player(slot);
        const int bound = m && player_bound(slot, m, p);

        /* The match goes on without a late player until that console has loaded the map. */
        if (m && !bound && client != me && mp_late_loading(slot, m)) {
            loading++;
            count--;
            continue;
        }

        if (!bound) {
            if (m && client != me && now >= dme.retry_players) {
                rac3_mp_net_room_send(m->id, RELAY_REPLAY, (const uint8_t*)"", 0);
            }
            continue;
        }

        if (client != me && !GREF(int16_t, p + 0x1A0) && !GREF(int16_t, p + 0x1A6)
            && !GREF(gaddr, entry)) {
#ifdef RAC3_PAL
            GFN(void (*)(int), 0x00199878u)((int)p);
#else
            GFN(void (*)(int), 0x001999B8u)((int)p);
#endif
            if (mp_net_log()) {
                rac3_mp_log(
                    "[info] rac3: hero attach session=%d client=%d slot=%d hero=%08x\n",
                    m->id,
                    client,
                    slot,
                    GREF(gaddr, entry)
                );
            }
        }
        const gaddr hero = GREF(gaddr, entry);
        if (hero && GREF(gaddr, hero + 0x2558) == p && GREF(int32_t, hero + 0x2544) == slot) {
            attached++;
            locals += client == me;

            /* The hero of a late player is here now, and counts like any other. */
            if (m->late) {
                mp_late_arrived(slot, m);
            }
        }
    }

    /* The game starts once it has as many heroes as this says. Later it only counts the players. */
    const int players_here = dme.playing ? count + loading : count;

    GREF(int32_t, gs + 0x178) = players_here;
    GREF(int32_t, NET_BLOCK + 0x130) = players_here;
    const int ready =
        count > 0 && attached == count && !extra && locals == GREF(int32_t, NET_BLOCK + 12);
    if (now >= dme.retry_players || ready != dme.heroes_ready) {
        if (mp_net_log()) {
            rac3_mp_log(
                "[info] rac3: heroes gen=%u client=%d attached=%d expected=%d extra=%d\n",
                dme.generation,
                me,
                attached,
                count,
                extra
            );
        }
        dme.retry_players = now + 1000;
    }
    /* Hold a received release locally until all constructors have run. The deadline stays
     * the host's. Never manufacture a smaller count just to open the unit gate. */
    const int checked = ready && mp_net_integrity_ready(gs);

    /* A match that runs is never held again, whoever joins it. */
    if (checked && GREF(int16_t, gs + 0xF0) == 8) {
        dme.playing = 1;
    }

    if (!checked && !dme.playing && (room.host != srv.session || ready)
        && GREF(int16_t, gs + 0xF0) == 8) {
        dme.held_start = 1;
        GREF(int16_t, gs + 0xF0) = 7;
    } else if (checked && dme.held_start) {
        GREF(int16_t, gs + 0xF0) = 8;
        dme.held_start = 0;
    }
    /* When slot zero left during loading, func_L39_00575CC8 can still mark all
     * the successor's slots loaded, but none of them is the release sentinel.
     * Only mirror the transition once the game has actually scheduled the start. */
    if (checked && room.host == srv.session && GREF(int16_t, gs + 0xE0) < 0
        && GREF(int16_t, gs + 0xF0) == 7 && GREF(int32_t, gs + 0x170) >= 0) {
        int loaded = 0;
        for (int i = 0; i < GAME_CLIENTS; i++) {
            loaded += GREF(int16_t, rac3_mp_wide_settings(0xE0, i)) >= 0
                      && GREF(int16_t, rac3_mp_wide_settings(0xF0, i)) == 8;
        }
        if (loaded == count) {
            GREF(int16_t, gs + 0xF0) = 8;
        }
    }
    dme.heroes_ready = ready;
    return ready;
}

/* A member came in: it gets every object this console owns. */
void mp_net_obj_send_all_to(int32_t session) {
    for (int i = 0; i < obj_count; i++) {
        if (publisher(i, srv.session)) {
            obj_send(i, session);
        }
    }
}

/* The settings object's slots (client:state per slot with a client), logged when they change: the
 * room's staging as this console sees it (OPENRAC_RAC3_NET_LOG). */
static void gs_log(const char* who) {
    static char last[512];
    char line[512];
    size_t n = 0;
    const int slots = rac3_mp_wide_slots();

    /* Each game slot adds its client and state, while the line has room. */
    for (int slot = 0; slot < slots && n + 16 < sizeof line; slot++) {
        const gaddr client = rac3_mp_wide_settings(0x0E0u, slot);
        const gaddr state = rac3_mp_wide_settings(0x0F0u, slot);

        /* An empty slot has no client and is left out. */
        if (client == 0 || GREF(int16_t, client) < 0) {
            continue;
        }

        n += (size_t)snprintf(
            line + n,
            sizeof line - n,
            " %d:%d/%d[%.8s]",
            slot,
            GREF(int16_t, client),
            GREF(int16_t, state),
            (const char*)G(rac3_mp_wide_settings(0x080u, slot))
        );
    }

    line[n] = 0;

    /* A line is written only when the slots changed since the last one. */
    if (strcmp(line, last) != 0) {
        snprintf(last, sizeof last, "%s", line);
        rac3_mp_log("[info] rac3: online: settings (%s), slot client/state:%s\n", who, line);
    }
}

/* The host may change before LEFT, or the old server may omit LEFT altogether.
 * Transfer the surviving settings object in place so every guest pointer stays valid. */
void mp_net_obj_host(int32_t old_host) {
    const int host = mp_net_room_index_of(room.host);
    memset(&pending_wide, 0, sizeof pending_wide);
    for (int i = 0; i < obj_count; i++) {
        if (host < 0 || objs[i].session != old_host || objs[i].type != gs_wide.type) {
            continue;
        }
        objs[i].session = room.host;
        objs[i].creator = host;
        objs[i].owner = -1;
        objs[i].revision = 0;
        GREF(int32_t, objs[i].record + 4) = -1;
        GREF(int32_t, objs[i].record + 8) = host;
        obj_callback(obj_type[objs[i].type].on_update, -1, objs[i].id, -2, 1);
        if (room.host == srv.session) {
            obj_send(i, 0);
        }
    }
}

/* func_00199180's registered PlayerData fields in registration order. The mask at
 * +0x7C belongs to this receiver. The sender's dirty bits must never overwrite it. */
static void update_player(int i, const uint8_t* data) {
    static const uint8_t fields[][2] = {
        {0, 16},   {16, 12},   {28, 4},    {0x34, 4},  {0x38, 4}, {0x3C, 4}, {0x40, 4},
        {0x44, 4}, {0x48, 4},  {0x4C, 4},  {0x80, 2},  {0x82, 2}, {0x84, 2}, {0x50, 4},
        {0x54, 4}, {0x58, 12}, {0x64, 12}, {0x70, 12}, {0x86, 2},
    };
    for (unsigned f = 0; f < sizeof fields / sizeof fields[0]; f++) {
        const int at = fields[f][0], size = fields[f][1];
        if (memcmp(objs[i].sent + at, data + at, size)) {
            memcpy(G(objs[i].data + at), data + at, size);
            obj_callback(obj_type[objs[i].type].on_update, objs[i].owner, objs[i].id, (int)f, 1);
        }
    }
}

/* Match legacy pairs (no trailer) or the same new revision on both halves. */
static uint32_t snapshot_revision(reader r, size_t size) {
    if (r.n == size) {
        return 0;
    }
    r.p += size;
    r.n -= size;
    return (uint32_t)mp_net_rd_i32(&r);
}

static unsigned settings_u16(const uint8_t* field) {
    return field[0] | (unsigned)field[1] << 8;
}

/* A settings broadcast can cross LEFT at the server. It must not put a
 * departed client back in the map after func_001970F8 removed its slots.
 * A newer host snapshot carries both the removal and the current deadline. */
static int settings_members(const uint8_t* base, size_t wide) {
    unsigned count[RAC3_ROOM_MAX] = {0};
    const gaddr current = GREF(gaddr, SETTINGS);
    const int locked = current && mp_net_match_locked() && settings_u16(base + 0xF0) >= 7;
    if (locked
        && (settings_u16(base + 0x17C) != GREF(uint16_t, current + 0x17C)
            || get32(base + 0x180) != GREF(int32_t, current + 0x180))) {
        return 0;
    }
    if (wide && wide != 16 * 46) {
        return 0;
    }
    for (int slot = 0; slot < GAME_CLIENTS; slot++) {
        const uint8_t* data = slot < 8 ? base : pending_wide.data;
        const int stride = slot < 8 ? 8 : 16;
        const int i = slot < 8 ? slot : slot - 8;
        const int client = (int16_t)settings_u16(data + 28 * stride + 2 * i);
        if (client == -1) {
            continue;
        }
        if (client < 0 || client >= room.capacity || slot >= room.capacity || ++count[client] > 2
            || settings_u16(data + 30 * stride + 2 * i) > 8
            || settings_u16(data + 24 * stride + 2 * i) >= 22
            || settings_u16(data + 26 * stride + 2 * i) >= RAC3_ROOM_MAX
            || !memchr(data + 16 * i, 0, 16) || !memchr(data + 16 * stride + 8 * i, 0, 5)) {
            return 0;
        }
        /* A stalled member keeps its slots until it leaves. */
        const member* m = mp_net_room_member_at(client);
        if (!m || m->excluded) {
            return 0;
        }
        if (locked) {
            const int previous = GREF(int16_t, rac3_mp_wide_settings(0xE0, slot));
            if (previous >= 0 && previous != client) {
                return 0;
            }
        }
    }
    return 1;
}

/* func_00172B58 validates the object before calling its type hook. No malformed create
 * may reserve an id or expose an unbound slot to an update callback. */
int mp_net_obj_receive(int kind, int32_t from, reader* r) {
    const int32_t id = mp_net_rd_i32(r);
    const int client = mp_net_room_index_of(from);
    const size_t wide = GAME_CLIENTS > 8 ? rac3_mp_wide_object_size() : 0;
    if (id <= 0 || client < 0) {
        mp_net_drop(from, kind, -1, "object-identity");
        return 0;
    }
    if (kind == RELAY_OBJECT_WIDE) {
        if (from != room.host || !wide || wide > sizeof pending_wide.data
            || (r->n != wide && r->n != wide + 4)) {
            mp_net_drop(from, kind, -1, "wide-settings");
            return 0;
        }
        if (pending_wide.from) {
            mp_net_drop(pending_wide.from, kind, -1, "wide-incomplete");
        }
        pending_wide.generation = dme.generation;
        pending_wide.id = id;
        pending_wide.from = from;
        pending_wide.revision = snapshot_revision(*r, wide);
        memcpy(pending_wide.data, r->p, wide);
        return 0;
    }

    const int companion = pending_wide.from == from;
    if (companion) {
        pending_wide.from = 0;
    }
    int i = obj_find(id);
    if (kind == RELAY_OBJECT_RELEASE) {
        if (i < 0 || !publisher(i, from) || r->n) {
            mp_net_drop(from, kind, -1, "release-authority");
            return 0;
        }
        obj_destroy(i);
        obj_finish_removals();
        return 1;
    }
    const int32_t type = mp_net_rd_i32(r);
    const int32_t owner = mp_net_rd_i32(r);
    const int32_t creator = mp_net_rd_i32(r);
    const int fresh = i < 0;
    const int settings = type == gs_wide.type;
    const int size = type >= 0 && type < OBJ_TYPES ? obj_type[type].size : 0;
    if (size <= 0
        || (r->n != (size_t)size
            && !(settings && (r->n == (size_t)size + 4 || r->n == (size_t)size + 8)))
        || creator != client || (owner != client && !(settings && owner == -1))
        || (!fresh && (objs[i].type != type || objs[i].session != from || !publisher(i, from)))) {
        mp_net_drop(from, kind, -1, "object-header");
        return 0;
    }

    const uint32_t revision = snapshot_revision(*r, (size_t)size);
    int64_t origin = room.origin;
    if (settings) {
        const int64_t now = mp_net_host_ms() + server_clock.offset;
        if (r->n == (size_t)size + 8) {
            reader epoch = {r->p + size + 4, 4};
            origin = (int64_t)(uint32_t)mp_net_rd_i32(&epoch) << 30;
        } else if (fresh) {
            /* Legacy publishers use the low 31 bits of the server clock. */
            origin = now & ~INT64_C(0x7fffffff);
        }
        if (size < 0x1A4 || origin > now + CLOCK_MAX_RTT_MS || now - origin > INT32_MAX
            || from != room.host || (fresh && GREF(gaddr, SETTINGS))
            || (!fresh && objs[i].revision && revision <= objs[i].revision)
            || (wide
                && (pending_wide.generation != dme.generation || !companion || pending_wide.id != id
                    || pending_wide.revision != revision))) {
            mp_net_drop(from, kind, -1, "settings-authority-or-revision");
            return 0;
        }
        /* A snapshot that raced JOINED can be replayed once SLOTS arrives. */
        if (!settings_members(r->p, wide)) {
            pending_wide.from = 0;
            mp_net_drop(from, kind, -1, "settings-departed");
            rac3_mp_net_room_send(from, RELAY_REPLAY, (const uint8_t*)"", 0);
            return 0;
        }
    } else {
        /* The menus would bind a player to data the map does not have. The map asks for all the
         * players once more. */
        if (mp_late_outside()) {
            return 0;
        }

        const int slot = size == PLAYER_BYTES ? get32(r->p + PLAYER_SLOT) : -1;
        if (slot < 0 || slot >= room.capacity || !GREF(gaddr, SETTINGS)
            || GREF(int16_t, rac3_mp_wide_settings(0xE0, slot)) != creator
            || GREF(gaddr, net_player(slot) + 4) != (fresh ? 0 : objs[i].data)
            || (!fresh && GREF(int32_t, objs[i].data + PLAYER_SLOT) != slot)) {
            mp_net_drop(from, kind, -1, "player-slot");
            return 0;
        }
    }
    if (fresh) {
        i = obj_new(id, type, owner, creator, settings ? 4 : 2);
        if (i < 0) {
            mp_net_drop(from, kind, -1, "object-capacity");
            return 0;
        }
    }
    if (settings && origin != room.origin) {
        room.origin = origin;
        server_clock.last = 0;
    }
    if (settings && wide) {
        memcpy(G(gs_wide.data), pending_wide.data, wide);
        memcpy(gs_wide.sent, pending_wide.data, wide);
        pending_wide.from = 0;
    }
    if (objs[i].owner != owner) {
        objs[i].owner = owner;
        GREF(int32_t, objs[i].record + 4) = owner;
        obj_callback(obj_type[type].on_update, owner, id, -2, 1);
    }
    objs[i].revision = revision;
    if (fresh || settings) {
        memcpy(G(objs[i].data), r->p, (size_t)size);
    } else {
        update_player(i, r->p);
    }
    memcpy(objs[i].sent, r->p, (size_t)size);
    if (settings) {
        GREF(int32_t, objs[i].data + 0x1A0) = id;
    } else {
        dme.player_object[creator] = id;
    }

    /* From 7 on the match is loading or running (seen in game code: net_handle_join_request). */
    if (fresh && settings) {
        mp_late_settings(settings_u16(r->p + 0xF0) >= 7);
    }

    if (fresh) {
        obj_callback(obj_type[type].on_create, creator, id, 0, 0);
    } else if (settings) {
        obj_callback(obj_type[type].on_update, owner, id, -1, 1);
    }
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: object %s gen=%u session=%d client=%d id=%08x slot=%d rev=%u\n",
            fresh ? "create" : "update",
            dme.generation,
            from,
            creator,
            (unsigned)id,
            settings ? -1 : get32(r->p + PLAYER_SLOT),
            revision
        );
        if (settings) {
            gs_log("received");
        }
    }
    return 1;
}

/* ---- Net objects (the store above) ---- */

/* Ends DME's net object type as the game does, and keeps its size for the port's object store.
 *
 * Replaces the game's func_0016EE30 (rac3-decomp, src/mp_core/dme/object_type.c). */
int mp_func_0016EE30(gaddr type_out, gaddr name, int size) {
    const int r = mp_func_0016EE30__game(type_out, name, size);
    const int32_t type = GREF(int32_t, type_out);

    /* Only a type the game registered and the store has room for is kept. */
    if (r == 0 && type >= 0 && type < OBJ_TYPES) {
        obj_type[type].size = size;

        /* The settings object's type is the one that gets the wide part. */
        if (name != 0 && strcmp((const char*)G((gaddr)name), "tNW_GameSettings") == 0) {
            gs_wide.type = type;
        }
    }

    return r;
}

/* Keeps a net object type's callbacks for the port's object store, then registers them as the game
 * does.
 *
 * Replaces the game's func_0016EEB0 (rac3-decomp, src/mp_core/dme/object_type.c). */
int mp_func_0016EEB0(int type, gaddr on_create, gaddr on_update, gaddr on_destroy) {
    /* A type past the store's table is left to the game alone. */
    if (type >= 0 && type < OBJ_TYPES) {
        obj_type[type].on_create = on_create;
        obj_type[type].on_update = on_update;
        obj_type[type].on_destroy = on_destroy;
    }

    return mp_func_0016EEB0__game(type, on_create, on_update, on_destroy);
}

/* The translated caller passes all ten arguments, including the name and type that
 * the EE caller put on its stack. Native callers share the same object store.
 *
 * Replaces the game's func_0016EC18 (rac3-decomp, src/mp_core/dme/object_type.c). */
int mp_func_0016EC18(
    int id_out,
    int owner,
    int state,
    int delay,
    int flags,
    int field30,
    int mode,
    int initial,
    int name,
    int type
) {
    return mp_net_obj_create(
        (gaddr)id_out, owner, state, delay, flags, field30, mode, (gaddr)initial, (gaddr)name, type
    );
}

/* func_0016FD68 initializes the entire guest record before returning the id. */
int mp_net_obj_create(
    gaddr id_out,
    int ownership,
    int state,
    int delay,
    int flags,
    int field30,
    int mode,
    gaddr initial,
    gaddr name,
    int type
) {
    if (!id_out) {
        return 23;
    }
    GREF(int32_t, id_out) = -1;
    const int me = mp_net_room_index_of(srv.session);
    if (!name || (unsigned)type >= OBJ_TYPES || !dme.joined) {
        return 23;
    }
    if (me < 0) {
        return 21;
    }
    /* A transferred settings id can still have the original host in its high word. */
    int32_t id;
    do {
        id = (int32_t)((uint32_t)me << 16 | (uint32_t)obj_next++);
    } while (obj_find(id) >= 0);
    const int i = obj_new(id, type, ownership == 2 ? -1 : me, me, state);

    /* A full table, or an unknown type, fails the create. */
    if (i < 0) {
        mp_net_drop(srv.session, RELAY_OBJECT, -1, "create-failed");
        rac3_mp_log("[warning] rac3: online: net object of type %d not created\n", type);
        return 19;
    }

    const gaddr record = objs[i].record;
    GREF(uint8_t, record + 1) = (uint8_t)flags;
    GREF(uint8_t, record + 3) = (uint8_t)mode;
    snprintf((char*)G(record + 12), 16, "%.15s", (const char*)G(name));
    GREF(int32_t, record + 0x2C) = GREF(int32_t, NET_BLOCK + 0x128) + delay;
    GREF(int32_t, record + 0x30) = field30;

    /* The game may create an object with no initial data. */
    if (initial != 0) {
        memcpy(G(objs[i].data), G(initial), (size_t)obj_type[type].size);
    }

    GREF(int32_t, id_out) = id;

    /* The create is logged only when OPENRAC_RAC3_NET_LOG asks for it. */
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: online: object create gen=%u session=%d client=%d id=%08x type=%d "
            "bytes=%d\n",
            dme.generation,
            srv.session,
            me,
            (unsigned)id,
            type,
            obj_type[type].size
        );
    }

    /* func_00199C80 and func_0019A180 both send after binding the object. */
    return 0;
}

/* func_0016ED00 returns a null record for a miss. Only a null output is invalid. */
int mp_func_0016ED00(gaddr record_out, int id) {
    if (!record_out) {
        return 23;
    }
    const int i = obj_find(id);
    GREF(gaddr, record_out) = i < 0 ? 0 : objs[i].record;
    return 0;
}

/* func_00172528 announces the local player's object. Each peer also infers the association
 * from the owner in RELAY_OBJECT, so this works with the original relay format. */
int mp_func_0016ED68(int id) {
    const int me = mp_net_room_index_of(srv.session);
    const int i = obj_find(id);
    if (!dme.joined || me < 0) {
        return 8;
    }
    if (i < 0) {
        return 30;
    }
    if (objs[i].owner != me || objs[i].state != 2) {
        return 8;
    }
    dme.player_object[me] = id;
    return 0;
}

/* Releases object `id`: it loses its owner and the change goes to the room; 1 when there is no such
 * object.
 *
 * Replaces the game's func_0016EDD0 (rac3-decomp, src/mp_core/dme/object_type.c). */
int mp_func_0016EDD0(int id) {
    const int i = obj_find(id);

    /* An unknown object cannot be released. */
    if (i < 0 || !publisher(i, srv.session)) {
        return 8;
    }
    /* Release gives up ownership (owner -1); the object stays with everyone. */
    objs[i].owner = -1;
    GREF(int32_t, objs[i].record + 0x4) = -1;
    return obj_send(i, 0);
}

/* nwobj_send(target, id): the whole object to one client index or to all (-1).
 *
 * Replaces the game's func_0016EF40 (rac3-decomp, src/mp_core/dme/object_type.c). */
int mp_func_0016EF40(int target, int id) {
    const int i = obj_find(id);

    /* An unknown object cannot be sent. */
    if (i < 0) {
        return 1;
    }

    const member* m = target >= 0 ? mp_net_room_member_at(target) : NULL;

    if (target != -1 && !m) {
        mp_net_drop(srv.session, RELAY_OBJECT, -1, "object-target");
        return 21;
    }
    return obj_send(i, m ? m->id : 0);
}

/* Timer 0's count in ticks of 147456 a millisecond (0x0012DCB0), which the lobby's waits, list
 * refreshes (the game list's serial, 0x006D5AB8) and DME's clock divide by 0x24000: the port runs
 * no timer 0, so the host's clock, from the first call.
 *
 * Replaces the game's func_0012DCB0 (rac3-decomp, src/mp_core/kernel/timer.c). */
long long mp_func_0012DCB0(void) {
    static int64_t start_ns;

    const int64_t ns = mp_net_host_ns();

    /* The clock starts on the first call, 1 ms in, so 0 never means a time. */
    if (start_ns == 0) {
        start_ns = ns - 1000000;
    }

    return (long long)((uint64_t)((ns - start_ns) / 1000) * 147456u / 1000u);
}
