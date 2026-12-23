/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Game-thread menu services. An absent callback means this game does not offer that control. */
#pragma once

#include <stdint.h>

#include "openrac/mp_evidence.h"

/* A public account or invitation from the original social pipe. */
typedef struct {
    int32_t id;
    int online;
    char name[32];
} openrac_tab_contact;

/* A missing sample is negative. A certificate digest is separate from the server key. */
typedef struct {
    int server_ms, host_ms, tls, udp, bound, running, relay, healthy, seconds;
    double loss;
    uint64_t received, missing;
    char protocol[24], certificate[65], server_key[65];
} openrac_tab_link;

/* Invitation ids stay on the server that supplied them. */
typedef struct {
    uint64_t id;
    int seconds, players, capacity;
    char name[33], map[32], mode[16];
} openrac_tab_invite;

/* One server report, game or restriction. Never retain a row after the next page request. */
typedef struct {
    int id, reason, players, capacity, seconds, samples, lines, allowed;
    char player[65], author[65], code[7], text[257];
} openrac_tab_case;

/* Each bit in powers is indexed by a player action. Game and server actions are separate. */
enum openrac_tab_operation {
    OPENRAC_TAB_KICK,
    OPENRAC_TAB_MUTE_CHAT,
    OPENRAC_TAB_MUTE_VOICE,
    OPENRAC_TAB_BAN_KEY,
    OPENRAC_TAB_BAN_DEVICE,
    OPENRAC_TAB_BAN_NETWORK,
    OPENRAC_TAB_REPORT,
    OPENRAC_TAB_GRANT,
    OPENRAC_TAB_REVOKE,
    OPENRAC_TAB_RENAME,
    OPENRAC_TAB_TEAM,
    OPENRAC_TAB_BAN_IP
};

enum openrac_tab_page {
    OPENRAC_TAB_REPORTS = 1,
    OPENRAC_TAB_GAMES,
    OPENRAC_TAB_BANS
};

/* What operator_access answers. */
enum openrac_tab_access {
    OPENRAC_TAB_MANAGES = 1,
    OPENRAC_TAB_READS_REPORTS
};

/* All reads and actions run on the game thread. Actions return zero on refusal. */
typedef struct openrac_mp_tab {
    /* Match a staging row to the current room session. Zero means an empty or reserved seat. */
    int32_t (*staging_player)(int row);
    /* Read server and host timings, UDP state, TLS and reconnection status. */
    openrac_tab_link (*connection)(void);
    /* Read the current server's invitations by age. Accept or decline a stable invitation id. */
    int (*invitation)(int index, openrac_tab_invite* out);
    int (*answer)(uint64_t id, int accept);
    /* Read up to 32 friends, incoming clan invitations or blocked accounts. */
    int (*contacts)(openrac_tab_contact* rows, const char* list);
    /* Refresh suppression after changing account blocks. */
    void (*blocks_changed)(void);
    /* Read or step through all choices on the list or hosting page. */
    int (*count)(int host);
    const char* (*name)(int host, int row);
    int (*choice)(int host, int row);
    const char* (*value)(int host, int row, int choice);
    int (*step)(int host, int row, int by);
    /* Report with recent receipts and observations. Sharing with the issuer requires opt-in. */
    const char* (*reason)(int category);
    const char* (*issuer)(void);
    int (*report)(int32_t session, int category, const char* note, int share);
    /* Read the permitted actions for this target and the server's duration choices in minutes. */
    unsigned (*powers)(int32_t session);
    int (*game_mutes)(void);
    int (*length)(int index, const char** label);
    const char* (*ip_warning)(void);
    /* Send a permitted action with its duration, team if changing sides and a reason. */
    int (*moderate)(int32_t session, int operation, int minutes, int team, const char* reason);
    /* OPENRAC_TAB_MANAGES reads the server-wide queues and acts on an entry by stable id or game
     * code. OPENRAC_TAB_READS_REPORTS only reads the pending reports. Zero hides them all. */
    int (*operator_access)(void);
    int (*ask)(int list, int page);
    int (*total)(int list, int* page, int* more);
    int (*item)(int list, int index, openrac_tab_case* out);
    /* Ask for one report. Read its evidence until the next request or role change. */
    int (*evidence)(int id);
    const openrac_report_detail* (*detail)(int id);
    int (*review)(int id, int accept);
    int (*edit)(int id, int minutes, const char* reason);
    int (*lift)(int id, const char* reason);
    int (*close)(const char* code, const char* reason);
    int (*broadcast)(const char* text);
} openrac_mp_tab;
