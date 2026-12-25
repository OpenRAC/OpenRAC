/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * A remote player's playback over a simulated connection, on the game's own packet queue in guest
 * memory. The clocks are simulated too, so an hour of play on each bad line takes a moment. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "mp_playback.c"

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%s, line %d: %s\n", g_case, __LINE__, #c);                            \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

#define PLAYER 0x1000u
#define NET 0x8000u
#define CLIENT 3
#define ENTRY_SIZE 0xA4u
#define QUEUE 0x1F0u
#define TICK_MS (1000.0 / 60.0)
#define TICKS 72000 /* 20 minutes */

uint8_t* openrac_guest_base;
static const char* g_case = "start";

int mp_net_log(void) {
    return 1;
}

void rac3_mp_log(const char* format, ...) {
    CHECK(strchr(format, '\n'));
}

/* The last part that was sent. */
static struct {
    uint8_t bytes[128];
    size_t length;
    int count, spare;
} g_part;

int mp_net_send_part(const uint8_t* packet, size_t length, int spare) {
    CHECK(length <= sizeof g_part.bytes);
    memcpy(g_part.bytes, packet, length);
    g_part.length = length;
    g_part.spare = spare;
    g_part.count++;
    return 1;
}

gaddr mp_net_map_player(int slot) {
    return slot == 1 ? PLAYER : 0;
}

/* ---- The game's side ---- */

static struct {
    int next;   /* the first packet not in the queue yet */
    int last;   /* the last tick that was played, -1 before the first */
    int packet; /* the number of the current packet */
    int played; /* frames that showed a new tick */
    int held;   /* frames without */
    int still;  /* of those, frames after the guess */
    int again;  /* reads of the last report */
    int missed; /* ticks 0 and 2 that were passed over */
    int state;  /* the state change that was applied */
    int shown;  /* a new tick was shown in this frame */
} seen;

/* The heights of the player on its owner's console and here. */
static float g_owner, g_own;

static gaddr entry(int i) {
    return NET + QUEUE + (gaddr)i * ENTRY_SIZE;
}

/* func_0019AF90 for packets in order: the queue takes 16, and a full one loses its newest. A number
 * that is there or was played is refused. */
static void queue(int number, uint8_t flags) {
    const gaddr newest = GREF(gaddr, NET + QUEUE_NEWEST);
    gaddr e = newest;

    if ((uint8_t)(GREF(int32_t, NET + QUEUE_SEQUENCE) - number) < 100 && seen.last >= 0) {
        return;
    }

    for (gaddr i = GREF(gaddr, NET + QUEUE_CURRENT); i; i = GREF(gaddr, i + ENTRY_NEWER)) {
        if (GREF(uint8_t, i + ENTRY_SEQUENCE) == (uint8_t)number) {
            return;
        }
    }

    if (GREF(int32_t, NET + QUEUE_COUNT) < QUEUE_MOST) {
        for (int i = 0; i < QUEUE_MOST; i++) {
            if (!GREF(uint8_t, entry(i) + ENTRY_USED)) {
                e = entry(i);
                break;
            }
        }

        GREF(uint8_t, e + ENTRY_USED) = 1;
        GREF(gaddr, e + ENTRY_NEWER) = 0;
        GREF(gaddr, e + ENTRY_OLDER) = newest;
        GREF(int32_t, NET + QUEUE_COUNT)++;

        if (newest) {
            GREF(gaddr, newest + ENTRY_NEWER) = e;
        } else {
            GREF(gaddr, NET + QUEUE_CURRENT) = e;
            GREF(uint8_t, NET + QUEUE_TICK) = 0;
            GREF(int32_t, NET + QUEUE_SEQUENCE) = number & 255;
        }

        GREF(gaddr, NET + QUEUE_NEWEST) = e;
    }

    GREF(uint8_t, e + ENTRY_SEQUENCE) = (uint8_t)number;
    GREF(int32_t, e) = number; /* The whole number stands in for the packet's ticks. */
    GREF(uint8_t, e + PACKET_FLAGS) = flags;
}

/* The first `ticks` ticks of a packet. The buttons changed in each. */
static void receive_part(int number, int ticks) {
    static const uint8_t k_parts[] = {0, 0x10 | PART_ONE, 0x30, 0x70 | PART_THREE};
    uint8_t packet[PACKET_BUTTONS] = {0};

    packet[ENTRY_SEQUENCE] = (uint8_t)number;
    packet[PACKET_FLAGS] = ticks < PACKET_TICKS ? k_parts[ticks] | PACKET_PART | PACKET_FULL : 0xF0;
    rac3_mp_playback_receive(CLIENT, packet, sizeof packet);
    /* The game sees no change in a tick that is not there. */
    CHECK(packet[PACKET_FLAGS] >> PACKET_CHANGES == (1 << ticks) - 1);
    queue(number, packet[PACKET_FLAGS]);
    rac3_mp_playback_received();
}

static void receive(int number) {
    receive_part(number, PACKET_TICKS);
}

/* func_L39_00662C90 and func_L39_00664760: plays one tick of the current packet. */
static void play(gaddr player) {
    CHECK(player == PLAYER);
    CHECK(!GREF(uint8_t, NET + QUEUE_GAPS) && !GREF(uint8_t, NET + QUEUE_CATCHING_UP));

    const gaddr packet = GREF(gaddr, NET + QUEUE_CURRENT);

    seen.shown = packet != 0;

    if (!packet) {
        seen.held++;
        return;
    }

    const int number = GREF(int32_t, packet);
    const int tick = GREF(uint8_t, NET + QUEUE_TICK);

    CHECK(GREF(uint8_t, packet + ENTRY_USED) && tick < PACKET_TICKS);
    CHECK(GREF(int32_t, NET + QUEUE_SEQUENCE) == (number & 255));
    /* The rest of a part is played only when it will not come any more, with no change in it. */
    CHECK(
        tick < ticks_in(GREF(uint8_t, packet + PACKET_FLAGS)) || GREF(gaddr, packet + ENTRY_NEWER)
    );
    /* The order holds, and a tick is never played twice. */
    CHECK(number * PACKET_TICKS + tick > seen.last);

    for (int t = seen.last + 1; seen.last >= 0 && t < number * PACKET_TICKS + tick; t++) {
        seen.missed += !(t & 1);
    }

    seen.last = number * PACKET_TICKS + tick;
    seen.packet = number;
    seen.played++;

    if (tick == 0) {
        GREF(float, player + PLAYER_SENT_PLACE + 8) = g_owner;
    } else if (tick == 2) {
        GREF(float, player + PLAYER_PLAYED_PLACE + 8) = g_own;
        GREF(int32_t, player + PLAYER_PLAYED_PACKET) = number & 255;
    }

    if (tick >= GREF(uint8_t, player + PLAYER_CHANGE_TICK)
        && GREF(uint8_t, player + PLAYER_CHANGE_PACKET) == (uint8_t)number) {
        seen.state++;
        GREF(uint8_t, player + PLAYER_CHANGE_TICK) = NO_CHANGE;
    }

    if (tick + 1 == PACKET_TICKS) {
        next_packet(NET);
    } else {
        GREF(uint8_t, NET + QUEUE_TICK)++;
    }
}

static void read_report(gaddr player) {
    CHECK(player == PLAYER);
    seen.again++;
    seen.still += !memcmp(G(NET + QUEUE_REPORT), k_rest, REPORT_BYTES);
}

static void begin(const char* name) {
    g_case = name;
    memset(openrac_guest_base, 0, 0x10000);
    memset(&seen, 0, sizeof seen);
    memset(g_playback, 0, sizeof g_playback);
    seen.last = -1;
    GREF(gaddr, PLAYER + PLAYER_NET) = NET;
    GREF(int32_t, NET) = CLIENT;
    GREF(int32_t, PLAYER + PLAYER_SLOT) = 1;
    GREF(uint8_t, PLAYER + PLAYER_CHANGE_TICK) = NO_CHANGE;
}

static void frame(void) {
    memset(G(NET + QUEUE_REPORT), 0x11, REPORT_BYTES);
    rac3_mp_playback_update(40, PLAYER, play, read_report);
}

/* ---- The line ---- */

struct line {
    const char* name;
    double delay, jitter, loss, burst; /* ms, ms, percent, packets */
    double hold, every;                /* ms: nothing passes, then all of it at once */
    double sender, receiver;           /* ticks a second */
    double hang;                       /* ms: how long this console stops, once a minute */
    /* The most that may be seen: delay over the line's own, ms standing still a minute, frames a
     * minute that show no new tick, percent of ticks 0 and 2 that were passed over. */
    double over, still, held, missed;
};

static double chance(void) {
    return rand() / (RAND_MAX + 1.0);
}

static int g_step;            /* ticks between two sends: 1, or 2 on a busy line */
static double arrival[TICKS]; /* of each part, and the whole of each packet */

/* When each packet is there. A lost one comes with the next that passes, as the bundles repeat it,
 * and the queue takes them in order. */
static int send_all(const struct line* l) {
    const int packets = TICKS / g_step;
    int lost = 0;

    for (int p = 0; p < packets; p++) {
        const double sent = (p + 1) * g_step * 1000.0 / l->sender;
        const double end = l->burst ? 1 / l->burst : 1;

        lost = lost ? chance() >= end : chance() < end * l->loss / (100 - l->loss);
        arrival[p] = lost ? INFINITY : sent + l->delay + chance() * l->jitter;

        if (l->hold && !lost) {
            const double left = l->every - fmod(sent, l->every);

            arrival[p] += left <= l->hold ? left : 0;
        }
    }

    for (int p = packets - 2; p >= 0; p--) {
        arrival[p] = isinf(arrival[p]) ? arrival[p + 1] : arrival[p];
    }

    for (int p = 1; p < packets; p++) {
        arrival[p] = fmax(arrival[p], arrival[p - 1]);
    }

    return packets;
}

static void run(const struct line* l, unsigned seed) {
    begin(l->name);
    srand(seed);

    const int packets = send_all(l);
    const double end = (TICKS - 600) * 1000 / l->sender;
    double late = 0, now = 0, next_hang = 60000;
    int frames = 0;

    while (now < end) {
        while (seen.next < packets && arrival[seen.next] <= now) {
            const int tick = seen.next * g_step;

            receive_part(tick / PACKET_TICKS, tick % PACKET_TICKS + g_step);
            seen.next++;
        }

        frame();

        if (seen.shown) {
            late += now - (seen.last + 1) * 1000 / l->sender;
            frames++;
        }

        now += 1000 / l->receiver;

        if (l->hang && now > next_hang) {
            now += l->hang;
            next_hang += 60000;
        }
    }

    const double minutes = end / 60000;
    const double over = late / frames - l->delay - l->jitter / 2;
    const double still = seen.still * 1000 / l->receiver / minutes;
    const double held = seen.held / minutes;
    const double missed = seen.missed * 200.0 / TICKS;

    if (over > l->over || still > l->still || held > l->held || missed > l->missed) {
        fprintf(
            stderr,
            "%s, step %d, seed %u: %.0f ms over the line (%.0f), still %.0f ms a minute (%.0f), "
            "held %.1f frames a minute (%.0f), missed %.2f %% (%.2f)\n",
            l->name,
            g_step,
            seed,
            over,
            l->over,
            still,
            l->still,
            held,
            l->held,
            missed,
            l->missed
        );
        exit(1);
    }
}

static const struct line k_lines[] = {
    {"perfect", 0, 0, 0, 0, 0, 0, 60, 60, 0, 40, 0, 1, 0},
    {"cable", 10, 2, 0, 0, 0, 0, 60, 60, 0, 45, 0, 1, 0},
    {"far", 150, 5, 0, 0, 0, 0, 60, 60, 0, 55, 0, 2, 0},
    {"wifi", 20, 8, 1, 2, 0, 0, 60, 60, 0, 55, 150, 60, 0.5},
    {"bad", 50, 20, 5, 2, 0, 0, 60, 60, 0, 80, 400, 160, 1},
    {"awful", 80, 40, 15, 4, 0, 0, 60, 60, 0, 110, 3300, 500, 10},
    {"jitter", 20, 120, 0, 0, 0, 0, 60, 60, 0, 95, 0, 100, 0},
    {"wifi holds", 20, 0, 0, 0, 250, 3000, 60, 60, 0, 80, 2600, 300, 8},
    {"outages", 20, 0, 0, 0, 700, 8000, 60, 60, 0, 100, 4700, 340, 10},
    /* The clocks of two consoles are never the same. */
    {"fast sender", 20, 2, 0, 0, 0, 0, 60.2, 60, 0, 50, 0, 2, 0},
    {"slow sender", 20, 2, 0, 0, 0, 0, 59.8, 60, 0, 35, 0, 30, 0},
    /* A computer that cannot keep up sends and plays fewer ticks. */
    {"slow computer there", 20, 2, 0, 0, 0, 0, 50, 60, 0, 40, 0, 650, 0},
    {"very slow computer there", 20, 2, 0, 0, 0, 0, 40, 60, 0, 45, 0, 1300, 0},
    {"slow computer here", 20, 2, 0, 0, 0, 0, 60, 50, 0, 75, 0, 2, 0},
    {"hitches here", 20, 2, 0, 0, 0, 0, 60, 60, 400, 60, 0, 2, 1},
    {"hangs here", 20, 2, 0, 0, 0, 0, 60, 60, 5000, 50, 0, 2, 9},
};

/* ---- Single cases ---- */

/* A press must not stay fresh and the player must not run on for ever when the line is dead. */
static void check_silence(void) {
    begin("silence");

    for (int i = 0; i < 6; i++) {
        receive(i);
    }

    for (int i = 0; i < 200; i++) {
        frame();
    }

    CHECK(seen.last == 23 && seen.missed == 0);
    /* Every frame without data read a report again: first the last one, then the empty one. */
    CHECK(seen.again == seen.held && seen.again - seen.still == TIMELINE_GUESS);

    /* The player is back after the silence and catches up with all ticks in order. */
    for (int i = 6; i < 8; i++) {
        receive(i);
    }

    for (int i = 0; i < 60; i++) {
        frame();
    }

    CHECK(seen.last == 31 && seen.missed == 0);
}

/* The guessed way between two packets is added to what the game corrects. Then the player stands. */
static void check_guess(void) {
    begin("guess");
    receive(0);
    receive(1);
    GREF(float, PLAYER + PLAYER_STICK) = 1;

    for (int i = 0; i < 2 * TIMELINE_GUESS; i++) {
        frame();
        CHECK(!!GREF(float, PLAYER + PLAYER_STICK) == (g_playback[1].dry <= TIMELINE_GUESS));
    }

    CHECK(g_playback[1].dry > TIMELINE_GUESS);
    GREF(float, PLAYER + PLAYER_PLACE) = 3;
    GREF(float, PLAYER + PLAYER_PLAYED_PLACE) = 10;
    receive(2);
    frame();
    CHECK(GREF(float, PLAYER + PLAYER_PLAYED_PLACE) == 13);
    CHECK(!g_playback[1].dry);
}

/* The game's correction of a player on foot, and its move. `g_owner` is where the owner stands. */
static void play_correction(gaddr player) {
    const gaddr packet = GREF(gaddr, NET + QUEUE_CURRENT);
    const int tick = GREF(uint8_t, NET + QUEUE_TICK);
    uint8_t* left = &GREF(uint8_t, player + PLAYER_CORRECTING);
    float* error = &GREF(float, player + PLAYER_ERROR);
    float* move = &GREF(float, player + PLAYER_CORRECTION);
    float* place = &GREF(float, player + PLAYER_PLACE);
    float* measured = &GREF(float, player + PLAYER_PLAYED_PLACE);
    const int follows = packet
                        && GREF(int32_t, player + PLAYER_PLAYED_PACKET)
                               == (uint8_t)(GREF(uint8_t, packet + ENTRY_SEQUENCE) - 1);

    if (packet && !tick && !*left && follows && fabsf(g_owner - *measured) > 0.04f) {
        *error = g_owner - *measured;
        *left = PACKET_TICKS;
    }

    if (packet && *left) {
        --*left;
        *move = fmaxf(fminf(*error / 4, CORRECTION_GAME), -CORRECTION_GAME);
    }

    rac3_mp_playback_pad(player, read_report);
    CHECK(fabsf(*move) <= CORRECTION_MOST + 0.001f);
    *place += *move;
    *move = 0;

    if (packet && tick == MEASURED_TICK) {
        const gaddr next = GREF(gaddr, packet + ENTRY_NEWER);

        *measured = *place;

        /* The game takes the place of the packet before here, which mp_playback.c puts right. */
        if (next) {
            GREF(uint16_t, next + PACKET_PLACE) = (uint16_t)(g_owner * PACKET_UNIT);
            *left = fabsf(g_owner - *place) > 0.3f ? PACKET_TICKS : 0;
            *error = -100;
        }
    }

    play(player);
}

/* A player that is some units off gets there at once and does not go past it, whether the next
 * packet is early or not. */
static void check_correction(void) {
    for (int early = 0; early < 2; early++) {
        for (float owner = 0.5f; owner < 6; owner += 0.5f) {
            begin("correction");
            g_owner = owner;
            receive(0);
            GREF(int32_t, PLAYER + PLAYER_PLAYED_PACKET) = 255;

            const int ticks = (int)(owner / CORRECTION_MOST) + 6;
            float* place = &GREF(float, PLAYER + PLAYER_PLACE);
            int number = 1;

            if (early) {
                receive(number++);
            }

            for (int i = 0; i < 60; i++) {
                if (GREF(int32_t, NET + QUEUE_COUNT) < 1 + early) {
                    receive(number++);
                }

                rac3_mp_playback_update(40, PLAYER, play_correction, read_report);
                CHECK(*place < owner + 0.01f);
                CHECK(i < ticks || *place > owner - 0.05f);
            }
        }
    }

    g_owner = 0;
}

/* A player whose slot is taken by another one starts with a clean timeline. */
static void check_new_player(void) {
    begin("new player");
    g_playback[1].player = PLAYER + 4;
    g_playback[1].time.ahead = 5;
    g_playback[1].time.running = 1;
    frame();
    CHECK(!g_playback[1].time.running && !g_playback[1].time.ahead && !seen.again);

    /* No net player, or a slot outside the room: the game's update runs alone. */
    GREF(int32_t, PLAYER + PLAYER_SLOT) = PLAYERS;
    receive(0);
    frame();
    CHECK(seen.played == 1);
}

/* The sequence is one byte. The state change of a packet that was played already still counts, and
 * one for a later packet waits for it. */
static void check_state_changes(void) {
    begin("state changes");

    int number = 250;

    for (; number < 253; number++) {
        receive(number);
    }

    for (int i = 0; i < 60; i++) {
        if (i % PACKET_TICKS == 0) {
            receive(number++);
        }

        frame();
    }

    CHECK(seen.packet > 256);

    /* Late by three packets, over the byte's end. */
    GREF(uint8_t, PLAYER + PLAYER_CHANGE_PACKET) = (uint8_t)(seen.packet - 3);
    GREF(uint8_t, PLAYER + PLAYER_CHANGE_TICK) = 2;
    receive(number++);
    frame();
    CHECK(seen.state == 1);

    /* Two packets early: it waits. */
    const int due = seen.packet + 2;

    GREF(uint8_t, PLAYER + PLAYER_CHANGE_PACKET) = (uint8_t)due;
    GREF(uint8_t, PLAYER + PLAYER_CHANGE_TICK) = 2;

    while (seen.state == 1) {
        CHECK(seen.packet <= due);

        if (GREF(int32_t, NET + QUEUE_COUNT) < 3) {
            receive(number++);
        }

        frame();
    }

    CHECK(seen.packet == due);

    /* Far too old: it must not be taken for a new one. */
    GREF(uint8_t, PLAYER + PLAYER_CHANGE_PACKET) = (uint8_t)(seen.packet - 100);
    GREF(uint8_t, PLAYER + PLAYER_CHANGE_TICK) = 0;
    receive(number++);
    frame();
    CHECK(seen.state == 2);
}

/* Plays 20 packets with these heights. Returns how often the player was put on the ground. */
static int jump(const char* name, float owner, float climb, float own, int state, gaddr vehicle) {
    begin(name);
    g_owner = owner;
    g_own = own;
    GREF(int32_t, PLAYER + PLAYER_SENT_STATE) = state;
    GREF(gaddr, PLAYER + PLAYER_VEHICLE) = vehicle;

    for (int i = 0; i < 20 * PACKET_TICKS; i++) {
        if (i % PACKET_TICKS == 0) {
            receive(250 + i / PACKET_TICKS);
            g_owner += climb;
        }

        const int before = seen.state;

        frame();

        if (seen.state > before) {
            CHECK(fabsf(GREF(float, PLAYER + PLAYER_CHANGE_PLACE + 8) - g_owner) < 0.01f);
            CHECK(GREF(uint8_t, PLAYER + PLAYER_CHANGE_STATE) == STATE_STANDS);
            g_own = g_owner;
        }
    }

    return seen.state;
}

/* A jump the owner did not make ends once. */
static void check_wrong_jump(void) {
    CHECK(jump("wrong jump", 200, 0, 202.5f, 2, 0) == 1);
    CHECK(jump("a step", 200, 0, 200.6f, 2, 0) == 0);
    CHECK(jump("the owner is in the air too", 200, 0.5f, 210, 2, 0) == 0);
    CHECK(jump("dead", 200, 0, 202.5f, 0x76, 0) == 0);
    CHECK(jump("in a vehicle", 200, 0, 202.5f, 2, 0x2000) == 0);

    /* The owner jumped and stands again: the jump that is shown late ends by itself. */
    begin("late jump");
    see_height(&g_playback[1], 100);
    see_height(&g_playback[1], 101);
    see_height(&g_playback[1], 100);
    CHECK(g_playback[1].flew == FLIGHT);
    see_height(&g_playback[1], 150);
    CHECK(!g_playback[1].flew);
}

/* One tick of the local player, which sends a packet. Returns the place it holds. */
static float own_tick(float place, int removed, uint8_t* packet, size_t length) {
    float exact;
    uint16_t axis;

    memset(packet, 0, length);
    packet[PACKET_FLAGS] = length > PACKET_INPUT + 17 ? PACKET_FULL : 0;
    axis = (uint16_t)(place * PACKET_UNIT + 0.5f);
    memcpy(packet + PACKET_PLACE, &axis, sizeof axis);
    memcpy(packet + length - 12, &place, sizeof place);

    rac3_mp_playback_own_begin(PLAYER, removed);
    GREF(float, PLAYER + PLAYER_PLACE) = place;
    rac3_mp_playback_own_send(packet, length);
    rac3_mp_playback_own_end();

    memcpy(&axis, packet + PACKET_PLACE, sizeof axis);
    memcpy(&exact, packet + length - 12, sizeof exact);

    if (packet[PACKET_FLAGS] & PACKET_FULL) {
        CHECK(fabsf(exact - axis / PACKET_UNIT) < 0.01f);
    }

    return axis / PACKET_UNIT;
}

/* The place in a packet fits its input, and never is one from before a jump to another place. */
static void check_own_place(void) {
    uint8_t packet[PACKET_INPUT + 40];
    const size_t full = sizeof packet, part = PACKET_INPUT + 12;
    float place = 100;

    begin("own place");
    CHECK(own_tick(place, 5, packet, part) == place);

    for (int i = 0; i < 20; i++) {
        place += 0.125f;
        const float sent = own_tick(place, 5, packet, i & 1 ? full : part);
        CHECK(sent == place - (i < 4 ? 0 : 5) * 0.125f);
    }

    CHECK(own_tick(place + 0.125f, 0, packet, full) == place + 0.125f);
    CHECK(own_tick(place + 0.25f, 2, packet, full) == place);

    /* Another life starts somewhere else. */
    for (int i = 0; i < 6; i++) {
        CHECK(own_tick(300, 5, packet, full) == 300);
    }

    /* In a vehicle. */
    GREF(gaddr, PLAYER + PLAYER_VEHICLE) = 0x2000;
    place = 300;

    for (int i = 0; i < 6; i++) {
        place += 0.25f;
        CHECK(own_tick(place, 5, packet, full) == place);
    }

    GREF(gaddr, PLAYER + PLAYER_VEHICLE) = 0;

    /* A packet outside the player's update is left alone. */
    memset(packet, 1, full);
    rac3_mp_playback_own_send(packet, full);
    CHECK(packet[PACKET_PLACE] == 1);
}

/* A player who runs and sends: the parts of each packet have what the whole one will have. */
static void check_parts(void) {
    uint8_t packet[PACKET_INPUT + 30];
    uint8_t part[PACKET_INPUT] = {0};
    float place = 100;
    int32_t ticks = 0;

    begin("parts");
    memset(&g_part, 0, sizeof g_part);
    memset(g_own_places, 0, sizeof g_own_places);

    for (int number = 0; number < 12; number++) {
        for (int tick = 1; tick <= PACKET_TICKS; tick++) {
            const uint32_t look = (uint32_t)(number * 8 + tick);

            place += 0.125f;
            GREF(int32_t, PLAYER + PLAYER_TICKS) = ++ticks;
            GREF(uint8_t, PLAYER + PLAYER_NEXT_NUMBER) = (uint8_t)number;
            GREF(uint32_t, PLAYER + PLAYER_LOOKS + 4u * ((ticks - 1) % LOOKS)) = look;
            GREF(int32_t, PLAYER + PLAYER_LOOK_NEXT) = ticks % LOOKS;
            GREF(int32_t, PLAYER + PLAYER_LOOK_COUNT) = ticks < LOOKS ? ticks : LOOKS;
            GREF(uint16_t, PLAYER + PLAYER_STICKS + 2u * (tick - 1)) = (uint16_t)look;
            GREF(uint8_t, PLAYER + PLAYER_CHANGES) = 0x0D;
            GREF(uint8_t, PLAYER + PLAYER_BUTTONS) = 0xA5;
            GREF(int32_t, PLAYER + PLAYER_BUTTON_BITS) = 5;

            rac3_mp_playback_own_begin(PLAYER, 5);
            GREF(float, PLAYER + PLAYER_PLACE) = place;

            if (tick == PACKET_TICKS) {
                memset(packet, 0, sizeof packet);
                packet[PACKET_FLAGS] = number % 5 == 4 ? PACKET_FULL : 0;
                packet[sizeof packet - PACKET_END] = 77;
                rac3_mp_playback_own_send(packet, sizeof packet);
            }

            rac3_mp_playback_own_end();

            if (tick < PACKET_TICKS && number > 1) {
                static const uint8_t k_counts[] = {0, PART_ONE | 0x10, 0x10, PART_THREE | 0x50};
                uint32_t looks[PACKET_TICKS];
                uint16_t sticks[PACKET_TICKS];

                memcpy(part, g_part.bytes, sizeof part);
                memcpy(looks, g_part.bytes, sizeof looks);
                memcpy(sticks, g_part.bytes + PACKET_INPUT, sizeof sticks);
                CHECK(looks[0] == look - (uint32_t)tick + 1 && looks[tick - 1] == look);
                CHECK(looks[tick] == look && looks[3] == look);
                CHECK(sticks[0] == looks[0] && sticks[tick - 1] == look && sticks[3] == look);
                CHECK(part[ENTRY_SEQUENCE] == number && ticks_in(part[PACKET_FLAGS]) == tick);
                CHECK((part[PACKET_FLAGS] & 0xF0) == k_counts[tick]);
                CHECK(g_part.bytes[PACKET_BUTTONS] == 0xA5);

                /* The state of every fifth packet goes with the next one's first part. */
                const int full = number % 5 == 0 && tick == 1;

                CHECK(g_part.length == PACKET_BUTTONS + 1u + (full ? PACKET_END : 0));
                CHECK((part[PACKET_FLAGS] & PACKET_FULL) == full);
                CHECK(!full || g_part.bytes[PACKET_BUTTONS + 1] == 77);
                CHECK(g_part.spare == (tick != 2));
            }

            if (tick == PACKET_TICKS && number > 1) {
                CHECK(!memcmp(part + PACKET_PLACE, packet + PACKET_PLACE, 6));
            }
        }
    }

    /* The first packets have no place that fits yet. */
    CHECK(g_part.count == 33);
}

int main(void) {
    openrac_guest_base = calloc(1, 0x10000);

    for (size_t i = 0; i < sizeof k_lines / sizeof *k_lines; i++) {
        for (unsigned seed = 1; seed <= 10; seed++) {
            g_step = 1 + (seed & 1);
            run(&k_lines[i], seed);
        }
    }

    check_silence();
    check_guess();
    check_correction();
    check_new_player();
    check_state_changes();
    check_wrong_jump();
    check_own_place();
    check_parts();
    free(openrac_guest_base);
    return 0;
}
