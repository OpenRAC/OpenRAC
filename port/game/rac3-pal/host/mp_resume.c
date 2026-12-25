/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Keep the original endpoint and peer key across network changes. Never send a login
 * or a token to a replacement endpoint picked up from a new server list.
 */
#include "mp_connection.h"
#include "mp_net_internal.h"
#include "mp_replay.h"
#include "openrac/game_host.h"

/* The game thread owns the credential until logout, a refusal or the deadline. */
static struct {
    char host[255], port[16], key[65];
    uint8_t token[8];
    int armed, sent, snapshot, verified;
    int repeats; /* The server also sends again what the last connection lost (mp_replay.h). */
    uint32_t delivered;
    int32_t account, session, greeting;
    int64_t until, retry, attempt;
} reconnect;

mp_reconnect_state mp_reconnect(void) {
    const int64_t left = reconnect.until - mp_net_host_ms();
    return (mp_reconnect_state){reconnect.until != 0, left > 0 ? (int)((left + 999) / 1000) : 0};
}

void mp_reconnect_cancel(void) {
    if (reconnect.until) {
        reconnect.until = 1;
    }
}

/* Explicit leave or a new connection retires the previous credential. */
void mp_resume_clear(void) {
    mp_replay_reset();
    memset(&reconnect, 0, sizeof reconnect);
}

/* Remember the endpoint before the mutable city list can change. */
void mp_resume_endpoint(const char* host, const char* port) {
    if (reconnect.until) {
        openrac_transport_expect_key(srv.stream, reconnect.key);
        return;
    }
    mp_resume_clear();
    snprintf(reconnect.host, sizeof reconnect.host, "%s", host);
    snprintf(reconnect.port, sizeof reconnect.port, "%s", port);
}

/* Keep the original id while the server assigns a temporary connection id. */
int mp_resume_hello(int32_t id) {
    reconnect.greeting = id;
    return reconnect.until != 0;
}

/* The server counts frames too, so both can send again what was lost. */
void mp_resume_repeats(void) {
    reconnect.repeats = 1;
}

int mp_resume_repeating(void) {
    return reconnect.repeats && reconnect.until != 0;
}

void mp_resume_delivered(uint32_t count) {
    reconnect.delivered = count;
}

int mp_resume_temporary(void) {
    return reconnect.until && reconnect.greeting != reconnect.session;
}

/* Return true when this offer is part of a rebind, including a failed attempt. */
int mp_resume_offer(reader body, int offered) {
    const char* key = offered && srv.stream ? openrac_transport_peer_key(srv.stream) : NULL;
    const int secure = offered && srv.rooms && body.n >= 8 && key && strlen(key) == 64
                       && openrac_transport_secure(srv.stream);
    if (!reconnect.until) {
        if (secure) {
            memcpy(reconnect.token, body.p, 8);
            memcpy(reconnect.key, key, sizeof reconnect.key);
            reconnect.session = srv.session;
            reconnect.armed = 1;
        }
        return 0;
    }
    if (!secure || strcmp(key, reconnect.key) || mp_net_host_ms() >= reconnect.until) {
        mp_reconnect_cancel();
        mp_net_link_close(&srv);
        return 1;
    }
    if (!reconnect.sent) {
        reconnect.sent = 1;
        mp_net_srv_begin(PACKET_PARTY, PARTY_RESUME);
        mp_net_srv_text(room.in ? room.code : "");
        mp_net_srv_i32(reconnect.session);
        mp_net_srv_bytes(reconnect.token, 8);
        if (reconnect.repeats) {
            mp_net_srv_i32((int32_t)mp_replay_received());
        }
        mp_net_srv_end();
        return 1;
    }
    if (reconnect.greeting != reconnect.session || memcmp(reconnect.token, body.p, 8)) {
        mp_reconnect_cancel();
        mp_net_link_close(&srv);
        return 1;
    }
    srv.session = reconnect.session;
    srv.account = reconnect.account;
    srv.verified_index = reconnect.verified;
    srv.login = LOGIN_READY;
    reconnect.snapshot = 1;
    reconnect.attempt = mp_net_host_ms();
    return 1;
}

static void send_again(const uint8_t* frame, size_t length) {
    mp_net_srv_begin(frame[0], -1);
    mp_net_srv_bytes(frame + 1, length - 1);
    mp_net_srv_end();
}

/* Only a complete INFO and SLOTS pair, or the lobby roster, restores gameplay. */
void mp_resume_complete(int party) {
    if (!reconnect.snapshot || !!room.in != !!party) {
        return;
    }
    reconnect.until = 0;
    reconnect.sent = reconnect.snapshot = 0;
    if (party) {
        mp_net_heartbeat_start();
    }
    if (reconnect.repeats) {
        mp_replay_resend(reconnect.delivered, send_again);
    }
}

/* Preserve the game clock, seats, mutes and chat across unexpected link losses. */
int mp_resume_drop(void) {
    if (!reconnect.until) {
        if (!reconnect.armed || srv.login != LOGIN_READY || !openrac_online.active
            || !openrac_online.count || lobby.join_waiting || lobby.create_waiting) {
            mp_resume_clear();
            return 0;
        }
        mp_net_drop_queue();
        reconnect.account = srv.account;
        reconnect.verified = srv.verified_index;
        reconnect.until = mp_net_host_ms() + 120000;
    }
    reconnect.sent = reconnect.snapshot = 0;
    reconnect.greeting = 0;
    reconnect.retry = mp_net_host_ms() + 1000;
    server_clock.probe = 0;
    if (openrac_online.voice_close) {
        openrac_online.voice_close(0);
    }
    /* The old roster is gone. Its voice restriction survives until the held session answers. */
    const struct openrac_voice_scene* voice = &openrac_online.voice;
    openrac_online.voice = (struct openrac_voice_scene){.mute_until = voice->mute_until,
                                                        .mute_received = voice->mute_received,
                                                        .game_muted = voice->game_muted};
    return 1;
}

/* Retry the same TLS peer on the normal network pump. A silent rebind gets a fresh socket. */
int mp_resume_pump(void) {
    const int64_t now = mp_net_host_ms();
    if (!reconnect.until) {
        return 0;
    }
    if (now >= reconnect.until) {
        mp_resume_clear();
        mp_net_link_close(&srv);
        srv_up = 2;
        return 0;
    }
    if (srv.stream && now - reconnect.attempt >= 8000) {
        mp_net_link_close(&srv);
    }
    if (!srv.stream && now >= reconnect.retry) {
        reconnect.attempt = now;
        reconnect.retry = now + 2000;
        mp_net_link_open(&srv, reconnect.host, reconnect.port, net_login.name);
    }
    return 1;
}

/* During authentication only the greeting, clocks and token may be sent. */
int mp_resume_allows(int packet, int op) {
    return !reconnect.until || packet == PACKET_HELLO || packet == PACKET_TIME
           || (packet == PACKET_PARTY && op == PARTY_RESUME);
}

/* Retain the game session while the transport is down. */
int mp_resume_active(void) {
    return reconnect.until != 0;
}

/* A live room requires a replacement membership snapshot after the token is accepted. */
int mp_resume_snapshot(void) {
    return reconnect.snapshot;
}
