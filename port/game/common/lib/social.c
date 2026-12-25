/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The inherited pipe carries a length-prefixed snapshot as printable hex.
 * Publish only after every page and every field checks out. */
#include "openrac/social.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "openrac/player_login.h"

/* Page size leaves room for the ticket and the generation in an 8192-byte response. */
enum {
    PAGE_BYTES = 3800,
    SNAPSHOT_BYTES = 65536,
    COMMAND_BYTES = 1200
};

static openrac_social_profile current;

/* Roles are replaced as a unit on the game thread. */
static struct {
    int32_t session;
    char key[65];
} bindings[32];

/* Session numbers may be reused on another connection. */
void openrac_social_reset_peers(void) {
    memset(bindings, 0, sizeof bindings);
}

/* Empty keys cannot authorize account actions. */
void openrac_social_bind(int32_t session, const char* id) {
    if (session <= 0 || !id || strlen(id) != 64 || strspn(id, "0123456789abcdef") != 64) {
        return;
    }
    for (int i = 0; i < 32; i++) {
        if (!bindings[i].session || bindings[i].session == session) {
            bindings[i].session = session;
            memcpy(bindings[i].key, id, 65);
            return;
        }
    }
}

/* Unknown peers have no persistent settings. */
const char* openrac_social_key(int32_t session) {
    for (int i = 0; i < 32; i++) {
        if (session > 0 && bindings[i].session == session) {
            return bindings[i].key;
        }
    }
    return "";
}

static const char digits[] = "0123456789abcdef";

/* Once a field fails, all subsequent reads stay at the end. */
typedef struct {
    const uint8_t* data;
    size_t left;
    int failed;
} social_reader;

/* Return NULL before advancing past the announced payload. */
static const uint8_t* take(social_reader* r, size_t bytes) {
    if (r->failed || bytes > r->left) {
        r->failed = 1;
        return NULL;
    }
    const uint8_t* start = r->data;
    r->data += bytes;
    r->left -= bytes;
    return start;
}

/* Read portable little-endian integers without alignment assumptions. */
static uint64_t integer(social_reader* r, size_t bytes) {
    const uint8_t* p = take(r, bytes);
    uint64_t value = 0;
    if (p) {
        while (bytes) {
            value = (value << 8) | p[--bytes];
        }
    }
    return value;
}

/* Bad counts must never become loop limits. */
static int count(social_reader* r, int limit) {
    int value = (int)integer(r, 1);
    if (value > limit) {
        r->failed = 1;
        return 0;
    }
    return value;
}

/* Only printable, terminated text reaches the game. */
static void field(social_reader* r, char* dest, size_t capacity) {
    size_t length = (size_t)integer(r, 2);
    const uint8_t* p = take(r, length);
    if (!p || length >= capacity) {
        r->failed = 1;
        return;
    }
    for (size_t i = 0; i < length; i++) {
        if (p[i] < 32 || p[i] > 126) {
            r->failed = 1;
            return;
        }
    }
    memcpy(dest, p, length);
    dest[length] = 0;
}

/* A single zero denotes an empty command argument. */
static void encode(char* out, const uint8_t* p, size_t length) {
    for (size_t i = 0; i < length; i++) {
        out[2 * i] = digits[p[i] >> 4];
        out[2 * i + 1] = digits[p[i] & 15];
    }
    out[2 * length] = 0;
}

/* The tag is derived locally so it can never disagree with the key. */
static void key(social_reader* r, char* dest, char* tag) {
    const uint8_t* p = take(r, 32);
    if (!p) {
        return;
    }
    encode(dest, p, 32);
    if (tag) {
        for (int i = 0; i < 4; i++) {
            tag[i] = dest[i] >= 'a' ? (char)(dest[i] - 'a' + 'A') : dest[i];
        }
        tag[4] = 0;
    }
}

/* Directory ids are optional for players without a name claim. */
static void person(social_reader* r, openrac_social_person* p) {
    key(r, p->key, p->tag);
    field(r, p->name, sizeof p->name);
    p->account = (uint32_t)integer(r, 4);
}

/* Read one list into a fixed array owned by the snapshot. */
static int people(social_reader* r, openrac_social_person* out, int limit) {
    const int n = count(r, limit);
    for (int i = 0; i < n; i++) {
        person(r, out + i);
    }
    return n;
}

/* The zero card code is private or unavailable. */
static void friends(social_reader* r, openrac_social_profile* p) {
    p->friend_count = count(r, 32);
    for (int i = 0; i < p->friend_count; i++) {
        openrac_social_friend* f = p->friends + i;
        person(r, &f->player);
        f->seen = integer(r, 8);
        f->verified = count(r, 1);
        f->online = count(r, 1);
        field(r, f->presence, sizeof f->presence);
        field(r, f->server, sizeof f->server);
        f->joinable = count(r, 1);
        f->platform = count(r, 5) - 1;
        f->input = count(r, 6) - 1;
        field(r, f->label, sizeof f->label);
        if ((f->joinable && (!f->online || !f->server[0])) || ((f->platform < 0) != (f->input < 0))
            || (f->platform == 4) != !!f->label[0]) {
            r->failed = 1;
        }
    }
    p->outgoing_count = people(r, p->outgoing, 16);
    p->block_count = people(r, p->blocks, 64);
    p->inbox_count = count(r, 16);
    for (int i = 0; i < p->inbox_count; i++) {
        openrac_social_note* note = p->inbox + i;
        person(r, &note->from);
        key(r, note->id, NULL);
        note->expires = integer(r, 8);
        note->kind = count(r, OPENRAC_SOCIAL_CLAN);
        field(r, note->target, sizeof note->target);
        field(r, note->code, sizeof note->code);
        if (!note->kind || note->expires <= p->now) {
            r->failed = 1;
        }
    }
}

/* A clan can be absent even for a signed-in player. */
static void clan_info(social_reader* r, openrac_social_clan* c) {
    if (!count(r, 1)) {
        return;
    }
    field(r, c->name, sizeof c->name);
    field(r, c->tag, sizeof c->tag);
    field(r, c->message, sizeof c->message);
    c->message_id = (uint32_t)integer(r, 4);
    key(r, c->leader, NULL);
    c->member_count = people(r, c->members, 16);
    c->invited_count = people(r, c->invited, 16);
}

/* Server entries are full host and port pairs, never credentials. */
static int servers(social_reader* r, char entries[][261]) {
    const int n = count(r, 32);
    for (int i = 0; i < n; i++) {
        field(r, entries[i], sizeof entries[i]);
    }
    return n;
}

/* Decode only schema 2. A trailing byte is a malformed snapshot. */
static int decode(social_reader* r, openrac_social_profile* p) {
    if (integer(r, 1) != 2) {
        return 0;
    }
    key(r, p->key, p->tag);
    field(r, p->name, sizeof p->name);
    p->invisible = count(r, 1);
    p->backup = count(r, 1);
    p->locked = count(r, 1);
    p->trustees = count(r, 5);
    p->ready = integer(r, 8);
    p->blocked_until = integer(r, 8);
    p->recovered = integer(r, 8);
    p->now = integer(r, 8);
    p->device_count = count(r, 16);
    for (int i = 0; i < p->device_count; i++) {
        field(r, p->devices[i].label, sizeof p->devices[i].label);
        p->devices[i].current = count(r, 1);
    }
    friends(r, p);
    clan_info(r, &p->clan);
    p->player_count = count(r, 32);
    for (int i = 0; i < p->player_count; i++) {
        openrac_social_history* h = p->players + i;
        key(r, h->key, NULL);
        field(r, h->name, sizeof h->name);
        field(r, h->map, sizeof h->map);
        h->played = integer(r, 8);
        h->games = (uint32_t)integer(r, 4);
        h->wins = (uint32_t)integer(r, 4);
        if (h->wins > h->games) {
            r->failed = 1;
        }
    }
    p->favourite_count = servers(r, p->favourites);
    p->recent_count = servers(r, p->recent);
    p->voice_count = count(r, 64);
    for (int i = 0; i < p->voice_count; i++) {
        key(r, p->voices[i].key, NULL);
        p->voices[i].volume = count(r, 200);
        p->voices[i].muted = count(r, 1);
    }
    return !r->failed && !r->left && p->name[0];
}

/* Require unsigned decimal with exactly one following space. */
static unsigned token(const char** cursor) {
    const char* p = *cursor;
    unsigned value = 0;
    while (*p >= '0' && *p <= '9') {
        const unsigned digit = (unsigned)(*p++ - '0');
        if (value > (UINT_MAX - digit) / 10) {
            return 0;
        }
        value = value * 10 + digit;
    }
    if (*p != ' ') {
        return 0;
    }
    *cursor = p + 1;
    return value;
}

/* Refuse odd hex, partial intermediate pages and crossed snapshot generations. */
static size_t pages(uint8_t* data) {
    unsigned generation = 0, total = 1;
    size_t size = 0;
    for (unsigned i = 0; i < total; i++) {
        char request[64], answer[8001];
        snprintf(request, sizeof request, "social2 %u %u", generation, i);
        if (!openrac_player_social(request, answer, sizeof answer)) {
            return 0;
        }
        const char* p = answer;
        const unsigned next = token(&p);
        const unsigned n = token(&p);
        if (!next || !n || n > 1 + SNAPSHOT_BYTES / PAGE_BYTES
            || (i && (generation != next || total != n))) {
            return 0;
        }
        total = n;
        generation = next;
        const size_t length = strlen(p);
        if (!length || length % 2 || length > PAGE_BYTES * 2
            || (i + 1 < total && length != PAGE_BYTES * 2) || length / 2 > SNAPSHOT_BYTES - size) {
            return 0;
        }
        for (size_t j = 0; j < length; j += 2) {
            const char* hi = strchr(digits, p[j]);
            const char* lo = strchr(digits, p[j + 1]);
            if (!hi || !lo) {
                return 0;
            }
            data[size++] = (uint8_t)((hi - digits) * 16 + (lo - digits));
        }
    }
    return size;
}

/* All game callers run on the game thread. Keep large scratch buffers off its stack. */
int openrac_social_refresh(void) {
    static uint8_t bytes[SNAPSHOT_BYTES];
    static openrac_social_profile next;
    social_reader r = {bytes, pages(bytes), 0};
    memset(&next, 0, sizeof next);
    if (!decode(&r, &next)) {
        return 0;
    }
    current = next;
    return 1;
}

/* A player name is always present after a successful read. */
const openrac_social_profile* openrac_social_read(void) {
    return current.name[0] ? &current : NULL;
}

/* A subsequent guest must not see the previous player's profile. */
void openrac_social_clear(void) {
    memset(&current, 0, sizeof current);
    openrac_social_reset_peers();
}

/* Only exact keys match. */
int openrac_social_blocked(const char* id) {
    for (int i = 0; id && i < current.block_count; i++) {
        if (!strcmp(id, current.blocks[i].key)) {
            return 1;
        }
    }
    return 0;
}

/* Voice settings follow the player between sessions. */
const openrac_social_voice* openrac_social_settings(const char* id) {
    for (int i = 0; id && i < current.voice_count; i++) {
        if (!strcmp(id, current.voices[i].key)) {
            return current.voices + i;
        }
    }
    return NULL;
}

/* Never forward newlines or raw user text through the game log. */
static int argument(char* out, const char* value, size_t limit) {
    if (!value || strlen(value) > limit) {
        return 0;
    }
    for (const char* p = value; *p; p++) {
        if (*p < 32 || *p > 126) {
            return 0;
        }
    }
    encode(out, (const uint8_t*)value, strlen(value));
    return 1;
}

/* The launcher also checks the action and every field before signing. */
static int change(const char* action, const char* left, const char* right) {
    char a[601], b[601], request[COMMAND_BYTES + 1], answer[16];
    if (!argument(a, left, 300) || !argument(b, right, 300)) {
        return 0;
    }
    int len = snprintf(
        request, sizeof request, "change2 %s %s %s", action, a[0] ? a : "0", b[0] ? b : "0"
    );
    if (len <= 0 || len > COMMAND_BYTES || !openrac_player_social(request, answer, sizeof answer)) {
        return 0;
    }
    (void)openrac_social_refresh();
    return 1;
}

/* Mute leaves a player's volume intact. */
int openrac_social_set_voice(const char* id, int volume, int muted) {
    char value[16];
    if (volume < 0 || volume > 200) {
        return 0;
    }
    snprintf(value, sizeof value, "%d,%d", volume, !!muted);
    return change("voice", id, value);
}

/* The home stores visibility, the UI offers invisibility. */
int openrac_social_invisible(int enabled) {
    return change("visible", enabled ? "0" : "1", "");
}

/* Guard edits with the message revision the player read. */
int openrac_social_clan_message(const char* text, uint32_t id) {
    char value[16];
    snprintf(value, sizeof value, "%u", (unsigned)id);
    return change("notice", text, value);
}

/* Activity is private to the launcher until the player's next visible poll. */
int openrac_social_activity(
    const char* text, const char* server, int joinable, int platform, int input, const char* label
) {
    char a[81], b[513], c[33], request[COMMAND_BYTES + 1], answer[16];
    if (!argument(a, text, 40) || !argument(b, server, 256) || !argument(c, label, 16) || !a[0]
        || (joinable && !b[0]) || platform < -1 || platform > 4 || input < -1 || input > 5
        || ((platform < 0) != (input < 0)) || (platform == 4) != !!c[0]) {
        return 0;
    }
    int len = snprintf(
        request,
        sizeof request,
        "activity2 %s %s %d %d %d %s",
        a,
        b[0] ? b : "0",
        !!joinable,
        platform + 1,
        input + 1,
        c[0] ? c : "0"
    );
    if (len <= 0 || len > COMMAND_BYTES) {
        return 0;
    }
    return openrac_player_social(request, answer, sizeof answer);
}

/* Ask a player by name or public key. */
int openrac_social_add(const char* name_or_key) {
    return change("invite", name_or_key, "");
}

/* Accept a friend request or clan invitation by its full inbox id. */
int openrac_social_accept(const char* note_id) {
    return change("accept", note_id, "");
}

/* Dismiss an incoming invitation or request. */
int openrac_social_decline(const char* note_id) {
    return change("dismiss", note_id, "");
}

/* Remove a friend or cancel a sent request. */
int openrac_social_remove(const char* key) {
    return change("revoke", key, "");
}

/* Block a player across games and remove any friendship. */
int openrac_social_block(const char* name_or_key) {
    return change("block", name_or_key, "");
}

/* Lift a block without sending a request. */
int openrac_social_unblock(const char* key) {
    return change("unblock", key, "");
}

/* Invite a friend to a server with an optional six-character room code after a space. */
int openrac_social_invite(const char* key, const char* location) {
    return change("join", key, location);
}

/* Tell the launcher that the player follows a current invitation: `invited` answers for it then. */
int openrac_social_open(const char* note_id) {
    return change("open", note_id, "");
}

/* Start a clan with a name and up to five tag characters. */
int openrac_social_clan_create(const char* name, const char* tag) {
    return change("clan", name, tag);
}

/* Invite a new clan member. */
int openrac_social_clan_invite(const char* name_or_key) {
    return change("clanInvite", name_or_key, "");
}

/* Withdraw a clan invitation. */
int openrac_social_clan_withdraw(const char* key) {
    return change("withdraw", key, "");
}

/* Leave the clan. The next member succeeds a departing leader. */
int openrac_social_clan_leave(void) {
    return change("leave", "", "");
}

/* Remove a member as the clan leader. */
int openrac_social_clan_remove(const char* key) {
    return change("kick", key, "");
}

/* Hand leadership to another member. */
int openrac_social_clan_promote(const char* key) {
    return change("leader", key, "");
}

/* Disband the current clan as its leader. */
int openrac_social_clan_disband(void) {
    return change("disband", "", "");
}

/* Add or move a favourite server to the top. */
int openrac_social_favourite(const char* address) {
    return change("favourite", address, "");
}

/* Remove a favourite server. */
int openrac_social_unfavourite(const char* address) {
    return change("forget", address, "");
}

/* Remember a recently played server. */
int openrac_social_recent(const char* address) {
    return change("recent", address, "");
}

/* Remove a recent server. */
int openrac_social_forget_server(const char* address) {
    return change("forgetRecent", address, "");
}

/* Forget shared history for this player. */
int openrac_social_forget_player(const char* key) {
    return change("forgetPlayer", key, "");
}

/* Refresh from the home and publish pending changes. */
int openrac_social_sync(void) {
    return change("refresh", "", "");
}
