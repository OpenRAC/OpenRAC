/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Public launcher data. Call on the game thread. Setters return 1 after
 * acknowledgement and refresh the local snapshot. Guests return 0. */
#ifndef OPENRAC_SOCIAL_H
#define OPENRAC_SOCIAL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Keys and note ids are lowercase hex. Tags are the four uppercase key digits. */
typedef struct {
    char key[65], name[17], tag[5];
    uint32_t account; /* Zero for an unnamed account or scoped guest. */
} openrac_social_person;

/* Times are Unix seconds. A zero seen time means private or unknown. */
typedef struct {
    openrac_social_person player;
    uint64_t seen;
    int verified, online, joinable;
    int platform, input; /* Same values as the game card, -1 for hidden or unknown. */
    char presence[41], server[261], label[17];
} openrac_social_friend;

/* The inbox covers friend requests, game invitations and clan invitations. */
enum openrac_social_kind {
    OPENRAC_SOCIAL_FRIEND = 1,
    OPENRAC_SOCIAL_GAME,
    OPENRAC_SOCIAL_CLAN
};

/* A game invitation names a server and optional code. A clan invite names the clan. */
typedef struct {
    openrac_social_person from;
    uint64_t expires;
    int kind;
    char id[65], target[261], code[7];
} openrac_social_note;

/* Each match is counted once. A shared win requires both players on the winning team. */
typedef struct {
    char key[65], name[33], map[33];
    uint64_t played;
    uint32_t games, wins;
} openrac_social_history;

/* Empty name means no membership. Only the leader can change other members. */
typedef struct {
    char name[17], tag[6], message[200], leader[65];
    uint32_t message_id;
    int member_count, invited_count;
    openrac_social_person members[16], invited[16];
} openrac_social_clan;

/* The device label is a short public key prefix. */
typedef struct {
    char label[13];
    int current;
} openrac_social_device;

/* Gain is a percentage from 0 through 200. Mute preserves gain. */
typedef struct {
    char key[65];
    int volume, muted;
} openrac_social_voice;

/* Recovery words are set up for every player key. The wait times are Unix seconds. */
typedef struct {
    char key[65], name[17], tag[5];
    int invisible, backup, locked, trustees;
    uint64_t ready, blocked_until, recovered, now;
    int device_count, friend_count, outgoing_count, block_count, inbox_count;
    int player_count, favourite_count, recent_count, voice_count;
    openrac_social_device devices[16];
    openrac_social_friend friends[32];
    openrac_social_person outgoing[16], blocks[64];
    openrac_social_note inbox[16];
    openrac_social_clan clan;
    openrac_social_history players[32];
    char favourites[32][261], recent[32][261];
    openrac_social_voice voices[64];
} openrac_social_profile;

/* Copy the launcher's latest snapshot. No hub connection is needed. */
int openrac_social_refresh(void);
/* Read the last complete snapshot, or NULL before the first successful refresh. */
const openrac_social_profile* openrac_social_read(void);
/* Forget the current snapshot and any session bindings on logout. */
void openrac_social_clear(void);
/* Forget session keys on disconnect or a full roster replacement. */
void openrac_social_reset_peers(void);
/* Record a validated public key from the server roles roster. */
void openrac_social_bind(int32_t session, const char* key);
/* Resolve a live session to a key, or the empty string if no key was supplied. */
const char* openrac_social_key(int32_t session);
/* Return 1 if this exact player key is blocked. */
int openrac_social_blocked(const char* key);
/* Find a saved voice setting. NULL means 100 percent and unmuted. */
const openrac_social_voice* openrac_social_settings(const char* key);
/* Save a player's voice volume and mute together. */
int openrac_social_set_voice(const char* key, int volume, int muted);
/* Change visibility. Invisible also clears the presence lease. */
int openrac_social_invisible(int enabled);
/* Publish a clan message against the displayed message revision, or clear it with empty text. */
int openrac_social_clan_message(const char* text, uint32_t message_id);
/* Supply current activity for the next visible poll. A hidden card uses -1 for both enums. */
int openrac_social_activity(
    const char* text, const char* server, int joinable, int platform, int input, const char* label
);
/* Ask a player by name or public key. */
int openrac_social_add(const char* name_or_key);
/* Accept a friend request or clan invitation by its full inbox id. */
int openrac_social_accept(const char* note_id);
/* Dismiss an incoming invitation or request. */
int openrac_social_decline(const char* note_id);
/* Remove a friend or cancel a sent request. */
int openrac_social_remove(const char* key);
/* Block a player across games and remove any friendship. */
int openrac_social_block(const char* name_or_key);
/* Lift a block without sending a request. */
int openrac_social_unblock(const char* key);
/* Invite a friend to a server with an optional six-character room code after a space. */
int openrac_social_invite(const char* key, const char* location);
/* Tell the launcher that the player follows a current invitation: `invited` answers for it then. */
int openrac_social_open(const char* note_id);
/* Start a clan with a name and up to five tag characters. */
int openrac_social_clan_create(const char* name, const char* tag);
/* Invite a new clan member. */
int openrac_social_clan_invite(const char* name_or_key);
/* Withdraw a clan invitation. */
int openrac_social_clan_withdraw(const char* key);
/* Leave the clan. The next member succeeds a departing leader. */
int openrac_social_clan_leave(void);
/* Remove a member as the clan leader. */
int openrac_social_clan_remove(const char* key);
/* Hand leadership to another member. */
int openrac_social_clan_promote(const char* key);
/* Disband the current clan as its leader. */
int openrac_social_clan_disband(void);
/* Add or move a favourite server to the top. */
int openrac_social_favourite(const char* address);
/* Remove a favourite server. */
int openrac_social_unfavourite(const char* address);
/* Remember a recently played server. */
int openrac_social_recent(const char* address);
/* Remove a recent server. */
int openrac_social_forget_server(const char* address);
/* Forget shared history for this player. */
int openrac_social_forget_player(const char* key);
/* Refresh from the home and publish pending changes. */
int openrac_social_sync(void);

#ifdef __cplusplus
}
#endif
#endif
