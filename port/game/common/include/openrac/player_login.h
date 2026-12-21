/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * A login signature from the launcher, or a guest's scoped installation id.
 * No method accepts or returns a player secret. */
#ifndef OPENRAC_PLAYER_LOGIN_H
#define OPENRAC_PLAYER_LOGIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum openrac_login_result {
    OPENRAC_LOGIN_FAILED,
    OPENRAC_LOGIN_PLAYER,
    OPENRAC_LOGIN_GUEST
};

/* Takes one exact-length server challenge. An unavailable signer fails closed. */
enum openrac_login_result openrac_player_answer(
    int hub, const char* challenge, size_t length, char* answer, size_t capacity
);

/* Reads or writes this device's 256 cosmetic profile bytes. Returns 1 on success,
 * 0 for a missing profile and -1 if the launcher cannot service the request. */
int openrac_player_career(uint8_t* bytes, int write);

/* Keeps an opaque signed receipt in the player's card folder. */
int openrac_player_result(const uint8_t* data, size_t size);
/* A bounded social command on the inherited login pipe. Returns 0 for a guest,
 * a refusal or an unavailable launcher. A success may have an empty payload. */
int openrac_player_social(const char* command, char* answer, size_t capacity);

/* Asks the launcher for consent to close the previous game on this server. */
void openrac_player_conflict(void);

#ifdef __cplusplus
}
#endif

#endif
