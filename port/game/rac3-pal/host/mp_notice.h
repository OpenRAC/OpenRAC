/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * RAC3 operator notices (EXT_NOTICES): what the link reads and the game's message box shows.
 */
#ifndef OPENRAC_RAC3_MP_NOTICE_H
#define OPENRAC_RAC3_MP_NOTICE_H

/* A structured NOTICE's kind. The text is at most 256 characters (1024 UTF-8 bytes); its action is
 * empty or "server:" and a key of 1 to 24 of [a-z0-9_]. */
enum {
    NOTICE_INFO,
    NOTICE_WARNING,
    NOTICE_MAINTENANCE
};

#define NOTICE_TEXT_BYTES 1024
#define NOTICE_ACTION_KEY 24

/* mp_ui_notices.c: an operator's notice of `kind` (NOTICE_*), with the server key of the action the player
 * may choose ("" none). The action is only sent if the player chooses it in the box. */
void rac3_mp_ui_server_notice(const char* text, int kind, const char* action);

#endif
