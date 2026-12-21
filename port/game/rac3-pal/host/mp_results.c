/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * func_L39_00670C50 publishes five parallel arrays. Send the same values by game
 * slot, without the retail struct's unused bytes, pointers, names or account data.
 * The server alone knows which authenticated player occupied each starting slot. */

#include "mp_net_internal.h"

#define RESULT_BYTES 9
#define RESULT_HEADER 10
#define RESULT_CAPACITY (RESULT_HEADER + RESULT_BYTES * RAC3_ROOM_MAX)
#define CHECKPOINT_MS 10000

/* Convert the game's three little-endian halfwords and three byte columns to rows. */
static void result_rows(uint8_t* out, const uint8_t* scores, int count) {
    for (int i = 0; i < count; i++, out += RESULT_BYTES) {
        const uint8_t* kills = scores + 4 * i;
        const uint8_t* suicides = scores + 4 * count + 2 * i;
        out[0] = kills[1];
        out[1] = kills[0];
        out[2] = kills[3];
        out[3] = kills[2];
        out[4] = suicides[1];
        out[5] = suicides[0];
        for (int j = 0; j < 3; j++) {
            out[6 + j] = scores[(6 + j) * count + i];
        }
    }
}

/* A reliable broadcast contains the DME class and id, then the complete 0x68-byte
 * message. func_L39_00670D90 uses reason, objective winner and both capture totals. */
static int result_decode(
    uint8_t* out,
    int width,
    int flags,
    const uint8_t* packet,
    size_t length,
    const uint8_t* wide,
    size_t extra
) {
    if (width < 8 || width > RAC3_ROOM_MAX || !(flags & 0x40) || length != 2 + 0x68 || !packet
        || packet[0] != 2 || packet[1] != CHANNEL_MATCH_STATE || packet[2 + 0x0C] != 0x82
        || packet[2] < 1 || packet[2] > 5 || extra != (size_t)(width - 8) * RESULT_BYTES
        || (extra && !wide)) {
        return 0;
    }
    const uint8_t* end = packet + 2;
    out[0] = (uint8_t)width;
    out[1] = end[0];
    for (int i = 0; i < 4; i++) {
        out[2 + i] = end[0x1F - i];
    }
    out[6] = end[0x0F];
    out[7] = end[0x0E];
    out[8] = end[0x11];
    out[9] = end[0x10];
    result_rows(out + RESULT_HEADER, end + 0x20, 8);
    if (extra) {
        result_rows(out + RESULT_HEADER + 8 * RESULT_BYTES, wide, width - 8);
    }
    return 1;
}

/* START can precede the game's queued HOST_CHANGED callback. Wait for both before sending. */
void mp_net_results_start(reader frame) {
    if (!room.in || frame.n != 29) {
        return;
    }
    struct result_request next = {0};
    memcpy(next.id, frame.p, sizeof next.id);
    frame.p += sizeof next.id;
    frame.n -= sizeof next.id;
    next.epoch = mp_net_rd_i32(&frame);
    next.host = mp_net_rd_i32(&frame);
    next.width = mp_net_rd_u8(&frame);
    next.sequence = mp_net_rd_i32(&frame);
    if (next.host <= 0 || next.epoch < room.epoch || next.width < 8 || next.width > RAC3_ROOM_MAX
        || next.sequence < 0) {
        return;
    }
    room.results = next;
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: result start session=%d host=%d epoch=%d width=%d\n",
            srv.session,
            next.host,
            next.epoch,
            next.width
        );
    }
}

/* Legacy servers never issue START, even when a client advertises this extension. */
static int result_host(void) {
    return room.in && srv.stream && srv.session > 0 && room.host == srv.session
           && room.results.host == srv.session && room.results.epoch == room.epoch
           && room.results.width == GAME_CLIENTS && room.results.sequence < INT32_MAX;
}

/* The server advances the sequence once per accepted observation in this host epoch. */
static void result_send(int opcode, const uint8_t* data) {
    if (srv.out_len > LINK_OUT - LINK_FRAME_MAX) {
        mp_net_drop(srv.session, PACKET_RESULTS, CHANNEL_MATCH_STATE, "result-capacity");
        return;
    }
    mp_net_srv_begin(PACKET_RESULTS, opcode);
    mp_net_srv_bytes(room.results.id, sizeof room.results.id);
    mp_net_srv_i32(room.results.epoch);
    mp_net_srv_i32(++room.results.sequence);
    mp_net_srv_bytes(data, RESULT_HEADER + (size_t)data[0] * RESULT_BYTES);
    mp_net_srv_end();
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: result sent session=%d epoch=%d seq=%d reason=%d width=%d\n",
            srv.session,
            room.epoch,
            room.results.sequence,
            data[1],
            data[0]
        );
    }
}

/* Read the same mode tables as func_L39_00670C50 while heroes are live. The
 * checkpoint has no winner and is useful if a host leaves before the final. */
void mp_net_results_tick(void) {
    if (!result_host() || !room.started || !dme.heroes_ready || !mp_net_map_players()) {
        return;
    }
    const int64_t now = mp_net_host_ms();
    if (now < room.results.next_ms) {
        return;
    }
    room.results.next_ms = now + CHECKPOINT_MS;
    const int count = room.results.width;
    uint8_t columns[RESULT_BYTES * RAC3_ROOM_MAX];
    static const uint32_t offsets[] = {0x18, 0x198, 0x38, 0x48, 0x50};
    static const int strides[] = {4, 2, 1, 1, 1};
    int pos = 0;
    for (int i = 0; i < 5; i++) {
        const int size = count * strides[i];
        if (rac3_mp_wide_mode_copy(offsets[i], 0, count, columns + pos, 1) != size) {
            mp_net_drop(srv.session, PACKET_RESULTS, CHANNEL_MATCH_STATE, "result-mode");
            return;
        }
        pos += size;
    }

    uint8_t data[RESULT_CAPACITY] = {0};
    data[0] = (uint8_t)count;
    memset(data + 2, 0xFF, 4);
    result_rows(data + RESULT_HEADER, columns, count);
    result_send(RESULTS_CHECKPOINT, data);
}

/* Only the outgoing reliable broadcast can supply a final. Never reinterpret
 * a received command or a stale end block as a locally hosted match. */
void mp_net_results_end(
    int flags, const uint8_t* packet, size_t length, const uint8_t* wide, size_t extra
) {
    if (!result_host()) {
        return;
    }
    uint8_t data[RESULT_CAPACITY];
    if (!result_decode(data, room.results.width, flags, packet, length, wide, extra)) {
        mp_net_drop(srv.session, PACKET_RESULTS, CHANNEL_MATCH_STATE, "result-format");
        return;
    }
    result_send(RESULTS_FINAL, data);
    room.results.host = 0;
}
