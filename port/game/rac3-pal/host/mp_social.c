/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Level 39 owns all labels, confirmation prompts and empty states. Only feed
 * its Medius callbacks. The inherited pipe never returns keys or room codes. */
#include "mp_social.h"

#include "openrac/game_host.h"
#include "openrac/player_login.h"

typedef struct {
    int32_t id;
    int online;
    char name[32];
} social_row;

/* Read a positive Medius id without wrapping a long or negative field. */
static int32_t number(const char** cursor) {
    const char* p = *cursor;
    int32_t value = 0;
    if (*p < '0' || *p > '9') {
        return -1;
    }
    while (*p >= '0' && *p <= '9') {
        const int digit = *p++ - '0';
        if (value > (INT32_MAX - digit) / 10) {
            return -1;
        }
        value = value * 10 + digit;
    }
    *cursor = p;
    return value;
}

/* The name in an account record is printable ASCII, encoded as hex for the pipe. */
static int read_text(const char** cursor, char* name, int capacity) {
    const char* p = *cursor;
    const char* digits = "0123456789abcdef";
    int length = 0;
    while (*p && *p != ' ' && *p != ',') {
        const char* hi = strchr(digits, p[0]);
        const char* lo = p[1] ? strchr(digits, p[1]) : NULL;
        if (!hi || !lo || length + 1 >= capacity) {
            return 0;
        }
        const int code = (int)((hi - digits) * 16 + (lo - digits));
        if (code < 32 || code > 126) {
            return 0;
        }
        name[length++] = (char)code;
        p += 2;
    }
    name[length] = 0;
    *cursor = p;
    return length != 0;
}

/* Keep the original menu-walker fixture entirely local, including the eight-player cap. */
static int fixture(social_row* rows, const char* names) {
    int count = 0;
    while (*names && count < 8) {
        const size_t length = strcspn(names, ",");
        if (length) {
            rows[count].id = MP_SOCIAL_MOCK_ID + count;
            rows[count].online = 1;
            snprintf(rows[count].name, 32, "%.*s", (int)(length < 31 ? length : 31), names);
            count++;
        }
        names += length + (names[length] == ',');
    }
    return count;
}

/* Parse all entries first. A truncated last entry must not strand a waiting menu. */
static int roster(social_row* rows, const char* action) {
    char answer[4096];
    const char* names = openrac_env_string("OPENRAC_RAC3_MP_BUDDIES");
    if (names && !strcmp(action, "buddies")) {
        return fixture(rows, names);
    }
    if (!openrac_player_social(action, answer, sizeof answer)) {
        return -1;
    }
    const char* at = answer;
    int count = 0;
    while (*at) {
        if (count == 32) {
            return -1;
        }
        social_row* row = &rows[count++];
        row->id = number(&at);
        if (row->id <= 0 || *at++ != ' ') {
            return -1;
        }
        row->online = number(&at);
        if (row->online < 0 || row->online > 1 || *at++ != ' ' || !read_text(&at, row->name, 32)) {
            return -1;
        }
        if (*at && (*at++ != ',' || !*at)) {
            return -1;
        }
    }
    return count;
}

/* func_L39_006CD808, 006D5DF8 and 006D0990 swap lists only at EndOfList.
 * func_L39_00696010 reads the invitation name eight bytes later than a member's. */
static void list(const lobby_reply* r, const uint8_t* req, const char* action) {
    social_row rows[32];
    uint8_t reply[LOBBY_REPLY_MAX];
    const int count = roster(rows, action);
    if (count <= 0 || lobby_queued + count >= LOBBY_QUEUE) {
        if (mp_net_log() && count != 0) {
            rac3_mp_log("[info] rac3: social drop request=%02x queued=%d\n", r->type, lobby_queued);
        }
        mp_net_lobby_start(reply, r, req, M_NO_RESULT);
        mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
        return;
    }
    for (int i = 0; i < count; i++) {
        const social_row* row = &rows[i];
        mp_net_lobby_start(reply, r, req, M_SUCCESS);
        put32(reply + M_BODY, row->id);
        put_text(reply + (r->type == 0x64 ? 0x28 : 0x20), row->name, 32);
        if (r->type == 0xD6) {
            put32(reply + 0x40, row->online);
            put32(reply + 0x44, row->online ? M_WORLD_LOBBY : -1);
            put32(reply + 0x48, -1);
        }
        put32(reply + r->size - 4, i == count - 1);
        mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
    }
}

/* func_L39_006CED88 compares the leader to the Medius login id. A direct
 * connection uses a session id for this console instead of a ladder id. */
static int clan_info(uint8_t* reply, const char* data, int type) {
    char clan[32], leader[32];
    const char* p = data;
    const int32_t id = number(&p);
    if (id <= 0 || *p++ != ' ') {
        return 0;
    }
    const int32_t owner = number(&p);
    if (owner <= 0 || *p++ != ' ' || !read_text(&p, clan, 32) || *p++ != ' '
        || !read_text(&p, leader, 32) || *p++ != ' ' || (strcmp(p, "0") && strcmp(p, "1"))) {
        return 0;
    }
    put32(reply + M_BODY, id);
    /* func_L39_00691900 reads the name four bytes earlier in GetClanByID.
     * GetClanByName omits the echoed 32-byte name. */
    if (type == LOBBY_MY_CLAN_REQUEST) {
        put_text(reply + 0x24, clan, 32);
        put32(reply + 0x44, *p == '1' ? mp_net_login_id() : owner);
        put_text(reply + 0x48, leader, 32);
    } else {
        const int offset = type == LOBBY_CLAN_BY_ID_REQUEST ? 0x40 : 0x20;
        if (offset == 0x40) {
            put_text(reply + 0x20, clan, 32);
        }
        put32(reply + offset, owner);
        put_text(reply + offset + 4, leader, 32);
    }
    return 1;
}

/* func_L39_00692918, 00692C38 and 00692F20 immediately dereference
 * GetClanByID for each opponent. Keep those public fields with the list
 * so a link loss between the two requests cannot return a null pointer. */
typedef struct {
    int32_t ticket;
    int32_t from;
    int32_t to;
    uint8_t opponent[0x64];
} clan_match;

static clan_match matches[16];
static int match_count;

static int parse_matches(const char* p, int32_t own) {
    int count = 0;
    while (*p) {
        if (count == 16) {
            return -1;
        }
        clan_match* row = &matches[count++];
        row->ticket = number(&p);
        if (row->ticket <= 0 || *p++ != ' ') {
            return -1;
        }
        row->from = number(&p);
        if (row->from <= 0 || *p++ != ' ') {
            return -1;
        }
        row->to = number(&p);
        if (row->to <= 0 || *p++ != ' ' || row->to == row->from
            || (row->from != own && row->to != own)) {
            return -1;
        }
        const size_t size = strcspn(p, ",");
        char info[160];
        if (size >= sizeof info) {
            return -1;
        }
        memcpy(info, p, size);
        info[size] = 0;
        memset(row->opponent, 0, sizeof row->opponent);
        if (!clan_info(row->opponent, info, LOBBY_CLAN_BY_ID_REQUEST)
            || get32(row->opponent + M_BODY) != (row->from == own ? row->to : row->from)) {
            return -1;
        }
        p += size;
        if (*p) {
            p++;
            if (!*p) {
                return -1;
            }
        }
    }
    return count;
}

/* func_L39_006D25E0 reads EndOfList at +0x1BC. The last word is
 * the challenge id used by func_L39_00692420 for replies and revocation. */
static void challenges(const lobby_reply* r, const uint8_t* req, size_t size) {
    uint8_t reply[LOBBY_REPLY_MAX];
    char data[4096];
    match_count = 0;
    if (size >= 0x3C
        && openrac_player_social(
            get32(req + 0x34) ? "challenges 1" : "challenges 0", data, sizeof data
        )) {
        const int count = parse_matches(data, get32(req + 0x28));
        if (count > 0 && lobby_queued + count < LOBBY_QUEUE) {
            match_count = count;
        }
    }
    const int replies = match_count ? match_count : 1;
    for (int i = 0; i < replies; i++) {
        mp_net_lobby_start(reply, r, req, match_count ? M_SUCCESS : M_NO_RESULT);
        if (match_count) {
            put32(reply + 0x1c, matches[i].from);
            put32(reply + 0x20, matches[i].to);
        }
        put32(reply + 0x1bc, i + 1 >= match_count);
        put32(reply + 0x1c0, match_count ? matches[i].ticket : 0);
        mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
    }
}

/* func_L39_006D9C90 and 006CEEE0 send a 32-byte keyboard field. Bound it
 * before encoding, so no name can append an operation to the private pipe. */
static int by_text(
    const char* action, const uint8_t* field, size_t limit, char* answer, size_t capacity
) {
    char hex[401];
    size_t i = 0;
    while (i < limit && field[i]) {
        snprintf(hex + 2 * i, 3, "%02x", field[i]);
        i++;
    }
    if (!i || i == limit) {
        return 0;
    }
    char command[432];
    snprintf(command, sizeof command, "%s %s", action, hex);
    return openrac_player_social(command, answer, capacity);
}

/* The Players screen can hand us a session alias instead of an account.
 * Only a verified roster row can convert it. Guests have no persistent id. */
static int32_t account_id(int32_t id) {
    for (int i = 0; i < openrac_online.count; i++) {
        const struct openrac_chat_member* player = &openrac_online.members[i];
        if (player->game_id == id) {
            return player->account <= INT32_MAX ? (int32_t)player->account : 0;
        }
    }
    return id & MEMBER_SESSION_IDS ? 0 : id;
}

/* func_L39_006CDD90 and 006D6378 consume the status of a single change.
 * Never acknowledge a rejected mutation as success. */
static int change(const char* action, int32_t id) {
    char command[64], answer[64];
    if (id <= 0) {
        return 0;
    }
    snprintf(command, sizeof command, "%s %d", action, id);
    return openrac_player_social(command, answer, sizeof answer);
}

/* Translate only the supported requests. Unknown lists stay with mp_lobby.c. */
int mp_social_request(const lobby_reply* r, const uint8_t* req, size_t size) {
    if (r->cls != 1 || size < 21) {
        return 0;
    }
    const char* action = NULL;
    uint8_t reply[LOBBY_REPLY_MAX];
    char answer[432], command[48];
    int32_t id = 0;
    int ok = 1;
    mp_net_lobby_start(reply, r, req, M_SUCCESS);
    switch (r->cls << 8 | r->type) {
        case LOBBY_BUDDY_LIST_REQUEST:
            list(r, req, "buddies");
            return 1;
        case LOBBY_IGNORE_LIST_REQUEST:
            list(r, req, "ignored");
            return 1;
        case LOBBY_CLAN_MEMBER_LIST_REQUEST:
            snprintf(answer, sizeof answer, "members %d", mp_net_login_id());
            list(r, req, answer);
            return 1;
        case LOBBY_CLAN_INVITATION_LIST_REQUEST:
            list(r, req, "clanInbox");
            return 1;
        case LOBBY_CLAN_CHALLENGE_LIST_REQUEST:
            challenges(r, req, size);
            return 1;
        case LOBBY_CLAN_CHALLENGE_REQUEST:
        case LOBBY_CLAN_CHALLENGE_REVOKE_REQUEST:
            id = size >= 0x2C ? get32(req + 0x28) : 0;
            ok = change(r->type == 0x6A ? "challenge" : "cancelMatch", id);
            break;
        case LOBBY_CLAN_CHALLENGE_REPLY_REQUEST: {
            id = size >= 0x30 ? get32(req + 0x28) : 0;
            const int response = size >= 0x30 ? get32(req + 0x2C) : 0;
            ok =
                (response == 1 || response == 3) && change(response == 1 ? "agree" : "decline", id);
            break;
        }
        case LOBBY_CLAN_INVITATIONS_SENT_REQUEST:
            list(r, req, "clanSent");
            return 1;
        case LOBBY_CLAN_INVITATION_REVOKE_REQUEST:
            action = "withdraw";
            break;
        case LOBBY_CLAN_MESSAGE_LIST_REQUEST:
        case LOBBY_CLAN_ALL_MESSAGES_REQUEST: {
            /* func_L39_006D0F08 and 006D12C8 copy one 200-byte bulletin.
             * Only the leader receives the editable id and status. */
            const char* p = answer;
            if (!openrac_player_social("bulletin", answer, sizeof answer) || (id = number(&p)) <= 0
                || *p++ != ' ' || !read_text(&p, (char*)reply + 0x20, 200) || *p) {
                put32(reply + M_STATUS, M_NO_RESULT);
            } else {
                put32(reply + M_BODY, id);
            }
            break;
        }
        case LOBBY_CLAN_MESSAGE_POST_REQUEST:
            ok = size >= 0xEE && by_text("post", req + 0x26, 200, answer, sizeof answer);
            break;
        case LOBBY_CLAN_MESSAGE_EDIT_REQUEST:
            id = size >= 0xF4 ? get32(req + 0x28) : 0;
            snprintf(command, sizeof command, "edit %d", id);
            ok = id > 0 && by_text(command, req + 0x2C, 200, answer, sizeof answer);
            break;
        case LOBBY_CLAN_MESSAGE_DELETE_REQUEST:
            ok = size >= 0x2C && change("erase", get32(req + 0x28));
            break;
        case LOBBY_CLAN_BY_ID_REQUEST:
        case LOBBY_CLAN_BY_NAME_REQUEST:
        case LOBBY_MY_CLAN_REQUEST: {
            const int type = r->cls << 8 | r->type;
            if (type == LOBBY_CLAN_BY_NAME_REQUEST) {
                ok = size >= 0x4C && by_text("clanName", req + 0x2C, 32, answer, sizeof answer);
            } else if (type == LOBBY_CLAN_BY_ID_REQUEST) {
                id = size >= 0x30 ? get32(req + 0x2C) : 0;
                for (int i = 0; i < match_count; i++) {
                    if (get32(matches[i].opponent + M_BODY) == id) {
                        memcpy(
                            reply + M_BODY,
                            matches[i].opponent + M_BODY,
                            sizeof matches[i].opponent - M_BODY
                        );
                        mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
                        return 1;
                    }
                }
                snprintf(command, sizeof command, "clanId %d", id);
                ok = id > 0 && openrac_player_social(command, answer, sizeof answer);
            } else {
                match_count = 0;
                ok = openrac_player_social("clanInfo", answer, sizeof answer);
            }
            if (!ok || !clan_info(reply, answer, type)) {
                put32(reply + M_STATUS, M_NO_RESULT);
            }
            mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
            return 1;
        }
        case LOBBY_ACCOUNT_ID_REQUEST: {
            /* The id precedes the status in this one reply. Missing = -0x3DD. */
            if (size >= 0x46 && by_text("lookup", req + 0x26, 32, answer, sizeof answer)) {
                const char* p = answer;
                id = number(&p);
            }
            put32(reply + 0x18, id > 0 ? id : 0);
            put32(reply + 0x1C, id > 0 ? 0 : -0x3DD);
            break;
        }
        case LOBBY_BUDDY_ADD_REQUEST:
            action = "invite";
            break;
        case LOBBY_BUDDY_REMOVE_REQUEST:
            action = "revoke";
            break;
        case LOBBY_IGNORE_ADD_REQUEST:
            action = "block";
            break;
        case LOBBY_IGNORE_REMOVE_REQUEST:
            action = "unblock";
            break;
        case LOBBY_CLAN_CREATE_REQUEST:
            ok = size >= 0x4C && by_text("clan", req + 0x2C, 32, answer, sizeof answer);
            if (ok) {
                const char* p = answer;
                id = number(&p);
                ok = id > 0;
                put32(reply + M_BODY, id);
            }
            break;
        case LOBBY_CLAN_DISBAND_REQUEST:
            ok = size >= 0x2C && change("disband", get32(req + 0x28));
            break;
        case LOBBY_CLAN_INVITATION_REPLY_REQUEST:
            if (size >= 0x30) {
                id = get32(req + 0x28);
                const int response = get32(req + 0x2C);
                ok = (response == 1 || response == 2)
                     && change(response == 1 ? "acceptClan" : "dismissClan", id);
            } else {
                ok = 0;
            }
            break;
        case LOBBY_CLAN_INVITE_REQUEST:
            action = "clanInvite";
            break;
        case LOBBY_CLAN_MEMBER_REMOVE_REQUEST:
            action = "kick";
            break;
        case LOBBY_CLAN_LEADER_TRANSFER_REQUEST:
            action = "leader";
            break;
        default:
            return 0;
    }
    if (action) {
        id = size >= 0x2C ? account_id(get32(req + 0x28)) : 0;
        ok = change(action, id);
    }
    if (!ok) {
        put32(reply + M_STATUS, -985);
    }
    if (mp_net_log() && (action || !ok)) {
        rac3_mp_log(
            "[info] rac3: social %s request=%02x account=%d\n", ok ? "change" : "drop", r->type, id
        );
    }
    mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
    return 1;
}
