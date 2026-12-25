/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The game's secure admin controls and bounded replies.
 */
#include "mp_admin.h"

#include "mp_fairplay.h"
#include "mp_net_internal.h"
#include "mp_text.h"
#include "mpui/words.h"
#include "openrac/game_host.h"

/* A complete page replaces the previous one in one step. */
typedef struct {
    int loaded, page, more, count;
    mp_admin_row rows[MP_PAGE_SIZE];
} admin_page;

static admin_page pages[3];
static mp_report_detail evidence;
static int requested_report; /* A later selection takes precedence over a slow reply. */
static mp_sanction sanctions[8];
static int64_t notice_expires[8];
static int notice_count;

int mp_admin_self(void) {
    return mp_admin_role(srv.session);
}

int mp_admin_manages(int role) {
    return role == MP_ADMIN || role == MP_OWNER;
}

int mp_admin_reviews(int role) {
    return mp_admin_manages(role) || role == MP_MODERATOR;
}

int mp_admin_limit(void) {
    return mp_admin_self() == MP_MODERATOR ? 10080 : 0;
}

const char* mp_admin_reason(int index) {
    static const char* const reasons[] =
        {"Cheating",
         "Harassment or hate",
         "Offensive name",
         "Spam",
         "Leaving or idling",
         "Something else"};
    return (unsigned)index < MP_REASON_COUNT ? reasons[index] : NULL;
}

int mp_admin_length(int index, const char** label) {
    static const int minutes[] = {10, 60, 1440, 10080, 43200, 0};
    static const char* const names[] = {"10 min", "1 h", "1 day", "1 week", "30 days", "For ever"};
    if ((unsigned)index >= sizeof minutes / sizeof *minutes
        || (mp_admin_limit() && (!minutes[index] || minutes[index] > mp_admin_limit()))) {
        return -1;
    }
    if (label) {
        *label = names[index];
    }
    return minutes[index];
}

const char* mp_admin_ip_warning(void) {
    return "Shared addresses can ban other players too, especially on mobile networks (CGNAT).";
}

/* Keep strings bounded, printable and valid UTF-8 in both directions. */
static int admin_text(const char* text, size_t max, int optional) {
    if (!text || (!optional && !*text) || strlen(text) > max) {
        return 0;
    }
    const uint8_t* s = (const uint8_t*)text;
    int visible = optional;
    while (*s) {
        uint32_t c = *s++;
        if (c >= 128) {
            if (c < 194 || c > 244) {
                return 0;
            }
            int tails = c < 224 ? 1 : c < 240 ? 2 : 3;
            c &= 127u >> (tails + 1);
            for (int i = 0; i < tails; ++i) {
                if ((*s & 192) != 128) {
                    return 0;
                }
                c = c << 6 | (*s++ & 63);
            }
            if ((tails == 2 && c < 2048) || (tails == 3 && c < 65536)
                || (c >= 0xD800 && c <= 0xDFFF) || c > 0x10FFFF) {
                return 0;
            }
        }
        if (c < 32 || (c >= 127 && c <= 159) || (c >= 0x200B && c <= 0x200F)
            || (c >= 0x2028 && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) || c == 0xFEFF) {
            return 0;
        }
        visible |= c != ' ';
    }
    return visible;
}

/* Durations are selected from the menu, including permanent bans. */
static int valid_length(int minutes) {
    for (int i = 0; mp_admin_length(i, NULL) >= 0; ++i) {
        if (mp_admin_length(i, NULL) == minutes) {
            return 1;
        }
    }
    return 0;
}

/* Do not write inside a frame being prepared for another service. */
static int admin_ready(void) {
    return srv.admin && mp_filters_secure() && tx == &srv
           && srv.out_len <= LINK_OUT - LINK_FRAME_MAX;
}

/* Report the sender and channel only. A peer observation cannot impose a sanction. */
void mp_admin_invalid_relay(int32_t from, int channel) {
    static int64_t next;
    if (!admin_ready() || !room.in || from <= 0 || from == srv.session || !mp_net_room_member(from)
        || mp_net_host_ms() < next) {
        return;
    }
    next = mp_net_host_ms() + 10000;
    mp_net_srv_begin(PACKET_REPORT, 2);
    mp_net_srv_i32(from);
    mp_net_srv_u8((unsigned)channel < 255 ? channel : 255);
    mp_net_srv_end();
}

/* Zero is no length for these, not for ever, so a moderator may send it too. */
static int without_length(int kind) {
    return kind == MP_KICK || kind == MP_TEAM || kind == MP_GRANT || kind == MP_REVOKE
           || ((kind == MP_MUTE_CHAT || kind == MP_MUTE_VOICE) && mp_admin_game_mutes());
}

/* One server-side target and one bounded reason per action. */
static int player_action(int32_t session, int kind, int minutes, int team, const char* reason) {
    if (!admin_ready() || !(mp_admin_powers(session) & (1u << kind))
        || !(valid_length(minutes) || (!minutes && without_length(kind)))
        || !admin_text(reason, 128, 0) || (unsigned)team > 1) {
        return 0;
    }
    mp_net_srv_begin(PACKET_ADMIN, 0);
    mp_net_srv_u8(kind);
    mp_net_srv_i32(session);
    mp_net_srv_i32(minutes);
    if (kind == MP_TEAM) {
        mp_net_srv_u8(team);
    }
    mp_net_srv_text(reason);
    mp_net_srv_end();
    return 1;
}

int mp_admin_team(int32_t session, int team, const char* reason) {
    return player_action(session, MP_TEAM, 0, team, reason);
}

int mp_admin_kick(int32_t session, int minutes, const char* reason) {
    return player_action(session, MP_KICK, minutes, 0, reason);
}

int mp_admin_chat(int32_t session, int minutes, const char* reason) {
    return player_action(session, MP_MUTE_CHAT, minutes, 0, reason);
}

int mp_admin_voice(int32_t session, int minutes, const char* reason) {
    return player_action(session, MP_MUTE_VOICE, minutes, 0, reason);
}

int mp_admin_rename(int32_t session, int minutes, const char* reason) {
    return player_action(session, MP_RENAME, minutes, 0, reason);
}

int mp_admin_ban(int32_t session, int kind, int minutes, const char* reason) {
    if (kind != MP_BAN_KEY && kind != MP_BAN_DEVICE && kind != MP_BAN_NETWORK
        && kind != MP_BAN_IP) {
        return 0;
    }
    return player_action(session, kind, minutes, 0, reason);
}

int mp_admin_grant(int32_t session, int grant, const char* reason) {
    return player_action(session, grant ? MP_GRANT : MP_REVOKE, 0, 0, reason);
}

int mp_report_player(int32_t session, int reason, const char* note, int share) {
    if (!admin_ready() || !(mp_admin_powers(session) & (1u << MP_REPORT))
        || !mp_admin_reason(reason) || !admin_text(note, 256, 1) || (unsigned)share > 1
        || (share && !*mp_report_issuer())) {
        return 0;
    }
    mp_net_srv_begin(PACKET_REPORT, 0);
    mp_net_srv_i32(session);
    mp_net_srv_u8(reason);
    mp_net_srv_u8(share);
    if (share) {
        mp_net_srv_text(mp_report_issuer());
    }
    mp_net_srv_text(note);
    mp_filters_evidence();
    mp_fairplay_evidence(session);
    mp_net_srv_end();
    return 1;
}

/* Only server admins may change what the review pages list. */
static int manage(void) {
    return admin_ready() && mp_admin_manages(mp_admin_self());
}

/* A moderator reads reports and their evidence, and no other page. */
static int may_read(int list) {
    const int role = mp_admin_self();
    return list == MP_REPORTS ? mp_admin_reviews(role) : mp_admin_manages(role);
}

int mp_admin_ask(int list, int page) {
    if (!admin_ready() || list < MP_REPORTS || list > MP_BANS || !may_read(list)
        || (unsigned)page > 65535) {
        return 0;
    }
    mp_net_srv_begin(PACKET_ADMIN, list);
    mp_net_srv_u8(page >> 8);
    mp_net_srv_u8(page & 255);
    mp_net_srv_end();
    return 1;
}

int mp_admin_count(int list, int* page, int* more) {
    if (list < MP_REPORTS || list > MP_BANS || !pages[list - 1].loaded || !may_read(list)) {
        return -1;
    }
    const admin_page* data = pages + list - 1;
    if (page) {
        *page = data->page;
    }
    if (more) {
        *more = data->more;
    }
    return data->count;
}

const mp_admin_row* mp_admin_item(int list, int index) {
    if (index < 0 || index >= mp_admin_count(list, NULL, NULL)) {
        return NULL;
    }
    return &pages[list - 1].rows[index];
}

int mp_admin_evidence(int id) {
    if (!admin_ready() || !may_read(MP_REPORTS) || id <= 0) {
        return 0;
    }
    requested_report = id;
    evidence.id = 0;
    mp_net_srv_begin(PACKET_ADMIN, 10);
    mp_net_srv_i32(id);
    mp_net_srv_end();
    return 1;
}

const mp_report_detail* mp_admin_detail(int id) {
    return id > 0 && evidence.id == id && may_read(MP_REPORTS) ? &evidence : NULL;
}

int mp_admin_review(int id, int accept) {
    if (!manage() || id <= 0 || (unsigned)accept > 1) {
        return 0;
    }
    mp_net_srv_begin(PACKET_ADMIN, 4);
    mp_net_srv_i32(id);
    mp_net_srv_u8(accept);
    mp_net_srv_end();
    return 1;
}

/* Lifting a sanction also records a reason. */
static int change_ban(int op, int id, int minutes, const char* reason) {
    if (!manage() || id <= 0 || !admin_text(reason, 128, 0) || !valid_length(minutes)) {
        return 0;
    }
    mp_net_srv_begin(PACKET_ADMIN, op);
    mp_net_srv_i32(id);
    mp_net_srv_i32(minutes);
    mp_net_srv_text(reason);
    mp_net_srv_end();
    return 1;
}

int mp_admin_edit(int id, int minutes, const char* reason) {
    return change_ban(7, id, minutes, reason);
}

int mp_admin_lift(int id, const char* reason) {
    return change_ban(8, id, 0, reason);
}

int mp_admin_close(const char* code, const char* reason) {
    if (!manage() || !code || strlen(code) != 6
        || strspn(code, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != 6
        || !admin_text(reason, 128, 0)) {
        return 0;
    }
    mp_net_srv_begin(PACKET_ADMIN, 5);
    mp_net_srv_text(code);
    mp_net_srv_text(reason);
    mp_net_srv_end();
    return 1;
}

int mp_admin_broadcast(const char* text) {
    if (!manage() || !admin_text(text, 256, 0)) {
        return 0;
    }
    mp_net_srv_begin(PACKET_ADMIN, 6);
    mp_net_srv_text(text);
    mp_net_srv_end();
    return 1;
}

/* A server must supply complete fields, with no invisible suffix after a NUL. */
static int admin_field(reader* r, char* out, size_t size, int optional) {
    if (r->n < 2) {
        return 0;
    }
    size_t length = (size_t)mp_net_rd_u16(r);
    if (length == 65535) {
        length = 0;
    }
    if (length >= size || length > r->n || memchr(r->p, 0, length)) {
        return 0;
    }
    memcpy(out, r->p, length);
    out[length] = 0;
    r->p += length;
    r->n -= length;
    return admin_text(out, size - 1, optional);
}

const mp_sanction* mp_notice_sanction(int index) {
    if ((unsigned)index >= (unsigned)notice_count) {
        return NULL;
    }
    if (notice_expires[index]) {
        const int64_t left = notice_expires[index] - mp_net_host_ms();
        sanctions[index].seconds = left > 0 ? (int)((left + 999) / 1000) : 0;
    }
    return sanctions + index;
}

void mp_notice_clear(void) {
    memset(sanctions, 0, sizeof sanctions);
    notice_count = 0;
}

/* Says how much of a sanction is left in the game's language, to follow its name. A kick has no
 * length. */
static void sanction_length(char* out, size_t size, const mp_sanction* item) {
    const int minutes = (int)(((int64_t)item->seconds + 59) / 60);

    if (item->game_only) {
        snprintf(out, size, "%s", openrac_say(" until this game ends"));
    } else if (item->seconds < 0) {
        snprintf(out, size, "%s", openrac_say(" for ever"));
    } else if (item->seconds == 0) {
        *out = 0;
    } else if (minutes <= 120) {
        openrac_say_count(out, size, minutes, " for {0} min", " for {0} min", NULL);
    } else if (minutes <= 2880) {
        openrac_say_count(out, size, (minutes + 59) / 60, " for {0} hour", " for {0} hours", NULL);
    } else {
        openrac_say_count(
            out, size, (minutes + 1439) / 1440, " for {0} day", " for {0} days", NULL
        );
    }
}

/* A refusal can arrive before the server assigns a session. Retain it through teardown. */
static int sanction_packet(reader r) {
    static const char* const names[] =
        {"Kicked",
         "Chat muted",
         "Voice muted",
         "Banned",
         "Device banned",
         "Network banned",
         NULL,
         NULL,
         NULL,
         "Change your name in the launcher",
         "Team changed",
         "Address banned",
         "Game closed"};
    if (r.n < 6) {
        return 0;
    }
    mp_sanction item = {0};
    item.kind = mp_net_rd_u8(&r);
    int flags = mp_net_rd_u8(&r);
    item.game_only = flags & 1;
    item.closing = !!(flags & 2);
    item.seconds = mp_net_rd_i32(&r);
    if (item.kind > MP_CLOSE || !names[item.kind] || flags > 3 || item.seconds < -1
        || !admin_field(&r, item.author, sizeof item.author, 0)
        || !admin_field(&r, item.reason, sizeof item.reason, 0)
        || !admin_field(&r, item.appeal, sizeof item.appeal, 1) || r.n) {
        return 0;
    }
    if (item.appeal[0]) {
        const char* host = item.appeal + 8;
        if (strncmp(item.appeal, "https://", 8)) {
            return 0;
        }
        const size_t n = strcspn(host, "/?#");
        if (!n
            || n
                   != strspn(
                       host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:[]"
                   )) {
            return 0;
        }
        memcpy(item.domain, host, n);
    }
    snprintf(item.action, sizeof item.action, "%s", names[item.kind]);
    memmove(sanctions + 1, sanctions, 7 * sizeof item);
    memmove(notice_expires + 1, notice_expires, 7 * sizeof *notice_expires);
    sanctions[0] = item;
    notice_expires[0] = item.seconds > 0 ? mp_net_host_ms() + (int64_t)item.seconds * 1000 : 0;
    /* Legacy servers only send notices. Closing the notice must leave capture disabled. */
    if (item.kind == MP_MUTE_VOICE && !item.closing && !openrac_online.voice.mute_received) {
        if (item.game_only) {
            openrac_online.voice.game_muted = item.seconds != 0;
        } else {
            openrac_online.voice.mute_until = item.seconds < 0 ? -1 : notice_expires[0];
        }
    }
    if (notice_count < 8) {
        notice_count++;
    }
    char when[64];
    sanction_length(when, sizeof when, &item);
    char message[768];
    /* The reason is an admin's own words or one of mp_admin_reason's. */
    openrac_say_with(
        message,
        sizeof message,
        *item.domain ? "{0}{1}. Reason: {2}. By {3}. Appeal at {4}"
                     : "{0}{1}. Reason: {2}. By {3}.",
        (
            const char* const[]
        ){openrac_say(item.action), when, openrac_say(item.reason), item.author, item.domain, NULL}
    );
    if (item.closing || srv.login != LOGIN_READY) {
        srv.refusal_text = TEXT_LOGIN_REFUSED;
        snprintf(srv.refusal, sizeof srv.refusal, "%s", message);
    }
    rac3_mp_ui_server_notice(message, NOTICE_WARNING, "");
    return 1;
}

/* Parse each complete page before making any of its rows visible. */
static int admin_list(int op, reader r) {
    if (r.n < 4 || !may_read(op)) {
        return 0;
    }
    admin_page page = {.loaded = 1};
    page.page = mp_net_rd_u16(&r);
    page.more = mp_net_rd_u8(&r);
    page.count = mp_net_rd_u8(&r);
    if (page.more > 1 || page.count > MP_PAGE_SIZE) {
        return 0;
    }
    for (int i = 0; i < page.count; i++) {
        mp_admin_row* row = page.rows + i;
        if (op == MP_GAMES) {
            if (!admin_field(&r, row->code, sizeof row->code, 0)
                || strspn(row->code, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != 6
                || !admin_field(&r, row->player, sizeof row->player, 0)
                || !admin_field(&r, row->text, 65, 1) || r.n < 3) {
                return 0;
            }
            row->players = mp_net_rd_u8(&r);
            row->capacity = mp_net_rd_u8(&r);
            row->allowed = mp_net_rd_u8(&r);
            if (row->allowed > 1 || row->players < 1 || row->players > row->capacity
                || row->capacity > 24) {
                return 0;
            }
        } else if (op == MP_REPORTS) {
            if (r.n < 4 || (row->id = mp_net_rd_i32(&r)) <= 0
                || !admin_field(&r, row->author, sizeof row->author, 0)
                || !admin_field(&r, row->player, sizeof row->player, 0) || !r.n
                || !mp_admin_reason(row->reason = mp_net_rd_u8(&r))
                || !admin_field(&r, row->text, sizeof row->text, 1) || r.n < 3) {
                return 0;
            }
            row->accuracy = mp_net_rd_u8(&r);
            row->lines = mp_net_rd_u8(&r);
            row->samples = mp_net_rd_u8(&r);
            if (row->accuracy > 100 || row->lines > 20 || row->samples > 1) {
                return 0;
            }
        } else {
            if (r.n < 5 || (row->id = mp_net_rd_i32(&r)) <= 0
                || (row->kind = mp_net_rd_u8(&r)) > MP_BAN_IP
                || !admin_field(&r, row->player, sizeof row->player, 0)
                || !admin_field(&r, row->author, sizeof row->author, 0)
                || !admin_field(&r, row->text, 129, 0) || r.n < 5) {
                return 0;
            }
            row->seconds = mp_net_rd_i32(&r);
            row->allowed = mp_net_rd_u8(&r);
            if (row->seconds < -1 || row->allowed > 1) {
                return 0;
            }
        }
    }
    if (r.n) {
        return 0;
    }
    pages[op - 1] = page;
    return 1;
}

/* Decode a complete big-endian sample from mp_fairplay.c write_sample. */
static openrac_report_sample report_sample(const uint8_t* s) {
    reader row = {s, 20};
    openrac_report_sample sample = {0};
    sample.age_ms = mp_net_rd_u16(&row);
    sample.x = mp_net_rd_u16(&row) / 64.0f;
    sample.y = mp_net_rd_u16(&row) / 64.0f;
    sample.z = mp_net_rd_u16(&row) / 64.0f;
    const int16_t hp = (int16_t)mp_net_rd_u16(&row);
    sample.has_health = hp != INT16_MIN;
    sample.health = sample.has_health ? hp / 100.0f : 0;
    sample.weapon = mp_net_rd_u8(&row);
    sample.vehicle = mp_net_rd_u8(&row);
    sample.context = mp_net_rd_u8(&row);
    sample.flags = mp_net_rd_u8(&row);
    sample.ammo_mask = mp_net_rd_u16(&row);
    sample.interval_ms = mp_net_rd_u16(&row);
    sample.damage = mp_net_rd_u8(&row);
    sample.damage_weapon = mp_net_rd_u8(&row);
    return sample;
}

/* The original recipient's CHAT2 bytes are still untrusted on the admin's console. */
static int report_detail(reader r) {
    mp_report_detail next = {0};
    if (!may_read(MP_REPORTS) || r.n < 19 || (next.id = mp_net_rd_i32(&r)) <= 0
        || (next.observer = mp_net_rd_i32(&r)) < 0 || (next.subject = mp_net_rd_i32(&r)) <= 0
        || next.observer == next.subject) {
        return 0;
    }
    next.generation = mp_net_rd_i32(&r);
    next.slot = mp_net_rd_u8(&r);
    next.traffic = mp_net_rd_u8(&r);
    if (next.traffic > 64 || r.n < 2u * next.traffic + 1
        || (next.generation ? next.slot >= RAC3_ROOM_MAX : next.slot != 255)) {
        return 0;
    }
    for (int i = 0; i < next.traffic; ++i) {
        next.traffic_ms[i] = (uint16_t)mp_net_rd_u16(&r);
        if (next.traffic_ms[i] > 62000) {
            return 0;
        }
    }
    if ((next.count = mp_net_rd_u8(&r)) > 20) {
        return 0;
    }
    for (int i = 0; i < next.count; ++i) {
        if (r.n < 6 || (next.chat_ms[i] = mp_net_rd_i32(&r)) < 0 || next.chat_ms[i] > 120000) {
            return 0;
        }
        const size_t n = (size_t)mp_net_rd_u16(&r);
        if (n < 12 || n > 139 || r.n < n) {
            return 0;
        }
        reader line = {r.p, n};
        if (mp_net_rd_u8(&line) != PACKET_CHAT2 || (next.sender[i] = mp_net_rd_i32(&line)) <= 0
            || mp_net_rd_u8(&line) > 2) {
            return 0;
        }
        int format = mp_net_rd_u8(&line);
        mp_net_rd_i32(&line);
        if (format == 1 && line.n == 1 && line.p[0] < 8) {
            snprintf(
                next.chat[i],
                sizeof next.chat[i],
                "%s",
                mp_text_quick(openrac_game_language, line.p[0])
            );
        } else if (format || !mp_text_clean(next.chat[i], line.p, line.n, 0)) {
            return 0;
        }
        r.p += n;
        r.n -= n;
    }
    if (!r.n || (next.samples = mp_net_rd_u8(&r)) > 60 || !!next.samples != !!next.generation
        || r.n != 20u * next.samples) {
        return 0;
    }
    int previous = 60001;
    for (int i = 0; i < next.samples; ++i) {
        const uint8_t* s = r.p + i * 20;
        int age = s[0] << 8 | s[1];
        if (age >= previous || s[10] > 15 || (s[11] > 3 && s[11] != 255) || s[13] >= 64
            || s[19] > 15) {
            return 0;
        }
        previous = age;
        next.state[i] = report_sample(s);
    }
    /* Server reviews have no observer and cannot include player evidence. */
    if (!next.observer && (next.count || next.samples || next.traffic)) {
        return 0;
    }
    /* A late, well-formed reply can arrive after the admin opens a different report. */
    if (next.id == requested_report) {
        evidence = next;
    }
    return 1;
}

void mp_admin_reset(void) {
    requested_report = 0;
    memset(pages, 0, sizeof pages);
    memset(&evidence, 0, sizeof evidence);
}

/* A closing IP sanction may precede HELLO on this game connection. */
int mp_admin_packet(int packet, reader r) {
    if (packet == PACKET_SANCTION) {
        return (srv.admin || srv.login == LOGIN_OFFER) && sanction_packet(r);
    }
    /* A resumed session may get the current deadline immediately after HELLO. */
    if (packet == PACKET_ADMIN && srv.admin && r.n == 5 && r.p[0] == 11 && srv.stream
        && openrac_transport_secure(srv.stream)) {
        mp_net_rd_u8(&r);
        const int seconds = mp_net_rd_i32(&r);
        if (seconds < -1) {
            return 0;
        }
        if (mp_resume_temporary()) {
            return 1;
        }
        openrac_online.voice.mute_received = 1;
        openrac_online.voice.game_muted = 0;
        openrac_online.voice.mute_until =
            seconds > 0 ? mp_net_host_ms() + (int64_t)seconds * 1000 : seconds;
        return 1;
    }
    if (packet != PACKET_ADMIN || !srv.admin || !mp_filters_secure() || !r.n) {
        return 0;
    }
    int op = mp_net_rd_u8(&r);
    if (op == 0 && r.n == 1 && r.p[0] <= 1) {
        rac3_mp_ui_action_result(r.p[0]);
        return 1;
    }
    if (op >= MP_REPORTS && op <= MP_BANS) {
        return admin_list(op, r);
    }
    if (op == 9) {
        char code[7];
        if (!admin_field(&r, code, sizeof code, 0) || r.n != 1 || r.p[0] > 1 || !room.in
            || room.started || strcmp(room.code, code)) {
            return 0;
        }
        for (int i = 0; i < mp_net_local_players(); ++i) {
            rac3_room_team_local(i, r.p[0]);
        }
        return 1;
    }
    return op == 10 && report_detail(r);
}
