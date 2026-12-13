/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Deadlocked NTSC-U on-demand VU0 microcode blocks (Round 2 / Thing 2):
 *   - 0x00117A60 -> VU 0x0A40..0x0B10 (entries 0xA40, 0xAA8)
 *   - 0x001170D0 -> VU 0x0000..0x0978 (entries 0x0, 0xB0, 0xF0, 0x738, 0x858)
 *   - 0x00100080 -> VU 0x0000..0x0A40 (entries 0x0 coroutine, 0x888, 0x908, 0x968)
 */

#include <stdint.h>
#include <string.h>

#include "openrac/ee.h"
#include "openrac/ps2float.h"

/* VU0 lane masks match the upper-instruction destination field (x=8..w=1). */
enum {
    W = 1,
    Z = 2,
    Y = 4,
    X = 8,
    XY = X | Y,
    XZ = X | Z,
    XYZ = X | Y | Z,
    XYZW = X | Y | Z | W,
    ACC = 32
};

enum vu_op {
    VU_ADD,
    VU_SUB,
    VU_MUL,
    VU_MADD,
    VU_MSUB
};

/* Active microcode block uploaded via VIF0 to VU0 0x0000. */
enum rac4_vu0_block_id {
    RAC4_VU0_BLOCK_1170D0 = 0x001170D0u,
    RAC4_VU0_BLOCK_100080 = 0x00100080u,
    RAC4_VU0_BLOCK_100AE0 = 0x00100AE0u,
    RAC4_VU0_BLOCK_115B50 = 0x00115B50u
};

static const float vf0[4] = {0.0f, 0.0f, 0.0f, 1.0f};
static uint32_t g_active_vu0_block = RAC4_VU0_BLOCK_1170D0;
static uint32_t g_vu0_100080_wait_pc = 0u;
static uint32_t g_vu0_vi27 = 0u;

static void vu_set_dest(
    openrac_vu0_state* vu, unsigned dest, unsigned mask, const float result[4]
) {
    /* Register 0 is the constant vf0 and is never written, so a destination of 0 only updates
     * the flags. */
    if (!dest) {
        return;
    }

    float* out = (dest == ACC) ? vu->acc : vu->vf[dest];

    /* Write the result back one lane at a time. */
    for (int lane = 0; lane < 4; ++lane) {
        /* Only a lane the mask selects is overwritten; the other lanes keep their value. */
        if (mask & (X >> lane)) {
            out[lane] = result[lane];
        }
    }
}

static void vu_fmac(
    openrac_vu0_state* vu,
    unsigned dest,
    unsigned mask,
    unsigned source,
    const float right[4],
    enum vu_op op
) {
    const float* left = source ? vu->vf[source] : vf0;
    float result[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    uint32_t mac = 0;

    /* Each of the four lanes (x, y, z, w) is computed on its own, and its MAC flag bits are ORed
     * into mac. */
    for (int lane = 0; lane < 4; ++lane) {
        /* A lane the destination mask does not select computes nothing and adds no MAC bits. */
        if (!(mask & (X >> lane))) {
            continue;
        }

        const float a = left[lane];
        const float b = right[lane];

        /* Pick the lane arithmetic: ADD, SUB and MUL combine the two inputs, MADD and MSUB add
         * or subtract their product from ACC. */
        switch (op) {
            case VU_ADD:
                result[lane] = openrac_ps2_add(a, b);
                break;
            case VU_SUB:
                result[lane] = openrac_ps2_sub(a, b);
                break;
            case VU_MUL:
                result[lane] = openrac_ps2_mul(a, b);
                break;
            case VU_MADD:
                result[lane] = openrac_ps2_add(vu->acc[lane], openrac_ps2_mul(a, b));
                break;
            case VU_MSUB:
                result[lane] = openrac_ps2_sub(vu->acc[lane], openrac_ps2_mul(a, b));
                break;
        }

        mac |= openrac_vu0_mac(result[lane], lane);
    }

    vu_set_dest(vu, dest, mask, result);
    openrac_vu0_set_mac(vu, mac);
}

static void vu_broadcast(
    openrac_vu0_state* vu,
    unsigned dest,
    unsigned mask,
    unsigned source,
    float scalar,
    enum vu_op op
) {
    const float right[4] = {scalar, scalar, scalar, scalar};

    vu_fmac(vu, dest, mask, source, right, op);
}

static void vu_opmula(openrac_vu0_state* vu, unsigned fs, unsigned ft) {
    const float* left = fs ? vu->vf[fs] : vf0;
    const float* right = ft ? vu->vf[ft] : vf0;
    const float x = openrac_ps2_mul(left[1], right[2]);
    const float y = openrac_ps2_mul(left[2], right[0]);
    const float z = openrac_ps2_mul(left[0], right[1]);

    vu->acc[0] = x;
    vu->acc[1] = y;
    vu->acc[2] = z;
    openrac_vu0_set_mac(vu, openrac_vu0_mac(x, 0) | openrac_vu0_mac(y, 1) | openrac_vu0_mac(z, 2));
}

static void vu_max(openrac_vu0_state* vu, unsigned dest, unsigned mask, unsigned fs, unsigned ft) {
    const float* left = fs ? vu->vf[fs] : vf0;
    const float* right = ft ? vu->vf[ft] : vf0;
    float result[4] = {0.0f, 0.0f, 0.0f, 0.0f};

    /* Each lane takes the right input when the left one compares less, otherwise the left one:
     * the larger of the two. */
    for (int lane = 0; lane < 4; ++lane) {
        /* Only the lanes the mask selects are computed; vu_set_dest writes just those. */
        if (mask & (X >> lane)) {
            result[lane] = openrac_ps2_lt(left[lane], right[lane]) ? right[lane] : left[lane];
        }
    }

    vu_set_dest(vu, dest, mask, result);
}

static void vu_max_scalar(
    openrac_vu0_state* vu, unsigned dest, unsigned mask, unsigned fs, float scalar
) {
    const float* left = fs ? vu->vf[fs] : vf0;
    float result[4] = {0.0f, 0.0f, 0.0f, 0.0f};

    /* Each lane takes the scalar when the lane compares less than it, otherwise keeps the lane:
     * the larger of the two. */
    for (int lane = 0; lane < 4; ++lane) {
        /* Only the lanes the mask selects are computed; vu_set_dest writes just those. */
        if (mask & (X >> lane)) {
            result[lane] = openrac_ps2_lt(left[lane], scalar) ? scalar : left[lane];
        }
    }

    vu_set_dest(vu, dest, mask, result);
}

static void vu_mini_scalar(
    openrac_vu0_state* vu, unsigned dest, unsigned mask, unsigned fs, float scalar
) {
    const float* left = fs ? vu->vf[fs] : vf0;
    float result[4] = {0.0f, 0.0f, 0.0f, 0.0f};

    /* Each lane takes the scalar when the lane compares greater than it, otherwise keeps the
     * lane: the smaller of the two. */
    for (int lane = 0; lane < 4; ++lane) {
        /* Only the lanes the mask selects are computed; vu_set_dest writes just those. */
        if (mask & (X >> lane)) {
            result[lane] = openrac_ps2_gt(left[lane], scalar) ? scalar : left[lane];
        }
    }

    vu_set_dest(vu, dest, mask, result);
}

static void vu_mfir(openrac_vu0_state* vu, unsigned ft, unsigned mask, unsigned vi_src) {
    /* Register 0 is the constant vf0 and is never written. */
    if (!ft) {
        return;
    }

    const int32_t sval = (int32_t)(int16_t)(vu->vi[vi_src] & 0xFFFFu);

    /* Each selected lane receives the integer register sign-extended from its low 16 bits, as a
     * raw bit pattern. */
    for (int lane = 0; lane < 4; ++lane) {
        /* Only a lane the mask selects is written. */
        if (mask & (X >> lane)) {
            memcpy(&vu->vf[ft][lane], &sval, sizeof(sval));
        }
    }
}

static uint32_t vu_ilw_w(uint32_t slot) {
    const uint32_t* src = (const uint32_t*)G(openrac_vu0_addr(slot));

    return src[3] & 0xFFFFu;
}

static void vu_move(openrac_vu0_state* vu, unsigned dest, unsigned mask, unsigned fs) {
    /* Register 0 is the constant vf0 and is never written. */
    if (!dest) {
        return;
    }

    const float* src = fs ? vu->vf[fs] : vf0;

    /* Each selected lane is copied bit for bit, with no float arithmetic on it. */
    for (int lane = 0; lane < 4; ++lane) {
        /* Only a lane the mask selects is written. */
        if (mask & (X >> lane)) {
            memcpy(&vu->vf[dest][lane], &src[lane], sizeof(float));
        }
    }
}

static void vu_itof(
    openrac_vu0_state* vu, unsigned dest, unsigned mask, unsigned fs, unsigned frac_bits
) {
    /* Register 0 is the constant vf0 and is never written. */
    if (!dest) {
        return;
    }

    const float* src = fs ? vu->vf[fs] : vf0;
    const float scale = frac_bits ? openrac_ee_f((127u - frac_bits) << 23) : 1.0f;

    /* Each selected lane is converted from a 32 bit integer to a float. */
    for (int lane = 0; lane < 4; ++lane) {
        /* A lane the mask does not select keeps its old value in the destination. */
        if (!(mask & (X >> lane))) {
            continue;
        }

        uint32_t bits = 0;

        memcpy(&bits, &src[lane], sizeof(bits));
        float f = openrac_ps2_itof(bits);

        /* A nonzero frac_bits is the fixed point form: the converted value is scaled by
         * 2^-frac_bits. */
        if (frac_bits) {
            f = openrac_ps2_mul(f, scale);
        }

        vu->vf[dest][lane] = f;
    }
}

static void vu_ftoi(
    openrac_vu0_state* vu, unsigned dest, unsigned mask, unsigned fs, unsigned frac_bits
) {
    /* Register 0 is the constant vf0 and is never written. */
    if (!dest) {
        return;
    }

    const float* src = fs ? vu->vf[fs] : vf0;
    const float scale = frac_bits ? openrac_ee_f((127u + frac_bits) << 23) : 1.0f;

    /* Each selected lane is converted from a float to a 32 bit integer, scaled by 2^frac_bits
     * first in the fixed point forms. */
    for (int lane = 0; lane < 4; ++lane) {
        /* A lane the mask does not select keeps its old value in the destination. */
        if (!(mask & (X >> lane))) {
            continue;
        }

        float v = frac_bits ? openrac_ps2_mul(src[lane], scale) : src[lane];
        const uint32_t bits = openrac_ps2_ftoi(v);

        memcpy(&vu->vf[dest][lane], &bits, sizeof(bits));
    }
}

static void vu_mtir(openrac_vu0_state* vu, unsigned vi_dst, unsigned fs, unsigned lane) {
    /* Integer register 0 always reads as 0 and is never written. */
    if (!vi_dst) {
        return;
    }

    const float* src = fs ? vu->vf[fs] : vf0;
    uint32_t bits = 0;

    memcpy(&bits, &src[lane], sizeof(bits));
    vu->vi[vi_dst] = bits & 0xFFFFu;
}

static void vu_lq_slot(openrac_vu0_state* vu, unsigned ft, unsigned mask, uint32_t slot) {
    /* Register 0 is the constant vf0 and is never written. */
    if (!ft) {
        return;
    }

    const float* src = (const float*)G(openrac_vu0_addr(slot));

    /* Each selected lane is loaded from the same lane of the slot. */
    for (int lane = 0; lane < 4; ++lane) {
        /* Only a lane the mask selects is written. */
        if (mask & (X >> lane)) {
            memcpy(&vu->vf[ft][lane], &src[lane], sizeof(float));
        }
    }
}

static void vu_sq_slot(openrac_vu0_state* vu, unsigned fs, unsigned mask, uint32_t slot) {
    const float* src = fs ? vu->vf[fs] : vf0;
    float* dst = (float*)G(openrac_vu0_addr(slot));

    /* Each selected lane is stored to the same lane of the slot. */
    for (int lane = 0; lane < 4; ++lane) {
        /* Only a lane the mask selects is stored. */
        if (mask & (X >> lane)) {
            memcpy(&dst[lane], &src[lane], sizeof(float));
        }
    }
}

static void vu_set_vi(openrac_vu0_state* vu, unsigned vi_dst, uint32_t val) {
    /* Integer register 0 always reads as 0 and is never written; the others keep the low 16
     * bits. */
    if (vi_dst) {
        vu->vi[vi_dst] = val & 0xFFFFu;
    }
}

static void vu_div(openrac_vu0_state* vu, float s, float t) {
    vu->q = openrac_ps2_div(s, t);
    openrac_vu0_set_div(vu, 0, s, t);
}

static void vu_rsqrt(openrac_vu0_state* vu, float s, float t) {
    vu->q = openrac_ps2_rsqrt(s, t);
    openrac_vu0_set_div(vu, 2, s, t);
}

/* ============================================================================
 * Block 1: EE 0x00117A60 -> VU0 0x0A40..0x0B10
 * Callers: func_0046E2F0 (vcallms 0xA40, vcallms 0xAA8)
 * ============================================================================ */

static void vu_m43_basis(openrac_vu0_state* vu, unsigned left0, unsigned right0, unsigned out0) {
    /* One output column per pass: the three right rows weighted by that column of the three left
     * rows, a 3x3 matrix product. The translation column follows the loop. */
    for (unsigned col = 0; col < 3; ++col) {
        vu_broadcast(vu, ACC, XYZW, right0 + 0, vu->vf[left0 + 0][col], VU_MUL);
        vu_broadcast(vu, ACC, XYZW, right0 + 1, vu->vf[left0 + 1][col], VU_MADD);
        vu_broadcast(vu, out0 + col, XYZW, right0 + 2, vu->vf[left0 + 2][col], VU_MADD);
    }

    vu_broadcast(vu, ACC, XYZW, right0 + 0, vu->vf[left0 + 0][3], VU_MUL);
    vu_broadcast(vu, ACC, XYZW, right0 + 1, vu->vf[left0 + 1][3], VU_MADD);
    vu_broadcast(vu, ACC, XYZW, right0 + 2, vu->vf[left0 + 2][3], VU_MADD);
    vu_broadcast(vu, out0 + 3, XYZW, right0 + 3, vf0[3], VU_MADD);
}

/* 0xA40: vf20..vf23 = affine(vf1..vf3) * (vf5..vf8). */
void rac4_vu0_a40_basis(void) {
    vu_m43_basis(OPENRAC_VU0, 1, 5, 20);
}

/* 0xAA8: vf24..vf27 = affine(vf11..vf13) * (vf15..vf18). */
void rac4_vu0_aa8_basis(void) {
    vu_m43_basis(OPENRAC_VU0, 11, 15, 24);
}

/* ============================================================================
 * Block 2 (Priority 1 entries): EE 0x001170D0 -> VU0 0x0000..0x0978
 * Callers: func_0046E088 (0x0, 0xB0, 0xF0), func_0046E0E0 (0x738, 0x858)
 * ============================================================================ */

/* 0x0000 (block 0x001170D0): Save vf16..vf23 to slots 187..215 (step 4) and
 * vf1..vf14 to slots 131..183 (step 4). Note [E] is at 0x00A0 with 0x00A8 delay slot. */
void rac4_vu0_1170d0_save_all(void) {
    openrac_vu0_state* vu = OPENRAC_VU0;

    /* Registers vf16..vf23 go to slots 187..215, one slot every 4. */
    for (unsigned i = 0; i < 8; ++i) {
        vu_sq_slot(vu, 16u + i, XYZW, 187u + i * 4u);
    }

    /* Registers vf1..vf14 go to slots 131..183, one slot every 4. */
    for (unsigned i = 0; i < 14; ++i) {
        vu_sq_slot(vu, 1u + i, XYZW, 131u + i * 4u);
    }
}

/* 0x00B0 (block 0x001170D0): Restore vf16..vf23 from slots 187..215 (step 4). */
void rac4_vu0_b0_restore_vf16_vf23(void) {
    openrac_vu0_state* vu = OPENRAC_VU0;

    /* Registers vf16..vf23 come back from slots 187..215, one slot every 4. */
    for (unsigned i = 0; i < 8; ++i) {
        vu_lq_slot(vu, 16u + i, XYZW, 187u + i * 4u);
    }
}

/* 0x00F0 (block 0x001170D0): Restore vf1..vf14 from slots 131..183 (step 4). */
void rac4_vu0_f0_restore_vf1_vf14(void) {
    openrac_vu0_state* vu = OPENRAC_VU0;

    /* Registers vf1..vf14 come back from slots 131..183, one slot every 4. */
    for (unsigned i = 0; i < 14; ++i) {
        vu_lq_slot(vu, 1u + i, XYZW, 131u + i * 4u);
    }
}

/* Shared core for 0x738 and 0x858 (block 0x001170D0): quaternion-to-basis + scale + pivot. */
static void vu_1170d0_quat_xform(
    openrac_vu0_state* vu,
    unsigned q_reg,
    unsigned s_reg,
    unsigned t_reg,
    unsigned flag_reg,
    unsigned sq_reg,
    unsigned diff_reg,
    unsigned sum_reg,
    unsigned den_reg,
    unsigned alt_base,
    unsigned cur_base,
    unsigned out_alt
) {
    vu_fmac(vu, sq_reg, XYZW, q_reg, vu->vf[q_reg], VU_MUL);
    vu_mtir(vu, 1, flag_reg, 3);
    vu_opmula(vu, q_reg, q_reg);
    vu_set_vi(vu, 7, 0x7Fu);
    vu_broadcast(vu, diff_reg, XYZW, q_reg, vu->vf[q_reg][3], VU_MSUB);
    vu_set_vi(vu, 1, vu->vi[1] & vu->vi[7]);
    vu_broadcast(vu, sum_reg, XYZW, q_reg, vu->vf[q_reg][3], VU_MADD);

    const int match = (vu->vi[1] == vu->vi[2]);

    vu_broadcast(vu, ACC, XYZW, 25, vu->vf[sq_reg][0], VU_MUL);
    vu_set_vi(vu, 2, vu->vi[2] + 1u);
    vu_broadcast(vu, ACC, XYZW, 26, vu->vf[sq_reg][1], VU_MADD);

    /* When vi1 equals vi2, register 1 of the current bank is replaced by the same register of
     * the alternate bank. */
    if (match) {
        vu_move(vu, cur_base + 1, XYZW, alt_base + 1);
    }

    vu_broadcast(vu, ACC, XYZW, 27, vu->vf[sq_reg][2], VU_MADD);

    /* When vi1 equals vi2, register 2 of the current bank is replaced by the same register of
     * the alternate bank. */
    if (match) {
        vu_move(vu, cur_base + 2, XYZW, alt_base + 2);
    }

    vu_broadcast(vu, den_reg, XYZW, 28, vu->vf[sq_reg][3], VU_MADD);

    /* When vi1 equals vi2, register 0 of the current bank is replaced by the same register of
     * the alternate bank. */
    if (match) {
        vu_move(vu, cur_base + 0, XYZW, alt_base + 0);
    }

    vu_broadcast(vu, sq_reg, XYZ, s_reg, vu->vf[24][0], VU_MUL);
    vu_broadcast(vu, flag_reg, XYZ, t_reg, vu->vf[24][1], VU_MUL);

    /* When vi1 equals vi2, register 3 of the current bank is replaced by the same register of
     * the alternate bank. */
    if (match) {
        vu_move(vu, cur_base + 3, XYZW, alt_base + 3);
    }

    const unsigned m0 = cur_base + 0;
    const unsigned m1 = cur_base + 1;
    const unsigned m2 = cur_base + 2;
    const unsigned m3 = cur_base + 3;
    const unsigned o0 = q_reg;
    const unsigned o1 = s_reg;
    const unsigned o2 = t_reg;

    /* Snapshot diff/sum/den before o0..o2 overlap in bank A (vf1..3 vs vf4..6) / bank B (vf12..14 vs vf15..17). */
    const float diff[4] =
        {vu->vf[diff_reg][0], vu->vf[diff_reg][1], vu->vf[diff_reg][2], vu->vf[diff_reg][3]};
    const float sum[4] =
        {vu->vf[sum_reg][0], vu->vf[sum_reg][1], vu->vf[sum_reg][2], vu->vf[sum_reg][3]};
    const float den[4] =
        {vu->vf[den_reg][0], vu->vf[den_reg][1], vu->vf[den_reg][2], vu->vf[den_reg][3]};

    vu_broadcast(vu, ACC, XYZW, m1, diff[2], VU_MUL);
    vu_div(vu, vf0[3], den[3]);
    vu_broadcast(vu, ACC, XYZW, m2, sum[1], VU_MADD);
    vu_broadcast(vu, o0, XYZW, m0, den[0], VU_MADD);

    vu_broadcast(vu, ACC, XYZW, m0, sum[2], VU_MUL);
    vu_broadcast(vu, ACC, XYZW, m1, den[1], VU_MADD);
    vu_broadcast(vu, o1, XYZW, m2, diff[0], VU_MADD);

    vu_broadcast(vu, ACC, XYZW, m0, diff[1], VU_MUL);
    vu_broadcast(vu, ACC, XYZW, m1, sum[0], VU_MADD);
    vu_broadcast(vu, o2, XYZW, m2, den[2], VU_MADD);

    vu_broadcast(vu, ACC, XYZW, m0, vu->vf[flag_reg][0], VU_MUL);
    vu_mtir(vu, 1, flag_reg, 3);
    vu_broadcast(vu, ACC, XYZW, m1, vu->vf[flag_reg][1], VU_MADD);
    vu_set_vi(vu, 8, 0x80u);
    vu_broadcast(vu, ACC, XYZW, m2, vu->vf[flag_reg][2], VU_MADD);
    vu_set_vi(vu, 1, vu->vi[1] & vu->vi[8]);

    vu_broadcast(vu, o0, XYZW, o0, vu->q, VU_MUL);
    vu_broadcast(vu, o1, XYZW, o1, vu->q, VU_MUL);
    const int use_alt = (vu->vi[1] == 0);

    vu_broadcast(vu, o2, XYZW, o2, vu->q, VU_MUL);
    vu_broadcast(vu, diff_reg, XYZW, m3, vf0[3], VU_MADD);

    const unsigned dst = use_alt ? out_alt : o0;
    const float sx = vu->vf[sq_reg][0];
    const float sy = vu->vf[sq_reg][1];
    const float sz = vu->vf[sq_reg][2];

    vu_broadcast(vu, dst + 0, XYZW, o0, sx, VU_MUL);
    vu_broadcast(vu, dst + 1, XYZW, o1, sy, VU_MUL);
    vu_broadcast(vu, dst + 2, XYZW, o2, sz, VU_MUL);
}

/* 0x0738 (block 0x001170D0): Bank-A bone transform. */
void rac4_vu0_738_bone_a(void) {
    vu_1170d0_quat_xform(OPENRAC_VU0, 1, 2, 3, 23, 7, 4, 5, 6, 12, 8, 5);
}

/* 0x0858 (block 0x001170D0): Bank-B bone transform. */
void rac4_vu0_858_bone_b(void) {
    vu_1170d0_quat_xform(OPENRAC_VU0, 12, 13, 14, 29, 18, 15, 16, 17, 1, 19, 16);
}

/* Shared keyframe decoder used by 0x160/0x250, 0x330/0x4B0, and 0x620 (block 0x001170D0). */
static void vu_1170d0_unpack_slots(openrac_vu0_state* vu, unsigned r0, unsigned r2) {
    vu_itof(vu, 1, XYZW, r0 + 0, 0);
    vu_itof(vu, 2, XYZW, r0 + 1, 0);
    vu_itof(vu, 3, XYZW, r2 + 0, 0);
    vu_itof(vu, 4, XYZW, r2 + 1, 0);

    vu_broadcast(vu, ACC, XYZW, 1, vu->vf[31][3], VU_MUL);
    vu_broadcast(vu, 5, XYZW, 2, vu->vf[31][0], VU_MADD);
    vu_broadcast(vu, ACC, XYZW, 3, vu->vf[31][3], VU_MUL);
    vu_broadcast(vu, 6, XYZW, 4, vu->vf[31][0], VU_MADD);

    vu_broadcast(vu, 1, XYZW, 30, vu->vf[5][0], VU_ADD);
    vu_broadcast(vu, 2, XYZW, 30, vu->vf[5][1], VU_ADD);
    vu_broadcast(vu, 3, XYZW, 30, vu->vf[5][2], VU_ADD);
    vu_broadcast(vu, 4, XYZW, 30, vu->vf[5][3], VU_ADD);

    vu_set_vi(vu, 9, vu->vi[9] & vu->vi[14]);
    const uint32_t base = vu->vi[9];

    /* The registers vf1..vf4 are stored from slot 128 + base, one slot every 4, wrapping within
     * the 256 slots of the data area. */
    for (unsigned i = 0; i < 4; ++i) {
        vu_sq_slot(vu, 1u + i, XYZW, (128u + base + i * 4u) & 0xFFu);
    }

    vu_broadcast(vu, 1, XYZW, 30, vu->vf[6][0], VU_ADD);
    vu_broadcast(vu, 2, XYZW, 30, vu->vf[6][1], VU_ADD);
    vu_broadcast(vu, 3, XYZW, 30, vu->vf[6][2], VU_ADD);
    vu_broadcast(vu, 4, XYZW, 30, vu->vf[6][3], VU_ADD);

    /* The registers vf1..vf4 are stored from slot 144 + base, one slot every 4, wrapping within
     * the 256 slots of the data area. */
    for (unsigned i = 0; i < 4; ++i) {
        vu_sq_slot(vu, 1u + i, XYZW, (144u + base + i * 4u) & 0xFFu);
    }
}

static void vu_1170d0_load_unpack_indices(openrac_vu0_state* vu, unsigned r0, unsigned r2) {
    vu_mtir(vu, 1, r0, 0);
    vu_mtir(vu, 2, r0, 1);
    vu_mtir(vu, 3, r0, 2);
    vu_mtir(vu, 4, r0, 3);
    vu_mtir(vu, 5, r2, 0);
    vu_mtir(vu, 6, r2, 1);
    vu_mtir(vu, 7, r2, 2);
    vu_mtir(vu, 8, r2, 3);
}

static void vu_1170d0_160_bank(
    openrac_vu0_state* vu, unsigned in_base, unsigned flag_reg, unsigned dst_base
) {
    vu_1170d0_load_unpack_indices(vu, in_base + 0, in_base + 2);
    vu_mtir(vu, 9, in_base + 1, 0);
    vu_mfir(vu, flag_reg, X, 4);
    vu_mfir(vu, flag_reg, Z, 8);
    vu_1170d0_unpack_slots(vu, in_base + 0, in_base + 2);
    vu_itof(vu, flag_reg, XZ, flag_reg, 0);
    vu_broadcast(vu, ACC, XZ, 30, vu->vf[31][1], VU_ADD);
    vu_broadcast(vu, flag_reg, XZ, flag_reg, vu->vf[31][2], VU_MADD);

    /* Lane l of the first output register is loaded from the slot that vi(1 + l) names, one slot
     * per lane. */
    for (unsigned l = 0; l < 4; ++l) {
        vu_lq_slot(vu, dst_base + 0, X >> l, vu->vi[1 + l]);
    }

    /* Lane l of the second output register is loaded from the slot that vi(5 + l) names, one
     * slot per lane. */
    for (unsigned l = 0; l < 4; ++l) {
        vu_lq_slot(vu, dst_base + 1, X >> l, vu->vi[5 + l]);
    }
}

/* 0x0250 (block 0x001170D0): Direct Bank-B animation unpack. */
void rac4_vu0_250_anim_b(void) {
    vu_1170d0_160_bank(OPENRAC_VU0, 20, 26, 24);
}

/* 0x0160 (block 0x001170D0): Unpacks Bank A if (int16)vi13 >= 0, else Bank B; flips vi13. */
void rac4_vu0_160_anim(void) {
    openrac_vu0_state* vu = OPENRAC_VU0;
    const int neg = ((int16_t)(vu->vi[13] & 0xFFFFu)) < 0;

    vu_set_vi(vu, 13, (uint32_t)(-(int32_t)(int16_t)(vu->vi[13] & 0xFFFFu)));

    /* A negative vi13 takes the bank B path and a nonnegative one the bank A path. The test uses
     * vi13 as it was before the negation above. */
    if (neg) {
        rac4_vu0_250_anim_b();
    } else {
        vu_1170d0_160_bank(vu, 10, 16, 14);
    }
}

static void vu_1170d0_330_bank(openrac_vu0_state* vu, unsigned in_base, unsigned alt_base) {
    vu_set_vi(vu, 11, vu_ilw_w(vu->vi[15]));
    vu_set_vi(vu, 12, vu_ilw_w((vu->vi[15] + 1u) & 0xFFu));
    vu_mtir(vu, 9, in_base + 1, 0);
    vu_1170d0_load_unpack_indices(vu, in_base + 0, in_base + 2);
    vu_1170d0_unpack_slots(vu, in_base + 0, in_base + 2);

    /* Lane l of alt_base + 0 goes to the x lane of vf(5 + l), which transposes that register
     * into the x lanes of vf5..vf8. */
    for (unsigned l = 0; l < 4; ++l) {
        vu_broadcast(vu, 5 + l, X, 0, vu->vf[alt_base + 0][l], VU_ADD);
    }

    /* Lane l of alt_base + 1 goes to the y lane of vf(5 + l), which transposes that register
     * into the y lanes of vf5..vf8. */
    for (unsigned l = 0; l < 4; ++l) {
        vu_broadcast(vu, 5 + l, Y, 0, vu->vf[alt_base + 1][l], VU_ADD);
    }

    /* Lane l of vf1 is loaded from the slot that vi(1 + l) names, one slot per lane. */
    for (unsigned l = 0; l < 4; ++l) {
        vu_lq_slot(vu, 1, X >> l, vu->vi[1 + l]);
    }

    /* Lane l of vf2 is loaded from the slot that vi(5 + l) names, one slot per lane. */
    for (unsigned l = 0; l < 4; ++l) {
        vu_lq_slot(vu, 2, X >> l, vu->vi[5 + l]);
    }

    vu_broadcast(vu, ACC, X, 5, vu->vf[1][0], VU_MUL);
    vu_broadcast(vu, ACC, X, 6, vu->vf[1][1], VU_MADD);
    vu_broadcast(vu, ACC, X, 7, vu->vf[1][2], VU_MADD);
    vu_broadcast(vu, 0, X, 8, vu->vf[1][3], VU_MADD);
    const uint32_t dot1_neg = (vu->status & 2u);

    vu_set_vi(vu, 10, vu->vi[11] & vu->vi[12]);
    vu_set_vi(vu, 13, (uint32_t)(-(int32_t)(int16_t)(vu->vi[13] & 0xFFFFu)));
    vu_broadcast(vu, ACC, Y, 5, vu->vf[2][0], VU_MUL);
    vu_broadcast(vu, ACC, Y, 6, vu->vf[2][1], VU_MADD);
    vu_broadcast(vu, ACC, Y, 7, vu->vf[2][2], VU_MADD);
    vu_broadcast(vu, 0, Y, 8, vu->vf[2][3], VU_MADD);
    const uint32_t dot2_neg = (vu->status & 2u);

    /* FSAND vi1, 0x002 executes in the IBNE vi10 branch delay slot. */
    vu_set_vi(vu, 1, dot1_neg);

    /* The correction runs only when vi11 and vi12, the low 16 bits of the w words of slots vi15
     * and vi15 + 1, have no set bit in common (vi10 is their AND). */
    if (vu->vi[10] == 0u) {
        /* A zero vi11 scales alt_base + 0 by vf28.w, then adds or subtracts the vf1 term scaled
         * by vf28.x. */
        if (vu->vi[11] == 0u) {
            vu_broadcast(vu, ACC, XYZW, alt_base + 0, vu->vf[28][3], VU_MUL);

            /* The vf1 term is subtracted when the first dot product set bit 1 of the status
             * register, and added otherwise. */
            if (vu->vi[1] == 0u) {
                vu_broadcast(vu, alt_base + 0, XYZW, 1, vu->vf[28][0], VU_MADD);
            } else {
                vu_broadcast(vu, alt_base + 0, XYZW, 1, vu->vf[28][0], VU_MSUB);
            }
        }

        vu_set_vi(vu, 2, dot2_neg);

        /* A zero vi12 scales alt_base + 1 by vf28.w, then adds or subtracts the vf2 term scaled
         * by vf28.x. */
        if (vu->vi[12] == 0u) {
            vu_broadcast(vu, ACC, XYZW, alt_base + 1, vu->vf[28][3], VU_MUL);

            /* The vf2 term is subtracted when the second dot product set bit 1 of the status
             * register, and added otherwise. */
            if (vu->vi[2] == 0u) {
                vu_broadcast(vu, alt_base + 1, XYZW, 2, vu->vf[28][0], VU_MADD);
            } else {
                vu_broadcast(vu, alt_base + 1, XYZW, 2, vu->vf[28][0], VU_MSUB);
            }
        }
    }

    vu_sq_slot(vu, 29, XYZ, vu->vi[15]);
    vu_set_vi(vu, 15, vu->vi[15] + 1u);
    vu_sq_slot(vu, 29, XYZ, vu->vi[15]);
    vu_set_vi(vu, 15, vu->vi[15] + 1u);
}

/* 0x04B0 (block 0x001170D0): Direct Bank-B hemisphere-checked keyframe unpack. */
void rac4_vu0_4b0_anim_b(void) {
    vu_1170d0_330_bank(OPENRAC_VU0, 20, 24);
}

/* 0x0330 (block 0x001170D0): Unpacks Bank A if (int16)vi13 >= 0, else Bank B. */
void rac4_vu0_330_anim(void) {
    /* A negative vi13 takes the bank B path and a nonnegative one the bank A path. */
    if (((int16_t)(OPENRAC_VU0->vi[13] & 0xFFFFu)) < 0) {
        rac4_vu0_4b0_anim_b();
    } else {
        vu_1170d0_330_bank(OPENRAC_VU0, 10, 14);
    }
}

/* 0x0620 (block 0x001170D0): Unpacks translation/vec3 pair to slots vi4 and vi8. */
void rac4_vu0_620_anim_pos(void) {
    openrac_vu0_state* vu = OPENRAC_VU0;
    const int neg = ((int16_t)(vu->vi[13] & 0xFFFFu)) < 0;

    vu_set_vi(vu, 13, (uint32_t)(-(int32_t)(int16_t)(vu->vi[13] & 0xFFFFu)));
    const unsigned in_base = neg ? 20u : 10u;

    vu_move(vu, 7, XYZW, in_base + 0);
    vu_move(vu, 8, XYZW, in_base + 2);
    vu_mtir(vu, 9, in_base + 1, 0);
    vu_1170d0_load_unpack_indices(vu, 7, 8);
    vu_1170d0_unpack_slots(vu, in_base + 0, in_base + 2);
    vu_lq_slot(vu, 1, X, vu->vi[1]);
    vu_lq_slot(vu, 1, Y, vu->vi[2]);
    vu_lq_slot(vu, 1, Z, vu->vi[3]);
    vu_lq_slot(vu, 2, X, vu->vi[5]);
    vu_lq_slot(vu, 2, Y, vu->vi[6]);
    vu_lq_slot(vu, 2, Z, vu->vi[7]);
    vu_sq_slot(vu, 1, XYZ, vu->vi[4]);
    vu_sq_slot(vu, 2, XYZ, vu->vi[8]);
}

/* ============================================================================
 * Block 3: EE 0x00100080 -> VU0 0x0000..0x0A40
 * Caller: func_0043FC30 (vcallms 0x0 + vcallmsr $vi27 in {0x888, 0x908, 0x968})
 * ============================================================================ */

/* Shared lighting + projection tail at VU0 0x0990..0x0A38 (block 0x00100080). */
static void vu_100080_vtx_tail(openrac_vu0_state* vu) {
    vu_broadcast(vu, ACC, XYZW, 18, vu->vf[4][0], VU_MUL);
    vu_broadcast(vu, ACC, XYZW, 19, vu->vf[4][1], VU_MADD);
    vu_broadcast(vu, 4, XYZW, 20, vu->vf[5][2], VU_MADD);

    vu_broadcast(vu, ACC, XYZW, 18, vu->vf[1][0], VU_MUL);
    vu_broadcast(vu, ACC, XYZW, 19, vu->vf[1][1], VU_MADD);
    vu_broadcast(vu, ACC, XYZW, 20, vu->vf[1][2], VU_MADD);
    vu_broadcast(vu, 1, XYZW, 21, vf0[3], VU_MADD);

    vu_broadcast(vu, ACC, XYZ, 25, vu->vf[4][0], VU_MUL);
    vu_broadcast(vu, ACC, XYZ, 26, vu->vf[4][1], VU_MADD);
    vu_broadcast(vu, 2, XYZ, 27, vu->vf[4][2], VU_MADD);

    vu_broadcast(vu, ACC, XYZW, 22, vu->vf[4][0], VU_MUL);
    vu_broadcast(vu, ACC, XYZW, 23, vu->vf[4][1], VU_MADD);
    vu_broadcast(vu, 3, XYZW, 24, vu->vf[4][2], VU_MADD);

    vu_max(vu, 2, XYZ, 2, 0);
    vu_ftoi(vu, 1, XYZW, 1, 0);
    vu_broadcast(vu, 3, XY, 3, vf0[3], VU_ADD);

    vu_broadcast(vu, ACC, XYZW, 31, vf0[3], VU_MUL);
    vu_broadcast(vu, ACC, XYZW, 28, vu->vf[2][0], VU_MADD);
    vu_broadcast(vu, ACC, XYZW, 29, vu->vf[2][1], VU_MADD);
    vu_broadcast(vu, 2, XYZW, 30, vu->vf[2][2], VU_MADD);
    vu_ftoi(vu, 3, XY, 3, 12);
}

static void vu_100080_common_prep(openrac_vu0_state* vu) {
    vu_itof(vu, 9, XYZW, 9, 12);
    vu_broadcast(vu, 4, XY, 8, vu->vf[8][2], VU_MUL);
    vu_broadcast(vu, 5, Z, 0, vu->vf[8][3], VU_ADD);
    vu_itof(vu, 1, XYZW, 7, 0);
}

/* 0x0888 ($vi27 = 0x111): 3-weight skinning transform + light. */
void rac4_vu0_888_skin3(void) {
    openrac_vu0_state* vu = OPENRAC_VU0;

    vu_100080_common_prep(vu);

    /* Each of the 4 output rows vf(18 + r) is the sum of the rows vf(10 + r), vf(14 + r) and
     * vf(18 + r) weighted by vf9.x, y and z. */
    for (unsigned r = 0; r < 4; ++r) {
        vu_broadcast(vu, ACC, XYZW, 10 + r, vu->vf[9][0], VU_MUL);
        vu_broadcast(vu, ACC, XYZW, 14 + r, vu->vf[9][1], VU_MADD);
        vu_broadcast(vu, 18 + r, XYZW, 18 + r, vu->vf[9][2], VU_MADD);
    }

    vu_100080_vtx_tail(vu);
}

/* 0x0908 ($vi27 = 0x121): 2-weight skinning transform + light. */
void rac4_vu0_908_skin2(void) {
    openrac_vu0_state* vu = OPENRAC_VU0;

    vu_100080_common_prep(vu);

    /* Each of the 4 output rows vf(18 + r) is the sum of the rows vf(10 + r) and vf(14 + r)
     * weighted by vf9.x and y. */
    for (unsigned r = 0; r < 4; ++r) {
        vu_broadcast(vu, ACC, XYZW, 10 + r, vu->vf[9][0], VU_MUL);
        vu_broadcast(vu, 18 + r, XYZW, 14 + r, vu->vf[9][1], VU_MADD);
    }

    vu_100080_vtx_tail(vu);
}

/* 0x0968 ($vi27 = 0x12D): 1-weight rigid transform + light. */
void rac4_vu0_968_skin1(void) {
    openrac_vu0_state* vu = OPENRAC_VU0;

    vu_broadcast(vu, 4, XY, 8, vu->vf[8][2], VU_MUL);
    vu_move(vu, 18, XYZW, 10);
    vu_broadcast(vu, 5, Z, 0, vu->vf[8][3], VU_ADD);
    vu_move(vu, 19, XYZW, 11);
    vu_itof(vu, 1, XYZW, 7, 0);
    vu_move(vu, 20, XYZW, 12);
    vu_move(vu, 21, XYZW, 13);
    vu_100080_vtx_tail(vu);
}

/*
 * 0x0000 (block 0x00100080): Double-buffered EE/VU0 lockstep pipeline.
 * On real PS2 hardware, VU0 polls vi1 == 0 or vi2 == 0 in a tight loop while
 * func_0043FC30 prepares the next inputs and writes ctc2 $zero, $vi1/$vi2.
 * In synchronous host execution, rac4_vu0_100080_step() suspends whenever
 * a poll condition is false and resumes cleanly once EE clears vi1 or vi2.
 */
static void vu_100080_common_a_half(
    openrac_vu0_state* vu,
    unsigned out_acc_reg,
    unsigned out_ftoi_reg,
    unsigned src_slot_255,
    unsigned dst_slot_8,
    int vi_counter_idx,
    unsigned vi_done_flag
) {
    vu_broadcast(vu, ACC, XYZW, 23, vu->vf[13][3], VU_MADD);
    vu_broadcast(vu, 17, XYZW, 24, vf0[3], VU_MADD);
    vu_mtir(vu, 8, 3, 3);
    vu_itof(vu, 13, XYZW, 1, 0);
    vu_mtir(vu, 6, 3, 2);
    vu_broadcast(vu, 16, X, 16, vu->vf[16][1], VU_ADD);
    vu_lq_slot(vu, src_slot_255, XYZW, 255u);
    vu_max(vu, 20, XYZW, 19, 20);
    vu_move(vu, 14, XYZW, 2);
    vu_broadcast(vu, ACC, XYZW, 25, vu->vf[15][0], VU_MUL);
    vu_sq_slot(vu, 5, XYZW, (vu->vi[8] + 0u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 26, vu->vf[15][1], VU_MADD);
    vu_sq_slot(vu, 6, XYZW, (vu->vi[8] + 1u) & 0xFFu);
    vu_broadcast(vu, 19, XYZW, 27, vu->vf[15][2], VU_MADD);
    vu_sq_slot(vu, 7, XYZW, (vu->vi[8] + 2u) & 0xFFu);
    vu_broadcast(vu, 16, X, 16, vu->vf[16][2], VU_ADD);
    vu_sq_slot(vu, 8, XYZW, (vu->vi[8] + 3u) & 0xFFu);
    vu_broadcast(vu, 14, XY, 14, vu->vf[14][2], VU_MUL);
    vu_lq_slot(vu, 21, XYZW, (vu->vi[6] + 0u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 28, vu->vf[20][0], VU_MUL);
    vu_lq_slot(vu, 22, XYZW, (vu->vi[6] + 1u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 29, vu->vf[20][1], VU_MADD);
    vu_lq_slot(vu, 23, XYZW, (vu->vi[6] + 2u) & 0xFFu);
    vu_broadcast(vu, 20, XYZW, 30, vu->vf[20][2], VU_MADD);
    vu_lq_slot(vu, 24, XYZW, (vu->vi[6] + 3u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 21, vu->vf[14][0], VU_MUL);
    vu_lq_slot(vu, 27, XYZW, 251u);
    vu_broadcast(vu, ACC, XYZW, 22, vu->vf[14][1], VU_MADD);
    vu_set_vi(vu, vi_done_flag, 1u);
    vu_broadcast(vu, 15, XYZW, 23, vu->vf[14][3], VU_MADD);

    /* A positive vi_counter_idx names the vi register this half decrements (vi5 at both calls). */
    if (vi_counter_idx > 0) {
        vu_set_vi(vu, (unsigned)vi_counter_idx, vu->vi[vi_counter_idx] - 1u);
    }

    vu_broadcast(vu, ACC, XYZW, 20, vu->q, VU_MUL);
    vu_fmac(vu, 20, XYZW, 19, vu->vf[27], VU_MUL);
    vu_lq_slot(vu, 27, XYZW, 254u);
    vu_broadcast(vu, out_acc_reg, XYZW, 31, vf0[3], VU_MADD);
    vu_ftoi(vu, out_ftoi_reg, XYZW, 18, 0);
    /* Parallel pair: RSQRT reads pre-overwrite vf16[0] before MUL updates vf16. */
    vu_rsqrt(vu, vf0[3], vu->vf[16][0]);
    vu_fmac(vu, 16, XYZW, 15, vu->vf[15], VU_MUL);
    vu_broadcast(vu, ACC, XYZW, 21, vu->vf[13][1], VU_MUL);
    vu_broadcast(vu, ACC, XYZW, 22, vu->vf[13][2], VU_MADD);
    vu_move(vu, 18, XYZW, 17);
    (void)dst_slot_8;
}

static void vu_100080_blend2_half(
    openrac_vu0_state* vu,
    unsigned out_acc_reg,
    unsigned out_ftoi_reg,
    unsigned src_slot_255,
    unsigned vi_counter_idx,
    unsigned vi_done_flag
) {
    vu_broadcast(vu, ACC, XYZW, 23, vu->vf[13][3], VU_MADD);
    vu_mtir(vu, 8, 4, 2);
    vu_broadcast(vu, 17, XYZW, 24, vf0[3], VU_MADD);
    vu_mtir(vu, 6, 3, 2);
    vu_itof(vu, 13, XYZW, 1, 0);
    vu_mtir(vu, 7, 3, 3);
    vu_itof(vu, 24, XYZW, 4, 12);
    vu_mtir(vu, 9, 4, 3);
    vu_broadcast(vu, 16, X, 16, vu->vf[16][1], VU_ADD);
    vu_move(vu, 14, XYZW, 2);
    vu_max(vu, 20, XYZW, 19, 20);
    vu_sq_slot(vu, 5, XYZW, (vu->vi[8] + 0u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 25, vu->vf[15][0], VU_MUL);
    vu_sq_slot(vu, 6, XYZW, (vu->vi[8] + 1u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 26, vu->vf[15][1], VU_MADD);
    vu_sq_slot(vu, 7, XYZW, (vu->vi[8] + 2u) & 0xFFu);
    vu_broadcast(vu, 19, XYZW, 27, vu->vf[15][2], VU_MADD);
    vu_sq_slot(vu, 8, XYZW, (vu->vi[8] + 3u) & 0xFFu);
    vu_broadcast(vu, 16, X, 16, vu->vf[16][2], VU_ADD);
    vu_lq_slot(vu, src_slot_255, XYZW, 255u);
    vu_broadcast(vu, 14, XY, 14, vu->vf[14][2], VU_MUL);
    vu->i = 16.0f;
    vu_broadcast(vu, 24, XYZW, 24, vu->i, VU_MUL);
    vu_lq_slot(vu, 25, XYZW, (vu->vi[6] + 0u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 28, vu->vf[20][0], VU_MUL);
    vu_lq_slot(vu, 21, XYZW, (vu->vi[7] + 0u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 29, vu->vf[20][1], VU_MADD);
    vu_lq_slot(vu, 26, XYZW, (vu->vi[6] + 1u) & 0xFFu);
    vu_broadcast(vu, 20, XYZW, 30, vu->vf[20][2], VU_MADD);
    vu_lq_slot(vu, 22, XYZW, (vu->vi[7] + 1u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 25, vu->vf[24][0], VU_MUL);
    vu_lq_slot(vu, 27, XYZW, (vu->vi[6] + 2u) & 0xFFu);
    vu_broadcast(vu, 21, XYZW, 21, vu->vf[24][1], VU_MADD);
    vu_lq_slot(vu, 23, XYZW, (vu->vi[7] + 2u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 26, vu->vf[24][0], VU_MUL);
    vu_lq_slot(vu, 25, XYZW, (vu->vi[6] + 3u) & 0xFFu);
    vu_broadcast(vu, 22, XYZW, 22, vu->vf[24][1], VU_MADD);
    vu_lq_slot(vu, 15, XYZW, (vu->vi[7] + 3u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 27, vu->vf[24][0], VU_MUL);
    vu_set_vi(vu, vi_done_flag, 1u);
    vu_broadcast(vu, 23, XYZW, 23, vu->vf[24][1], VU_MADD);
    vu_lq_slot(vu, 27, XYZW, 251u);
    vu_broadcast(vu, ACC, XYZW, 25, vu->vf[24][0], VU_MUL);
    vu_lq_slot(vu, 26, XYZW, 253u);
    vu_broadcast(vu, 24, XYZW, 15, vu->vf[24][1], VU_MADD);
    vu_lq_slot(vu, 25, XYZW, 252u);
    vu_broadcast(vu, ACC, XYZW, 21, vu->vf[14][0], VU_MUL);
    vu_sq_slot(vu, 21, XYZW, (vu->vi[9] + 0u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 22, vu->vf[14][1], VU_MADD);
    vu_sq_slot(vu, 22, XYZW, (vu->vi[9] + 1u) & 0xFFu);
    vu_broadcast(vu, 15, XYZW, 23, vu->vf[14][3], VU_MADD);
    vu_sq_slot(vu, 23, XYZW, (vu->vi[9] + 2u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 20, vu->q, VU_MUL);
    vu_sq_slot(vu, 24, XYZW, (vu->vi[9] + 3u) & 0xFFu);
    vu_fmac(vu, 20, XYZW, 19, vu->vf[27], VU_MUL);
    vu_broadcast(vu, out_acc_reg, XYZW, 31, vf0[3], VU_MADD);
    vu_lq_slot(vu, 27, XYZW, 254u);
    vu_ftoi(vu, out_ftoi_reg, XYZW, 18, 0);

    /* The counter stops at 0 and is not decremented below it. */
    if (vu->vi[vi_counter_idx] != 0u) {
        vu_set_vi(vu, (unsigned)vi_counter_idx, vu->vi[vi_counter_idx] - 1u);
    }

    vu_rsqrt(vu, vf0[3], vu->vf[16][0]);
    vu_fmac(vu, 16, XYZW, 15, vu->vf[15], VU_MUL);
    vu_broadcast(vu, ACC, XYZW, 21, vu->vf[13][1], VU_MUL);
    vu_broadcast(vu, ACC, XYZW, 22, vu->vf[13][2], VU_MADD);
    vu_move(vu, 18, XYZW, 17);
}

static void vu_100080_blend3_half(
    openrac_vu0_state* vu,
    unsigned out_acc_reg,
    unsigned out_ftoi_reg,
    unsigned src_slot_255,
    unsigned vi_counter_idx,
    unsigned vi_done_flag
) {
    vu_broadcast(vu, ACC, XYZW, 23, vu->vf[13][3], VU_MADD);
    vu_mtir(vu, 6, 3, 2);
    vu_broadcast(vu, 17, XYZW, 24, vf0[3], VU_MADD);
    vu_mtir(vu, 7, 3, 3);
    vu_itof(vu, 13, XYZW, 1, 0);
    vu_mtir(vu, 8, 3, 1);
    vu_itof(vu, 24, XYZW, 4, 12);
    vu_mtir(vu, 9, 4, 3);
    vu_broadcast(vu, 16, X, 16, vu->vf[16][1], VU_ADD);
    vu_move(vu, 14, XYZW, 2);
    vu_max(vu, 20, XYZW, 19, 20);
    vu_broadcast(vu, ACC, XYZW, 25, vu->vf[15][0], VU_MUL);
    vu_set_vi(vu, 8, vu->vi[8] & vu->vi[10]);
    vu_broadcast(vu, ACC, XYZW, 26, vu->vf[15][1], VU_MADD);
    vu_set_vi(vu, (unsigned)vi_counter_idx, vu->vi[vi_counter_idx] - 1u);
    vu_broadcast(vu, 19, XYZW, 27, vu->vf[15][2], VU_MADD);
    vu_lq_slot(vu, src_slot_255, XYZW, 255u);
    vu_broadcast(vu, 16, X, 16, vu->vf[16][2], VU_ADD);
    vu->i = 16.0f;
    vu_broadcast(vu, 24, XYZW, 24, vu->i, VU_MUL);
    vu_set_vi(vu, vi_done_flag, 1u);
    vu_broadcast(vu, 14, XY, 14, vu->vf[14][2], VU_MUL);
    vu_lq_slot(vu, 15, XYZW, (vu->vi[6] + 0u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 28, vu->vf[20][0], VU_MUL);
    vu_lq_slot(vu, 25, XYZW, (vu->vi[7] + 0u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 29, vu->vf[20][1], VU_MADD);
    vu_lq_slot(vu, 21, XYZW, (vu->vi[8] + 0u) & 0xFFu);
    vu_broadcast(vu, 20, XYZW, 30, vu->vf[20][2], VU_MADD);
    vu_lq_slot(vu, 26, XYZW, (vu->vi[6] + 1u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 15, vu->vf[24][0], VU_MUL);
    vu_lq_slot(vu, 27, XYZW, (vu->vi[7] + 1u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 25, vu->vf[24][1], VU_MADD);
    vu_lq_slot(vu, 22, XYZW, (vu->vi[8] + 1u) & 0xFFu);
    vu_broadcast(vu, 21, XYZW, 21, vu->vf[24][2], VU_MADD);
    vu_lq_slot(vu, 15, XYZW, (vu->vi[6] + 2u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 26, vu->vf[24][0], VU_MUL);
    vu_lq_slot(vu, 25, XYZW, (vu->vi[7] + 2u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 27, vu->vf[24][1], VU_MADD);
    vu_lq_slot(vu, 23, XYZW, (vu->vi[8] + 2u) & 0xFFu);
    vu_broadcast(vu, 22, XYZW, 22, vu->vf[24][2], VU_MADD);
    vu_lq_slot(vu, 26, XYZW, (vu->vi[6] + 3u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 15, vu->vf[24][0], VU_MUL);
    vu_lq_slot(vu, 27, XYZW, (vu->vi[7] + 3u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 25, vu->vf[24][1], VU_MADD);
    vu_lq_slot(vu, 15, XYZW, (vu->vi[8] + 3u) & 0xFFu);
    vu_broadcast(vu, 23, XYZW, 23, vu->vf[24][2], VU_MADD);
    vu_broadcast(vu, ACC, XYZW, 26, vu->vf[24][0], VU_MUL);
    vu_lq_slot(vu, 25, XYZW, 252u);
    vu_broadcast(vu, ACC, XYZW, 27, vu->vf[24][1], VU_MADD);
    vu_lq_slot(vu, 26, XYZW, 253u);
    vu_broadcast(vu, 24, XYZW, 15, vu->vf[24][2], VU_MADD);
    vu_lq_slot(vu, 27, XYZW, 251u);
    vu_broadcast(vu, ACC, XYZW, 21, vu->vf[14][0], VU_MUL);
    vu_sq_slot(vu, 21, XYZW, (vu->vi[9] + 0u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 22, vu->vf[14][1], VU_MADD);
    vu_sq_slot(vu, 22, XYZW, (vu->vi[9] + 1u) & 0xFFu);
    vu_broadcast(vu, 15, XYZW, 23, vu->vf[14][3], VU_MADD);
    vu_sq_slot(vu, 23, XYZW, (vu->vi[9] + 2u) & 0xFFu);
    vu_broadcast(vu, ACC, XYZW, 20, vu->q, VU_MUL);
    vu_sq_slot(vu, 24, XYZW, (vu->vi[9] + 3u) & 0xFFu);
    vu_fmac(vu, 20, XYZW, 19, vu->vf[27], VU_MUL);
    vu_broadcast(vu, out_acc_reg, XYZW, 31, vf0[3], VU_MADD);
    vu_lq_slot(vu, 27, XYZW, 254u);
    vu_ftoi(vu, out_ftoi_reg, XYZW, 18, 0);
    /* Parallel pair: RSQRT reads pre-overwrite vf16[0] before MUL updates vf16. */
    vu_rsqrt(vu, vf0[3], vu->vf[16][0]);
    vu_fmac(vu, 16, XYZW, 15, vu->vf[15], VU_MUL);
    vu_broadcast(vu, ACC, XYZW, 21, vu->vf[13][1], VU_MUL);
    vu_broadcast(vu, ACC, XYZW, 22, vu->vf[13][2], VU_MADD);
    vu_move(vu, 18, XYZW, 17);
}

static void vu_100080_flush_half(
    openrac_vu0_state* vu,
    unsigned out_acc_reg,
    unsigned out_ftoi_reg,
    unsigned src_slot_255,
    unsigned vi_done_flag
) {
    vu_broadcast(vu, 16, X, 16, vu->vf[16][1], VU_ADD);
    vu_lq_slot(vu, src_slot_255, XYZW, 255u);
    vu_max(vu, 20, XYZW, 19, 20);
    vu_broadcast(vu, ACC, XYZW, 25, vu->vf[15][0], VU_MUL);
    vu_broadcast(vu, ACC, XYZW, 26, vu->vf[15][1], VU_MADD);
    vu_broadcast(vu, 19, XYZW, 27, vu->vf[15][2], VU_MADD);
    vu_broadcast(vu, 16, X, 16, vu->vf[16][2], VU_ADD);
    vu_broadcast(vu, ACC, XYZW, 28, vu->vf[20][0], VU_MUL);
    vu_broadcast(vu, ACC, XYZW, 29, vu->vf[20][1], VU_MADD);
    vu_broadcast(vu, 20, XYZW, 30, vu->vf[20][2], VU_MADD);
    vu_lq_slot(vu, 27, XYZW, 251u);
    vu_set_vi(vu, vi_done_flag, 1u);
    vu_set_vi(vu, 11, vu->vi[11] - 1u);
    vu_broadcast(vu, ACC, XYZW, 20, vu->q, VU_MUL);
    vu_fmac(vu, 20, XYZW, 19, vu->vf[27], VU_MUL);
    vu_lq_slot(vu, 27, XYZW, 254u);
    vu_broadcast(vu, out_acc_reg, XYZW, 31, vf0[3], VU_MADD);
    vu_ftoi(vu, out_ftoi_reg, XYZW, 18, 0);
    vu_rsqrt(vu, vf0[3], vu->vf[16][0]);
    vu_move(vu, 18, XYZW, 17);
}

/* Executes 0x00100080 @ 0x0 from `pc` until it either reaches [E] (returns 0)
 * or hits an EE handshake poll (returns the nonzero resume PC). */
static uint32_t vu_100080_run_from(openrac_vu0_state* vu, uint32_t pc) {
    /* Runs the program one basic block at a time. The loop ends by returning: 0 at the [E] end
     * of the program, or the pc to resume from when the program stops at an EE poll. */
    for (;;) {
        /* Each case is the basic block at that VU address, and it sets pc to the next block. */
        switch (pc) {
            case 0x0000u: {
                vu_max_scalar(vu, 15, XYZW, 0, vf0[3]);
                vu_set_vi(vu, 3, vu->vi[3] - 1u);
                vu_max_scalar(vu, 16, XYZW, 0, vf0[3]);
                vu_set_vi(vu, 1, 1u);
                vu_max_scalar(vu, 19, XYZW, 0, vf0[3]);
                vu_div(vu, vf0[0], vf0[3]);
                vu_max_scalar(vu, 20, XYZW, 0, vf0[3]);
                vu_set_vi(vu, 11, 2u);

                /* On entry vi3, vi4 and vi5 hold how many 2-weight, 3-weight and 1-weight halves
                 * to run. A nonnegative vi3 after its decrement takes the 2-weight path, a nonzero
                 * vi4 the 3-weight path, and otherwise the 1-weight path runs. */
                if ((int16_t)(vu->vi[3] & 0xFFFFu) >= 0) {
                    pc = 0x01E8u;
                } else if (vu->vi[4] != 0u) {
                    pc = 0x0438u;
                } else {
                    pc = 0x0038u;
                }

                break;
            }
            case 0x0038u:
                /* vi5 counts the 1-weight halves left. At 0, go to the flush half at 0x06D8
                 * instead of running another 1-weight half. */
                if (vu->vi[5] == 0u) {
                    vu_broadcast(vu, ACC, XYZW, 23, vu->vf[13][3], VU_MADD);
                    vu_broadcast(vu, 17, XYZW, 24, vf0[3], VU_MADD);
                    vu_mtir(vu, 8, 3, 3);
                    pc = 0x06D8u;
                    break;
                }

                vu_100080_common_a_half(vu, 11, 12, 11, 8, 5, 2);
                pc = 0x00F0u;
                break;
            case 0x00F0u:
                /* The next half writes vf9 and vf10 and sets vi1 when done, so it waits for vi1
                 * to be clear. The EE clears it; until then the run returns this pc and resumes
                 * here. */
                if (vu->vi[1] != 0u) {
                    return 0x00F0u;
                }

                pc = 0x0110u;
                break;
            case 0x0110u:
                /* With no 1-weight halves left, go to 0x07B0, whose flush half writes vf9 and
                 * vf10. */
                if (vu->vi[5] == 0u) {
                    vu_broadcast(vu, ACC, XYZW, 23, vu->vf[13][3], VU_MADD);
                    vu_broadcast(vu, 17, XYZW, 24, vf0[3], VU_MADD);
                    vu_mtir(vu, 8, 3, 3);
                    pc = 0x07B0u;
                    break;
                }

                vu_100080_common_a_half(vu, 9, 10, 9, 8, 5, 1);
                pc = 0x01C8u;
                break;
            case 0x01C8u:
                /* The next half writes vf11 and vf12 and sets vi2 when done, so it waits for vi2
                 * to be clear. The EE clears it; until then the run returns this pc and resumes
                 * here. */
                if (vu->vi[2] != 0u) {
                    return 0x01C8u;
                }

                pc = 0x0038u;
                break;
            case 0x01E8u: {
                const int b2_done = (vu->vi[3] == 0u);
                vu_100080_blend2_half(vu, 11, 12, 11, 3, 2);

                /* b2_done means vi3 was already 0, so that was the last 2-weight half: go on to
                 * the 3-weight halves at 0x0560 if vi4 is nonzero, else to the 1-weight path at
                 * 0x00F0. Otherwise the 2-weight run continues at 0x02F0. */
                if (b2_done) {
                    pc = (vu->vi[4] == 0u) ? 0x00F0u : 0x0560u;
                    break;
                }

                pc = 0x02F0u;
                break;
            }
            case 0x02F0u:
                /* The next half writes vf9 and vf10 and sets vi1 when done, so it waits for vi1
                 * to be clear. The EE clears it; until then the run returns this pc and resumes
                 * here. */
                if (vu->vi[1] != 0u) {
                    return 0x02F0u;
                }

                pc = 0x0310u;
                break;
            case 0x0310u: {
                const int b2_done = (vu->vi[3] == 0u);
                vu_100080_blend2_half(vu, 9, 10, 9, 3, 1);

                /* b2_done means vi3 was already 0, so that was the last 2-weight half: go on to
                 * the 3-weight halves at 0x06A8 if vi4 is nonzero, else to the 1-weight path at
                 * 0x01C8. Otherwise the 2-weight run continues at 0x0418. */
                if (b2_done) {
                    pc = (vu->vi[4] == 0u) ? 0x01C8u : 0x06A8u;
                    break;
                }

                pc = 0x0418u;
                break;
            }
            case 0x0418u:
                /* The next half writes vf11 and vf12 and sets vi2 when done, so it waits for vi2
                 * to be clear. The EE clears it; until then the run returns this pc and resumes
                 * here. */
                if (vu->vi[2] != 0u) {
                    return 0x0418u;
                }

                pc = 0x01E8u;
                break;
            case 0x0438u:
                vu_100080_blend3_half(vu, 11, 12, 11, 4, 2);

                /* The 3-weight half has decremented vi4. At 0 there are no more 3-weight
                 * halves, so the 1-weight path at 0x00F0 runs; otherwise the other buffer's
                 * 3-weight half at 0x0560 follows. */
                if (vu->vi[4] == 0u) {
                    pc = 0x00F0u;
                    break;
                }

                pc = 0x0560u;
                break;
            case 0x0560u:
                /* The next half writes vf9 and vf10 and sets vi1 when done, so it waits for vi1
                 * to be clear. The EE clears it; until then the run returns this pc and resumes
                 * here. */
                if (vu->vi[1] != 0u) {
                    return 0x0560u;
                }

                pc = 0x0580u;
                break;
            case 0x0580u:
                vu_100080_blend3_half(vu, 9, 10, 9, 4, 1);

                /* The 3-weight half has decremented vi4. At 0 there are no more 3-weight
                 * halves, so the 1-weight path at 0x01C8 runs; otherwise the other buffer's
                 * 3-weight half at 0x06A8 follows. */
                if (vu->vi[4] == 0u) {
                    pc = 0x01C8u;
                    break;
                }

                pc = 0x06A8u;
                break;
            case 0x06A8u:
                /* The next half writes vf11 and vf12 and sets vi2 when done, so it waits for vi2
                 * to be clear. The EE clears it; until then the run returns this pc and resumes
                 * here. */
                if (vu->vi[2] != 0u) {
                    return 0x06A8u;
                }

                pc = 0x0438u;
                break;
            case 0x06C8u:
                /* vi11 starts at 2 and each flush half takes one off. At 0 both buffers are
                 * flushed, so the program is done: it returns 0, as at 0x0878 [E]. */
                if (vu->vi[11] == 0u) {
                    return 0u; /* Reaches 0x0878 [E] + 0x0880. */
                }

                pc = 0x06D8u;
                break;
            case 0x06D8u:
                vu_100080_flush_half(vu, 11, 12, 11, 2);
                pc = 0x0780u;
                break;
            case 0x0780u:
                /* The flush half at 0x07B8 writes vf9 and vf10 and sets vi1, so the run first
                 * waits for the EE to clear vi1. Until then it returns this pc and resumes here. */
                if (vu->vi[1] != 0u) {
                    return 0x0780u;
                }

                /* vi11 starts at 2 and each flush half takes one off. At 0 both buffers are
                 * flushed, so the program is done: it returns 0, as at 0x0878 [E]. */
                if (vu->vi[11] == 0u) {
                    return 0u; /* 0x07A0 branches to 0x0878 [E] + 0x0880. */
                }

                pc = 0x07B8u;
                break;
            case 0x07B0u:
                pc = 0x07B8u;
                break;
            case 0x07B8u:
                vu_100080_flush_half(vu, 9, 10, 9, 1);
                pc = 0x0858u;
                break;
            case 0x0858u:
                /* The flush half at 0x06D8 writes vf11 and vf12 and sets vi2, so the run first
                 * waits for the EE to clear vi2. Until then it returns this pc and resumes here. */
                if (vu->vi[2] != 0u) {
                    return 0x0858u;
                }

                pc = 0x06C8u;
                break;
            default:
                return 0u;
        }
    }
}

void rac4_vu0_100080_start(void) {
    g_vu0_100080_wait_pc = vu_100080_run_from(OPENRAC_VU0, 0x0000u);
}

uint32_t rac4_vu0_100080_resume(void) {
    /* There is no suspended run when the program has finished or never started, so there is
     * nothing to resume. */
    if (g_vu0_100080_wait_pc == 0u) {
        return 0u;
    }

    g_vu0_100080_wait_pc = vu_100080_run_from(OPENRAC_VU0, g_vu0_100080_wait_pc);

    return g_vu0_100080_wait_pc;
}

void rac4_vu0_set_vif0_block(uint32_t ee_block_addr) {
    /* Only the four known microcode blocks can be made active; any other address is ignored. */
    if (ee_block_addr == RAC4_VU0_BLOCK_1170D0 || ee_block_addr == RAC4_VU0_BLOCK_100080
        || ee_block_addr == RAC4_VU0_BLOCK_100AE0 || ee_block_addr == RAC4_VU0_BLOCK_115B50) {
        g_active_vu0_block = ee_block_addr;
        g_vu0_100080_wait_pc = 0u;
    }
}

/* ============================================================================
 * Block 4: EE 0x00100AE0 -> VU0 0x0000..0x0648
 * Callers: func_L00_00668B80 (0x0, 0x160), func_L00_00674160 (0x2C0, 0x420, 0x580)
 * ============================================================================ */

static void vu_100ae0_itof15_pass(openrac_vu0_state* vu, unsigned in_base, unsigned out_base) {
    vu->i = openrac_ee_f(0x478000F3u);

    /* Each of the four registers has its xyz converted from integers with 15 fraction bits. */
    for (unsigned r = 0; r < 4; ++r) {
        vu_itof(vu, in_base + r, XYZ, in_base + r, 15);
    }

    /* Each register is transformed by the matrix rows vf24, vf25 and vf26, weighted by its x, y
     * and z. */
    for (unsigned r = 0; r < 4; ++r) {
        vu_broadcast(vu, ACC, XYZW, 24, vu->vf[in_base + r][0], VU_MUL);
        vu_broadcast(vu, ACC, XYZW, 25, vu->vf[in_base + r][1], VU_MADD);
        vu_broadcast(vu, in_base + r, XYZW, 26, vu->vf[in_base + r][2], VU_MADD);
    }

    /* Each register's xyz is scaled by vf30 into vf(17 + r). */
    for (unsigned r = 0; r < 4; ++r) {
        vu_fmac(vu, 17 + r, XYZ, in_base + r, vu->vf[30], VU_MUL);
    }

    /* Each register's xyz becomes the larger of itself and its scaled copy in vf(17 + r). */
    for (unsigned r = 0; r < 4; ++r) {
        vu_max(vu, in_base + r, XYZ, in_base + r, 17 + r);
    }

    /* Each register is transformed by vf27, vf28 and vf29, weighted by its x, y and z, and
     * offset by vf31. The result goes to the output register vf(out_base + r). */
    for (unsigned r = 0; r < 4; ++r) {
        vu_broadcast(vu, ACC, XYZW, 31, vf0[3], VU_MUL);
        vu_broadcast(vu, ACC, XYZW, 27, vu->vf[in_base + r][0], VU_MADD);
        vu_broadcast(vu, ACC, XYZW, 28, vu->vf[in_base + r][1], VU_MADD);
        vu_broadcast(vu, out_base + r, XYZW, 29, vu->vf[in_base + r][2], VU_MADD);
    }

    /* Each output's xyz is limited to the value held in I. */
    for (unsigned r = 0; r < 4; ++r) {
        vu_mini_scalar(vu, out_base + r, XYZ, out_base + r, vu->i);
    }
}

/* 0x0000 (block 0x00100AE0): Bank-A ITOF15 quad transform/clamp -> vf9..vf12. */
void rac4_vu0_100ae0_0(void) {
    vu_100ae0_itof15_pass(OPENRAC_VU0, 1, 9);
}

/* 0x0160 (block 0x00100AE0): Bank-B ITOF15 quad transform/clamp -> vf13..vf16. */
void rac4_vu0_100ae0_160(void) {
    vu_100ae0_itof15_pass(OPENRAC_VU0, 5, 13);
}

static void vu_100ae0_mulz_pass(openrac_vu0_state* vu, unsigned in_base, unsigned bias_base) {
    vu->i = openrac_ee_f(0x478000F3u);

    /* The x and y of each register are multiplied by its z. */
    for (unsigned r = 0; r < 4; ++r) {
        vu_broadcast(vu, in_base + r, XY, in_base + r, vu->vf[in_base + r][2], VU_MUL);
    }

    /* Each register is transformed by the matrix rows vf24, vf25 and vf26, weighted by its x, y
     * and w. */
    for (unsigned r = 0; r < 4; ++r) {
        vu_broadcast(vu, ACC, XYZW, 24, vu->vf[in_base + r][0], VU_MUL);
        vu_broadcast(vu, ACC, XYZW, 25, vu->vf[in_base + r][1], VU_MADD);
        vu_broadcast(vu, in_base + r, XYZW, 26, vu->vf[in_base + r][3], VU_MADD);
    }

    /* Each register's xyz is scaled by vf30 into vf(17 + r). */
    for (unsigned r = 0; r < 4; ++r) {
        vu_fmac(vu, 17 + r, XYZ, in_base + r, vu->vf[30], VU_MUL);
    }

    /* Each register's xyz becomes the larger of itself and its scaled copy in vf(17 + r). */
    for (unsigned r = 0; r < 4; ++r) {
        vu_max(vu, in_base + r, XYZ, in_base + r, 17 + r);
    }

    /* Each register is transformed by vf27, vf28 and vf29, weighted by its x, y and z, and
     * offset by the bias register vf(bias_base + r). */
    for (unsigned r = 0; r < 4; ++r) {
        vu_broadcast(vu, ACC, XYZW, bias_base + r, vf0[3], VU_MUL);
        vu_broadcast(vu, ACC, XYZW, 27, vu->vf[in_base + r][0], VU_MADD);
        vu_broadcast(vu, ACC, XYZW, 28, vu->vf[in_base + r][1], VU_MADD);
        vu_broadcast(vu, in_base + r, XYZW, 29, vu->vf[in_base + r][2], VU_MADD);
    }

    /* Each register's xyz is limited to the value held in I. */
    for (unsigned r = 0; r < 4; ++r) {
        vu_mini_scalar(vu, in_base + r, XYZ, in_base + r, vu->i);
    }
}

/* 0x02C0 (block 0x00100AE0): Bank-A accumulate onto vf9..vf12 -> vf1..vf4. */
void rac4_vu0_100ae0_2c0(void) {
    vu_100ae0_mulz_pass(OPENRAC_VU0, 1, 9);
}

/* 0x0420 (block 0x00100AE0): Bank-B accumulate onto vf13..vf16 -> vf5..vf8. */
void rac4_vu0_100ae0_420(void) {
    vu_100ae0_mulz_pass(OPENRAC_VU0, 5, 13);
}

/* 0x0580 (block 0x00100AE0): Perspective/depth/specular pass. */
void rac4_vu0_100ae0_580(void) {
    openrac_vu0_state* vu = OPENRAC_VU0;

    vu_rsqrt(vu, vu->vf[25][0], vu->vf[9][0]);
    vu_max(vu, 13, X, 11, 0);
    vu_itof(vu, 5, XYZ, 5, 0);
    vu_broadcast(vu, 6, XY, 6, vu->vf[6][2], VU_MUL);
    vu_fmac(vu, 11, XYZ, 10, vu->vf[4], VU_MUL);
    vu_broadcast(vu, 2, XYZ, 8, vu->vf[13][0], VU_MUL);

    vu_broadcast(vu, ACC, XYZW, 28, vu->vf[5][0], VU_MUL);
    vu_broadcast(vu, ACC, XYZW, 29, vu->vf[5][1], VU_MADD);
    vu_broadcast(vu, ACC, XYZW, 30, vu->vf[5][2], VU_MADD);
    vu_ftoi(vu, 1, XYZ, 2, 0);
    vu_broadcast(vu, 3, XYZW, 31, vf0[3], VU_MADD);

    vu_broadcast(vu, ACC, XYZW, 21, vu->vf[6][0], VU_MUL);
    vu_broadcast(vu, ACC, XYZW, 22, vu->vf[6][1], VU_MADD);
    vu_broadcast(vu, 4, XYZW, 23, vu->vf[6][3], VU_MADD);

    vu_broadcast(vu, 9, X, 9, vu->q, VU_MUL);
    vu_fmac(vu, 10, XYZ, 26, vu->vf[3], VU_SUB);
    vu_broadcast(vu, 11, XYZW, 11, vu->q, VU_MUL);
    vu_broadcast(vu, 9, W, 26, vu->vf[9][0], VU_SUB);
    vu_fmac(vu, 12, XYZ, 10, vu->vf[10], VU_MUL);
    vu_broadcast(vu, 8, XYZ, 27, vu->vf[9][3], VU_MUL);
    vu_broadcast(vu, 7, W, 24, vu->vf[9][3], VU_MUL);

    vu_broadcast(vu, ACC, X, 11, vu->vf[11][1], VU_ADD);
    vu_broadcast(vu, 11, X, 25, vu->vf[11][2], VU_MADD);
    vu_broadcast(vu, ACC, X, 12, vu->vf[12][1], VU_ADD);
    vu_broadcast(vu, 9, X, 25, vu->vf[12][2], VU_MADD);
    vu_broadcast(vu, 11, X, 11, vu->vf[7][3], VU_ADD);
}

/* ============================================================================
 * Block 5: EE 0x00115B50 -> VU0 0x0000..0x06A0
 * Caller: func_L00_00672068 (0x0, 0x150, 0x2A0, 0x4A0)
 * ============================================================================ */

static void vu_115b50_color_pass(openrac_vu0_state* vu, unsigned reg_base) {
    vu->i = openrac_ee_f(0x3E99999Au); /* 0.3f */

    /* Each of the four registers is converted from integers with 12 fraction bits. */
    for (unsigned r = 0; r < 4; ++r) {
        vu_itof(vu, reg_base + r, XYZW, reg_base + r, 12);
    }

    /* Each register is transformed by the matrix rows vf1, vf2 and vf3, weighted by its x, y and
     * z. */
    for (unsigned r = 0; r < 4; ++r) {
        vu_broadcast(vu, ACC, XYZW, 1, vu->vf[reg_base + r][0], VU_MUL);
        vu_broadcast(vu, ACC, XYZW, 2, vu->vf[reg_base + r][1], VU_MADD);
        vu_broadcast(vu, reg_base + r, XYZW, 3, vu->vf[reg_base + r][2], VU_MADD);
    }

    /* Each register is multiplied lane by lane with vf9 into vf(11 + r). */
    for (unsigned r = 0; r < 4; ++r) {
        vu_fmac(vu, 11 + r, XYZW, 9, vu->vf[reg_base + r], VU_MUL);
    }

    /* The z of each product becomes its z plus its y plus its x scaled by vf31.z. */
    for (unsigned r = 0; r < 4; ++r) {
        vu_broadcast(vu, ACC, Z, 11 + r, vu->vf[11 + r][1], VU_ADD);
        vu_broadcast(vu, 11 + r, Z, 31, vu->vf[11 + r][0], VU_MADD);
    }

    /* Each register is scaled by the z that the previous loop left in its product. */
    for (unsigned r = 0; r < 4; ++r) {
        vu_broadcast(vu, reg_base + r, XYZW, reg_base + r, vu->vf[11 + r][2], VU_MUL);
    }

    vu_fmac(vu, ACC, XYZW, 0, vu->vf[9], VU_ADD);

    /* Each register becomes ACC (vf9 plus vf0) minus itself times vf31.w. */
    for (unsigned r = 0; r < 4; ++r) {
        vu_broadcast(vu, reg_base + r, XYZW, reg_base + r, vu->vf[31][3], VU_MSUB);
    }

    vu_broadcast(vu, ACC, XYZW, 0, vu->vf[29][0], VU_ADD);

    /* Each register becomes ACC (vf0 plus vf29.x) plus itself times I, which holds 0.3. */
    for (unsigned r = 0; r < 4; ++r) {
        vu_broadcast(vu, reg_base + r, XYZW, reg_base + r, vu->i, VU_MADD);
    }
}

/* 0x0000 (block 0x00115B50): Bank-A color/basis blend (vf5..vf8). */
void rac4_vu0_115b50_0(void) {
    vu_115b50_color_pass(OPENRAC_VU0, 5);
}

/* 0x0150 (block 0x00115B50): Bank-B color/basis blend (vf15..vf18). */
void rac4_vu0_115b50_150(void) {
    vu_115b50_color_pass(OPENRAC_VU0, 15);
}

static void vu_115b50_norm_pass(openrac_vu0_state* vu, unsigned v_base, unsigned n_base) {
    vu->i = openrac_ee_f(0x3FC00000u); /* 1.5f */

    /* Each of the three vector registers is converted from integers with 4 fraction bits. */
    for (unsigned r = 0; r < 3; ++r) {
        vu_itof(vu, v_base + r, XYZW, v_base + r, 4);
    }

    /* Each vector register has the matching register vf(1 + r) subtracted from it. */
    for (unsigned r = 0; r < 3; ++r) {
        vu_fmac(vu, v_base + r, XYZW, v_base + r, vu->vf[1 + r], VU_SUB);
    }

    vu_fmac(vu, ACC, XYZW, v_base + 0, vu->vf[v_base + 0], VU_MUL);
    vu_fmac(vu, ACC, XYZW, v_base + 1, vu->vf[v_base + 1], VU_MADD);
    vu_fmac(vu, 10, XYZW, v_base + 2, vu->vf[v_base + 2], VU_MADD);

    /* Fast inverse-sqrt seed #1 via float/int exponent bit manipulation. */
    vu_broadcast(vu, ACC, XYZW, 28, vu->vf[31][2], VU_ADD);
    vu_itof(vu, 11, XYZW, 10, 0);
    vu_broadcast(vu, 12, XYZW, 10, vu->vf[31][3], VU_MUL);
    vu_broadcast(vu, 11, XYZW, 11, vu->vf[31][3], VU_MSUB);
    vu_ftoi(vu, 10, XYZW, 11, 0);
    vu_fmac(vu, 11, XYZW, 10, vu->vf[10], VU_MUL);
    vu_fmac(vu, 12, XYZW, 10, vu->vf[12], VU_MUL);
    vu_broadcast(vu, ACC, XYZW, 10, vu->i, VU_MUL);
    vu_fmac(vu, 10, XYZW, 11, vu->vf[12], VU_MSUB);

    /* Each of the three normal registers is converted from integers with 12 fraction bits. */
    for (unsigned r = 0; r < 3; ++r) {
        vu_itof(vu, n_base + r, XYZW, n_base + r, 12);
    }

    /* Each vector register is scaled by vf10, the inverse square root estimate from the steps
     * above. */
    for (unsigned r = 0; r < 3; ++r) {
        vu_fmac(vu, v_base + r, XYZW, v_base + r, vu->vf[10], VU_MUL);
    }

    vu_fmac(vu, ACC, XYZW, v_base + 0, vu->vf[n_base + 0], VU_MUL);
    vu_fmac(vu, ACC, XYZW, v_base + 1, vu->vf[n_base + 1], VU_MADD);
    vu_fmac(vu, 10, XYZW, v_base + 2, vu->vf[n_base + 2], VU_MADD);

    /* Each normal register is scaled by vf10, which now holds, lane by lane, the sum of the
     * three vector registers times the matching normal registers. */
    for (unsigned r = 0; r < 3; ++r) {
        vu_fmac(vu, n_base + r, XYZW, n_base + r, vu->vf[10], VU_MUL);
    }

    /* Each normal register becomes vf28 plus the matching vector register, minus itself times
     * vf30.x. */
    for (unsigned r = 0; r < 3; ++r) {
        vu_fmac(vu, ACC, XYZW, 28, vu->vf[v_base + r], VU_ADD);
        vu_broadcast(vu, n_base + r, XYZW, n_base + r, vu->vf[30][0], VU_MSUB);
    }

    const unsigned tmp = n_base + 2; /* vf9 for 0x2A0, vf19 for 0x4A0 */
    vu_fmac(vu, ACC, XYZW, tmp, vu->vf[tmp], VU_ADD);
    vu_broadcast(vu, tmp, XYZW, 30, vf0[3], VU_MADD);
    vu_broadcast(vu, ACC, XYZW, 28, vu->vf[31][2], VU_ADD);
    vu_itof(vu, tmp, XYZW, tmp, 0);
    vu_broadcast(vu, tmp, XYZW, tmp, vu->vf[31][3], VU_MSUB);
    vu_ftoi(vu, tmp, XYZW, tmp, 0);

    vu_broadcast(vu, ACC, XYZW, 28, vu->vf[31][3], VU_ADD);
    vu_fmac(vu, n_base + 0, XYZW, n_base + 0, vu->vf[tmp], VU_MUL);
    vu_fmac(vu, n_base + 1, XYZW, n_base + 1, vu->vf[tmp], VU_MUL);

    /* Read snapshots so overlapping dst regs (vf6..vf9 / vf16..vf19) preserve sequential semantics. */
    const float a0[4] = {
        vu->vf[n_base + 0][0], vu->vf[n_base + 0][1], vu->vf[n_base + 0][2], vu->vf[n_base + 0][3]
    };
    const float a1[4] = {
        vu->vf[n_base + 1][0], vu->vf[n_base + 1][1], vu->vf[n_base + 1][2], vu->vf[n_base + 1][3]
    };
    vu_broadcast(vu, v_base + 2, X, 31, a0[0], VU_MADD);
    vu_broadcast(vu, v_base + 2, Y, 31, a1[0], VU_MADD);
    vu_broadcast(vu, v_base + 3, X, 31, a0[1], VU_MADD);
    vu_broadcast(vu, v_base + 3, Y, 31, a1[1], VU_MADD);
    vu_broadcast(vu, v_base + 4, X, 31, a0[2], VU_MADD);
    vu_broadcast(vu, v_base + 4, Y, 31, a1[2], VU_MADD);
    vu_broadcast(vu, v_base + 5, X, 31, a0[3], VU_MADD);
    vu_broadcast(vu, v_base + 5, Y, 31, a1[3], VU_MADD);
}

/* 0x02A0 (block 0x00115B50): Bank-A reflection/basis (vf4..vf9). */
void rac4_vu0_115b50_2a0(void) {
    vu_115b50_norm_pass(OPENRAC_VU0, 4, 7);
}

/* 0x04A0 (block 0x00115B50): Bank-B reflection/basis (vf14..vf19). */
void rac4_vu0_115b50_4a0(void) {
    vu_115b50_norm_pass(OPENRAC_VU0, 14, 17);
}

/* ============================================================================
 * Block-aware dispatchers for shared VU0 entry points (0x0, 0x160, vcallmsr)
 * ============================================================================ */

void rac4_vu0_entry_0x0(void) {
    /* Entry 0x0 is a different routine in each block. g_active_vu0_block, the last known block
     * passed to rac4_vu0_set_vif0_block, picks it; the 0x001170D0 save routine is the default. */
    switch (g_active_vu0_block) {
        case RAC4_VU0_BLOCK_100080:
            rac4_vu0_100080_start();
            break;
        case RAC4_VU0_BLOCK_100AE0:
            rac4_vu0_100ae0_0();
            break;
        case RAC4_VU0_BLOCK_115B50:
            rac4_vu0_115b50_0();
            break;
        case RAC4_VU0_BLOCK_1170D0:
        default:
            rac4_vu0_1170d0_save_all();
            break;
    }
}

void rac4_vu0_entry_0x160(void) {
    /* Entry 0x160 is the Bank-B ITOF15 pass in block 0x00100AE0 and the keyframe unpack in every
     * other block. */
    if (g_active_vu0_block == RAC4_VU0_BLOCK_100AE0) {
        rac4_vu0_100ae0_160();
    } else {
        rac4_vu0_160_anim();
    }
}

void rac4_vu0_call_vi27(uint32_t vi27) {
    const uint32_t addr = (vi27 & 0x7FFFu) * 8u;

    /* The VU address that the EE wrote to CMSAR0 selects the routine. An address with no
     * translation does nothing. */
    switch (addr) {
        case 0x0000u:
            rac4_vu0_entry_0x0();
            break;
        case 0x00B0u:
            rac4_vu0_b0_restore_vf16_vf23();
            break;
        case 0x00F0u:
            rac4_vu0_f0_restore_vf1_vf14();
            break;
        case 0x0150u:
            rac4_vu0_115b50_150();
            break;
        case 0x0160u:
            rac4_vu0_entry_0x160();
            break;
        case 0x0250u:
            rac4_vu0_250_anim_b();
            break;
        case 0x02A0u:
            rac4_vu0_115b50_2a0();
            break;
        case 0x02C0u:
            rac4_vu0_100ae0_2c0();
            break;
        case 0x0330u:
            rac4_vu0_330_anim();
            break;
        case 0x0420u:
            rac4_vu0_100ae0_420();
            break;
        case 0x04A0u:
            rac4_vu0_115b50_4a0();
            break;
        case 0x04B0u:
            rac4_vu0_4b0_anim_b();
            break;
        case 0x0580u:
            rac4_vu0_100ae0_580();
            break;
        case 0x0620u:
            rac4_vu0_620_anim_pos();
            break;
        case 0x0738u:
            rac4_vu0_738_bone_a();
            break;
        case 0x0858u:
            rac4_vu0_858_bone_b();
            break;
        case 0x0888u:
            rac4_vu0_888_skin3();
            break;
        case 0x0908u:
            rac4_vu0_908_skin2();
            break;
        case 0x0968u:
            rac4_vu0_968_skin1();
            break;
        case 0x0A40u:
            rac4_vu0_a40_basis();
            break;
        case 0x0AA8u:
            rac4_vu0_aa8_basis();
            break;
        default:
            break;
    }
}

/* Record the CMSAR0 instruction index written by the EE. */
void rac4_vu0_set_vi27(uint32_t vi27) {
    g_vu0_vi27 = vi27 & 0xFFFFu;
}

/* Start the current VIF0 block at the saved CMSAR0 index. */
void rac4_vu0_vcallmsr(void) {
    rac4_vu0_call_vi27(g_vu0_vi27);
}

/* Resume the skinning coroutine when the EE changes its handshake registers. */
void rac4_vu0_vi_sync(void) {
    /* A skinning run left waiting at a poll is resumed here, because the EE may have just
     * cleared vi1 or vi2. */
    if (g_vu0_100080_wait_pc != 0u) {
        rac4_vu0_100080_resume();
    }
}

/* Keep the local EE reference implementation available for comparison with hostgen. */
#ifdef OPENRAC_RAC4_VU0_REFERENCE_ANIM
/* Hand-written EE+VU0 animation keyframe evaluator and layer blender
 * (0x0046DC80..0x0046E0DC, L00: 0x005DF6B0 / 0x005DF928). These routines pass
 * non-ABI scratchpad pointers and toggle state across internal jal/jr helpers
 * and dispatch VU0 microprograms 0x160/0x330/0x620 via vcallmsr $vi27. */
typedef struct rac4_anim_ctx {
    uint32_t vi27;
    uint32_t s4;
    int32_t s1;
    int32_t s5;
    uint32_t s6;
    uint32_t t2, t3, t4;
    uint32_t t5, t6, t7, t9;
    int32_t t8;
    uint32_t a2, a3;
    openrac_ee_q out_at;
    openrac_ee_q out_v0;
    openrac_ee_q out_v1;
} rac4_anim_ctx;

static openrac_ee_q anim_q_zero(void) {
    openrac_ee_q q = {0, 0};

    return q;
}

static openrac_ee_q anim_q_u64(uint64_t lo) {
    openrac_ee_q q;

    q.lo = lo;
    q.hi = 0;
    return q;
}

static openrac_ee_q anim_q_s32(uint32_t v) {
    openrac_ee_q q;

    q.lo = (uint64_t)(int64_t)(int32_t)v;
    q.hi = 0;
    return q;
}

static openrac_ee_q anim_lq(uint32_t addr) {
    const uint32_t a = addr & ~15u;
    openrac_ee_q q;

    q.lo = openrac_ee_ld(a);
    q.hi = openrac_ee_ld(a + 8u);

    return q;
}

static void anim_sq(uint32_t addr, openrac_ee_q q) {
    const uint32_t a = addr & ~15u;

    openrac_ee_sd(a, q.lo);
    openrac_ee_sd(a + 8u, q.hi);
}

static void anim_qmtc2(unsigned reg, openrac_ee_q q) {
    /* Register 0 is the constant vf0 and is never written. */
    if (reg == 0) {
        return;
    }

    openrac_vu0_state* vu = OPENRAC_VU0;

    vu->vf[reg][0] = openrac_ee_f(q.lo);
    vu->vf[reg][1] = openrac_ee_f(q.lo >> 32);
    vu->vf[reg][2] = openrac_ee_f(q.hi);
    vu->vf[reg][3] = openrac_ee_f(q.hi >> 32);
}

static openrac_ee_q anim_qmfc2(unsigned reg) {
    const openrac_vu0_state* vu = OPENRAC_VU0;
    openrac_ee_q q;

    q.lo = (uint64_t)openrac_ee_bits(vu->vf[reg][0])
           | ((uint64_t)openrac_ee_bits(vu->vf[reg][1]) << 32);
    q.hi = (uint64_t)openrac_ee_bits(vu->vf[reg][2])
           | ((uint64_t)openrac_ee_bits(vu->vf[reg][3]) << 32);

    return q;
}

static void anim_lqc2(unsigned reg, uint32_t addr) {
    anim_qmtc2(reg, anim_lq(addr));
}

static void anim_sqc2(unsigned reg, uint32_t addr) {
    anim_sq(addr, anim_qmfc2(reg));
}

static void anim_setup(rac4_anim_ctx* st, uint32_t vi27_bytes, float f12, float f13) {
    openrac_vu0_state* vu = OPENRAC_VU0;

    memset(st, 0, sizeof *st);
    st->vi27 = vi27_bytes >> 3;
    st->s4 = 0x70000000u;
    const uint32_t t6_cnt = openrac_ee_lbu(st->s4 + 0x2003u);

    st->t7 = st->s4 + 0x2010u;
    st->a3 = st->s4 + 0x3000u;
    const uint32_t t5_cnt = openrac_ee_lbu(st->s4 + 0x2004u);

    vu->vf[28][0] = f13;
    vu->vf[28][1] = 0.0f;
    vu->vf[28][2] = 0.0f;
    vu->vf[28][3] = openrac_ps2_sub(1.0f, f13);

    vu->vf[31][0] = f12;
    vu->vf[31][1] = openrac_ee_f(0x70000000u);
    vu->vf[31][2] = openrac_ee_f(0x67800000u);
    vu->vf[31][3] = openrac_ps2_sub(1.0f, f12);

    const uint32_t a2_cnt = openrac_ee_lbu(st->s4 + 0x2005u);
    const uint32_t t9_cnt = openrac_ee_lbu(st->s4 + 0x2006u);

    st->t6 = st->t7 + (t6_cnt << 4);
    st->t5 = st->t7 + (t6_cnt << 4) + (t5_cnt << 3);
    st->a2 = st->a3 + (a2_cnt << 4);
    st->t9 = st->s4 + (t9_cnt << 6);
    st->s6 = st->t9;

    vu->vf[30][0] = 0.0f;
    vu->vf[30][1] = 0.0f;
    vu->vf[30][2] = 0.0f;
    vu->vf[30][3] = 0.0f;
    vu->vi[14] = 0x7Fu;
    vu->vi[13] = 1u;
    st->t8 = 1;
    st->t2 = (uint32_t)-0x20;
    st->t3 = (uint32_t)-0x1F;
    st->t4 = (uint32_t)-0x1E;
}

static void anim_step(rac4_anim_ctx* st) {
    const openrac_ee_q zero = anim_q_zero();

    /* Each pass decodes one keyframe entry (an op byte at t5 and 8 bytes at t6), counts it off
     * in s1, and runs the VU0 routine on it. The loop repeats only while s5 is positive and s1
     * is not 0; every other path returns. */
    for (;;) {
        const int8_t op = (int8_t)openrac_ee_lb(st->t5);

        st->t5 += 1u;
        const uint64_t raw_v0 = openrac_ee_ld(st->t6);

        st->t6 += 8u;
        const openrac_ee_q q_v0 = openrac_ee_mmi(OPENRAC_MMI_PEXTLB, zero, anim_q_u64(raw_v0), 0);

        st->s1 -= 1;

        openrac_ee_q q_v1, q_a0, q_at;

        /* The op byte selects where the entry's data comes from: 0x00 reads the t7 table, 0x18
         * the a3 tables, and any other op the packed a2 table, widened and added to the base at
         * t7. */
        if (op == 0x00) {
            q_v1 = anim_lq(st->t7);
            st->t2 += 0x20u;
            q_a0 = anim_lq(st->t7);
            st->t7 += 0x10u;
            q_at = openrac_ee_mmi(OPENRAC_MMI_PEXTLH, q_v1, anim_q_s32(st->t2), 0);
        } else if (op == 0x18) {
            q_a0 = anim_lq(st->a3 + 0x800u);
            st->t4 += 0x20u;
            q_v1 = anim_lq(st->a3);
            st->a3 += 0x10u;
            q_at = openrac_ee_mmi(OPENRAC_MMI_PEXTLH, q_a0, anim_q_s32(st->t4), 0);
        } else {
            q_v1 = anim_q_u64(openrac_ee_ld(st->a2));
            st->t3 += 0x20u;
            q_a0 = anim_q_u64(openrac_ee_ld(st->a2 + 0x800u));
            st->a2 += 8u;
            const openrac_ee_q q_base = anim_lq(st->t7);

            q_v1 = openrac_ee_mmi(OPENRAC_MMI_PEXTLB, q_v1, zero, 0);
            st->t7 += 0x10u;
            q_a0 = openrac_ee_mmi(OPENRAC_MMI_PEXTLB, q_a0, zero, 0);
            q_v1 = openrac_ee_mmi(OPENRAC_MMI_PSRAH, zero, q_v1, 6);
            q_a0 = openrac_ee_mmi(OPENRAC_MMI_PSRAH, zero, q_a0, 6);
            q_v1 = openrac_ee_mmi(OPENRAC_MMI_PADDH, q_v1, q_base, 0);
            q_a0 = openrac_ee_mmi(OPENRAC_MMI_PADDH, q_a0, q_base, 0);
            q_at = openrac_ee_mmi(OPENRAC_MMI_PEXTLH, q_a0, anim_q_s32(st->t3), 0);
        }

        const int neg = st->t8 < 0;

        st->t8 = -st->t8;
        const unsigned base_vf = neg ? 20u : 10u;

        anim_qmtc2(base_vf + 1u, q_at);
        anim_qmtc2(base_vf + 0u, openrac_ee_mmi(OPENRAC_MMI_PEXTLH, q_v1, q_v0, 0));
        anim_qmtc2(base_vf + 2u, openrac_ee_mmi(OPENRAC_MMI_PEXTUH, q_v1, q_v0, 0));
        anim_qmtc2(base_vf + 3u, openrac_ee_mmi(OPENRAC_MMI_PEXTUH, q_a0, zero, 0));

        /* With a positive s5 no result is read back: each entry only runs the VU0 routine, and
         * the loop goes on to the next one. */
        if (st->s5 > 0) {
            rac4_vu0_call_vi27(st->vi27);

            /* Go on to the next entry until s1, the count of entries left, reaches 0. */
            if (st->s1 != 0) {
                continue;
            }

            return;
        }
        /* vcallmsr $vi27 sits in the delay slot of `beq $s5, $zero`, so it always runs;
         * only reading $v1 ($vf26/$vf16) is skipped when $s5 == 0. */
        rac4_vu0_call_vi27(st->vi27);

        /* A second result (v1, from vf26 or vf16) is read back only when s5 is nonzero. */
        if (st->s5 != 0) {
            st->out_v1 = anim_qmfc2(neg ? 16u : 26u);
        }

        st->out_at = anim_qmfc2(neg ? 14u : 24u);
        st->out_v0 = anim_qmfc2(neg ? 15u : 25u);
        return;
    }
}

static void anim_load_prev_and_step(rac4_anim_ctx* st) {
    /* The sign of t8 picks the register bank: the pair at t9 + 0x100 and t9 + 0x140 goes into
     * vf24 and vf25 when it is negative, otherwise into vf14 and vf15. */
    if (st->t8 < 0) {
        anim_lqc2(24u, st->t9 + 0x100u);
        anim_lqc2(25u, st->t9 + 0x140u);
    } else {
        anim_lqc2(14u, st->t9 + 0x100u);
        anim_lqc2(15u, st->t9 + 0x140u);
    }

    anim_step(st);
}

int func_0046DC80(float f12) {
    rac4_anim_ctx st;

    rac4_vu0_entry_0x0();
    anim_setup(&st, 0x160u, f12, 0.0f);
    st.s5 = -1;
    st.t9 -= 0x80u;
    anim_step(&st);
    st.t6 -= 8u;
    anim_step(&st);
    st.t6 -= 8u;
    anim_step(&st);
    st.s1 = (int32_t)openrac_ee_lbu(st.s4 + 0x2008u);
    anim_step(&st);

    /* Store each result pair 0x80 bytes after the last one. The loop ends once anim_step has
     * used the last entry (s1 is 0). */
    for (;;) {
        anim_sq(st.t9 + 0x80u, st.out_at);
        st.t9 += 0x80u;
        anim_sq(st.t9 + 0x40u, st.out_v0);

        /* The count s1 is 0 after the last entry, so stop storing. */
        if (st.s1 == 0) {
            break;
        }

        anim_step(&st);
    }

    st.s1 = (int32_t)openrac_ee_lbu(st.s4 + 0x2009u);

    /* This pass runs only when the count byte at 0x2009 is nonzero. */
    if (st.s1 != 0) {
        /* Each entry is decoded and its result pair stored 0x10 past the two addresses in
         * out_v1. The loop ends when s1 reaches 0. */
        for (;;) {
            anim_step(&st);
            anim_sq((uint32_t)st.out_v1.lo + 0x10u, st.out_at);
            anim_sq((uint32_t)st.out_v1.hi + 0x10u, st.out_v0);

            /* The count s1 is 0 after the last entry, so stop. */
            if (st.s1 == 0) {
                break;
            }
        }
    }

    st.s1 = (int32_t)openrac_ee_lbu(st.s4 + 0x200Au);

    /* This pass runs only when the count byte at 0x200A is nonzero. */
    if (st.s1 != 0) {
        /* Each entry is decoded and its result pair stored 0x20 past the two addresses in
         * out_v1. The loop ends when s1 reaches 0. */
        for (;;) {
            anim_step(&st);
            anim_sq((uint32_t)st.out_v1.lo + 0x20u, st.out_at);
            anim_sq((uint32_t)st.out_v1.hi + 0x20u, st.out_v0);

            /* The count s1 is 0 after the last entry, so stop. */
            if (st.s1 == 0) {
                break;
            }
        }
    }

    rac4_vu0_b0_restore_vf16_vf23();
    rac4_vu0_f0_restore_vf1_vf14();

    return 0;
}

int func_L00_005DF6B0(float f12) {
    return func_0046DC80(f12);
}

int func_0046DEF8(float f12, float f13) {
    openrac_vu0_state* vu = OPENRAC_VU0;
    rac4_anim_ctx st;

    vu->vi[15] = 0u;
    rac4_vu0_entry_0x0();
    anim_setup(&st, 0x330u, f12, f13);
    st.s5 = 0;
    anim_step(&st);
    st.t6 -= 8u;
    anim_step(&st);

    const uint32_t base_j = openrac_ee_lbu(st.s4 + 0x2006u);
    const float c4d80 = openrac_ee_f(0x4D800000u);

    vu->vf[29][0] = c4d80;
    vu->vf[29][1] = c4d80;
    vu->vf[29][2] = c4d80;
    vu->vf[29][3] = 0.0f;
    vu->vi[15] = base_j & 0xFFFEu;

    st.s1 = (int32_t)openrac_ee_lbu(st.s4 + 0x2008u);
    st.t9 -= 0x100u;
    st.t6 -= 8u;
    anim_load_prev_and_step(&st);
    st.t9 += 0x80u;

    /* This pass runs only when the count byte at 0x2008 is nonzero. */
    if (st.s1 != 0) {
        /* Each entry is stepped after the pair at t9 + 0x100 is reloaded, and its result pair is
         * stored 0x80 bytes after the last one. The loop ends when s1 reaches 0. */
        for (;;) {
            anim_load_prev_and_step(&st);
            anim_sq(st.t9 + 0x80u, st.out_at);
            st.t9 += 0x80u;
            anim_sq(st.t9 + 0x40u, st.out_v0);

            /* The count s1 is 0 after the last entry, so stop. */
            if (st.s1 == 0) {
                break;
            }
        }
    }
    /* func_0046E068: flush final quaternion pair. */
    st.out_at = anim_qmfc2(st.t8 < 0 ? 14u : 24u);
    st.out_v0 = anim_qmfc2(st.t8 < 0 ? 15u : 25u);
    anim_sq(st.t9 + 0x80u, st.out_at);
    anim_sq(st.t9 + 0xC0u, st.out_v0);

    st.vi27 = 0x620u >> 3;
    st.s5 = 1;
    st.s1 = (int32_t)openrac_ee_lbu(st.s4 + 0x2009u);

    /* This pass runs only when the count byte at 0x2009 is nonzero. */
    if (st.s1 != 0) {
        anim_step(&st);
    }

    const uint32_t n_joints = openrac_ee_lbu(st.s4 + 0x2007u);
    uint32_t v0 = st.s6 - 0x40u;
    const uint32_t s7 = v0 + (n_joints << 6);

    /* The loop below always runs its body once, so it is skipped when there are no joints. */
    if (n_joints != 0u) {
        vu->vi[2] = openrac_ee_lbu(st.s4 + 0x2006u);
        vu->vi[3] = vu->vi[2];
        anim_lqc2(10u, st.s6 + 0x10u);
        vu_lq_slot(vu, 11u, XYZW, vu->vi[2]);
        vu->vi[2] = (vu->vi[2] + 1u) & 0xFFFFu;

        /* One joint of 0x40 bytes per pass. The loop ends when v0 reaches s7, the end of the
         * joint array. */
        do {
            vu_broadcast(vu, ACC, XYZW, 10u, vu->vf[28][3], VU_MUL);
            const int8_t flag = (int8_t)openrac_ee_lb(v0 + 0x7Du);

            vu_broadcast(vu, 12u, XYZW, 11u, vu->vf[28][0], VU_MADD);
            v0 += 0x40u;
            anim_lqc2(1u, v0 + 0x30u);
            anim_lqc2(10u, v0 + 0x50u);
            vu_lq_slot(vu, 11u, XYZW, vu->vi[2]);
            vu->vi[2] = (vu->vi[2] + 1u) & 0xFFFFu;

            /* A flag byte of 0 lets the blended result in vf12 be stored back to the joint
             * entry. Otherwise the entry keeps its value. */
            if (flag == 0) {
                anim_sqc2(12u, v0 + 0x10u);
            }

            vu_sq_slot(vu, 1u, XYZ, vu->vi[3]);
            vu->vi[3] = (vu->vi[3] + 1u) & 0xFFFFu;
        } while (v0 != s7);
    }

    st.s1 = (int32_t)openrac_ee_lbu(st.s4 + 0x200Au);

    /* This pass runs only when the count byte at 0x200A is nonzero. */
    if (st.s1 != 0) {
        anim_step(&st);
    }

    /* The loop below always runs its body once, so it is skipped when there are no joints. */
    if (n_joints != 0u) {
        vu->vi[2] = openrac_ee_lbu(st.s4 + 0x2006u);
        anim_lqc2(10u, st.s6 + 0x20u);
        v0 = st.s6 - 0x80u;
        int8_t at_flag = 1;

        vu_lq_slot(vu, 11u, XYZW, vu->vi[2]);
        vu->vi[2] = (vu->vi[2] + 1u) & 0xFFFFu;

        /* One joint of 0x40 bytes per pass. The loop ends when v0 reaches s7, the end of the
         * joint array. */
        do {
            vu_broadcast(vu, ACC, XYZW, 10u, vu->vf[28][3], VU_MUL);
            v0 += 0x40u;
            anim_lqc2(10u, v0 + 0xA0u);

            /* A flag byte of 0 lets the blended result in vf12 be stored back to the joint
             * entry. Otherwise the entry keeps its value. */
            if (at_flag == 0) {
                anim_sqc2(12u, v0 + 0x20u);
            }

            vu_broadcast(vu, 12u, XYZW, 11u, vu->vf[28][0], VU_MADD);
            at_flag = (int8_t)openrac_ee_lb(v0 + 0x7Du);
            vu_lq_slot(vu, 11u, XYZW, vu->vi[2]);
            vu->vi[2] = (vu->vi[2] + 1u) & 0xFFFFu;
        } while (v0 != s7);
    }

    rac4_vu0_b0_restore_vf16_vf23();
    rac4_vu0_f0_restore_vf1_vf14();

    return 0;
}

int func_L00_005DF928(float f12, float f13) {
    return func_0046DEF8(f12, f13);
}

#endif

#ifdef OPENRAC_RAC4_VU0_SELF_TEST
#include <windows.h>
#include <math.h>
#include <stdio.h>

openrac_vu0_state openrac_vu0;
uint8_t* openrac_guest_base = NULL;

static int approx(float a, float b, float eps) {
    return fabsf(a - b) <= eps;
}

static int test_a40_aa8(void) {
    const float m1[3][4] = {
        {1.0f, 2.0f, 3.0f, 4.0f},
        {5.0f, 6.0f, 7.0f, 8.0f},
        {9.0f, 10.0f, 11.0f, 12.0f},
    };
    const float m2[4][4] = {
        {2.0f, 0.0f, 1.0f, -1.0f},
        {0.0f, 3.0f, -2.0f, 0.5f},
        {1.0f, -1.0f, 4.0f, 2.0f},
        {10.0f, 20.0f, 30.0f, 40.0f},
    };
    memset(&openrac_vu0, 0, sizeof openrac_vu0);
    memcpy(openrac_vu0.vf[1], m1, sizeof m1);
    memcpy(openrac_vu0.vf[5], m2, sizeof m2);
    rac4_vu0_a40_basis();

    memcpy(openrac_vu0.vf[11], m1, sizeof m1);
    memcpy(openrac_vu0.vf[15], m2, sizeof m2);
    rac4_vu0_aa8_basis();

    /* Each of the four output columns, in both the 0xA40 result (vf20..vf23) and the 0xAA8
     * result (vf24..vf27). */
    for (unsigned col = 0; col < 4; ++col) {
        /* Each of the four lanes of the column. */
        for (unsigned lane = 0; lane < 4; ++lane) {
            float exp = m2[0][lane] * m1[0][col] + m2[1][lane] * m1[1][col]
                        + m2[2][lane] * m1[2][col] + (col == 3 ? m2[3][lane] : 0.0f);

            /* Both results must match the 3x3 product of the two matrices, plus the translation
             * row for the last column. */
            if (!approx(openrac_vu0.vf[20 + col][lane], exp, 1e-4f)
                || !approx(openrac_vu0.vf[24 + col][lane], exp, 1e-4f)) {
                return 0;
            }
        }
    }

    return 1;
}

static int test_1170d0_save_restore(void* data) {
    uint32_t saved[32][4];
    uint32_t expected_data[256][4];
    openrac_vu0_state expected_vu;

    memset(&openrac_vu0, 0, sizeof openrac_vu0);

    /* Give each of the 32 registers four distinct bit patterns, including a NaN and a negative
     * zero, offset by the register number so a swapped register or lane shows up. */
    for (unsigned reg = 0; reg < 32; ++reg) {
        saved[reg][0] = 0x7FC00000u | reg;
        saved[reg][1] = 0x80000000u | reg;
        saved[reg][2] = 0x3F800000u + reg;
        saved[reg][3] = 0xF0123400u + reg;
    }

    memcpy(openrac_vu0.vf, saved, sizeof saved);
    memcpy(&expected_vu, &openrac_vu0, sizeof expected_vu);

    memset(data, 0x5A, 0x1000u);
    memcpy(expected_data, data, sizeof expected_data);

    /* Registers vf16..vf23 are expected in slots 187..215, one slot every 4. */
    for (unsigned i = 0; i < 8; ++i) {
        memcpy(expected_data[187 + i * 4], saved[16 + i], sizeof saved[0]);
    }

    /* Registers vf1..vf14 are expected in slots 131..183, one slot every 4. */
    for (unsigned i = 0; i < 14; ++i) {
        memcpy(expected_data[131 + i * 4], saved[1 + i], sizeof saved[0]);
    }

    rac4_vu0_1170d0_save_all();

    /* The save must write exactly the expected slots and leave the VU0 state unchanged. */
    if (memcmp(data, expected_data, sizeof expected_data) != 0
        || memcmp(&openrac_vu0, &expected_vu, sizeof expected_vu) != 0) {
        return 0;
    }

    memset(openrac_vu0.vf, 0x33, sizeof saved);
    memset(expected_vu.vf, 0x33, sizeof saved);
    memcpy(expected_vu.vf[16], saved[16], 8 * sizeof saved[0]);
    rac4_vu0_b0_restore_vf16_vf23();

    /* The restore must reload vf16..vf23 from the saved slots and change nothing else. */
    if (memcmp(&openrac_vu0, &expected_vu, sizeof expected_vu) != 0) {
        return 0;
    }

    memcpy(expected_vu.vf[1], saved[1], 14 * sizeof saved[0]);
    rac4_vu0_f0_restore_vf1_vf14();

    return memcmp(&openrac_vu0, &expected_vu, sizeof expected_vu) == 0;
}

static int test_738_858(void) {
    /* Standard quaternion->basis weights: 0.5*(+-1,+-1,+-1,+1) so Q=1/den.w = 2/|q|^2. */
    const float c25[4] = {0.5f, -0.5f, -0.5f, 0.5f};
    const float c26[4] = {-0.5f, 0.5f, -0.5f, 0.5f};
    const float c27[4] = {-0.5f, -0.5f, 0.5f, 0.5f};
    const float c28[4] = {0.5f, 0.5f, 0.5f, 0.5f};

    /* Bank A (0x738): 90 deg around Z, scale=(2,3,4), pivot=(7,8,9,1), bit7 set -> vf1..4. */
    memset(&openrac_vu0, 0, sizeof openrac_vu0);
    openrac_vu0.vf[1][2] = 0.70710678f;
    openrac_vu0.vf[1][3] = 0.70710678f;
    openrac_vu0.vf[2][0] = 2.0f;
    openrac_vu0.vf[2][1] = 3.0f;
    openrac_vu0.vf[2][2] = 4.0f;
    openrac_vu0.vf[8][0] = 1.0f;
    openrac_vu0.vf[9][1] = 1.0f;
    openrac_vu0.vf[10][2] = 1.0f;
    openrac_vu0.vf[11][0] = 7.0f;
    openrac_vu0.vf[11][1] = 8.0f;
    openrac_vu0.vf[11][2] = 9.0f;
    openrac_vu0.vf[11][3] = 1.0f;
    openrac_vu0.vf[24][0] = 1.0f;
    openrac_vu0.vf[24][1] = 0.0f;
    memcpy(openrac_vu0.vf[25], c25, sizeof c25);
    memcpy(openrac_vu0.vf[26], c26, sizeof c26);
    memcpy(openrac_vu0.vf[27], c27, sizeof c27);
    memcpy(openrac_vu0.vf[28], c28, sizeof c28);
    const uint32_t bit7_set = 0x80u;

    memcpy(&openrac_vu0.vf[23][3], &bit7_set, 4);
    openrac_vu0.vi[2] = 5u;

    rac4_vu0_738_bone_a();

    /* After the bank A transform, one entry of each of the three scaled basis rows must have its
     * expected value, the pivot x must be in vf4, and vi2 must have counted up to 6. */
    if (!approx(openrac_vu0.vf[1][1], -2.0f, 1e-4f) || !approx(openrac_vu0.vf[2][0], 3.0f, 1e-4f)
        || !approx(openrac_vu0.vf[3][2], 4.0f, 1e-4f) || !approx(openrac_vu0.vf[4][0], 7.0f, 1e-4f)
        || openrac_vu0.vi[2] != 6u) {
        return 0;
    }

    /* Bank B (0x858): vi1==vi2 copies vf1..4 into vf19..22, bit7 clear -> scaled basis in vf16..18. */
    memset(&openrac_vu0, 0, sizeof openrac_vu0);
    openrac_vu0.vf[12][3] = 1.0f;
    openrac_vu0.vf[13][0] = 5.0f;
    openrac_vu0.vf[13][1] = 6.0f;
    openrac_vu0.vf[13][2] = 7.0f;
    openrac_vu0.vf[1][0] = 1.0f;
    openrac_vu0.vf[2][1] = 1.0f;
    openrac_vu0.vf[3][2] = 1.0f;
    openrac_vu0.vf[4][0] = -1.0f;
    openrac_vu0.vf[4][1] = 2.0f;
    openrac_vu0.vf[4][2] = -3.0f;
    openrac_vu0.vf[4][3] = 1.0f;
    openrac_vu0.vf[24][0] = 1.0f;
    memcpy(openrac_vu0.vf[25], c25, sizeof c25);
    memcpy(openrac_vu0.vf[26], c26, sizeof c26);
    memcpy(openrac_vu0.vf[27], c27, sizeof c27);
    memcpy(openrac_vu0.vf[28], c28, sizeof c28);
    const uint32_t match_idx = 0x05u;

    memcpy(&openrac_vu0.vf[29][3], &match_idx, 4);
    openrac_vu0.vi[2] = 5u;

    rac4_vu0_858_bone_b();

    /* After the bank B transform, the scale must sit on the diagonal of vf16..vf18, vf15.y must
     * be 2.0, and vi2 must have counted up to 6. */
    if (!approx(openrac_vu0.vf[16][0], 5.0f, 1e-5f) || !approx(openrac_vu0.vf[17][1], 6.0f, 1e-5f)
        || !approx(openrac_vu0.vf[18][2], 7.0f, 1e-5f)
        || !approx(openrac_vu0.vf[15][1], 2.0f, 1e-5f) || openrac_vu0.vi[2] != 6u) {
        return 0;
    }

    return 1;
}

static int test_100080_skin_and_coro(void) {
    /* Verify 0x968 (1-bone rigid), 0x908 (2-bone), 0x888 (3-bone) shared tail. */
    memset(&openrac_vu0, 0, sizeof openrac_vu0);
    const uint32_t pos_i[4] = {10, 20, 30, 1};

    const uint32_t w_1000[4] = {2048, 2048, 0, 0}; /* 0.5, 0.5 in Q12 */
    memcpy(openrac_vu0.vf[7], pos_i, sizeof pos_i);
    memcpy(openrac_vu0.vf[9], w_1000, sizeof w_1000);
    openrac_vu0.vf[10][0] = 1.0f;
    openrac_vu0.vf[11][1] = 1.0f;
    openrac_vu0.vf[12][2] = 1.0f;
    openrac_vu0.vf[13][0] = 1.0f;
    openrac_vu0.vf[13][1] = 2.0f;
    openrac_vu0.vf[13][2] = 3.0f;
    openrac_vu0.vf[14][0] = 2.0f;
    openrac_vu0.vf[15][1] = 2.0f;
    openrac_vu0.vf[16][2] = 2.0f;
    openrac_vu0.vf[17][0] = 3.0f;
    openrac_vu0.vf[17][1] = 4.0f;
    openrac_vu0.vf[17][2] = 5.0f;

    rac4_vu0_968_skin1();
    int32_t out_i[4];

    memcpy(out_i, openrac_vu0.vf[1], sizeof out_i);

    /* The rigid transform must give the position plus the translation, truncated to integers:
     * (11, 22, 33). */
    if (out_i[0] != 11 || out_i[1] != 22 || out_i[2] != 33) {
        return 0;
    }

    rac4_vu0_908_skin2();
    memcpy(out_i, openrac_vu0.vf[1], sizeof out_i);

    /* Blended: 1.5*10+2=17, 1.5*20+3=33, 1.5*30+4=49. */
    if (out_i[0] != 17 || out_i[1] != 33 || out_i[2] != 49) {
        return 0;
    }

    const uint32_t w_3b[4] = {1024, 1024, 2048, 0}; /* 0.25, 0.25, 0.5 in Q12 */
    memcpy(openrac_vu0.vf[9], w_3b, sizeof w_3b);
    openrac_vu0.vf[18][0] = 4.0f;
    openrac_vu0.vf[19][1] = 4.0f;
    openrac_vu0.vf[20][2] = 4.0f;
    openrac_vu0.vf[21][0] = 0.0f;
    openrac_vu0.vf[21][1] = 0.0f;
    openrac_vu0.vf[21][2] = 0.0f;
    rac4_vu0_888_skin3();
    memcpy(out_i, openrac_vu0.vf[1], sizeof out_i);

    /* 0.25*(1..)+(0.25)*(2..)+(0.5)*(4..) -> diag 2.75, trans (1, 1.5, 2) -> (28.5, 56.5, 84.5) trunc -> (28, 56, 84). */
    if (out_i[0] != 28 || out_i[1] != 56 || out_i[2] != 84) {
        return 0;
    }

    /* Coroutine check with vi3=0, vi4=0, vi5=0 -> enters flush (vi11=2), pauses on vi1/vi2, finishes on resume. */
    memset(&openrac_vu0, 0, sizeof openrac_vu0);
    rac4_vu0_set_vif0_block(RAC4_VU0_BLOCK_100080);
    rac4_vu0_entry_0x0();

    /* With vi3, vi4 and vi5 all 0 the run goes straight to the flush path and stops at the vi1
     * poll at 0x0780, with vi11 down to 1. */
    if (g_vu0_100080_wait_pc != 0x0780u || openrac_vu0.vi[11] != 1u
        || !approx(openrac_vu0.vf[15][0], 1.0f, 1e-5f)
        || !approx(openrac_vu0.vf[16][0], 3.0f, 1e-5f)) {
        return 0;
    }

    openrac_vu0.vi[1] = 0u;

    /* With vi1 clear the run goes on to the vi2 poll at 0x0858, with vi11 down to 0. */
    if (rac4_vu0_100080_resume() != 0x0858u || openrac_vu0.vi[11] != 0u) {
        return 0;
    }

    openrac_vu0.vi[2] = 0u;

    /* With vi2 clear the program runs to its end, so resume returns 0. */
    if (rac4_vu0_100080_resume() != 0u) {
        return 0;
    }

    /* Schedule check: vi3=1, vi4=1, vi5=1 traverses blend2 (Bank A) -> 0x560 (Bank B blend3) -> 0x1C8 (common_a Bank A) -> flush. */
    memset(&openrac_vu0, 0, sizeof openrac_vu0);
    openrac_vu0.vi[3] = 1u;
    openrac_vu0.vi[4] = 1u;
    openrac_vu0.vi[5] = 1u;
    openrac_vu0.vf[31][3] = 1.0f;
    rac4_vu0_set_vif0_block(RAC4_VU0_BLOCK_100080);
    rac4_vu0_entry_0x0();

    /* After one 2-weight half the run stops at the 0x0560 poll, with vi3 at 0 and vi4 still 1. */
    if (g_vu0_100080_wait_pc != 0x0560u || openrac_vu0.vi[3] != 0u || openrac_vu0.vi[4] != 1u) {
        return 0;
    }

    openrac_vu0.vi[1] = 0u; /* wakes into 0x580 (blend3 Bank B) -> vi4=0 -> 0x1C8 */

    /* The 3-weight half has run: vi4 is 0, vi5 is still 1, and the run stops at the 0x01C8 poll. */
    if (rac4_vu0_100080_resume() != 0x01C8u || openrac_vu0.vi[4] != 0u || openrac_vu0.vi[5] != 1u) {
        return 0;
    }

    openrac_vu0.vi[2] = 0u; /* wakes into 0x038 (common_a Bank A) -> vi5=0 -> 0x0F0 */

    /* The 1-weight half has run: vi5 is 0, and the run stops at the 0x00F0 poll. */
    if (rac4_vu0_100080_resume() != 0x00F0u || openrac_vu0.vi[5] != 0u) {
        return 0;
    }

    openrac_vu0.vi[1] = 0u; /* wakes into 0x110 (vi5==0 -> 0x7B0 flush) -> 0x858 */

    /* The first flush half has run: vi11 is 1, and the run stops at the 0x0858 poll. */
    if (rac4_vu0_100080_resume() != 0x0858u || openrac_vu0.vi[11] != 1u) {
        return 0;
    }

    openrac_vu0.vi[2] = 0u; /* wakes -> 0x6C8 -> 0x6D8 -> 0x780 */

    /* The second flush half has run: vi11 is 0, and the run stops at the 0x0780 poll. */
    if (rac4_vu0_100080_resume() != 0x0780u || openrac_vu0.vi[11] != 0u) {
        return 0;
    }

    openrac_vu0.vi[1] = 0u; /* wakes -> 0x7A0 (vi11==0) -> done */

    /* With vi1 clear the program runs to its end, so resume returns 0. */
    if (rac4_vu0_100080_resume() != 0u) {
        return 0;
    }

    rac4_vu0_set_vif0_block(RAC4_VU0_BLOCK_1170D0);

    return 1;
}

static int test_1170d0_anim_entries(void* data) {
    memset(data, 0, 0x1000u);
    memset(&openrac_vu0, 0, sizeof openrac_vu0);

    /* Slot table at VU0 data slots 10..17 -> vf14/vf15 values. */
    float (*slots)[4] = (float (*)[4])data;

    /* Fill the eight slots 10..17 with the values 1 to 32 in order, so that a gathered lane
     * shows which slot it came from. */
    for (unsigned s = 0; s < 8; ++s) {
        /* Each of the four lanes of the slot. */
        for (unsigned c = 0; c < 4; ++c) {
            slots[10 + s][c] = (float)(1 + s * 4 + c);
        }
    }

    const uint32_t idx0[4] = {10, 11, 12, 13};
    const uint32_t idx1[4] = {0, 2, 0, 4};
    const uint32_t idx2[4] = {14, 15, 16, 17};

    memcpy(openrac_vu0.vf[10], idx0, sizeof idx0);
    memcpy(openrac_vu0.vf[11], idx1, sizeof idx1);
    memcpy(openrac_vu0.vf[12], idx2, sizeof idx2);
    memcpy(openrac_vu0.vf[20], idx0, sizeof idx0);
    memcpy(openrac_vu0.vf[21], idx1, sizeof idx1);
    memcpy(openrac_vu0.vf[22], idx2, sizeof idx2);
    openrac_vu0.vf[31][0] = 1.0f;
    openrac_vu0.vf[31][1] = 2.0f;
    openrac_vu0.vf[31][2] = 0.5f;
    openrac_vu0.vf[31][3] = 1.0f;
    openrac_vu0.vi[14] = 0x1Fu;

    /* 0x160 Bank A (vi13 = 1 -> >=0, flipped to -1). */
    openrac_vu0.vi[13] = 1u;
    rac4_vu0_entry_0x160();

    /* After the bank A call, vi13 must be 0xFFFF, vf14 and vf15 must hold lanes gathered from
     * the slot table, and vf16.x and z must be vi4 and vi8 times vf31.z plus vf31.y. */
    if (openrac_vu0.vi[13] != 0xFFFFu || !approx(openrac_vu0.vf[14][0], 1.0f, 1e-5f)
        || !approx(openrac_vu0.vf[14][1], 6.0f, 1e-5f)
        || !approx(openrac_vu0.vf[15][3], 32.0f, 1e-5f)
        || !approx(openrac_vu0.vf[16][0], 8.5f, 1e-5f)
        || !approx(openrac_vu0.vf[16][2], 10.5f, 1e-5f)) {
        return 0;
    }

    /* 0x160 -> 0x250 Bank B (vi13 = -1 -> <0, flipped to 1). */
    rac4_vu0_entry_0x160();

    /* After the bank B call, vi13 must have flipped back to 1 and vf24 and vf25 must hold the
     * gathered values. */
    if (openrac_vu0.vi[13] != 1u || !approx(openrac_vu0.vf[24][0], 1.0f, 1e-5f)
        || !approx(openrac_vu0.vf[25][3], 32.0f, 1e-5f)) {
        return 0;
    }

    /* 0x330: dot1 negative triggers MSUB flip on vf14 with vf28.w=1, vf28.x=2. */
    uint32_t (*uslots)[4] = (uint32_t (*)[4])data;
    uslots[30][3] = 0u; /* ilw.w 0(vi15) == 0 -> enable vf14 update */
    uslots[31][3] = 1u; /* ilw.w 1(vi15) != 0 -> skip vf15 update */
    openrac_vu0.vi[15] = 30u;
    openrac_vu0.vi[13] = 1u;
    openrac_vu0.vf[14][0] = -1.0f;
    openrac_vu0.vf[14][1] = -1.0f;
    openrac_vu0.vf[14][2] = -1.0f;
    openrac_vu0.vf[14][3] = -1.0f;
    openrac_vu0.vf[28][0] = 2.0f;
    openrac_vu0.vf[28][3] = 1.0f;
    openrac_vu0.vf[29][0] = 7.0f;
    openrac_vu0.vf[29][1] = 8.0f;
    openrac_vu0.vf[29][2] = 9.0f;
    rac4_vu0_330_anim();

    /* vf14.x = (-1)*1 - (slot10.x=1)*2 = -3; vi15 stepped by 2 -> 32; slots[30..31].xyz == vf29.xyz */
    if (!approx(openrac_vu0.vf[14][0], -3.0f, 1e-5f) || openrac_vu0.vi[15] != 32u
        || !approx(slots[30][0], 7.0f, 1e-5f) || !approx(slots[31][2], 9.0f, 1e-5f)) {
        return 0;
    }

    /* 0x330 delay-slot check: when vi10 != 0 (both ilw.w != 0), vi1 still gets FSAND 0x2 (clears stale 99 -> 0 on positive Bank B dot). */
    uslots[30][3] = 1u;
    uslots[31][3] = 1u;
    openrac_vu0.vi[15] = 30u;
    openrac_vu0.vi[1] = 99u;
    rac4_vu0_330_anim();

    /* vi1 must be 0 after the call. The FSAND in the branch delay slot replaces the stale 99. */
    if (openrac_vu0.vi[1] != 0u) {
        return 0;
    }

    /* 0x620: unpacks 3 lanes and writes slots vi4 and vi8. */
    const uint32_t p0[4] = {10, 11, 12, 40};
    const uint32_t p2[4] = {14, 15, 16, 41};

    memcpy(openrac_vu0.vf[10], p0, sizeof p0);
    memcpy(openrac_vu0.vf[12], p2, sizeof p2);
    openrac_vu0.vi[13] = 0u;
    rac4_vu0_620_anim_pos();
    return approx(slots[40][0], 1.0f, 1e-5f) && approx(slots[40][1], 6.0f, 1e-5f)
           && approx(slots[40][2], 11.0f, 1e-5f) && approx(slots[41][0], 17.0f, 1e-5f)
           && approx(slots[41][2], 27.0f, 1e-5f);
}

static int test_100ae0_and_115b50(void) {
    /* Block 0x00100AE0: identity basis in vf24..26 and vf27..29, vf30=0, vf31=(1,2,3,1) */
    memset(&openrac_vu0, 0, sizeof openrac_vu0);
    const uint32_t v32768[4] = {32768u, 0u, 0u, 0u}; /* itof15(32768) == 1.0 */
    const uint32_t v65536[4] = {65536u, 0u, 0u, 0u}; /* itof15(65536) == 2.0 */
    memcpy(openrac_vu0.vf[1], v32768, sizeof v32768);
    memcpy(openrac_vu0.vf[5], v65536, sizeof v65536);
    openrac_vu0.vf[24][0] = 1.0f;
    openrac_vu0.vf[25][1] = 1.0f;
    openrac_vu0.vf[26][2] = 1.0f;
    openrac_vu0.vf[27][0] = 1.0f;
    openrac_vu0.vf[28][1] = 1.0f;
    openrac_vu0.vf[29][2] = 1.0f;
    openrac_vu0.vf[31][0] = 1.0f;
    openrac_vu0.vf[31][1] = 2.0f;
    openrac_vu0.vf[31][2] = 3.0f;

    rac4_vu0_set_vif0_block(RAC4_VU0_BLOCK_100AE0);
    rac4_vu0_entry_0x0();   /* 0x0 in 100AE0 -> vf9.x = 1 + 1 = 2 */
    rac4_vu0_entry_0x160(); /* 0x160 in 100AE0 -> vf13.x = 2 + 1 = 3 */

    /* The 0x0 and 0x160 entries of block 0x00100AE0 must leave 2 in vf9.x and 3 in vf13.x. */
    if (!approx(openrac_vu0.vf[9][0], 2.0f, 1e-5f) || !approx(openrac_vu0.vf[13][0], 3.0f, 1e-5f)) {
        return 0;
    }
    /* 0x2C0 adds onto vf9..12; with vf1=(2,0,3,0), mulz -> x=6 -> add -> vf1.x = 2 + 6 = 8 */
    openrac_vu0.vf[1][0] = 2.0f;
    openrac_vu0.vf[1][2] = 3.0f;
    rac4_vu0_call_vi27(0x2C0u / 8u);
    openrac_vu0.vf[5][0] = 1.0f;
    openrac_vu0.vf[5][2] = 4.0f;
    rac4_vu0_call_vi27(0x420u / 8u);

    /* After the 0x2C0 and 0x420 calls, vf1.x must be 8 and vf5.x must be 7. */
    if (!approx(openrac_vu0.vf[1][0], 8.0f, 1e-5f) || !approx(openrac_vu0.vf[5][0], 7.0f, 1e-5f)) {
        return 0;
    }

    /* 0x580 sanity: rsqrt(25x=1 / 9x=4) = 0.5 -> vf11.x = (2*3) * 0.5 = 3; negative vf11.x clamps vf13.x to 0. */
    memset(&openrac_vu0, 0, sizeof openrac_vu0);
    openrac_vu0.vf[25][0] = 1.0f;
    openrac_vu0.vf[9][0] = 4.0f;
    openrac_vu0.vf[10][0] = 2.0f;
    openrac_vu0.vf[4][0] = 3.0f;
    openrac_vu0.vf[11][0] = -5.0f;
    openrac_vu0.vf[8][0] = 7.0f;
    rac4_vu0_100ae0_580();

    /* vf11.x must be 3, the negative input vf11.x must clamp vf13.x to 0, and so vf2.x is 0. */
    if (!approx(openrac_vu0.vf[11][0], 3.0f, 1e-5f) || openrac_vu0.vf[13][0] != 0.0f
        || openrac_vu0.vf[2][0] != 0.0f) {
        return 0;
    }

    /* Block 0x00115B50: 0x0 & 0x150 color pass: 0.5 + (3 - 6*1*0)*0.3 = 1.4f */
    memset(&openrac_vu0, 0, sizeof openrac_vu0);
    const uint32_t q12_one[4] = {4096u, 0u, 0u, 0u};

    memcpy(openrac_vu0.vf[5], q12_one, sizeof q12_one);
    memcpy(openrac_vu0.vf[15], q12_one, sizeof q12_one);
    openrac_vu0.vf[1][0] = 2.0f;
    openrac_vu0.vf[9][0] = 3.0f;
    openrac_vu0.vf[29][0] = 0.5f;
    openrac_vu0.vf[31][3] = 1.0f;
    rac4_vu0_set_vif0_block(RAC4_VU0_BLOCK_115B50);
    rac4_vu0_entry_0x0();
    rac4_vu0_call_vi27(0x150u / 8u);

    /* Both banks' color passes must give 0.5 + (3 - 0) * 0.3 = 1.4 in x. */
    if (!approx(openrac_vu0.vf[5][0], 1.4f, 1e-5f) || !approx(openrac_vu0.vf[15][0], 1.4f, 1e-5f)) {
        return 0;
    }

    /* Block 0x00115B50: 0x2A0 & 0x4A0 fast-inv-sqrt + UV projection. */
    memset(&openrac_vu0, 0, sizeof openrac_vu0);
    const uint32_t q4_one[4] = {16u, 0u, 0u, 0u};
    const uint32_t n_q12[4] = {4096u, 0u, 0u, 0u};

    memcpy(openrac_vu0.vf[4], q4_one, sizeof q4_one);
    memcpy(openrac_vu0.vf[7], n_q12, sizeof n_q12);
    memcpy(openrac_vu0.vf[14], q4_one, sizeof q4_one);
    memcpy(openrac_vu0.vf[17], n_q12, sizeof n_q12);
    openrac_vu0.vf[28][0] = (float)0x5F3759DFu;
    openrac_vu0.vf[30][0] = 1.0f;
    openrac_vu0.vf[31][3] = 0.5f;
    rac4_vu0_115b50_2a0();
    rac4_vu0_115b50_4a0();
    rac4_vu0_set_vif0_block(RAC4_VU0_BLOCK_1170D0);
    return isfinite(openrac_vu0.vf[6][0]) && isfinite(openrac_vu0.vf[16][0])
           && approx(openrac_vu0.vf[6][0], openrac_vu0.vf[16][0], 1e-6f);
}

int main(void) {
    openrac_guest_base = VirtualAlloc(NULL, OPENRAC_VU0_DATA + 0x1000u, MEM_RESERVE, PAGE_NOACCESS);

    /* Without reserved guest addresses the test cannot run, so stop with an error. */
    if (!openrac_guest_base) {
        fputs("VU0 blocks2 self-test could not reserve guest addresses\n", stderr);
        return 1;
    }

    void* data = VirtualAlloc(G(OPENRAC_VU0_DATA), 0x1000u, MEM_COMMIT, PAGE_READWRITE);

    /* Without a committed data page the test cannot run, so release the reservation and stop
     * with an error. */
    if (!data) {
        VirtualFree(openrac_guest_base, 0, MEM_RELEASE);
        fputs("VU0 blocks2 self-test could not commit data page\n", stderr);
        return 1;
    }

    const int a40_ok = test_a40_aa8();
    const int sr_ok = test_1170d0_save_restore(data);
    const int bone_ok = test_738_858();
    const int anim_ok = test_1170d0_anim_entries(data);
    const int s3_ok = test_100080_skin_and_coro();
    const int b45_ok = test_100ae0_and_115b50();

    VirtualFree(openrac_guest_base, 0, MEM_RELEASE);
    printf(
        "0xA40/0xAA8: %s\n0x0/0xB0/0xF0 (1170D0): %s\n0x738/0x858: "
        "%s\n0x160/0x250/0x330/0x4B0/0x620 (1170D0): %s\n0x100080 (0x0/0x888/0x908/0x968): "
        "%s\n0x100AE0 + 0x115B50: %s\n",
        a40_ok ? "PASS" : "FAIL",
        sr_ok ? "PASS" : "FAIL",
        bone_ok ? "PASS" : "FAIL",
        anim_ok ? "PASS" : "FAIL",
        s3_ok ? "PASS" : "FAIL",
        b45_ok ? "PASS" : "FAIL"
    );

    return !(a40_ok && sr_ok && bone_ok && anim_ok && s3_ok && b45_ok);
}
#endif
