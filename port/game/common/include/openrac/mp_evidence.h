/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * One verified report in game units. Ages run backwards from submission in milliseconds.
 */
#pragma once

#include <stdint.h>

/* A player observation can raise several checks. Missing health is separate from zero HP. */
typedef struct {
    int age_ms, has_health;
    float x, y, z, health;
    int weapon, vehicle, context, flags, ammo_mask, interval_ms, damage, damage_weapon;
} openrac_report_sample;

/* Sender ids belong to the reported session. A server review has no observer. */
typedef struct {
    int id, count, samples, slot, traffic;
    int32_t observer, subject, generation;
    uint16_t traffic_ms[64];
    int32_t sender[20], chat_ms[20];
    char chat[20][129];
    openrac_report_sample state[60];
} openrac_report_detail;
