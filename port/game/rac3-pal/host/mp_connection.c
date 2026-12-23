/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Game link state for the online menu. Read it on the game thread.
 */
#include "mp_connection.h"

#include "mp_net_internal.h"
#include "openrac/game_host.h"

/* A round trip traverses the same two links as reliable game traffic. */
static struct {
    int32_t host;
    int64_t sent, next, last;
    int ms;
} host_probe;

void mp_connection_tick(void) {
    const int64_t now = mp_net_host_ms();
    if (!room.in || room.host != host_probe.host || !srv.rooms || mp_resume_active()) {
        memset(&host_probe, 0, sizeof host_probe);
    }
    if (!srv.rooms || !room.in || room.host == srv.session || srv.login != LOGIN_READY
        || now < host_probe.next || mp_resume_active()) {
        return;
    }
    host_probe.host = room.host;
    host_probe.sent = now;
    host_probe.next = now + 3000;
    mp_net_srv_begin(PACKET_ROOMS, 2);
    mp_net_srv_i32((int32_t)(now >> 32));
    mp_net_srv_i32((int32_t)now);
    mp_net_srv_end();
}

void mp_connection_reply(reader r) {
    if (!srv.rooms || !room.in || srv.login != LOGIN_READY || r.n != 13) {
        return;
    }
    const int op = mp_net_rd_u8(&r);
    const int32_t id = mp_net_rd_i32(&r);
    if (op == 4 && room.host == srv.session && id != srv.session && mp_net_room_member(id)) {
        mp_net_srv_begin(PACKET_ROOMS, 3);
        mp_net_srv_i32(id);
        mp_net_srv_bytes(r.p, 8);
        mp_net_srv_end();
    } else if (op == 5 && id == room.host && id == host_probe.host && host_probe.sent) {
        const uint64_t high = (uint32_t)mp_net_rd_i32(&r);
        const uint64_t mark = high << 32 | (uint32_t)mp_net_rd_i32(&r);
        const int64_t now = mp_net_host_ms();
        if (mark == (uint64_t)host_probe.sent && now >= host_probe.sent && now <= host_probe.next) {
            host_probe.ms = (int)(now - host_probe.sent);
            host_probe.last = now;
            host_probe.sent = 0;
        }
    }
}

mp_connection_info mp_connection(void) {
    mp_connection_info info = {.server_ms = -1, .host_ms = -1, .loss_percent = -1};
    if (!srv.stream) {
        return info;
    }
    const char* protocol = openrac_transport_protocol(srv.stream);
    if (protocol) {
        snprintf(info.protocol, sizeof info.protocol, "%s", protocol);
    }
    if (openrac_transport_secure(srv.stream)) {
        info.tls = 1;
        const char* key = openrac_transport_peer_key(srv.stream);
        const char* certificate = openrac_transport_certificate(srv.stream);
        snprintf(info.server_key, sizeof info.server_key, "%s", key ? key : "");
        snprintf(info.certificate, sizeof info.certificate, "%s", certificate ? certificate : "");
    }
    if (mp_resume_active()) {
        return info;
    }
    if (server_clock.accepted) {
        info.server_ms = (int)server_clock.rtt;
    }
    if (room.in && room.host == srv.session) {
        info.host_ms = 0;
    } else if (room.in && room.host == host_probe.host && host_probe.last
               && mp_net_host_ms() - host_probe.last < 9000) {
        info.host_ms = host_probe.ms;
    }
    if (openrac_online.network) {
        uint64_t expected = 0;
        const unsigned bits = openrac_online.network(&info.received, &expected);
        info.udp = !!(bits & 1);
        info.bound = !!(bits & 2);
        info.state_healthy = !!(bits & 4);
        info.state_relay = !!(bits & 8);
        info.running = !!(bits & 16);
        if (expected && info.received <= expected) {
            info.missing = expected - info.received;
            info.loss_percent = 100.0 * (double)info.missing / (double)expected;
        }
    }
    return info;
}
