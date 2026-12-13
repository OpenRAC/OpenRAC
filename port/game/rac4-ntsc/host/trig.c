/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Deadlocked VU0 scalar trigonometry, reconstructed from its retail patch.
 * The VIF MPG packet at 0x0010F1E0 loads 148 instruction pairs at 0xB10.
 * Entry 0xC78 shifts x by pi/2; 0xC88 evaluates the sine polynomial.
 * This is a native implementation, not a matching claim
 * (common/lib/vu0_sine.h).
 */
#include "game/common/lib/vu0_sine.h"
#include "openrac/ee.h"

/* The patch's constants (its LOI pairs), as numbers: pi/2 at 0xC78 (0x3FC90FDB), pi at 0xC88
 * (0x40490FDB), and c7, c9, c3, c5 at 0xCC0, 0xCC8, 0xCD0, 0xCE0 (0xB94FB21F, 0x362E9C14,
 * 0xBE2AAAA4, 0x3C08873E). It has no -pi of its own: pi negated. */
static const openrac_vu0_sine_program program = {
    .half_pi = 0x1.921fb6p+0f,
    .pi = 0x1.921fb6p+1f,
    .minus_pi = -0x1.921fb6p+1f,
    .series = {-0x1.555548p-3f, 0x1.110e7cp-7f, -0x1.9f643ep-13f, 0x1.5d3828p-19f},
    .order = OPENRAC_VU0_SINE_HALVES,
};

/* Returns the cosine of `angle` (radians) as the game's VU0 routine computes it. */
float func_00453928(float angle) {
    return openrac_vu0_cosine(&program, angle);
}

/* Returns the sine of `angle` (radians) as the game's VU0 routine computes it. */
float func_00453940(float angle) {
    return openrac_vu0_sine(&program, angle);
}

/* Entry 0xC60 (hostgen.json asm.vu0_programs), which func_004F2728 starts with vcallms: its first
 * pair copies vf15.x to vf15.y (ADDx.y vf15, vf00, vf15x, beside LOI pi/2), the next adds pi/2 to
 * y (ADDi.y) and branches to the sine at 0xC88, which works on both: x the sine and y the cosine
 * of the angle in vf15.x. */
void rac4_vu0_sincos(void) {
    const float angle = OPENRAC_VU0->vf[15][0];

    OPENRAC_VU0->vf[15][0] = openrac_vu0_sine(&program, angle);
    OPENRAC_VU0->vf[15][1] = openrac_vu0_cosine(&program, angle);
}

/* Entries 0xC78 (cosine) and 0xC88 (sine) started with vcallms on vf15.x (func_004DF468 and
 * others): the result in vf15.x. 0xC78's first pair copies x to y as 0xC60's does, and the sine
 * at 0xC88 works on both, so y is left the sine. */
void rac4_vu0_cosine(void) {
    const float angle = OPENRAC_VU0->vf[15][0];

    OPENRAC_VU0->vf[15][0] = openrac_vu0_cosine(&program, angle);
    OPENRAC_VU0->vf[15][1] = openrac_vu0_sine(&program, angle);
}

void rac4_vu0_sine(void) {
    OPENRAC_VU0->vf[15][0] = openrac_vu0_sine(&program, OPENRAC_VU0->vf[15][0]);
}

/* The levels' copies (catalogue rows "main", level 0's place first). */
float func_L00_005BCE00(float angle) {
    return func_00453928(angle);
}

float func_L00_005BCE18(float angle) {
    return func_00453940(angle);
}

/* The rotation matrices built on func_004FE148, which starts the sincos at 0xC60 and hands the
 * sine back in $f1 and the cosine in $f2 (qmfc2, then prot3w): no prototype returns two floats,
 * so a translation of its callers read both as 0 and every matrix came out empty (the Boot Camp
 * pad's red light column, func_L01_00555028, collapsed to its axis). Each zeroes the matrix's
 * three rows, sets its axis to 1 and writes cos, sin, -sin, cos as its assembly does; the
 * four-row ones also set row 3 to vf0 (0, 0, 0, 1). */
enum Rac4Axis {
    RAC4_AXIS_X,
    RAC4_AXIS_Y,
    RAC4_AXIS_Z
};

static void rac4_rotation(openrac_u32 m, float angle, enum Rac4Axis axis, int four_rows) {
    const float s = openrac_vu0_sine(&program, angle);
    const float c = openrac_vu0_cosine(&program, angle);

    openrac_ee_sq(m + 0x00, 0, 0);
    openrac_ee_sq(m + 0x10, 0, 0);
    openrac_ee_sq(m + 0x20, 0, 0);

    /* The four-row matrices also set row 3 to vf0 (0, 0, 0, 1). */
    if (four_rows) {
        openrac_ee_sq(m + 0x30, 0, 0x3F80000000000000ull);
    }

    /* Each axis has its own places for the 1 and for cos, sin, -sin, cos, as the function it stands
     * for writes them. */
    switch (axis) {
        case RAC4_AXIS_X: /* func_004FE178, func_004FE1B8 */
            openrac_ee_sw(m + 0x00, 0x3F800000u);
            openrac_ee_swc1(m + 0x14, c);
            openrac_ee_swc1(m + 0x18, s);
            openrac_ee_swc1(m + 0x24, -s);
            openrac_ee_swc1(m + 0x28, c);
            break;
        case RAC4_AXIS_Y: /* level 0's 0x00695700 */
            openrac_ee_swc1(m + 0x00, c);
            openrac_ee_swc1(m + 0x08, -s);
            openrac_ee_sw(m + 0x14, 0x3F800000u);
            openrac_ee_swc1(m + 0x20, s);
            openrac_ee_swc1(m + 0x28, c);
            break;
        case RAC4_AXIS_Z: /* func_004FE1F0 */
            openrac_ee_swc1(m + 0x00, c);
            openrac_ee_swc1(m + 0x04, s);
            openrac_ee_swc1(m + 0x10, -s);
            openrac_ee_swc1(m + 0x14, c);
            openrac_ee_sw(m + 0x28, 0x3F800000u);
            break;
    }
}

int func_004FE178(int m, float angle) {
    rac4_rotation((openrac_u32)m, angle, RAC4_AXIS_X, 1);
    return 0;
}

int func_004FE1B8(int m, float angle) {
    rac4_rotation((openrac_u32)m, angle, RAC4_AXIS_X, 0);
    return 0;
}

int func_004FE1F0(int m, float angle) {
    rac4_rotation((openrac_u32)m, angle, RAC4_AXIS_Z, 0);
    return 0;
}

/* The levels' copies (catalogue rows "main", level 0's place first), and level 1's own. */
int func_L00_00695688(int m, float angle) {
    return func_004FE178(m, angle);
}

int func_L00_006956C8(int m, float angle) {
    return func_004FE1B8(m, angle);
}

int func_L00_00695700(int m, float angle) {
    rac4_rotation((openrac_u32)m, angle, RAC4_AXIS_Y, 0);
    return 0;
}

int func_L00_00695738(int m, float angle) {
    return func_004FE1F0(m, angle);
}

int func_L01_00652110(int m, float angle) {
    rac4_rotation((openrac_u32)m, angle, RAC4_AXIS_Z, 1);
    return 0;
}
