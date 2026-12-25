/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The playback of remote players.
 *
 * Game: func_0019AF90 (src/mp_core/net/player_state.c) puts each movement packet into the net
 * player's queue of 16. func_L39_00662C90 plays its four ticks, one a frame, and func_L39_00664760
 * takes the next packet (func_0019B478). An empty queue leaves the player's pad as it was, so even a
 * fresh press stays fresh. A long queue loses a whole packet each time.
 *
 * Here the frame's ticks are chosen by the player's timeline. To hold a tick, the packet is hidden from
 * the game for the frame and the last report is read once more. To pass over one, the place in the
 * packet moves on. Ticks 0 and 2 of a packet are always played, because the game reads the position
 * and the state in them.
 *
 * The game never corrects the height of a player in the air. A press its owner did not act on (cross
 * ends the wait for a respawn) is a jump on the other consoles only, for a second. Such a player is
 * put back on the ground.
 *
 * A packet's place belongs to a tick five before its last input, because the game delays the local
 * player's input by five ticks. The port has no such delay, so the place would be five ticks too new,
 * and the other consoles would stop the player for a moment at each corner to correct it. So the
 * packet gets the place of five ticks ago.
 *
 * A packet waits until its four ticks are full, which makes the first of them 50 ms late. So what there
 * is of it goes out after each tick, as a packet with PACKET_PART. The state that every fifth packet
 * ends with is that of its last tick, so it fits the next packet's place, and goes with that one's
 * first part. */
#include "mp_playback.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "mp_log.h"
#include "mp_net_internal.h"
#include "mp_timeline.h"

#define PLAYER_SLOT 0x2544u
#define PLAYER_NET 0x2558u
/* The state change that waits for its packet (channel 0, func_L39_00664760). */
#define PLAYER_CHANGE_PACKET 0x255Eu
#define PLAYER_CHANGE_TICK 0x255Fu
#define NO_CHANGE 0xFF
#define PLAYER_CHANGE_STATE 0x255Du
#define PLAYER_CHANGE_PLACE 0x2560u
#define PLAYER_CHANGE_ANGLES 0x256Cu
#define PLAYER_PLACE 0xA0u
#define PLAYER_ANGLES 0xB0u
#define PLAYER_VEHICLE 0x2528u
/* The left stick as the player's update sees it: raw, its length twice, and for how many ticks it
 * was held or at rest. */
#define PLAYER_STICK 0x110u
#define PLAYER_STICK_HELD 0x300u
#define PLAYER_STICK_REST 0x304u
#define PLAYER_STICK_LENGTH 0x2468u
#define PLAYER_STICK_RAW 0x248Cu
/* The newest packet's place, this console's place at the same tick, that tick's packet and the last
 * state that was sent. */
#define PLAYER_SENT_PLACE 0x4D30u
#define PLAYER_PLAYED_PLACE 0x4D40u
#define PLAYER_CORRECTING 0x4D23u /* ticks left of moving it there */
#define PLAYER_ERROR 0x4D50u      /* the way it is off */
#define PLAYER_CORRECTION 0x15A0u /* what is added to its move in a tick */
#define PLAYER_PLAYED_ANGLES 0x4D70u
#define PLAYER_PLAYED_PACKET 0x4D88u
#define PLAYER_SENT_STATE 0x4D8Cu
#define STATE_STANDS 0
#define STATE_ON_FOOT 5 /* the states up to here stand, walk and run */

/* What a local player's next packet is made of (struct HeroUpdate, hero_attack_input_mp.c). */
#define PLAYER_LOOKS 0x2378u /* eight packed angles, a ring */
#define PLAYER_LOOK_NEXT 0x2398u
#define PLAYER_LOOK_COUNT 0x239Cu
#define PLAYER_SEAT 0x24C9u
#define PLAYER_STICKS 0x4314u /* the left one, two bytes a tick */
#define PLAYER_CHANGES 0x4324u
#define PLAYER_BUTTONS 0x4325u
#define PLAYER_BUTTON_BITS 0x4348u
#define PLAYER_TICKS 0x44E4u   /* counted since the match began */
#define PLAYER_WARM_UP 0x44ECu /* the first player sends nothing before this is 5 */
#define PLAYER_NEXT_NUMBER 0x44EDu
#define LOOKS 8

/* The net player's queue (struct StatePlayer) and an entry of it. */
#define QUEUE_FLAGS 0xC30u
#define QUEUE_TICK 0xC31u
#define QUEUE_SEQUENCE 0xC34u
#define QUEUE_COUNT 0xC38u
#define QUEUE_CATCHING_UP 0xC40u
#define QUEUE_GAPS 0xC42u
#define QUEUE_CURRENT 0xC44u
#define QUEUE_NEWEST 0xC48u
#define QUEUE_REPORT 0xC4Cu
#define ENTRY_SEQUENCE 0x16u
#define ENTRY_TICKS 0x18u /* the four ticks' reports */
#define ENTRY_NEWER 0x98u
#define ENTRY_OLDER 0x9Cu
#define ENTRY_USED 0xA0u

/* A movement packet (hero_attack_input_mp.c, struct HeroStatePacket). */
#define PACKET_PLACE 0x10 /* three uint16_t in 1/64 units */
#define PACKET_UNIT 64.0f
#define PACKET_FLAGS 0x17
#define PACKET_FULL 0x01
#define PACKET_SEAT 0x02
#define PACKET_VIEW 0x0C /* what the first words are: 0 where the player looks, 1 the right stick */
#define PACKET_PART 0x08 /* the port's own: only the first ticks are real. How many: */
#define PART_ONE 0x40    /* two without these bits, */
#define PART_THREE 0x80  /* which are the last ticks' changes in a whole one */
#define PACKET_CHANGES 4 /* shift: a bit for each tick whose buttons changed */
#define PACKET_INPUT 0x18
#define PACKET_BUTTONS 0x20
#define PACKET_END 17   /* angles and state, then the exact place, after every fifth packet */
#define PACKET_ANGLES 5 /* of it: angles and state */

#define PACKET_TICKS 4
#define REPORT_BYTES 20
#define QUEUE_MOST 16
#define PLAYERS 24
#define LATE_CHANGE 30  /* packets, 2 s: an older state change is of no use */
#define TOO_HIGH 1.0f   /* units above the place that was sent */
#define FLIGHT 12       /* packets, 0.8 s: as long as a jump takes to be over on every console */
#define FLAT 0.25f      /* units a player on the ground rises or falls in a packet */
#define PLACES 8        /* own places kept, more than the longest input delay */
#define PART_BITS 72    /* of buttons, more than three ticks can have */
#define MEASURED_TICK 2 /* after this tick of a packet the game notes the player's place */
#define CORRECTION_GAME 0.15f /* units a tick, the most by which the game moves it */
#define CORRECTION_MOST 0.5f  /* the same here: four times as fast as a player runs */
#define GUESS_FULL 4          /* ticks of a guess at full speed */
#define GUESS_FADES 8         /* ticks until it is the least */
#define GUESS_WALK 0.4f       /* of the stick */
#define PLACE_JUMP 2.0f       /* units in a tick: put somewhere else, not moved */
#define NEW_AFTER 60 /* frames without an update: another match or another life of the slot */

static struct playback {
    gaddr player, net;
    uint32_t frame; /* the last one it was updated in */
    int dry;        /* frames without a packet */
    int guess;      /* the same, but a frame with one takes only one away */
    float from[2];  /* where the player was before them */
    float stick[2]; /* the left one then */
    float way[2];   /* what is left of the correction */
    struct timeline time;
    float height;                         /* the last packet's */
    int flew;                             /* packets for which the owner's last jump still counts */
    int high;                             /* packets in a row with this console's copy too high */
    unsigned held, passed, stood, placed; /* for the log */
} g_playback[PLAYERS];

/* The part whose other ticks the game is being given. */
static struct {
    gaddr net, entry; /* no entry: a new packet */
    uint8_t number;
    int ticks; /* of the new one */
} g_joining;

/* The places of a local player at the end of its last ticks. */
static struct own {
    gaddr player;
    int newest, count;
    float places[PLACES][3];
    int removed;    /* the input delay that is off, in ticks */
    int32_t parted; /* the tick at which the last part went out */
    int has_state;  /* the next part ends with: */
    uint8_t state[PACKET_ANGLES];
} g_own_places[PLAYERS];

static struct own* g_sender; /* the player whose update runs */

/* A report with no button pressed and the sticks at rest. */
static const uint8_t k_rest[REPORT_BYTES] = {0, 0x79, 0xFF, 0xFF, 0x7F, 0x7F, 0x7F, 0x7F};

static int is_part(uint8_t flags) {
    return (flags & PACKET_VIEW) == PACKET_PART;
}

/* The real ticks of a packet. */
static int ticks_in(uint8_t flags) {
    if (!is_part(flags)) {
        return PACKET_TICKS;
    }

    return flags & PART_THREE ? 3 : flags & PART_ONE ? 1 : 2;
}

/* The ticks that wait, the rest of the current packet included. */
static int ticks_ready(gaddr net) {
    int packets = 0;
    gaddr last = 0;

    for (gaddr e = GREF(gaddr, net + QUEUE_CURRENT); e && packets < QUEUE_MOST;
         e = GREF(gaddr, e + ENTRY_NEWER)) {
        /* A part with newer packets behind it stays one: its last buttons are played on. The game
         * must not take the bits that count its ticks for changes. */
        if (last && is_part(GREF(uint8_t, last + PACKET_FLAGS))) {
            GREF(uint8_t, last + PACKET_FLAGS) &=
                (uint8_t)~(0xF0u << ticks_in(GREF(uint8_t, last + PACKET_FLAGS)));
        }

        packets++;
        last = e;
    }

    if (!packets) {
        return 0;
    }

    return (packets - 1) * PACKET_TICKS + ticks_in(GREF(uint8_t, last + PACKET_FLAGS))
           - GREF(uint8_t, net + QUEUE_TICK);
}

/* Goes on to the next packet as func_0019B478 does, without its throwing away of another one. */
static void next_packet(gaddr net) {
    const gaddr done = GREF(gaddr, net + QUEUE_CURRENT);
    const gaddr next = GREF(gaddr, done + ENTRY_NEWER);

    GREF(uint8_t, done + ENTRY_USED) = 0;
    GREF(int32_t, net + QUEUE_COUNT)--;
    GREF(gaddr, net + QUEUE_CURRENT) = next;
    GREF(uint8_t, net + QUEUE_TICK) = 0;

    if (next) {
        GREF(gaddr, next + ENTRY_OLDER) = 0;
        GREF(uint8_t, net + QUEUE_FLAGS) = 0;
        GREF(int32_t, net + QUEUE_SEQUENCE) = GREF(uint8_t, next + ENTRY_SEQUENCE);
    } else {
        GREF(gaddr, net + QUEUE_NEWEST) = 0;
    }
}

/* Notes the owner's height in the next packet. */
static void see_height(struct playback* p, float height) {
    const float change = fabsf(height - p->height);

    if (change >= FLAT) {
        p->flew = change < PLACE_JUMP ? FLIGHT : 0;
    } else if (p->flew) {
        p->flew--;
    }

    p->height = height;
}

/* Passes over `ticks` ticks. A few only go inside a packet, many go to the start of a later one.
 * Returns how many were passed. */
static int pass(struct playback* p, int ticks) {
    const gaddr net = p->net;
    const int tick = GREF(uint8_t, net + QUEUE_TICK);

    if (ticks < PACKET_TICKS) {
        /* Ticks 0 and 2 have to be played. The next frame starts at 1 or 3. */
        if (!(tick & 1)) {
            return 0;
        }

        if (tick + 1 == PACKET_TICKS) {
            next_packet(net);
        } else {
            GREF(uint8_t, net + QUEUE_TICK) = (uint8_t)(tick + 1);
        }

        return 1;
    }

    const gaddr player = p->player;
    int passed = 0;

    while (passed < ticks && GREF(gaddr, GREF(gaddr, net + QUEUE_CURRENT) + ENTRY_NEWER)) {
        passed += PACKET_TICKS - GREF(uint8_t, net + QUEUE_TICK);
        next_packet(net);
        see_height(
            p, GREF(uint16_t, GREF(gaddr, net + QUEUE_CURRENT) + PACKET_PLACE + 4) / PACKET_UNIT
        );
    }

    /* The game corrects the place only after a packet in order. This one brings the player to the
     * owner at once. */
    if (passed) {
        const gaddr packet = GREF(gaddr, net + QUEUE_CURRENT);

        memcpy(G(player + PLAYER_PLAYED_PLACE), G(player + PLAYER_PLACE), 3 * sizeof(float));
        memcpy(G(player + PLAYER_PLAYED_ANGLES), G(player + PLAYER_ANGLES), 3 * sizeof(float));
        GREF(int32_t, player + PLAYER_PLAYED_PACKET) =
            (uint8_t)(GREF(uint8_t, packet + ENTRY_SEQUENCE) - 1);
        GREF(uint8_t, player + PLAYER_CORRECTING) = 0;
    }

    return passed;
}

/* A state change that came after its packet was played would wait for ever. It counts now. */
static void late_change(gaddr player, gaddr net) {
    const int tick = GREF(uint8_t, player + PLAYER_CHANGE_TICK);
    const gaddr packet = GREF(gaddr, net + QUEUE_CURRENT);

    if (tick == NO_CHANGE || !packet) {
        return;
    }

    const uint8_t now = GREF(uint8_t, packet + ENTRY_SEQUENCE);
    const uint8_t late = (uint8_t)(now - GREF(uint8_t, player + PLAYER_CHANGE_PACKET));

    if (late > 0 && late <= LATE_CHANGE) {
        GREF(uint8_t, player + PLAYER_CHANGE_PACKET) = now;
        GREF(uint8_t, player + PLAYER_CHANGE_TICK) = 0;
    }
}

/* A player whose owner stays on the ground while it is in the air here goes to the owner's place.
 * After a real jump of the owner, which is only shown late, it lands by itself. Runs when the game has read a packet's place. */
static void end_wrong_jump(struct playback* p, uint8_t packet) {
    const gaddr player = p->player;
    const float height = GREF(float, player + PLAYER_SENT_PLACE + 8);

    see_height(p, height);

    const int high = GREF(int32_t, player + PLAYER_PLAYED_PACKET) == (uint8_t)(packet - 1)
                     && GREF(float, player + PLAYER_PLAYED_PLACE + 8) - height > TOO_HIGH
                     && !p->flew && GREF(uint32_t, player + PLAYER_SENT_STATE) <= STATE_ON_FOOT
                     && !GREF(gaddr, player + PLAYER_VEHICLE);

    p->high = high ? p->high + 1 : 0;

    if (p->high < 2 || GREF(uint8_t, player + PLAYER_CHANGE_TICK) != NO_CHANGE) {
        return;
    }

    memcpy(G(player + PLAYER_CHANGE_PLACE), G(player + PLAYER_SENT_PLACE), 3 * sizeof(float));
    memcpy(G(player + PLAYER_CHANGE_ANGLES), G(player + PLAYER_ANGLES), 3 * sizeof(float));
    GREF(uint8_t, player + PLAYER_CHANGE_STATE) = STATE_STANDS;
    GREF(uint8_t, player + PLAYER_CHANGE_PACKET) = packet;
    GREF(uint8_t, player + PLAYER_CHANGE_TICK) = 0;
    p->high = 0;
    p->placed++;
}

/* How much of the left stick is left after some frames of a guess. */
static float guess_speed(int guess) {
    const float slower = (float)(guess - GUESS_FULL) / GUESS_FADES * (1 - GUESS_WALK);

    return guess <= GUESS_FULL ? 1 : fmaxf(1 - slower, GUESS_WALK);
}

/* One frame with no new tick: the last buttons stay held. After a moment the player slows down, so a
 * turn that is not known yet takes it less far off, and in the end it stands. */
static void hold(struct playback* p, gaddr net, void (*apply_pad)(gaddr)) {
    const gaddr player = p->player;
    float* stick = &GREF(float, player + PLAYER_STICK);
    const int stands = p->dry > TIMELINE_GUESS;
    const float speed = stands ? 0 : p->dry ? guess_speed(p->guess) : 1;

    if (p->dry == 1) {
        memcpy(p->stick, stick, sizeof p->stick);
    }

    if (stands) {
        memcpy(G(net + QUEUE_REPORT), k_rest, REPORT_BYTES);
        GREF(int32_t, player + PLAYER_STICK_HELD) = 0;
        GREF(int32_t, player + PLAYER_STICK_REST)++;
        p->stood++;
    }

    p->held++;
    apply_pad(player);

    /* The game reads the left stick only when it has a packet. */
    if (speed < 1) {
        stick[0] = p->stick[0] * speed;
        stick[1] = p->stick[1] * speed;
        GREF(float, player + PLAYER_STICK_LENGTH) = GREF(float, player + PLAYER_STICK_RAW) =
            fminf(hypotf(stick[0], stick[1]), 1);
    }
}

/* Whether the move is a quarter of the way the player is off, or as much of it as the game allows. */
static int corrects_on_foot(gaddr player) {
    const float* error = &GREF(float, player + PLAYER_ERROR);
    const float* move = &GREF(float, player + PLAYER_CORRECTION);
    const float length = hypotf(move[0], move[1]);

    return fabsf(length - CORRECTION_GAME) < 0.001f
           || (length > 0
               && hypotf(error[0] / PACKET_TICKS - move[0], error[1] / PACKET_TICKS - move[1])
                      < 0.001f);
}

/* The game moves a player on foot by at most 0.15 units a tick to where the owner is, so one that is
 * some units off stays wrong for half a second. It also measures again before the last quarter of
 * the way, and goes past the place. Here the player is there when the game measures. This runs
 * after the game chose the move and before it moves the player. */
void rac3_mp_playback_pad(gaddr player, void (*game)(gaddr)) {
    game(player);

    const int slot = GREF(int32_t, player + PLAYER_SLOT);
    const int left = GREF(uint8_t, player + PLAYER_CORRECTING);
    float* move = &GREF(float, player + PLAYER_CORRECTION);

    if (slot < 0 || slot >= PLAYERS || g_playback[slot].player != player) {
        return;
    }

    float* way = g_playback[slot].way;
    const int tick = GREF(uint8_t, GREF(gaddr, player + PLAYER_NET) + QUEUE_TICK);

    if (left == PACKET_TICKS - 1) {
        memcpy(way, G(player + PLAYER_ERROR), sizeof g_playback[slot].way);
    } else if (tick == MEASURED_TICK + 1) {
        /* The place was measured since, and the next packet corrects what is left. */
        memset(way, 0, sizeof g_playback[slot].way);
    }

    if (left >= PACKET_TICKS || !corrects_on_foot(player)) {
        return;
    }

    const int ticks = (MEASURED_TICK - tick + PACKET_TICKS) % PACKET_TICKS + 1;
    const float step = hypotf(way[0], way[1]) / (float)ticks;
    const float part = (step > CORRECTION_MOST ? CORRECTION_MOST / step : 1) / (float)ticks;

    for (int i = 0; i < 2; i++) {
        move[i] = way[i] * part;
        way[i] -= move[i];
    }
}

/* When the next packet is there early, the game measures the player's place against the one of the
 * packet before. That is a packet's way too far back. */
static void measure_next(gaddr player, gaddr packet) {
    const gaddr next = GREF(gaddr, packet + ENTRY_NEWER);

    if (!next || GREF(uint8_t, player + PLAYER_CORRECTING) != PACKET_TICKS) {
        return;
    }

    for (gaddr i = 0; i < 3; i++) {
        GREF(float, player + PLAYER_ERROR + 4 * i) =
            GREF(uint16_t, next + PACKET_PLACE + 2 * i) / PACKET_UNIT
            - GREF(float, player + PLAYER_PLAYED_PLACE + 4 * i);
    }
}

/* Counts the frames without data. The game measures the way it has to correct from the end of the last
 * packet, so a guess between two packets is added to it. */
static void note_guess(struct playback* p, int ready) {
    const float* place = &GREF(float, p->player + PLAYER_PLACE);
    float* played = &GREF(float, p->player + PLAYER_PLAYED_PLACE);

    if (!ready) {
        p->guess++;

        if (!p->dry++) {
            memcpy(p->from, place, sizeof p->from);
        }

        return;
    }

    p->guess =
        p->guess > GUESS_FULL + GUESS_FADES ? GUESS_FULL + GUESS_FADES : p->guess - (p->guess > 0);

    if (p->dry && !GREF(uint8_t, p->net + QUEUE_TICK)) {
        played[0] += place[0] - p->from[0];
        played[1] += place[1] - p->from[1];
    }

    p->dry = 0;
}

void rac3_mp_playback_update(int map, gaddr player, void (*game)(gaddr), void (*apply_pad)(gaddr)) {
    const int slot = GREF(int32_t, player + PLAYER_SLOT);
    const gaddr net = GREF(gaddr, player + PLAYER_NET);

    if (slot < 0 || slot >= PLAYERS || !net) {
        game(player);
        return;
    }

    struct playback* p = &g_playback[slot];
    static uint32_t frame;
    static int last;

    /* The players of a frame come in the order of their slots. */
    frame += slot <= last;
    last = slot;

    if (p->player != player || p->net != net || frame - p->frame > NEW_AFTER) {
        memset(p, 0, sizeof *p);
        p->player = player;
        p->net = net;
        rac3_timeline_reset(&p->time);
    }

    p->frame = frame;
    /* The game's own delay and its throwing away of packets are off. */
    GREF(uint8_t, net + QUEUE_GAPS) = 0;
    GREF(uint8_t, net + QUEUE_CATCHING_UP) = 0;

    const int ready = ticks_ready(net);
    const int play = rac3_timeline_step(&p->time, ready, GREF(uint8_t, net + QUEUE_TICK) & 1);

    note_guess(p, ready);

    if (!play) {
        const gaddr packet = GREF(gaddr, net + QUEUE_CURRENT);

        if (p->time.running) {
            hold(p, net, apply_pad);
        }

        GREF(gaddr, net + QUEUE_CURRENT) = 0;
        game(player);
        GREF(gaddr, net + QUEUE_CURRENT) = packet;
        return;
    }

    if (play > 1) {
        p->passed += (unsigned)pass(p, play - 1);
    }

    late_change(player, net);

    const gaddr packet = GREF(gaddr, net + QUEUE_CURRENT);
    const int first = packet && !GREF(uint8_t, net + QUEUE_TICK);
    const int measured = packet && GREF(uint8_t, net + QUEUE_TICK) == MEASURED_TICK;

    game(player);

    if (measured) {
        measure_next(player, packet);
    }

    if (first) {
        end_wrong_jump(p, GREF(uint8_t, packet + ENTRY_SEQUENCE));
    }

    if (mp_net_log() && !(frame % 600)) {
        rac3_mp_log(
            "[info] rac3: playback map=%d slot=%d ready=%d cushion=%d held=%u passed=%u stood=%u "
            "placed=%u\n",
            map,
            slot,
            ready,
            p->time.cushion,
            p->held,
            p->passed,
            p->stood,
            p->placed
        );
    }
}

/* In the packet's own units. */
static void write_place(uint8_t* packet, const float* place) {
    for (int i = 0; i < 3; i++) {
        const uint16_t axis = (uint16_t)(place[i] * PACKET_UNIT + 0.5f);

        memcpy(packet + PACKET_PLACE + 2 * i, &axis, sizeof axis);
    }
}

void rac3_mp_playback_own_begin(gaddr player, int removed) {
    const int slot = GREF(int32_t, player + PLAYER_SLOT);

    if (slot < 0 || slot >= PLAYERS) {
        return;
    }

    struct own* own = &g_own_places[slot];

    if (own->player != player) {
        own->player = player;
        own->count = own->has_state = 0;
    }

    own->removed = removed;
    g_sender = own;
}

/* Sends the ticks there are of the packet that is being filled. */
static void send_part(struct own* own) {
    const gaddr player = own->player;
    const int32_t ticks = GREF(int32_t, player + PLAYER_TICKS);
    const int filled = ticks % PACKET_TICKS;
    const int age = own->removed - (PACKET_TICKS - filled);
    const int looks = GREF(int32_t, player + PLAYER_LOOK_COUNT);
    const int bits = GREF(int32_t, player + PLAYER_BUTTON_BITS);

    /* The place has to be the one the whole packet will have. */
    if (filled <= 0 || ticks == own->parted || age < 0 || own->count <= age || looks < filled
        || bits < 0 || bits > PART_BITS
        || (!GREF(int32_t, player + PLAYER_SLOT) && GREF(uint8_t, player + PLAYER_WARM_UP) < 5)) {
        return;
    }

    uint8_t packet[PACKET_BUTTONS + PART_BITS / 8 + PACKET_END] = {0};
    size_t length = PACKET_BUTTONS + (size_t)(bits + 7) / 8;

    for (int i = 0; i < PACKET_TICKS; i++) {
        const int back = i < filled ? filled - i : 1;
        const int look = (GREF(int32_t, player + PLAYER_LOOK_NEXT) + LOOKS - back) % LOOKS;
        const int tick = i < filled ? i : filled - 1;

        memcpy(packet + 4 * i, G(player + PLAYER_LOOKS + 4u * (gaddr)look), 4);
        memcpy(packet + PACKET_INPUT + 2 * i, G(player + PLAYER_STICKS + 2u * (gaddr)tick), 2);
    }

    const float* place = own->places[(own->newest + PLACES - age) % PLACES];

    write_place(packet, place);
    packet[ENTRY_SEQUENCE] = GREF(uint8_t, player + PLAYER_NEXT_NUMBER);
    packet[PACKET_FLAGS] =
        (uint8_t)(PACKET_PART | (GREF(uint8_t, player + PLAYER_SEAT) ? PACKET_SEAT : 0)
                  | (GREF(uint8_t, player + PLAYER_CHANGES) & ((1 << filled) - 1)) << PACKET_CHANGES
                  | (filled == 1   ? PART_ONE
                     : filled == 3 ? PART_THREE
                                   : 0));
    memcpy(packet + PACKET_BUTTONS, G(player + PLAYER_BUTTONS), length - PACKET_BUTTONS);

    if (own->has_state) {
        packet[PACKET_FLAGS] |= PACKET_FULL;
        memcpy(packet + length, own->state, PACKET_ANGLES);
        memcpy(packet + length + PACKET_ANGLES, place, 3 * sizeof(float));
        length += PACKET_END;
    }

    own->parted = ticks;

    if (mp_net_send_part(packet, length, filled % 2)) {
        own->has_state = 0;
    }
}

void rac3_mp_playback_own_end(void) {
    struct own* own = g_sender;

    if (!own) {
        return;
    }

    const float* place = &GREF(float, own->player + PLAYER_PLACE);
    const float* last = own->places[own->newest];
    const float x = place[0] - last[0], y = place[1] - last[1], z = place[2] - last[2];

    /* A new life, a teleporter or a vehicle: the places before it are of no use. */
    if (x * x + y * y + z * z > PLACE_JUMP * PLACE_JUMP
        || GREF(gaddr, own->player + PLAYER_VEHICLE)) {
        own->count = own->has_state = 0;
    }

    own->newest = (own->newest + 1) % PLACES;
    memcpy(own->places[own->newest], place, sizeof own->places[0]);
    own->count += own->count < PLACES;

    if (!GREF(gaddr, own->player + PLAYER_VEHICLE)) {
        send_part(own);
    }

    g_sender = NULL;
}

void rac3_mp_playback_own_send(uint8_t* packet, size_t length) {
    struct own* own = g_sender;

    if (!own || length < PACKET_INPUT) {
        return;
    }

    const int whole = (packet[PACKET_FLAGS] & PACKET_FULL) && length >= PACKET_INPUT + PACKET_END;

    if (whole) {
        memcpy(own->state, packet + length - PACKET_END, PACKET_ANGLES);
        own->has_state = 1;
    }

    if (own->removed <= 0) {
        return;
    }

    const float* now = &GREF(float, own->player + PLAYER_PLACE);
    const float* last = own->places[own->newest];

    /* The newest kept place is a tick old. */
    if (own->count < own->removed || GREF(gaddr, own->player + PLAYER_VEHICLE)
        || fabsf(now[0] - last[0]) + fabsf(now[1] - last[1]) + fabsf(now[2] - last[2])
               > PLACE_JUMP) {
        return;
    }

    const float* place = own->places[(own->newest + PLACES - (own->removed - 1)) % PLACES];

    write_place(packet, place);

    /* Every fifth packet ends with the exact place. */
    if (whole) {
        memcpy(packet + length - 3 * sizeof(float), place, 3 * sizeof(float));
    }
}

/* The queue of the player with this seat on client `client`, or 0. */
static gaddr queue_of(int client, int seat) {
    for (int slot = 0; slot < PLAYERS; slot++) {
        const gaddr player = mp_net_map_player(slot);
        const gaddr net = player ? GREF(gaddr, player + PLAYER_NET) : 0;

        if (net && GREF(int32_t, net) == client && seat-- == 0) {
            return net;
        }
    }

    return 0;
}

/* The entry of packet `number` in a player's queue, or 0. */
static gaddr entry_of(gaddr net, uint8_t number) {
    gaddr e = GREF(gaddr, net + QUEUE_CURRENT);

    while (e && GREF(uint8_t, e + ENTRY_SEQUENCE) != number) {
        e = GREF(gaddr, e + ENTRY_NEWER);
    }

    return e;
}

/* The game refuses a second packet of the same number. So for its queue the part is the packet
 * before, until the one with more ticks is in. It also takes the bits that count a part's ticks for
 * changes of the buttons, so they are kept from it. */
void rac3_mp_playback_receive(int client, uint8_t* packet, size_t length) {
    g_joining.net = g_joining.entry = 0;

    if (length < PACKET_INPUT) {
        return;
    }

    const int ticks = ticks_in(packet[PACKET_FLAGS]);

    if (is_part(packet[PACKET_FLAGS])) {
        packet[PACKET_FLAGS] &= (uint8_t)~(0xF0u << ticks);
    }

    const gaddr net = queue_of(client, packet[PACKET_FLAGS] & PACKET_SEAT ? 1 : 0);

    if (!net) {
        return;
    }

    const uint8_t number = packet[ENTRY_SEQUENCE];
    const gaddr e = entry_of(net, number);

    if (e && ticks_in(GREF(uint8_t, e + PACKET_FLAGS)) >= ticks) {
        return;
    }

    g_joining.net = net;
    g_joining.entry = e;
    g_joining.number = number;
    g_joining.ticks = ticks;

    if (e) {
        GREF(uint8_t, e + ENTRY_SEQUENCE) = (uint8_t)(number - 1);

        if (e == GREF(gaddr, net + QUEUE_CURRENT)) {
            GREF(int32_t, net + QUEUE_SEQUENCE) = (uint8_t)(number - 1);
        }
    }
}

/* Joins the packet the game just queued to its earlier part. */
static void join_part(gaddr net, gaddr part) {
    const gaddr whole = GREF(gaddr, part + ENTRY_NEWER);

    /* Its place and state stay those of the part, which may be playing already. */
    if (whole && GREF(uint8_t, whole + ENTRY_SEQUENCE) == g_joining.number) {
        const gaddr newer = GREF(gaddr, whole + ENTRY_NEWER);

        memcpy(G(part), G(whole), PACKET_PLACE);
        memcpy(G(part + ENTRY_TICKS), G(whole + ENTRY_TICKS), PACKET_TICKS * REPORT_BYTES);
        GREF(uint8_t, part + PACKET_FLAGS) =
            (uint8_t)((GREF(uint8_t, whole + PACKET_FLAGS) & ~PACKET_FULL)
                      | (GREF(uint8_t, part + PACKET_FLAGS) & PACKET_FULL));
        GREF(gaddr, part + ENTRY_NEWER) = newer;
        GREF(gaddr, newer ? newer + ENTRY_OLDER : net + QUEUE_NEWEST) = part;
        GREF(uint8_t, whole + ENTRY_USED) = 0;
        GREF(int32_t, net + QUEUE_COUNT)--;
    } else {
        g_joining.ticks = PACKET_TICKS; /* refused */
    }

    GREF(uint8_t, part + ENTRY_SEQUENCE) = g_joining.number;

    if (part == GREF(gaddr, net + QUEUE_CURRENT)) {
        GREF(int32_t, net + QUEUE_SEQUENCE) = g_joining.number;
    }
}

void rac3_mp_playback_received(void) {
    const gaddr net = g_joining.net;

    if (!net) {
        return;
    }

    if (g_joining.entry) {
        join_part(net, g_joining.entry);
    }

    const gaddr e = g_joining.ticks < PACKET_TICKS ? entry_of(net, g_joining.number) : 0;

    if (e && is_part(GREF(uint8_t, e + PACKET_FLAGS))) {
        GREF(uint8_t, e + PACKET_FLAGS) |= g_joining.ticks == 3   ? PART_THREE
                                           : g_joining.ticks == 1 ? PART_ONE
                                                                  : 0;
    }

    g_joining.net = 0;
}
