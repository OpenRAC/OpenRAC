/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Native lobby social requests, shared by the two discs. */
#ifndef OPENRAC_RAC3_MP_SOCIAL_H
#define OPENRAC_RAC3_MP_SOCIAL_H

#include "mp_net_internal.h"
#include "openrac/mp_tab.h"

/* Read a complete list of at most 32 contacts. A negative result means the pipe failed. */
int mp_social_rows(openrac_tab_contact* rows, const char* action);

/* Returns whether the social bridge has answered this request. */
int mp_social_request(const lobby_reply* r, const uint8_t* req, size_t size);

#endif
