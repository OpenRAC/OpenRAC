/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Named city rooms. All views last until the next game thread pump.
 */
#ifndef OPENRAC_RAC3_MP_ROOMS_H
#define OPENRAC_RAC3_MP_ROOMS_H

#include <stdint.h>

struct openrac_chat_line;
struct openrac_chat_member;

/* Room indices are stable on one connection. Each room takes 64 players. */
typedef struct {
    char name[49];
    int players;
} mp_room_row;

/* The last accepted room list, including any count updates. */
typedef struct {
    int count, selected;
    mp_room_row rows[32];
    const char* notice;
} mp_room_list;

/* Count zero means the server has no named rooms or the list is still loading. */
const mp_room_list* mp_rooms(void);
/* Ask to switch. The selected index only changes on server confirmation. */
int mp_room_join(int index);
/* The current roster includes public cards, account ids, mutes and speaking state. */
const struct openrac_chat_member* mp_room_players(int* count);
/* Return a public player key, or the empty string for a guest or missing peer. */
const char* mp_room_key(int32_t session);
/* Return the current room's lines, including local joins and leaves, oldest first. */
const struct openrac_chat_line* mp_room_lines(int* count);
/* Hold to transmit flat lobby audio. Release on blur or when closing the screen. */
void mp_room_talk(int held);
/* Send private text to another session, including players outside the roster. */
int mp_whisper(int32_t session, const char* text);
/* Channel 3 is private. Each line carries both the sender and destination. */
const struct openrac_chat_line* mp_whispers(int* count);
/* Attach up to twenty recent receipts from this player to a report. */
int mp_room_report(int32_t session, const char* reason);
/* Refresh friends and blocks after a change made through the launcher pipe. */
void mp_room_refresh(void);
/* Set a local contact block. Use the account when known, otherwise the guest session. */
int mp_room_block(int32_t session, uint64_t account, int blocked);
/* Test a verified account against the launcher's friends. */
int mp_room_friend(uint64_t account);

#endif
