/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Exercise the channel 5 parser and capture the host observation without a disc or network. */
#undef NDEBUG
#include <assert.h>

#include "../game/rac3-pal/host/mp_results.c"

net_link srv;
struct net_room_state room;
struct net_dme_state dme;
static int opcode, sent;
static uint8_t wire[512];
static size_t used;

int mp_net_log(void) {
    return 0;
}

void rac3_mp_log(const char* format, ...) {
    (void)format;
}

int rac3_mp_wide_slots(void) {
    return 24;
}

gaddr mp_net_map_players(void) {
    return 1;
}

int64_t mp_net_host_ms(void) {
    return 1000;
}

void mp_net_drop(int32_t from, int kind, int channel, const char* reason) {
    (void)from;
    (void)kind;
    (void)channel;
    (void)reason;
    assert(0);
}

int mp_net_rd_u8(reader* r) {
    assert(r->n);
    r->n--;
    return *r->p++;
}

int32_t mp_net_rd_i32(reader* r) {
    int value = 0;
    for (int i = 0; i < 4; i++) {
        value = value * 256 + mp_net_rd_u8(r);
    }
    return value;
}

void mp_net_srv_begin(int packet, int op) {
    assert(packet == 25);
    opcode = op;
    used = 0;
}

void mp_net_srv_bytes(const void* data, size_t n) {
    assert(used + n <= sizeof wire);
    memcpy(wire + used, data, n);
    used += n;
}

void mp_net_srv_i32(int32_t v) {
    const uint8_t bytes[] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
    mp_net_srv_bytes(bytes, 4);
}

void mp_net_srv_end(void) {
    sent++;
}

int rac3_mp_wide_mode_copy(uint32_t offset, int first, int count, uint8_t* bytes, int out) {
    assert(!first && count == 24 && out);
    int size = count * (offset == 0x18 ? 4 : offset == 0x198 ? 2 : 1);
    memset(bytes, 0, (size_t)size);
    bytes[size - 1] = (uint8_t)offset;
    return size;
}

int main(void) {
    uint8_t packet[106] = {2, 5, 1};
    packet[14] = 0x82;
    packet[16] = 3;
    packet[18] = 4;
    packet[30] = 1;
    packet[34] = 0x23;
    packet[35] = 1;
    packet[36] = 8;
    packet[66] = 7;
    packet[82] = 6;
    packet[90] = 5;
    packet[98] = 4;
    uint8_t extra[9 * 16] = {0};
    extra[60] = 42;
    extra[62] = 9;
    extra[94] = 2;
    extra[111] = 3;
    extra[127] = 4;
    extra[143] = 5;
    uint8_t data[RESULT_CAPACITY];
    const uint8_t stock[] = {8, 1, 0, 0, 0, 1, 0, 3, 0, 4, 1, 0x23, 0, 8, 0, 7, 6, 5, 4};
    const uint8_t last[] = {0, 42, 0, 9, 0, 2, 3, 4, 5};
    assert(result_decode(data, 8, 0x40, packet, sizeof packet, NULL, 0));
    assert(!memcmp(data, stock, sizeof stock));
    assert(result_decode(data, 24, 0xC0, packet, sizeof packet, extra, sizeof extra));
    assert(!memcmp(data + RESULT_HEADER + 9 * 23, last, sizeof last));
    for (size_t n = 0; n < sizeof packet; n++) {
        assert(!result_decode(data, 8, 0x40, packet, n, NULL, 0));
    }
    assert(!result_decode(data, 24, 0x40, packet, sizeof packet, extra, sizeof extra - 1));
    assert(!result_decode(data, 25, 0x40, packet, sizeof packet, extra, sizeof extra));
    assert(!result_decode(data, 8, 0x80, packet, sizeof packet, NULL, 0));
    packet[14]--;
    assert(!result_decode(data, 8, 0x40, packet, sizeof packet, NULL, 0));
    packet[14]++;
    srv.stream = (openrac_transport*)wire;
    room.in = room.started = dme.heroes_ready = 1;
    srv.session = room.host = 7;
    uint8_t start[29] = {0xAB};
    start[19] = 1;
    start[23] = 7;
    start[24] = 24;
    mp_net_results_start((reader){start, 29});
    mp_net_results_tick();
    assert(!sent);
    room.epoch = 1;
    mp_net_results_tick();
    mp_net_results_tick();
    assert(sent == 1 && opcode == 1 && used == 34 + 24 * 9 && wire[used - 1] == 0x50);
    mp_net_results_end(0xC0, packet, sizeof packet, extra, sizeof extra);
    assert(sent == 2 && opcode == 2 && used == 34 + 24 * 9);
    assert(wire[0] == 0xAB && wire[19] == 1 && wire[23] == 2);
    assert(!memcmp(wire + 24, data, sizeof data));
    mp_net_results_end(0xC0, packet, sizeof packet, extra, sizeof extra);
    assert(sent == 2);
    return 0;
}
