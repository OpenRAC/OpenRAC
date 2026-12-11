/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The bolt pickup limit a level's copy of moby_spawn_bolt_pickups forms (bolt_limit.c). */
#ifndef OPENRAC_RAC2_BOLT_LIMIT_H
#define OPENRAC_RAC2_BOLT_LIMIT_H

#include <stdint.h>

/* lui v1 and addiu s3,v1, without their immediates. */
#define RAC2_LUI_V1 0x3C030000u
#define RAC2_ADDIU_S3_V1 0x24730000u
#define RAC2_OPCODE_MASK 0xFFFF0000u
#define RAC2_IMMEDIATE_MASK 0xFFFFu

/* The limit the pair `hi`, `lo` forms (lui v1 then addiu s3,v1, whose immediate is signed), or 0
 * where the words are not that pair. */
static inline int rac2_bolt_limit_formed(uint32_t hi, uint32_t lo) {
    /* Only the lui and addiu on the limit's registers form it. */
    if ((hi & RAC2_OPCODE_MASK) != RAC2_LUI_V1 || (lo & RAC2_OPCODE_MASK) != RAC2_ADDIU_S3_V1) {
        return 0;
    }

    const uint32_t low = (uint32_t)(int32_t)(int16_t)(lo & RAC2_IMMEDIATE_MASK);

    return (int)(((hi & RAC2_IMMEDIATE_MASK) << 16) + low);
}

#endif
