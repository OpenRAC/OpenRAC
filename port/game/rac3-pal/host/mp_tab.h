/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors */
#pragma once

#include "openrac/mp_tab.h"

/* Return the menu services available for this session, including legacy server support. */
const openrac_mp_tab* mp_tab_services(void);
