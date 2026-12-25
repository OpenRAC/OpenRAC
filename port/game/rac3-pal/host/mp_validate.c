/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The relay contains one complete send. func_00152FB8 checks bytes consumed only
 * after calling the receiver. Validate the entire send before exposing it to DME.
 * See mp/relay.tsv and MP_PROTOCOL.md for the corresponding wire layouts. */
#include "mp_validate.h"

#include "mp_hits.h"
#include "mp_net_internal.h"
#include "openrac/game_host.h"

static unsigned relay_u16(const uint8_t* p) {
    return p[0] | (unsigned)p[1] << 8;
}

static uint32_t relay_le(const uint8_t* p) {
    return relay_u16(p) | relay_u16(p + 2) << 16;
}

static uint32_t relay_be(const uint8_t* p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (unsigned)p[2] << 8 | p[3];
}

/* Read the exponent as bits, including on builds with relaxed FP optimizations. */
static int finite_words(const uint8_t* p, int count) {
    for (int i = 0; i < count; i++) {
        if ((relay_le(p + 4 * i) & 0x7F800000u) == 0x7F800000u) {
            return 0;
        }
    }
    return 1;
}

/* func_L39_0066F260 reads a four-bit button and a stop bit up to three
 * times. Three continuations select the full 19-bit literal instead. */
static int pad_stream(const uint8_t* p, size_t n) {
    if (n < 32) {
        return 0;
    }

    unsigned bits = 0, mask = p[23] >> 4;

    /* A part has fewer ticks, and the bits after them tell how many (mp_playback.c). */
    if ((p[23] & 0x0C) == 0x08) {
        mask &= p[23] & 0x80 ? 7 : p[23] & 0x40 ? 1 : 3;
    }

    for (; mask; mask >>= 1) {
        if (!(mask & 1)) {
            continue;
        }
        for (int i = 0; i < 3; i++) {
            bits += 4;
            if (32 + bits / 8 >= n) {
                return 0;
            }
            const int stop = p[32 + bits / 8] & (0x80 >> (bits % 8));
            bits++;
            if (stop) {
                break;
            }
            if (i == 2) {
                bits += 4;
            }
        }
    }
    const size_t end = 32 + (bits + 7) / 8;
    return p[23] & 1 ? n == end + 17 && finite_words(p + end + 5, 3) : n == end;
}

static int moby_or_spawn(unsigned index) {
    return index < 4096 || index == UINT32_MAX;
}

/* func_L39_0066C280 writes the 24-byte header. func_L39_0066BBB8
 * allocates ten words per group and dispatches creates by registered class. */
static int unit_message(const uint8_t* p, size_t n, unsigned width) {
    if (n < 24 || n > 128 || relay_le(p) != n || relay_le(p + 4) >= width) {
        return 0;
    }
    const unsigned op = relay_le(p + 8), uid = relay_le(p + 12), arg = relay_le(p + 20);

    if ((uid >> 24 & 15) != 2 || uid >> 28 >= width) {
        return 0;
    }
    if (op == 3) {
        if (arg > 10 || n != 24 + 4 * arg || uid >> 28 != relay_le(p + 4)) {
            return 0;
        }
        for (unsigned i = 0; i < arg; i++) {
            if (p[27 + 4 * i] != p[15]) {
                return 0;
            }
        }
        return 1;
    }
    switch (op) {
        case 0:
            if (uid >> 28 != relay_le(p + 4)) {
                return 0;
            }
            switch (arg) {
                case 0x109A:
                    return n == 52 && finite_words(p + 24, 3) && moby_or_spawn(relay_le(p + 48));
                case 0x109D:
                    return n == 68 && finite_words(p + 24, 3) && moby_or_spawn(relay_le(p + 64));
                case 0x109F:
                    return n == 32 && relay_le(p + 24) < 4096;
                case 0x1A1B:
                    return n == 40 && relay_le(p + 24) < 4096;
                case 0x19F6:
                case 0x1A91:
                    return n == 28 && relay_le(p + 24) < 4096;
                default:
                    return 0;
            }
        case 1:
            /* A header-only ball bot update carries the target UID in arg. */
            if (n == 24) {
                return 1;
            }
            if (arg == 0) {
                return n == 28 || n == 36 || n == 40;
            }
            if (arg == 1 || arg == 2) {
                return n == 28 || (arg == 2 && n == 76);
            }
            if (arg == 3) {
                return n == 28 || n == 32;
            }
            return (arg == 5 && n == 36) || (arg == 7 && n == 40);
        case 2:
            return n == 24 && arg == uid;
        case 4:
        case 5:
            return n == 28 && arg < width && (op != 4 || arg == relay_le(p + 4));
        case 6:
            return n == 24 && arg == relay_le(p + 4);
        default:
            return 0;
    }
}

static int join_message(const uint8_t* p) {
    const unsigned count = relay_le(p);
    if (count < 1 || count > 2 || !memchr(p + 80, 0, 5)) {
        return 0;
    }
    for (unsigned i = 0; i < count; i++) {
        const unsigned team = relay_u16(p + 40 + 2 * i), skin = relay_u16(p + 44 + 2 * i);
        if ((team > 7 && team != 255 && team != 65535) || (skin >= 22 && skin != 65535)
            || !memchr(p + 48 + 16 * i, 0, 16)) {
            return 0;
        }
    }
    return 1;
}

/* func_0019A4D0 only reads the identity on staging edits. The leave,
 * release, removal and map-loaded sends leave the other bytes unspecified. */
static int slot_message(const uint8_t* p) {
    if (relay_le(p) > 1) {
        return 0;
    }
    switch (p[6]) {
        case 0:
        case 6:
            return (p[4] < 8 || p[4] == 255) && p[5] < 22 && memchr(p + 7, 0, 16)
                   && memchr(p + 23, 0, 5);
        case 1:
        case 2:
        case 3:
        case 4:
        case 8:
            return 1;
        default:
            return 0;
    }
}

/* func_L39_006625A8 stores an event and a target guber. Vehicles
 * carry a word, players two bytes. Level scripts include an objective
 * credit vector of either eight bytes or the negotiated width. */
static int directed_size(const uint8_t* p, unsigned count, unsigned width) {
    const int type = p[11] & 15, event = p[0] & 15;
    if (type == 3) {
        return count == 4;
    }
    if (type == 0 && event >= 5 && event <= 8) {
        return count == 2;
    }
    if (count == 0 || count == 1 || count == 2 || count == 4 || count == 5 || count == 6
        || count == 7 || count == 8 || count == 12 || count == 13 || count == 16 || count == 28
        || count == 40) {
        return 1;
    }
    return (event == 1 || event == 2) && width > 8
           && (count == width || count == width + 4 || (width == 24 && count >= 9 && count <= 28));
}

static int application(int channel, const uint8_t* p, size_t n, unsigned width) {
    switch (channel) {
        case 0:
            return n == 28 && p[0] < width && finite_words(p + 4, 6);
        case 1:
            return n == 32 && finite_words(p, 3);
        case 2:
            return n == 3 && p[1] >= 1 && p[1] <= 4;
        case 3:
            return n == 36 && (p[31] & 15) == 3 && finite_words(p, 6);
        case 4:
            /* The killer is a player, -1, or -10..-7 for a unit class (func_L39_0066F558). */
            return n == 12 && (p[0] < width || p[0] == 255 || (p[0] >= 0xF6 && p[0] <= 0xF9))
                   && p[2] < width && p[4] < 16;
        case 5:
            return n == 104 && (p[12] < 8 || (p[12] >= 0x80 && p[12] <= 0x82));
        case 7:
            return unit_message(p, n, width);
        case 9:
            return pad_stream(p, n);
        case 10:
            return n == 32 && p[0] < width && finite_words(p + 4, 6);
        case 11:
            return n == 8 && relay_le(p) < 256;
        case 12:
            return n >= 12 && n == 12 + ((relay_le(p) >> 4) & 63)
                   && directed_size(p, n - 12, width);
        case CHANNEL_HIT_CLAIM:
            return p[0] < width && p[1] < width && rac3_mp_hits_valid(p, n);
        case 14:
            return n == 36 && relay_u16(p) < 25 && (p[2] & 15) < width && !(p[2] & 0x30);
        case 15:
            return n == 16 && (p[13] & 15) < width && finite_words(p, 3);
        case 16:
            return n == 88 && join_message(p);
        case 17:
            return n == 32 && slot_message(p);
        case 18:
            return n == 4 && relay_le(p) <= 5;
        case 19:
            return n == 4 && relay_le(p) <= 1;
        default:
            return 0;
    }
}

/* The optional acknowledgement array belongs to the same complete copy. */
static int room_state(const uint8_t* p, size_t n, unsigned width) {
    if (n < 3 || p[0] != 1 || !p[1] || p[1] > 24 || p[2] > p[1] || p[2] > width
        || (n != 3u + 30u * p[2] && n != 3u + 38u * p[2])) {
        return 0;
    }
    uint32_t seen[2] = {0};
    for (int i = 0; i < p[2]; i++) {
        const uint8_t* r = p + 3 + 30 * i;
        const unsigned c = r[0] & 127, local = r[0] >> 7;
        if (c >= width || c >= p[1] || (seen[local] & (1u << c)) || r[1] > 1
            || relay_u16(r + 2) >= 24 || relay_u16(r + 4) >= 22 || !memchr(r + 6, 0, 5)
            || !memchr(r + 14, 0, 16)) {
            return 0;
        }
        seen[local] |= 1u << c;
    }
    return !(seen[1] & ~seen[0]);
}

/* Replacement happens before delivery. Reject bad lengths before a
 * malformed sample can evict the last good one from the receive queue. */
int mp_validate_body(int kind, int flags, const uint8_t* p, size_t n, int width) {
    if (width < 1 || width > 24) {
        return 0;
    }
    switch (kind) {
        case RELAY_ROOM_PACKET:
            return !(flags & ~0xD0) && n >= 2 && p[0] == 2
                   && application(p[1], p + 2, n - 2, width);
        case RELAY_OBJECT:
            if ((n != 160 && n != 436 && n != 440 && n != 444) || !relay_be(p) || p[0] >= 128
                || relay_be(p + 4) != (n == 160 ? 0u : 1u) || relay_be(p + 12) >= (unsigned)width) {
                return 0;
            }
            if (n == 160) {
                return relay_be(p + 8) == relay_be(p + 12)
                       && relay_le(p + 16 + 0x54) < (unsigned)width && finite_words(p + 16, 3)
                       && finite_words(p + 32, 3);
            }
            return (relay_be(p + 8) == relay_be(p + 12) || relay_be(p + 8) == UINT32_MAX)
                   && relay_u16(p + 16 + 0x17C) >= 40 && relay_u16(p + 16 + 0x17C) <= 55
                   && relay_le(p + 16 + 0x180) < 3 && relay_le(p + 16 + 0x178) <= (unsigned)width;
        case RELAY_OBJECT_RELEASE:
            return n == 4 && relay_be(p) > 0 && p[0] < 128;
        case RELAY_OBJECT_WIDE:
            return (n == 740 || n == 744) && relay_be(p) > 0 && p[0] < 128;
        case RELAY_MATCH_END_WIDE:
            return n >= 1 && p[0] > 8 && p[0] <= 24 && n == 1u + 9u * (p[0] - 8);
        case RELAY_ROOM_STATE:
            return room_state(p, n, width);
        case RELAY_ROOM_REQUEST:
            return (n == 8 || n == 37) && p[0] == 1 && p[1] < 2 && relay_u16(p + 2) < 24
                   && relay_u16(p + 4) < 22 && (relay_u16(p + 6) == 0 || relay_u16(p + 6) == 6)
                   && (n == 8
                       || (p[8] && p[8] <= 15 && relay_le(p + 9) && memchr(p + 13, 0, 16)
                           && memchr(p + 29, 0, 5)));
        case RELAY_REPLAY:
            return n == 0;
        case RELAY_KINDS:
            return !n || (n == 1 && p[0] == 1);
        default:
            return 0;
    }
}

/* The two immediate operands of each map's func_L39_0066C428
 * (NTSC-U 00669B20) address ten {class, update, destroy, create} rows.
 * Unknown classes leave func_L39_0066BBB8 spinning on its first node. */
static const gaddr unit_classes[] = {
#ifdef RAC3_PAL
    0x340030,
    0x340170,
    0x338070,
    0x337ef0,
    0x337f30,
    0x337ef0,
    0x348ab0,
    0x348bf0,
    0x348c30,
    0x348bb0,
    0x351030,
    0x351170,
    0x349070,
    0x348ef0,
    0x348f30,
    0x348ef0
#else
    0x3401b0,
    0x3402f0,
    0x3381f0,
    0x338070,
    0x3380b0,
    0x338070,
    0x348c30,
    0x348d70,
    0x348db0,
    0x348d30,
    0x3511b0,
    0x3512f0,
    0x3491f0,
    0x349070,
    0x3490b0,
    0x349070
#endif
};

int mp_validate_unit_class(int map, int id) {
    if (map < 40 || map > 55) {
        return 0;
    }
    for (int i = 0; i < 10; i++) {
        const gaddr at = unit_classes[map - 40] + 16 * i;
        if (GREF(int32_t, at) == id && GREF(gaddr, at + 12)) {
            return 1;
        }
    }
    return 0;
}

/* func_L39_006779A8 loads the base through gp. func_L39_00573580
 * uses the exclusive end two words later. The gp offsets come from the
 * load at +0x20 on each retail overlay, identical across regions. */
static int map_moby(int map, unsigned index, int cls) {
    static const uint16_t offsets[16] =
        {0x49c,
         0x69c,
         0x59c,
         0x41c,
         0x49c,
         0x41c,
         0x1c,
         0x11c,
         0x11c,
         0x11c,
         0x49c,
         0x69c,
         0x59c,
         0x41c,
         0x49c,
         0x41c};
    if (map < 40 || map > 55) {
        return 0;
    }
    const gaddr at = RAC3_MADDR(0x00241640u) + 0x6980u + offsets[map - 40];
    const gaddr first = GREF(gaddr, at), end = GREF(gaddr, at + 8);
    if (!first || end <= first || index >= (end - first) / 256u) {
        return 0;
    }
    return !cls || GREF(uint16_t, first + index * 256u + 0xAAu) == cls;
}

/* func_L40_0053F570 either spawns a moby (-1) or reuses a placed one.
 * Using another class's variables would give its constructor the wrong layout.
 * Only a create or group names its sender: func_00197498 puts the sender's
 * client in the UID. Every other op comes from whichever console believes it
 * should send it, so no owner is checked here:
 * - any console sends a destroy for a unit it sees die or leave the map
 *   (func_L39_0066C470 from func_L40_0040B1D0, func_L40_003EC050,
 *   func_L40_0053F508 and the others), not only the owner (func_L40_0053F6E0);
 * - a 0x109D update with argument 6 comes from the target's console
 *   (func_L40_003F11C8), and an attack message hands a Shock Droid to its
 *   target's console (func_L40_0053F038) without a handoff;
 * - a handoff (5) or claim (6) changes the owner only when it falls due on
 *   each console, and claims resolve by time (func_L39_0066C650), so the old
 *   owner keeps sending until then. */
static int unit_sender(const uint8_t* p, int map, int client) {
    const int op = (int)relay_le(p + 8);
    const int arg = (int)relay_le(p + 20);
    if (relay_le(p + 4) != (unsigned)client) {
        return 0;
    }
    if (!dme.heroes_ready) {
        return 1;
    }
    if (map < 40 || map > 55) {
        return 0;
    }
    const int group = map == 41 || map == 42 || map == 44 || map == 51 || map == 52 || map == 54;
    if (op == 3) {
        return group;
    }
    if (op != 0) {
        return 1;
    }
    if ((arg == 0x109D && !group) || (map >= 46 && map <= 49 && arg != 0x109F)) {
        return 0;
    }
    const unsigned index = relay_le(p + (arg == 0x109A ? 48 : arg == 0x109D ? 64 : 24));
    return index == UINT32_MAX || map_moby(map, index, arg);
}

/* As in func_L39_0061BED0, count only slots belonging to this DME client.
 * A staging row, a session id and a settings slot are different indices. */
static int sender_slot(int client, int slot, int ordinal) {
    if (!GREF(gaddr, RAC3_MADDR(0x00241640u))) {
        return 0;
    }
    for (int i = 0; i < room.capacity; i++) {
        if (GREF(int16_t, rac3_mp_wide_settings(0xE0, i)) != client) {
            continue;
        }
        if (slot >= 0 ? slot == i : ordinal-- == 0) {
            return 1;
        }
    }
    return 0;
}

int mp_validate_sender(int kind, const uint8_t* body, size_t bytes, int client, int host) {
    if (client < 0 || client >= room.capacity
        || !mp_validate_body(kind, 0, body, bytes, room.capacity)) {
        return 0;
    }
    if (kind == RELAY_OBJECT && bytes == 160) {
        return relay_be(body) >> 16 == (unsigned)client && body[16 + 0x3B] == client << 4;
    }
    if (kind == RELAY_KINDS) {
        return !bytes || host;
    }
    if (kind == RELAY_ROOM_STATE) {
        if (!host || (body[1] != room.capacity && !(body[1] == 8 && room.capacity < 8))) {
            return 0;
        }
        const unsigned tail = 3 + 30 * body[2];
        for (int i = 0; i < body[2]; i++) {
            const int tag = body[3 + 30 * i];
            const member* m = mp_net_room_member_at(tag & 127);
            if (!m || m->away || m->excluded
                || (bytes > tail && relay_le(body + tail + 8 * i) != (unsigned)m->id)) {
                return 0;
            }
        }
        return 1;
    }
    if (kind == RELAY_ROOM_REQUEST) {
        /* After a match a guest's request asks the host to open the room again. */
        return !host && room.host == srv.session
               && (!mp_net_match_locked() || rac3_room_after_match())
               && sender_slot(client, -1, body[1]);
    }
    if (kind != RELAY_ROOM_PACKET) {
        return 1;
    }
    const uint8_t* p = body + 2;
    const int map = openrac_game_loaded_overlay();
    switch (body[1]) {
        case 0:
        case 10:
            return sender_slot(client, p[0], 0);
        case 4:
            return sender_slot(client, p[2], 0);
        case 5:
            return host || p[12] == 0x80 || p[12] == 0x81;
        case 7:
            return unit_sender(p, map, client);
        case 9:
            return sender_slot(client, -1, (p[23] >> 1) & 1);
        case 11:
            return (map == 41 || map == 42 || map == 45 || map == 51 || map == 52 || map == 55)
                   && map_moby(map, relay_le(p), 0);
        case 12:
            return ((relay_le(p) >> 10) & 7) == (unsigned)(client & 7);
        case CHANNEL_HIT_CLAIM:
            return sender_slot(client, p[1], 0);
        case 14:
            return sender_slot(client, p[2] & 15, 0);
        case 17:
            if (p[6] >= 2 && p[6] <= 4) {
                return host;
            }
            return room.host == srv.session && sender_slot(client, -1, (int)relay_le(p))
                   && (p[6] != 8 || mp_net_match_locked());
        case 18:
            return host;
        case 19:
            return room.host == srv.session && !host;
        default:
            return 1;
    }
}
