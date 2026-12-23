/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Keep the window independent of game addresses and optional server features. */
#include "mp_tab.h"

#include "mp_social.h"
#include "openrac/game_host.h"

#if __has_include("mp_connection.h")
#include "mp_connection.h"
#endif
#if __has_include("mp_match.h")
#include "mp_match.h"
#endif
#if __has_include("mp_rooms.h")
#include "mp_rooms.h"
#endif
#if __has_include("mp_admin.h")
#include "mp_admin.h"
#endif

#ifdef OPENRAC_RAC3_MP_MATCH_H
/* The inbox can expire entries between frames. The answer uses the id we displayed. */
static int invitation(int index, openrac_tab_invite* out) {
    int count = 0;
    const mp_invitation* list = mp_inbox(&count);
    if (!list || index < 0 || index >= count || !out) {
        return 0;
    }
    const mp_invitation* item = &list[count - 1 - index];
    *out = (openrac_tab_invite){.id = item->id,
                                .seconds = item->seconds_left,
                                .players = item->players,
                                .capacity = item->capacity};
    snprintf(out->name, sizeof out->name, "%s", item->from.name);
    snprintf(out->map, sizeof out->map, "%s", item->map);
    snprintf(out->mode, sizeof out->mode, "%s", item->mode);
    return 1;
}
#endif

/* Follow fill_players through the occupied room slots. A chat roster may be one update behind. */
static int32_t staging_player(int row) {
    const int width = rac3_room_width();
    for (int slot = 0; slot < width && slot < RAC3_ROOM_MAX; ++slot) {
        const gaddr addr = rac3_mp_wide_settings(0xE0u, slot);
        if (!addr || addr > GUEST_RAM_SIZE - sizeof(int16_t)) {
            continue;
        }
        const int client = GREF(int16_t, addr);
        if ((unsigned)client >= RAC3_ROOM_MAX) {
            continue;
        }
        const rac3_room_player* player = rac3_room_player_at(slot);
        if (player && row-- == 0) {
            return player->session;
        }
    }
    return 0;
}

/* The original clock measures only the server. Never substitute it for a host probe. */
static openrac_tab_link connection_info(void) {
    openrac_tab_link link = {.server_ms = -1, .host_ms = -1, .loss = -1};
#ifdef OPENRAC_RAC3_MP_CONNECTION_H
    const mp_connection_info info = mp_connection();
    link.server_ms = info.server_ms;
    link.host_ms = info.host_ms;
    link.tls = info.tls;
    link.udp = info.udp;
    link.running = info.running;
    link.bound = info.bound;
    link.relay = info.state_relay;
    link.healthy = info.state_healthy;
    link.loss = info.loss_percent;
    link.received = info.received;
    link.missing = info.missing;
    link.seconds = mp_reconnect().seconds_left;
    snprintf(link.protocol, sizeof link.protocol, "%s", info.protocol);
    snprintf(link.certificate, sizeof link.certificate, "%s", info.certificate);
    snprintf(link.server_key, sizeof link.server_key, "%s", info.server_key);
#else
    /* The voice link can report its own UDP path when probes are unavailable. */
    link.udp = -1;
    if (srv.stream) {
        link.tls = openrac_transport_secure(srv.stream);
        if (server_clock.accepted) {
            link.server_ms = (int)server_clock.rtt;
        }
        if (room.in && room.host == srv.session) {
            link.host_ms = 0;
        }
    }
#endif
    return link;
}

#ifdef OPENRAC_RAC3_MP_ADMIN_H
/* Staff can review reports even while alone in a room. */
static int operator_access(void) {
    const int role = mp_admin_self();
    return mp_admin_manages(role)   ? OPENRAC_TAB_MANAGES
           : mp_admin_reviews(role) ? OPENRAC_TAB_READS_REPORTS
                                    : 0;
}

/* The server checks permissions again on receipt. Never send an unknown operation. */
static int moderate(int32_t session, int operation, int minutes, int team, const char* reason) {
    switch (operation) {
        case OPENRAC_TAB_KICK:
            return mp_admin_kick(session, minutes, reason);
        case OPENRAC_TAB_MUTE_CHAT:
            return mp_admin_chat(session, minutes, reason);
        case OPENRAC_TAB_MUTE_VOICE:
            return mp_admin_voice(session, minutes, reason);
        case OPENRAC_TAB_BAN_KEY:
        case OPENRAC_TAB_BAN_DEVICE:
        case OPENRAC_TAB_BAN_NETWORK:
        case OPENRAC_TAB_BAN_IP:
            return mp_admin_ban(session, operation, minutes, reason);
        case OPENRAC_TAB_GRANT:
        case OPENRAC_TAB_REVOKE:
            return mp_admin_grant(session, operation == OPENRAC_TAB_GRANT, reason);
        case OPENRAC_TAB_RENAME:
            return mp_admin_rename(session, minutes, reason);
        case OPENRAC_TAB_TEAM:
            return mp_admin_team(session, team, reason);
        default:
            return 0;
    }
}

/* Copy the displayed fields before any button can refresh the server page. */
static int case_row(int list, int index, openrac_tab_case* out) {
    const mp_admin_row* row = mp_admin_item(list, index);
    if (!row || !out) {
        return 0;
    }
    *out = (openrac_tab_case){.id = row->id,
                              .reason = row->reason,
                              .players = row->players,
                              .capacity = row->capacity,
                              .seconds = row->seconds,
                              .samples = row->samples,
                              .lines = row->lines,
                              .allowed = row->allowed};
    snprintf(out->player, sizeof out->player, "%s", row->player);
    snprintf(out->author, sizeof out->author, "%s", row->author);
    snprintf(out->code, sizeof out->code, "%s", row->code);
    snprintf(out->text, sizeof out->text, "%s", row->text);
    return 1;
}
#endif

#if defined(OPENRAC_RAC3_MP_ROOMS_H) || defined(OPENRAC_RAC3_MP_ADMIN_H)
/* Keep the room relay and the list filters on the same block list. */
static void refresh_blocks(void) {
#ifdef OPENRAC_RAC3_MP_ROOMS_H
    mp_room_refresh();
#endif
#ifdef OPENRAC_RAC3_MP_ADMIN_H
    mp_filters_refresh_blocks();
#endif
}
#endif

const openrac_mp_tab* mp_tab_services(void) {
    static openrac_mp_tab services = {
        .staging_player = staging_player,
        .connection = connection_info,
#ifdef OPENRAC_RAC3_MP_MATCH_H
        .invitation = invitation,
        .answer = mp_invite_answer,
#endif
        .contacts = mp_social_rows,
#if defined(OPENRAC_RAC3_MP_ROOMS_H) || defined(OPENRAC_RAC3_MP_ADMIN_H)
        .blocks_changed = refresh_blocks,
#endif
#ifdef OPENRAC_RAC3_MP_ADMIN_H
        .count = mp_filter_count,
        .name = mp_filter_name,
        .choice = mp_filter_choice,
        .value = mp_filter_value,
        .step = mp_filter_step,
        .powers = mp_admin_powers,
        .game_mutes = mp_admin_game_mutes,
        .length = mp_admin_length,
        .ip_warning = mp_admin_ip_warning,
        .moderate = moderate,
        .operator_access = operator_access,
        .reason = mp_admin_reason,
        .issuer = mp_report_issuer,
        .report = mp_report_player,
        .ask = mp_admin_ask,
        .total = mp_admin_count,
        .item = case_row,
        .evidence = mp_admin_evidence,
        .detail = mp_admin_detail,
        .review = mp_admin_review,
        .edit = mp_admin_edit,
        .lift = mp_admin_lift,
        .close = mp_admin_close,
        .broadcast = mp_admin_broadcast,
#endif
    };
#if defined(OPENRAC_RAC3_MP_ADMIN_H) && defined(EXT_ADMIN)
    /* Legacy servers understand the original report action without the extra fields. */
    services.report = srv.admin ? mp_report_player : NULL;
    services.powers = srv.admin ? mp_admin_powers : NULL;
#endif
    return &services;
}
