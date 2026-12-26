/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The match as bytes (mp_world.h). Addresses are this map's (mp_map_tables.h). Field offsets hold on
 * every map and both discs, as the maps' programs are copies of the same code. */
#include "mp_world.h"

#include <stdlib.h>
#include <string.h>

#include "mp_late.h"
#include "mp_map_tables.h"
#include "mp_net_internal.h"
#include "mp_validate.h"
#include "mp_wide.h"
#include "openrac/game_host.h"

/* ---- The bytes ---- */

/* The records. A new one goes at the end, and an old reader skips it. */
enum {
    RECORD_OBJECT = 1,  /* A network object of the map: a node, a turret, a flag, a pickup. */
    RECORD_VEHICLE = 2, /* A vehicle. */
    RECORD_MESSAGE = 3, /* A room packet about an AI unit, as its sender made it. */
    RECORD_UNIT = 4,    /* Where an AI unit is. */
    RECORD_SCORE = 5,   /* One player's score. */
    RECORD_MATCH = 6    /* The clock and the teams' captures. */
};

/* A record's u8 type and u16 length. */
#define RECORD_HEADER 3

/* No record's fields are longer. */
#define RECORD_MAX 512

/* Writes and reads the fields of records. A step past the end leaves `failed` set. */
struct bytes {
    uint8_t* at;
    size_t left;
    int failed;
};

/* Copies `length` bytes of the game's memory at `address` into the record, or back with `apply`. */
static void field(struct bytes* b, gaddr address, size_t length, int apply) {
    /* A record that is too short says nothing. */
    if (b->failed || b->left < length) {
        b->failed = 1;
        return;
    }

    /* The same walk over the fields writes them and reads them. */
    if (apply) {
        memcpy(G(address), b->at, length);
    } else {
        memcpy(b->at, G(address), length);
    }

    b->at += length;
    b->left -= length;
}

/* Writes one s32. */
static void write_word(struct bytes* b, int32_t value) {
    /* No room, or no bytes left, spoils the whole record. */
    if (b->failed || b->left < sizeof value) {
        b->failed = 1;
        return;
    }

    put32(b->at, value);
    b->at += sizeof value;
    b->left -= sizeof value;
}

/* Reads one s32, 0 past the end. */
static int32_t read_word(struct bytes* b) {
    /* A record that is too short says nothing. */
    if (b->failed || b->left < sizeof(int32_t)) {
        b->failed = 1;
        return 0;
    }

    const int32_t value = get32(b->at);

    b->at += sizeof value;
    b->left -= sizeof value;

    return value;
}

/* The whole match while it is written. */
struct output {
    uint8_t* bytes;
    size_t length, capacity;
    int failed;
};

/* Adds a record with the `length` bytes at `fields`. */
static void add_record(struct output* out, int type, const uint8_t* fields, size_t length) {
    /* A record that does not fit is left out whole. */
    if (out->failed || out->capacity - out->length < RECORD_HEADER + length) {
        out->failed = 1;
        return;
    }

    uint8_t* at = out->bytes + out->length;

    at[0] = (uint8_t)type;
    put16(at + 1, (int16_t)length);
    memcpy(at + RECORD_HEADER, fields, length);
    out->length += RECORD_HEADER + length;
}

/* ---- Mobys ---- */

/* A moby (seen in game code: moby_set_state, func_L39_006779A8). */
#define MOBY_POSITION 0x10u
#define MOBY_STATE 0x20u
#define MOBY_MODEL 0x24u /* Points at its class's data. */
#define MOBY_FLAGS 0x34u
#define MOBY_VARS 0x68u
#define MOBY_STATE_TIME 0x96u
#define MOBY_STATE_OLD 0x94u
#define MOBY_COLLISION 0x98u
#define MOBY_VISIBLE 0xA8u
#define MOBY_CLASS 0xAAu
#define MOBY_ACTION 0xBCu
#define MOBY_ANGLES 0xF0u
#define MODEL_COLLISION 0x10u

/* The flags that hide a moby and stop its collision, and the one an open crate has not
 * (seen in game code: pickup_event_handler). */
#define FLAGS_HIDDEN 0x41u

#define VEC4 16u
#define VEC3 12u

/* Puts a moby into `state` as the game does (seen in game code: moby_set_state). */
static void set_state(gaddr moby, int state) {
    GREF(uint8_t, moby + MOBY_STATE_OLD) = GREF(uint8_t, moby + MOBY_STATE);
    GREF(uint8_t, moby + MOBY_STATE) = (uint8_t)state;
    GREF(int16_t, moby + MOBY_STATE_TIME) = 0;
}

/* Hides a moby, or shows it, with its collision. */
static void set_hidden(gaddr moby, int hidden) {
    const gaddr model = GREF(gaddr, moby + MOBY_MODEL);

    /* A hidden object neither shows nor stops anybody. */
    if (hidden) {
        GREF(uint32_t, moby + MOBY_COLLISION) = 0;
        GREF(uint16_t, moby + MOBY_FLAGS) |= FLAGS_HIDDEN;
        return;
    }

    GREF(uint32_t, moby + MOBY_COLLISION) = model ? GREF(uint32_t, model + MODEL_COLLISION) : 0;
    GREF(uint16_t, moby + MOBY_FLAGS) &= (uint16_t)~FLAGS_HIDDEN;
    GREF(uint8_t, moby + MOBY_VISIBLE) = 0xFF;
}

/* ---- Events ---- */

/* An event of a network object (seen in game code: guber_event_read). */
#define EVENT_BYTES 0x60u
#define EVENT_TIME 0x04u
#define EVENT_UID 0x08u
#define EVENT_DATA 0x0Cu
#define EVENT_TARGET 0x50u
#define EVENT_SIZE_SHIFT 4
#define EVENT_SENDER_SHIFT 10
#define EVENT_SENDERS 8

/* A network object's own words (seen in game code: guber_type7_update). */
#define OBJECT_UID 0x00u
#define OBJECT_NEXT 0x0Cu
#define OBJECT_HANDLERS 0x14u
#define OBJECT_MOBY 0x18u
#define OBJECT_LAST_SEND 0x30u
#define OBJECT_DECIDER 0x44u
#define OBJECT_CONTROLLER 0x48u
#define OBJECT_PREVIOUS 0x4Cu
#define OBJECT_SEQUENCE 0x51u
#define HANDLERS_EVENT 0x14u

/* The list of the map's own network objects, and more than any map has (assumed). */
#define OBJECT_LIST 7u
#define OBJECTS_MAX 512

/* Hands the object an event as if it had come from another console. The game's own handler then
 * does everything that belongs to it. */
static void run_event(gaddr object, int kind, const int32_t* words, int count) {
    static gaddr event;
    const gaddr handlers = GREF(gaddr, object + OBJECT_HANDLERS);
    const gaddr handler = handlers ? GREF(gaddr, handlers + HANDLERS_EVENT) : 0;

    /* This object does not listen to events. */
    if (!handler) {
        return;
    }

    /* The event's bytes live in game memory, because the game reads them there. */
    if (event == 0) {
        event = openrac_guest_static(EVENT_BYTES);
    }

    /* The sender is a client that is not this console's: some handlers act for their own events. */
    const member* self = mp_net_room_member(srv.session);
    const int sender = ((self ? self->index : 0) + 1) % EVENT_SENDERS;

    memset(G(event), 0, EVENT_BYTES);
    GREF(uint32_t, event) = (uint32_t)kind | (uint32_t)(4 * count) << EVENT_SIZE_SHIFT
                            | (uint32_t)sender << EVENT_SENDER_SHIFT;
    GREF(int32_t, event + EVENT_TIME) = GREF(int32_t, NET_BLOCK + 0x128u);
    GREF(int32_t, event + EVENT_UID) = GREF(int32_t, object + OBJECT_UID);
    GREF(int32_t, event + EVENT_TARGET) = -1;
    memcpy(G(event + EVENT_DATA), words, 4u * (size_t)count);
    GFN(void (*)(int, int), handler)((int)object, (int)event);
}

/* ---- The map's network objects ---- */

/* The match's state (seen in game code: mp_match_update). */
#define MATCH_TEAMS 0x20Cu
#define MATCH_CAPTURES 0x210u
#define TEAMS_OWNERS 0xA8u
#define NODES 8

/* How a kind of object takes the host's state. */
enum {
    TAKE_STATE,  /* Its state and fields are copied. */
    TAKE_NODE,   /* Its owner takes it by the game's capture event. */
    TAKE_FIELDS, /* Only its fields are copied. */
    TAKE_FLAG,   /* The pickup and drop events. */
    TAKE_PICKUP  /* The open and taken events. */
};

/* One class's rule: how, and which of its variables are its state. */
struct object_rule {
    uint16_t moby_class;
    uint8_t take;

    struct {
        uint8_t offset, length;
    } fields[3];
};

/* The variables of the kinds with code here. */
#define NODE_INDEX 0x2Cu
#define FLAG_CARRIER 0x10u
#define PICKUP_ITEM 0x80u

enum {
    FLAG_HOME = 1,
    FLAG_CARRIED = 2,
    FLAG_EVENT_PICKUP = 0,
    FLAG_EVENT_DROP = 2,
    PICKUP_CLOSED = 1,
    PICKUP_TAKEN = 6,
    PICKUP_EVENT_OPEN = 0,
    PICKUP_EVENT_TAKE = 1,
    AMMO_TAKEN = 3
};

/* Classes and variables (seen in game code: node_net_event_capture, crank_net_event,
 * flag_net_event, pickup_event_handler, ammo_pickup_net_event, node_turret_event,
 * base_core_net_event, mp_node_handle_event). */
static const struct object_rule rules[] = {
    /* Siege nodes come first, as a capture also sets what hangs on the node. */
    {0x1A47, TAKE_NODE, {{0}}},
    /* The crank of a node: how far it is turned. */
    {0x1A27, TAKE_FIELDS, {{0x00, 8}}},
    /* Turrets and the bases' cores: their health. */
    {0x1A63, TAKE_STATE, {{0x30, 4}}},
    {0x1BBD, TAKE_STATE, {{0x30, 4}}},
    {0x16FE, TAKE_STATE, {{0x30, 4}}},
    {0x1AD6, TAKE_STATE, {{0x30, 4}}},
    {0x1C57, TAKE_STATE, {{0x30, 4}, {0x80, 4}}},
    /* A base's shield: whether it is up, since when, and its rebuilding. */
    {0x0CBE, TAKE_FIELDS, {{0x40, 4}, {0x68, 4}, {0xB8, 8}}},
    /* The flags of both teams: the carrier. */
    {0x1C2F, TAKE_FLAG, {{0}}},
    {0x1C31, TAKE_FLAG, {{0}}},
    /* Crates and what is in them: when it was taken. */
    {0x1ABA, TAKE_PICKUP, {{0x74, 4}}},
    {0x1ABB, TAKE_PICKUP, {{0x74, 4}}},
    {0x1ABC, TAKE_PICKUP, {{0x74, 4}}},
    {0x1ABD, TAKE_PICKUP, {{0x74, 4}}},
    {0x1ABE, TAKE_PICKUP, {{0x74, 4}}},
    {0x1ABF, TAKE_PICKUP, {{0x74, 4}}},
    {0x1AC0, TAKE_PICKUP, {{0x74, 4}}},
    {0x1AC1, TAKE_PICKUP, {{0x74, 4}}},
    {0x1AF2, TAKE_PICKUP, {{0x74, 4}}},
    {0x1B09, TAKE_PICKUP, {{0x74, 4}}},
    {0x1B0A, TAKE_PICKUP, {{0x74, 4}}},
    {0x1B0B, TAKE_PICKUP, {{0x74, 4}}},
    {0x1F1E, TAKE_PICKUP, {{0x74, 4}}},
    /* Ammo: the wait until it is back, and when it was taken. */
    {0x189C, TAKE_STATE, {{0x14, 8}}},
    {0x189D, TAKE_STATE, {{0x14, 8}}},
    {0x189E, TAKE_STATE, {{0x14, 8}}},
    {0x189F, TAKE_STATE, {{0x14, 8}}},
    {0x1B02, TAKE_STATE, {{0x14, 8}}},
    {0x1B03, TAKE_STATE, {{0x14, 8}}},
    {0x1B04, TAKE_STATE, {{0x14, 8}}},
    {0x1B05, TAKE_STATE, {{0x14, 8}}},
};

/* Returns the rule of a class, or NULL for one that needs none. */
static const struct object_rule* rule_of(int moby_class) {
    /* Each kind of object has one rule. */
    for (size_t i = 0; i < sizeof rules / sizeof rules[0]; i++) {
        /* This is its rule. */
        if (rules[i].moby_class == moby_class) {
            return &rules[i];
        }
    }

    return NULL;
}

/* Returns the address of the word with the owner of the node at `vars`, or 0 for none. */
static gaddr node_owner(gaddr vars) {
    const int node = GREF(int32_t, vars + NODE_INDEX);
    const gaddr teams = GREF(gaddr, rac3_mp_wide_mode() + MATCH_TEAMS);

    return teams && node >= 0 && node < NODES ? teams + TEAMS_OWNERS + 4u * (unsigned)node : 0;
}

/* Copies a rule's variables into the record, or back. */
static void rule_fields(const struct object_rule* rule, gaddr vars, struct bytes* b, int apply) {
    /* Up to three groups of bytes make up the object's own state. */
    for (int i = 0; i < 3 && rule->fields[i].length; i++) {
        field(b, vars + rule->fields[i].offset, rule->fields[i].length, apply);
    }
}

/* The words every object has in the record: its place in the moby table, class, UID and who
 * decides for it. */
#define OBJECT_WORDS 7

/* Adds the object at `object` to the match. */
static void write_object(struct output* out, int map, gaddr object) {
    uint8_t fields[RECORD_MAX];
    struct bytes b = {fields, sizeof fields, 0};
    const gaddr moby = GREF(gaddr, object + OBJECT_MOBY);
    const int index = mp_map_moby_index(map, moby);

    /* An object made during the match is not in the newcomer's map. */
    if (index < 0) {
        return;
    }

    const int moby_class = GREF(uint16_t, moby + MOBY_CLASS);
    const struct object_rule* rule = rule_of(moby_class);
    const gaddr vars = GREF(gaddr, moby + MOBY_VARS);

    write_word(&b, index | moby_class << 16);
    write_word(&b, GREF(int32_t, object + OBJECT_UID));
    write_word(&b, GREF(int32_t, object + OBJECT_DECIDER));
    write_word(&b, GREF(int32_t, object + OBJECT_CONTROLLER));
    write_word(&b, GREF(int32_t, object + OBJECT_PREVIOUS));
    write_word(&b, GREF(int32_t, object + OBJECT_LAST_SEND));
    write_word(&b, GREF(uint8_t, object + OBJECT_SEQUENCE) | GREF(uint8_t, moby + MOBY_STATE) << 8);

    /* An object without a rule stays as the level made it. */
    if (rule && vars) {
        const gaddr owner = rule->take == TAKE_NODE ? node_owner(vars) : 0;

        rule_fields(rule, vars, &b, 0);

        /* A node also says who holds it. */
        if (rule->take == TAKE_NODE) {
            write_word(&b, owner ? GREF(int32_t, owner) : -1);
        }

        /* A flag also says who carries it and where it lies. */
        if (rule->take == TAKE_FLAG) {
            write_word(&b, GREF(int32_t, vars + FLAG_CARRIER));
            field(&b, moby + MOBY_POSITION, VEC4, 0);
        }

        /* A pickup also says which item it gives. */
        if (rule->take == TAKE_PICKUP) {
            write_word(&b, GREF(uint8_t, vars + PICKUP_ITEM));
        }
    }

    /* A record that did not fit is not sent. */
    if (!b.failed) {
        add_record(out, RECORD_OBJECT, fields, sizeof fields - b.left);
    }
}

/* Gives a node its owner with everything that hangs on it: turrets, vehicles, the crank. */
static void apply_node(gaddr object, gaddr vars, struct bytes* b) {
    const gaddr owner = node_owner(vars);
    const int32_t capture[2] = {read_word(b), -1};

    /* The node has another owner here, so the game's own event changes it. */
    if (!b->failed && owner && capture[0] >= 0 && GREF(int32_t, owner) != capture[0]) {
        run_event(object, 0, capture, 2);
    }
}

/* Puts a flag on its carrier's back or on the ground. */
static void apply_flag(gaddr object, gaddr moby, gaddr vars, int state, struct bytes* b) {
    const int32_t carrier = read_word(b);
    int32_t place[4];

    /* A place and a turn. */
    for (int i = 0; i < 4; i++) {
        place[i] = read_word(b);
    }

    /* Half a flag is not used. */
    if (b->failed) {
        return;
    }

    /* A carried flag hangs on its carrier, and any other lies at its place. */
    if (state == FLAG_CARRIED) {
        /* The carrier's hero may come later than the match: the second one brings the flag. */
        if (carrier >= 0 && carrier < GAME_CLIENTS && rac3_mp_wide_player(carrier)
            && GREF(int32_t, vars + FLAG_CARRIER) != carrier) {
            run_event(object, FLAG_EVENT_PICKUP, &carrier, 1);
        }

        return;
    }

    /* A flag at home needs nothing. */
    if (state == FLAG_HOME && memcmp(G(moby + MOBY_POSITION), place, VEC3) != 0) {
        run_event(object, FLAG_EVENT_DROP, place, 4);
    }
}

/* Opens a crate, or takes away what was in it. */
static void apply_pickup(
    const struct object_rule* rule, gaddr object, gaddr vars, int state, struct bytes* b
) {
    const gaddr moby = GREF(gaddr, object + OBJECT_MOBY);
    const int here = GREF(uint8_t, moby + MOBY_STATE);
    struct bytes fields = *b;
    struct bytes rest = *b;

    rest.at += rule->fields[0].length;
    rest.left -= rest.left < rule->fields[0].length ? rest.left : rule->fields[0].length;

    const int32_t item = read_word(&rest);

    /* Half a pickup is not used. */
    if (rest.failed) {
        return;
    }

    /* It was taken before this player came, so it hides now. */
    if (state == PICKUP_TAKEN && here != PICKUP_TAKEN) {
        const int32_t nobody = -1;

        /* An open crate would give its item to the event's player, a closed one does not. */
        set_state(moby, PICKUP_CLOSED);
        run_event(object, PICKUP_EVENT_TAKE, &nobody, 1);
    } else if (state > PICKUP_CLOSED && state < PICKUP_TAKEN && here == PICKUP_CLOSED) {
        run_event(object, PICKUP_EVENT_OPEN, &item, 1);
    }

    rule_fields(rule, vars, &fields, 1);
}

/* Returns whether a class is one of the ammo pickups. */
static int is_ammo(int moby_class) {
    return (moby_class >= 0x189C && moby_class <= 0x189F)
           || (moby_class >= 0x1B02 && moby_class <= 0x1B05);
}

/* Returns the network object of moby `moby`, or 0. */
static gaddr object_of(const struct mp_map_tables* map, gaddr moby) {
    gaddr object = GREF(gaddr, map->lists + 4u * OBJECT_LIST);

    /* Each object of the match has its own row. */
    for (int i = 0; object && i < OBJECTS_MAX; i++) {
        /* This row belongs to the object. */
        if (GREF(gaddr, object + OBJECT_MOBY) == moby) {
            return object;
        }

        object = GREF(gaddr, object + OBJECT_NEXT);
    }

    return 0;
}

/* Puts one object of the record into the map. */
static void apply_object(const struct mp_map_tables* map, struct bytes* b) {
    int32_t words[OBJECT_WORDS];

    /* The first words say who decides about the object. */
    for (int i = 0; i < OBJECT_WORDS; i++) {
        words[i] = read_word(b);
    }

    const int moby_class = (int)((uint32_t)words[0] >> 16);
    const gaddr moby = b->failed ? 0 : mp_map_moby(map->map, words[0] & 0xFFFF, moby_class);
    const gaddr object = moby ? object_of(map, moby) : 0;

    /* This map has no such object. */
    if (!object) {
        return;
    }

    const int state = words[6] >> 8 & 0xFF;
    const struct object_rule* rule = rule_of(moby_class);
    const gaddr vars = GREF(gaddr, moby + MOBY_VARS);

    GREF(int32_t, object + OBJECT_UID) = words[1];
    GREF(int32_t, object + OBJECT_DECIDER) = words[2];
    GREF(int32_t, object + OBJECT_CONTROLLER) = words[3];
    GREF(int32_t, object + OBJECT_PREVIOUS) = words[4];
    GREF(int32_t, object + OBJECT_LAST_SEND) = words[5];
    GREF(uint8_t, object + OBJECT_SEQUENCE) = (uint8_t)words[6];

    /* Nothing here knows how to change this object. */
    if (!rule || !vars) {
        return;
    }

    /* Each kind of object changes in its own way. */
    switch (rule->take) {
        case TAKE_NODE:
            apply_node(object, vars, b);
            break;
        case TAKE_FLAG:
            apply_flag(object, moby, vars, state, b);
            break;
        case TAKE_PICKUP:
            apply_pickup(rule, object, vars, state, b);
            break;
        default:
            rule_fields(rule, vars, b, 1);
            break;
    }

    /* Any other kind only takes its new state. */
    if (rule->take == TAKE_STATE && GREF(uint8_t, moby + MOBY_STATE) != state) {
        set_state(moby, state);

        /* Taken ammo is gone from the map until it comes back. */
        if (is_ammo(moby_class) && state == AMMO_TAKEN) {
            set_hidden(moby, 1);
        }
    }
}

/* Adds the map's network objects, those of `nodes` or all others. */
static void write_objects(struct output* out, const struct mp_map_tables* map, int nodes) {
    gaddr object = GREF(gaddr, map->lists + 4u * OBJECT_LIST);

    /* The nodes go first, because other objects ask who holds them. */
    for (int i = 0; object && i < OBJECTS_MAX; i++) {
        const gaddr moby = GREF(gaddr, object + OBJECT_MOBY);

        /* This pass takes only its own half of the objects. */
        if (moby && (GREF(uint16_t, moby + MOBY_CLASS) == rules[0].moby_class) == nodes) {
            write_object(out, map->map, object);
        }

        object = GREF(gaddr, object + OBJECT_NEXT);
    }
}

void mp_world_hold(void) {
    const struct mp_map_tables* map = mp_map_tables_of(openrac_game_loaded_overlay());
    const member* host = mp_net_room_member(room.host);

    /* There is no match yet, or its host is gone. */
    if (!map || !host) {
        return;
    }

    gaddr object = GREF(gaddr, map->lists + 4u * OBJECT_LIST);

    /* The host decides about each object, as the one who did may have left. */
    for (int i = 0; object && i < OBJECTS_MAX; i++) {
        GREF(int32_t, object + OBJECT_DECIDER) = host->index;
        GREF(int32_t, object + OBJECT_CONTROLLER) = host->index;
        object = GREF(gaddr, object + OBJECT_NEXT);
    }
}

/* ---- Vehicles ---- */

/* A vehicle (seen in game code: vehicle_update_all, vehicle_handle_event). */
#define VEHICLE_BYTES 0x340u
#define VEHICLE_NET_PLACE 0x1F0u /* Place and angles as last sent, then as last drawn. */
#define VEHICLE_PLACE 0x230u
#define VEHICLE_MOBY 0x2D0u
#define VEHICLE_DRIVER 0x2D8u
#define VEHICLE_GUNNER 0x2DCu
#define VEHICLE_WRECK_TIME 0x2E8u
#define VEHICLE_WAIT 0x2F0u
#define VEHICLE_BITS 0x2F8u
#define VEHICLE_HEALTH 0x308u
#define VEHICLES_MAX 32

/* The flags of the team that owns its pad, and that it has one. */
#define VEHICLE_TEAM_FLAGS 0x700u

enum {
    VEHICLE_EVENT_DRIVER = 2,
    VEHICLE_EVENT_GUNNER = 3,
    VEHICLE_IN_PLAY = 0,
    VEHICLE_COMES_BACK = 7,
    VEHICLE_OUT_OF_PLAY = 8
};

/* Returns the UID of a rider, -1 for an empty seat. */
static int32_t rider_uid(gaddr player) {
    return player ? GREF(int32_t, player) : -1;
}

/* Adds vehicle `index` to the match. */
static void write_vehicle(struct output* out, gaddr vehicle, int index) {
    uint8_t fields[RECORD_MAX];
    struct bytes b = {fields, sizeof fields, 0};
    const gaddr moby = GREF(gaddr, vehicle + VEHICLE_MOBY);

    /* This place has no vehicle. */
    if (!moby) {
        return;
    }

    write_word(&b, index | GREF(uint8_t, moby + MOBY_ACTION) << 16);
    write_word(&b, rider_uid(GREF(gaddr, vehicle + VEHICLE_DRIVER)));
    write_word(&b, rider_uid(GREF(gaddr, vehicle + VEHICLE_GUNNER)));
    write_word(&b, GREF(int32_t, vehicle + VEHICLE_WRECK_TIME));
    write_word(&b, GREF(int32_t, vehicle + VEHICLE_WAIT));
    write_word(&b, (int32_t)(GREF(uint32_t, vehicle + VEHICLE_BITS) & VEHICLE_TEAM_FLAGS));
    write_word(&b, GREF(int32_t, vehicle + VEHICLE_HEALTH));
    field(&b, moby + MOBY_POSITION, VEC3, 0);
    field(&b, moby + MOBY_ANGLES, VEC3, 0);
    add_record(out, RECORD_VEHICLE, fields, sizeof fields - b.left);
}

/* Puts a driver and a gunner in a vehicle, where -1 is nobody. */
static void seat_riders(gaddr vehicle, int action, int32_t driver, int32_t gunner) {
    /* Riders sit down by the game's own events, which refuse a taken seat. */
    if (action == VEHICLE_IN_PLAY && driver != -1) {
        run_event(vehicle, VEHICLE_EVENT_DRIVER, &driver, 1);
    }

    /* A gunner sits in it, so the game's own event puts them there. */
    if (action == VEHICLE_IN_PLAY && gunner != -1) {
        run_event(vehicle, VEHICLE_EVENT_GUNNER, &gunner, 1);
    }
}

/* Puts one vehicle where the host has it, with its riders. */
static void apply_vehicle(const struct mp_map_tables* map, struct bytes* b) {
    int32_t words[7];
    int32_t place[6];

    /* Who sits in it and what it does. */
    for (int i = 0; i < 7; i++) {
        words[i] = read_word(b);
    }

    /* A place and a turn. */
    for (int i = 0; i < 6; i++) {
        place[i] = read_word(b);
    }

    const int index = words[0] & 0xFFFF;
    const int action = words[0] >> 16;
    const gaddr vehicle = map->vehicles + VEHICLE_BYTES * (unsigned)index;
    const gaddr moby =
        b->failed || index >= GREF(int32_t, map->vcount) ? 0 : GREF(gaddr, vehicle + VEHICLE_MOBY);

    /* This place has no vehicle. */
    if (!moby) {
        return;
    }

    /* The driver of this console knows better where its vehicle is. */
    const gaddr driver = GREF(gaddr, vehicle + VEHICLE_DRIVER);

    /* It stays where it is. */
    if (driver && GREF(uint8_t, driver + 0x1A14u)) {
        return;
    }

    /* The game keeps the place in two pairs of vectors. */
    const gaddr copies[] = {vehicle + VEHICLE_NET_PLACE, vehicle + VEHICLE_PLACE};

    /* Both get the same place and turn. */
    for (int i = 0; i < 2; i++) {
        memcpy(G(copies[i]), place, VEC3);
        memcpy(G(copies[i] + VEC4), place + 3, VEC3);
    }

    memcpy(G(moby + MOBY_POSITION), place, VEC3);
    memcpy(G(moby + MOBY_ANGLES), place + 3, VEC3);

    GREF(int32_t, vehicle + VEHICLE_WRECK_TIME) = words[3];
    GREF(int32_t, vehicle + VEHICLE_WAIT) = words[4];
    GREF(uint32_t, vehicle + VEHICLE_BITS) =
        (GREF(uint32_t, vehicle + VEHICLE_BITS) & ~VEHICLE_TEAM_FLAGS) | (uint32_t)words[5];
    GREF(int32_t, vehicle + VEHICLE_HEALTH) = words[6];
    GREF(uint8_t, moby + MOBY_ACTION) = (uint8_t)action;
    set_hidden(moby, action == VEHICLE_COMES_BACK || action == VEHICLE_OUT_OF_PLAY);

    seat_riders(vehicle, action, words[1], words[2]);
}

/* ---- AI units ---- */

/* An entry of the unit table (seen in game code: net_msg_send_create), and what the units'
 * variables begin with. */
#define UNITS 50
#define UNIT_BYTES 0x44u
#define UNIT_MOBY 0x1Cu
#define UNIT_ACTIVE 0x31u
#define UNIT_HEALTH 0x30u

/* A message about units on channel 7: s32 operation and UID behind class and channel. */
#define MESSAGE_OPERATION 10u
#define MESSAGE_UID 14u

enum {
    MESSAGE_CREATE = 0,
    MESSAGE_DESTROY = 2,
    MESSAGE_GROUP = 3
};

/* The messages that made the units now in the match, in their order. Two a unit, with room for
 * units whose end this console never heard of. */
#define UNIT_NOTES 160
#define NOTE_BYTES 256

struct unit_note {
    int32_t uid;
    int operation;
    size_t length;
    uint8_t bytes[NOTE_BYTES];
};

static struct {
    struct unit_note notes[UNIT_NOTES];
    int count;
} made;

/* The units to be placed once the game has made them. */
static struct {
    struct unit_place {
        int32_t uid;
        int32_t health;
        uint8_t place[VEC3];
        uint8_t angles[VEC3];
    } units[UNITS];

    int count;
    int frames;
} settle;

/* The network updates the game gets to make the units: two seconds. */
#define UNIT_SETTLE_FRAMES 120

/* Forgets note `at`. */
static void drop_note(int at) {
    memmove(
        &made.notes[at], &made.notes[at + 1], (size_t)(made.count - at - 1) * sizeof made.notes[0]
    );
    made.count--;
}

void mp_world_note(const uint8_t* message, size_t length) {
    /* Only units are made during a match. */
    if (length < MESSAGE_UID + 4 || length > NOTE_BYTES || message[0] != 2
        || message[1] != CHANNEL_UNIT_MESSAGE) {
        return;
    }

    const int operation = get32(message + MESSAGE_OPERATION);
    const int32_t uid = get32(message + MESSAGE_UID);

    /* Only messages that make, end or group units are kept. */
    if (operation != MESSAGE_CREATE && operation != MESSAGE_DESTROY && operation != MESSAGE_GROUP) {
        return;
    }

    /* A new message of a kind takes the old one's place, and a dead unit needs none. */
    for (int i = made.count - 1; i >= 0; i--) {
        /* The end of a unit makes its older messages useless. */
        if (made.notes[i].uid == uid
            && (operation == MESSAGE_DESTROY || made.notes[i].operation == operation)) {
            drop_note(i);
        }
    }

    /* The end itself needs no note. */
    if (operation == MESSAGE_DESTROY) {
        return;
    }

    /* The oldest one is the likeliest to be of a unit long gone. */
    if (made.count == UNIT_NOTES) {
        drop_note(0);
    }

    struct unit_note* note = &made.notes[made.count++];

    note->uid = uid;
    note->operation = operation;
    note->length = length;
    memcpy(note->bytes, message, length);
}

void mp_world_reset(void) {
    made.count = 0;
    settle.count = 0;
}

/* Returns the moby of unit `uid`, or 0 when the match has no such unit. */
static gaddr unit_moby(const struct mp_map_tables* map, int32_t uid) {
    /* Each unit of the match has its own row. */
    for (unsigned i = 0; i < UNITS; i++) {
        const gaddr unit = map->units + UNIT_BYTES * i;

        /* This row is in use and has the number asked for. */
        if (GREF(uint8_t, unit + UNIT_ACTIVE) && GREF(int32_t, unit) == uid) {
            return GREF(gaddr, unit + UNIT_MOBY);
        }
    }

    return 0;
}

/* Adds the messages that made the units, and where the units are now. */
static void write_units(struct output* out, const struct mp_map_tables* map) {
    /* The units are made by the same messages that made them on the host. */
    for (int i = 0; i < made.count; i++) {
        add_record(out, RECORD_MESSAGE, made.notes[i].bytes, made.notes[i].length);
    }

    /* Then each unit's place, health and state. */
    for (unsigned i = 0; i < UNITS; i++) {
        uint8_t fields[RECORD_MAX];
        struct bytes b = {fields, sizeof fields, 0};
        const gaddr unit = map->units + UNIT_BYTES * i;
        const gaddr moby = GREF(uint8_t, unit + UNIT_ACTIVE) ? GREF(gaddr, unit + UNIT_MOBY) : 0;
        const gaddr vars = moby ? GREF(gaddr, moby + MOBY_VARS) : 0;

        /* A free row has no unit. */
        if (!vars) {
            continue;
        }

        write_word(&b, GREF(int32_t, unit));
        write_word(&b, GREF(int32_t, vars + UNIT_HEALTH));
        field(&b, moby + MOBY_POSITION, VEC3, 0);
        field(&b, moby + MOBY_ANGLES, VEC3, 0);
        add_record(out, RECORD_UNIT, fields, sizeof fields - b.left);
    }
}

/* Gives a message about a unit to the game, unless it was here already. */
static void apply_message(const struct mp_map_tables* map, const uint8_t* bytes, size_t length) {
    const member* host = mp_net_room_member(room.host);

    /* Only a message that the game itself would take from its host is used. */
    if (!host || length < MESSAGE_UID + 4 || length > NOTE_BYTES || bytes[0] != 2
        || bytes[1] != CHANNEL_UNIT_MESSAGE
        || !mp_validate_body(RELAY_ROOM_PACKET, 0, bytes, length, RAC3_ROOM_MAX)) {
        return;
    }

    const int32_t uid = get32(bytes + MESSAGE_UID);

    /* A create message in the log means that its unit was made, or is on its way. */
    for (int i = 0; i < made.count; i++) {
        /* The same unit is made only once. */
        if (made.notes[i].uid == uid
            && made.notes[i].operation == get32(bytes + MESSAGE_OPERATION)) {
            return;
        }
    }

    /* A unit that stands here already is not made twice. */
    if (get32(bytes + MESSAGE_OPERATION) == MESSAGE_GROUP || !unit_moby(map, uid)) {
        mp_net_dme_replay(host->index, bytes, length);
    }
}

/* Remembers where a unit goes once it is here. */
static void apply_unit(struct bytes* b) {
    /* Too many units, or half a record. */
    if (settle.count == UNITS || b->left < 8 + 2 * VEC3) {
        return;
    }

    struct unit_place* unit = &settle.units[settle.count++];

    unit->uid = read_word(b);
    unit->health = read_word(b);
    memcpy(unit->place, b->at, VEC3);
    memcpy(unit->angles, b->at + VEC3, VEC3);
}

void mp_world_settle(void) {
    const struct mp_map_tables* map = mp_map_tables_of(openrac_game_loaded_overlay());

    /* There is no unit to put in its place. */
    if (!map || settle.count == 0) {
        return;
    }

    /* From the back, as each one that is done leaves the list. */
    for (int i = settle.count - 1; i >= 0; i--) {
        const struct unit_place* unit = &settle.units[i];
        const gaddr moby = unit_moby(map, unit->uid);
        const gaddr vars = moby ? GREF(gaddr, moby + MOBY_VARS) : 0;

        /* The unit is not made yet, so it waits. */
        if (!vars) {
            continue;
        }

        memcpy(G(moby + MOBY_POSITION), unit->place, VEC3);
        memcpy(G(moby + MOBY_ANGLES), unit->angles, VEC3);
        GREF(int32_t, vars + UNIT_HEALTH) = unit->health;
        settle.units[i] = settle.units[--settle.count];
    }

    /* A unit that is still missing died in the meantime. */
    if (++settle.frames >= UNIT_SETTLE_FRAMES) {
        settle.count = 0;
    }
}

/* ---- Scores and the clock ---- */

/* The arrays with a value a slot, and its bytes (seen in game code: mp_match_update). */
static const struct {
    uint16_t offset, length;
} scores[] =
    {{0x18, 4}, {0x198, 2}, {0x38, 1}, {0x40, 1}, {0x48, 1}, {0x50, 1}, {0x58, 4}, {0x78, 0x24}};

/* The first word of the match is its time limit, the next one the time it began. */
#define MATCH_CLOCK_BYTES 8u

/* The captures of both teams. */
#define CAPTURES_FIRST 0x8u
#define CAPTURES_BYTES 8u

/* Adds each player's score, then the clock and the captures. */
static void write_scores(struct output* out) {
    const gaddr match = rac3_mp_wide_mode();
    const gaddr captures = GREF(gaddr, match + MATCH_CAPTURES);
    uint8_t fields[RECORD_MAX] = {0};
    struct bytes b = {fields, sizeof fields, 0};

    /* Each player has a row of scores. */
    for (int slot = 0; slot < rac3_mp_wide_slots(); slot++) {
        size_t at = 1;

        fields[0] = (uint8_t)slot;

        /* Each score has its own size. */
        for (size_t i = 0; i < sizeof scores / sizeof scores[0]; i++) {
            rac3_mp_wide_mode_copy(scores[i].offset, slot, 1, fields + at, 1);
            at += scores[i].length;
        }

        /* A free slot has no score. */
        if (GREF(int16_t, rac3_mp_wide_settings(0xE0u, slot)) >= 0) {
            add_record(out, RECORD_SCORE, fields, at);
        }
    }

    field(&b, match, MATCH_CLOCK_BYTES, 0);

    /* Capture the Flag keeps its captures apart. */
    if (captures) {
        field(&b, captures + CAPTURES_FIRST, CAPTURES_BYTES, 0);
    }

    add_record(out, RECORD_MATCH, fields, sizeof fields - b.left);
}

/* Takes one player's score. This console counts its own players itself. */
static void apply_score(uint8_t* fields, size_t length) {
    const member* self = mp_net_room_member(srv.session);
    const int slot = fields[0];
    size_t at = 1;

    /* A player's own scores are not touched. */
    if (!self || slot >= rac3_mp_wide_slots()
        || GREF(int16_t, rac3_mp_wide_settings(0xE0u, slot)) == self->index) {
        return;
    }

    /* A shorter record leaves the last scores as they are. */
    for (size_t i = 0; i < sizeof scores / sizeof scores[0] && at + scores[i].length <= length;
         i++) {
        rac3_mp_wide_mode_copy(scores[i].offset, slot, 1, fields + at, 0);
        at += scores[i].length;
    }
}

/* Takes the clock and the captures. */
static void apply_match(struct bytes* b) {
    const gaddr match = rac3_mp_wide_mode();
    const gaddr captures = GREF(gaddr, match + MATCH_CAPTURES);

    field(b, match, MATCH_CLOCK_BYTES, 1);

    /* Capture the Flag keeps its captures apart. */
    if (captures) {
        field(b, captures + CAPTURES_FIRST, CAPTURES_BYTES, 1);
    }
}

/* ---- The whole match ---- */

size_t mp_world_write(uint8_t* bytes, size_t capacity) {
    const struct mp_map_tables* map = mp_map_tables_of(openrac_game_loaded_overlay());
    struct output out = {bytes, 0, capacity, 0};

    /* Without a match there is no world to tell about. */
    if (!map || !rac3_mp_wide_mode()) {
        return 0;
    }

    /* Nodes first: their capture resets the turrets and vehicles whose own records follow. */
    write_objects(&out, map, 1);
    write_objects(&out, map, 0);

    /* Each vehicle of the match. */
    for (int i = 0; i < GREF(int32_t, map->vcount) && i < VEHICLES_MAX; i++) {
        write_vehicle(&out, map->vehicles + VEHICLE_BYTES * (unsigned)i, i);
    }

    write_units(&out, map);
    write_scores(&out);

    return out.failed ? 0 : out.length;
}

/* Puts one record into the game. */
static void apply_record(
    const struct mp_map_tables* map, int type, uint8_t* fields, size_t length
) {
    struct bytes b = {fields, length, 0};

    /* Each kind of record has its own reader. */
    switch (type) {
        case RECORD_OBJECT:
            apply_object(map, &b);
            break;
        case RECORD_VEHICLE:
            apply_vehicle(map, &b);
            break;
        case RECORD_MESSAGE:
            apply_message(map, fields, length);
            break;
        case RECORD_UNIT:
            apply_unit(&b);
            break;
        case RECORD_SCORE:
            apply_score(fields, length);
            break;
        case RECORD_MATCH:
            apply_match(&b);
            break;
        default:
            break;
    }
}

void mp_world_apply(const uint8_t* data, size_t length) {
    const struct mp_map_tables* map = mp_map_tables_of(openrac_game_loaded_overlay());
    size_t at = 0;

    /* Without a match there is no world to change. */
    if (!map || !rac3_mp_wide_mode()) {
        return;
    }

    settle.count = settle.frames = 0;

    /* Each record says how long it is. */
    while (length - at > RECORD_HEADER) {
        uint8_t fields[RECORD_MAX];
        const size_t size = (size_t)data[at + 1] | (size_t)data[at + 2] << 8;

        /* A length that cannot be true ends the reading. */
        if (size > sizeof fields || size > length - at - RECORD_HEADER) {
            return;
        }

        /* The fields are copied, as the game's functions may write to what they get. */
        memcpy(fields, data + at + RECORD_HEADER, size);

        /* An empty record changes nothing. */
        if (size) {
            apply_record(map, data[at], fields, size);
        }

        at += RECORD_HEADER + size;
    }
}
