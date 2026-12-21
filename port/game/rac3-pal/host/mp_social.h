/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Native lobby social requests, shared by the two discs. */
#ifndef OPENRAC_RAC3_MP_SOCIAL_H
#define OPENRAC_RAC3_MP_SOCIAL_H

#include "mp_net_internal.h"

#define MP_SOCIAL_MOCK_ID 0x7000

/* Returns whether the social bridge has answered this request. */
int mp_social_request(const lobby_reply* r, const uint8_t* req, size_t size);

#endif
