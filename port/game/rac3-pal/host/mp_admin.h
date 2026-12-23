/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Local player's view of server moderation. The game thread owns every returned pointer.
 */
#ifndef OPENRAC_RAC3_MP_ADMIN_H
#define OPENRAC_RAC3_MP_ADMIN_H

#include <stdint.h>

#include "openrac/mp_evidence.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Role and operation numbers come from the game server. A power uses bit 1u << operation. */
enum {
    MP_PLAYER,
    MP_HOST,
    MP_CREATOR,
    MP_ADMIN,
    MP_OWNER,
    MP_MODERATOR /* Appointed on the website. Ranks above a creator and below an admin. */
};

enum {
    MP_KICK,
    MP_MUTE_CHAT,
    MP_MUTE_VOICE,
    MP_BAN_KEY,
    MP_BAN_DEVICE,
    MP_BAN_NETWORK,
    MP_REPORT,
    MP_GRANT,
    MP_REVOKE,
    MP_RENAME,
    MP_TEAM,
    MP_BAN_IP,
    MP_CLOSE
};

/* One reason per report. A note is optional and limited to 256 UTF-8 bytes. */
enum {
    MP_CHEATING,
    MP_HARASSMENT,
    MP_BAD_NAME,
    MP_SPAM,
    MP_IDLE,
    MP_OTHER,
    MP_REASON_COUNT
};

/* Page numbers start at zero. */
enum {
    MP_REPORTS = 1,
    MP_GAMES,
    MP_BANS,
    MP_PAGE_SIZE = 16
};

/* One row of a report, open game or ban page. Access only the fields for its page. */
typedef struct {
    int id, kind, seconds, allowed, reason, accuracy, lines, samples, players, capacity;
    char player[65], author[65], code[7], text[257];
} mp_admin_row;

/* The same read-only evidence backs the Tab and the room's admin controls. */
typedef openrac_report_detail mp_report_detail;

/* Seconds count down from receipt. -1 means the whole game or forever, according to game_only. */
typedef struct {
    int kind, seconds, game_only, closing;
    char action[64], author[65], reason[129], appeal[257], domain[257];
} mp_sanction;

/* Read the server badge for a roster session, including the local player. */
int mp_admin_role(int32_t session);
/* Read the server's current permissions for a target. Zero hides all actions. */
unsigned mp_admin_powers(int32_t session);
/* Read the local role, or MP_PLAYER before the secure roster arrives. */
int mp_admin_self(void);
/* Admins and the owner run the server's pages. The numbers do not follow the ranks. */
int mp_admin_manages(int role);
/* Those and moderators read pending reports. */
int mp_admin_reviews(int role);
/* The longest restriction the local role may give in minutes. Zero means any length. */
int mp_admin_limit(void);
/* A creator's chat and voice mutes end with the game, even for an admin. Hide duration here. */
int mp_admin_game_mutes(void);
/* Read one ready reason. Returns NULL past the end. */
const char* mp_admin_reason(int index);
/* Read a duration the local role may give, in minutes, and its short label. Zero means forever and
 * -1 ends the list. */
int mp_admin_length(int index, const char** label);
/* Show this warning before a shared-address ban. */
const char* mp_admin_ip_warning(void);
/* Move a console to side 0 or 1 during staging. */
int mp_admin_team(int32_t session, int team, const char* reason);
/* Kick from the game as host or creator, or from the server as admin. */
int mp_admin_kick(int32_t session, int minutes, const char* reason);
/* Mute text. A creator's mute always ends with this game. */
int mp_admin_chat(int32_t session, int minutes, const char* reason);
/* Mute voice separately with the same scope as text. */
int mp_admin_voice(int32_t session, int minutes, const char* reason);
/* Require a new name on the next login. */
int mp_admin_rename(int32_t session, int minutes, const char* reason);
/* Ban by key, device, IPv4 address or network using an MP_BAN_* value. */
int mp_admin_ban(int32_t session, int kind, int minutes, const char* reason);
/* The server operator can grant or remove server admin. */
int mp_admin_grant(int32_t session, int grant, const char* reason);
/* Read the optional report recipient's issuer name, or an empty string. */
const char* mp_report_issuer(void);
/* Send a report with the last displayed messages and available observations. Sharing is opt-in. */
int mp_report_player(int32_t session, int reason, const char* note, int share);
/* Ask for a page of pending reports, open games or active restrictions. */
int mp_admin_ask(int list, int page);
/* Return the latest page's row count, or -1 before a reply. Page and more may be NULL. */
int mp_admin_count(int list, int* page, int* more);
/* Read a row until the next reply or role change. NULL marks the end. */
const mp_admin_row* mp_admin_item(int list, int index);
/* Ask the server for the evidence attached to one pending report. */
int mp_admin_evidence(int id);
/* Read the last matching evidence reply, or NULL while waiting. */
const mp_report_detail* mp_admin_detail(int id);
/* Accept or dismiss a report. Neither choice bans anyone. */
int mp_admin_review(int id, int accept);
/* Set a new duration and reason on a listed ban or mute. */
int mp_admin_edit(int id, int minutes, const char* reason);
/* Lift a listed ban or mute. */
int mp_admin_lift(int id, const char* reason);
/* Close the listed game. */
int mp_admin_close(const char* code, const char* reason);
/* Send everyone a plain server notice. */
int mp_admin_broadcast(const char* text);
/* Read one current or refused-login notice by age, newest first. */
const mp_sanction* mp_notice_sanction(int index);
/* Clear previous notices when the player dismisses them. */
void mp_notice_clear(void);

#ifdef __cplusplus
}
#endif
#endif
