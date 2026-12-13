/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Ratchet: Deadlocked (NTSC-U): native level renderers (modeled on rac3-pal/host/render.c),
 * plus tail-jump thunk wrappers whose 8-byte MIPS `j <target>; nop` bodies do not expose
 * their target's argument registers to hostgen's signature pass.
 */
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "game_protos.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"

/* Level 0's globals, relocated to whichever level is currently loaded. */
#define L00(a) OPENRAC_LDATA(0, (gaddr)(a))

/* Level 0's addresses (verified from 00_multiplayer_menu.elf):
 * - list_pointer: DrawTfrag (0x0066E638 + 0x88) reads 0x00222EE0
 * - camera_rows: BuildViewMatrices (0x005ABAA8 + 0x14/0x30) uses 0x0022C9E0 (eye -0x20, view -0x160)
 * - view_context: BuildViewMatrices/UpdateFog uses 0x0023C640 (+0xB0/+0xB4 tan half-FOV)
 * - moby_max_distance: MobyProc (0x005E4618 + 0x170) lw $s7, -13543($gp) = 0x00222498
 * - moby_groups: MobyProc (0x005E4618 + 0xBC) copies 0x0023FC80 to SPR+0x3800
 * - sky_matrix: 0x0066A378 writes 4x4 matrix to 0x0032ACE0 before calling SkyDrawShell 0x00669BC8
 */
#define LIST_POINTER 0x00222EE0u
#define CAMERA_ROWS 0x0022C9E0u
#define VIEW_CONTEXT 0x0023C640u
#define MOBY_MAX_DISTANCE 0x00222498u
#define MOBY_GROUPS 0x0023FC80u
#define SKY_MATRIX 0x0032ACE0u

static void anchor_levels(void) {
    const gaddr ptr = L00(LIST_POINTER);

    /* A missing or out-of-memory list pointer leaves the frame recorder with no place. */
    if (ptr == 0 || ptr >= 0x02000000u) {
        openrac_frame_anchor(0);
        return;
    }

    const gaddr at = GREF(gaddr, ptr);

    openrac_frame_anchor(at < 0x02000000u ? at : 0);
}

/* DrawTfrag (L00:0x0066E638): terrain pass and world anchor in the display list. */
int func_L00_0066E638(void) {
    openrac_game_draw(OPENRAC_DRAW_TERRAIN);
    anchor_levels();
    openrac_frame_world(OPENRAC_DRAW_TERRAIN);
    return 0;
}

/* DrawTies (L00:0x006703A0). */
void func_L00_006703A0(void) {
    openrac_game_draw(OPENRAC_DRAW_TIES);
}

/* DrawShrubs (L00:0x00666EF8). */
void func_L00_00666EF8(void) {
    openrac_game_draw(OPENRAC_DRAW_SHRUBS);
}

/* SkyDrawShell (L00:0x00669BC8). */
int func_L00_00669BC8(int shell) {
    openrac_game_world_view();
    const gaddr mat = L00(SKY_MATRIX);

    float m[16] = {
        1.0f,
        0.0f,
        0.0f,
        0.0f,
        0.0f,
        1.0f,
        0.0f,
        0.0f,
        0.0f,
        0.0f,
        1.0f,
        0.0f,
        0.0f,
        0.0f,
        0.0f,
        1.0f,
    };

    /* The shell's matrix is read from the level when it lies in main memory; otherwise the identity
     * stands. */
    if (mat != 0 && mat + sizeof(m) <= 0x02000000u) {
        memcpy(m, G(mat), sizeof(m));
    }

    openrac_game_sky_shell(shell, m);
    openrac_game_draw(OPENRAC_DRAW_SKY);

    return 0;
}

/* MobyProc's drawn flag (+0x31), matching Deadlocked's MobyProc (0x005E4618):
 * occlusion bytes are at +0x2E (mask) and +0x2F (group index), modeBits at +0x34,
 * alpha at +0x23, drawDist at +0x32, state at +0x20. */
static void mark_drawn_mobys_at(
    gaddr first, int count, gaddr cam_rows, gaddr view_ctx, gaddr max_dist_addr, gaddr groups_addr
) {
    /* A list outside the 32 MB of main memory has no mobys to mark. */
    if (first == 0 || first >= 0x02000000u) {
        return;
    }

    /* A table of the level that is not in main memory yet leaves nothing to test against, so the
     * flags stay as they are. */
    if (cam_rows < 0x160u || cam_rows >= 0x02000000u || view_ctx == 0 || view_ctx >= 0x02000000u
        || max_dist_addr == 0 || max_dist_addr >= 0x02000000u || groups_addr == 0
        || groups_addr + 0x80u > 0x02000000u) {
        return;
    }

    float eye[3], block[12], rows[12], tx, ty;
    memcpy(eye, G(cam_rows - 0x20u), sizeof(eye));
    memcpy(block, G(cam_rows - 0x160u), sizeof(block));

    /* The view block's columns give the depth, side and height rows the test projects onto. */
    for (int c = 0; c < 3; ++c) {
        rows[c] = block[c * 4 + 2];
        rows[4 + c] = -block[c * 4 + 0];
        rows[8 + c] = -block[c * 4 + 1];
    }

    memcpy(&tx, G(view_ctx + 0xB0u), 4);
    memcpy(&ty, G(view_ctx + 0xB4u), 4);

    /* A tangent outside a sane range means the view context is not set yet, so a 4:3 default
     * stands. */
    if (!(tx > 0.05f && tx < 10.0f)) {
        tx = 0.63f;
    }

    /* Without a sane vertical tangent it follows the horizontal one at the 4:3 picture's ratio. */
    if (!(ty > 0.05f && ty < 10.0f)) {
        ty = tx * 0.756f;
    }

    const float kx = sqrtf(1.0f + tx * tx);
    const float ky = sqrtf(1.0f + ty * ty);
    const gaddr end = first + (gaddr)count * 0x100u;
    const int max_distance = GREF(int, max_dist_addr);
    const uint8_t* groups = G(groups_addr);

    /* Each moby of the list: `count` of them, or up to the end marker for -1, at most 4096. */
    for (gaddr m = first; (count < 0 || m != end) && m - first < 0x100u * 4096u; m += 0x100u) {
        /* A record that would run past main memory ends the walk. */
        if (m + 0x100u > 0x02000000u) {
            break;
        }

        uint8_t* b = G(m);
        const int8_t state = (int8_t)b[0x20];

        /* A state of -1 ends the moby list. */
        if (state == -1) {
            break;
        }

        /* Any other negative state is a moby not in play, whose flag stays as it is. */
        if (state < 0) {
            continue;
        }

        const uint8_t grp = b[0x2F];

        int drawn = (grp < 0x80u && (b[0x2E] & groups[grp]) != 0)
                    && (*(uint16_t*)(b + 0x34) & 0x81) == 0 && b[0x23] >= 8;

        /* A moby that passes the group and mode tests is then tested against its draw distance and
         * the view. */
        if (drawn) {
            float sphere[4];

            memcpy(sphere, b, sizeof(sphere));
            const float r = sphere[3] / 1024.0f;

            const float d[3] = {
                sphere[0] / 1024.0f - eye[0],
                sphere[1] / 1024.0f - eye[1],
                sphere[2] / 1024.0f - eye[2],
            };
            int distance = *(int16_t*)(b + 0x32);

            /* A moby's own draw distance is capped at the level's, when the level has one. */
            if (max_distance > 0 && distance > max_distance) {
                distance = max_distance;
            }

            const float z = d[0] * rows[0] + d[1] * rows[1] + d[2] * rows[2];
            const float x = d[0] * rows[4] + d[1] * rows[5] + d[2] * rows[6];
            const float y = d[0] * rows[8] + d[1] * rows[9] + d[2] * rows[10];

            drawn = z <= (float)distance && z + r > 32.0f / 1024.0f && fabsf(x) - r * kx <= tx * z
                    && fabsf(y) - r * ky <= ty * z;
        }

        b[0x31] = (uint8_t)(drawn ? 1 : 0);
    }
}

static void mark_drawn_mobys(gaddr first, int count) {
    mark_drawn_mobys_at(
        first, count, L00(CAMERA_ROWS), L00(VIEW_CONTEXT), L00(MOBY_MAX_DISTANCE), L00(MOBY_GROUPS)
    );
}

/* MobyProc (L00:0x005E4618): returns unchanged job list end `a1` (stored by func_L00_005DEB48). */
int func_L00_005E4618(int a0, int a1, int a2, int a3) {
    (void)a3;
    mark_drawn_mobys((gaddr)a0, a2);
    anchor_levels();

    /* The whole list (a2 is -1) is the world's pass, which marks where its mobys go. */
    if (a2 < 0) {
        openrac_frame_world_mobys();
    }

    openrac_game_draw(OPENRAC_DRAW_MOBYS);
    openrac_frame_mobys((gaddr)a0, a2);

    return a1;
}

/* 8-byte MIPS tail-jump thunks (`j <target>; nop`) whose 1-argument signature is hidden from
 * hostgen's instruction scan because the thunk never touches $a0 itself. */
int func_L00_00520F68(unsigned int a0) {
    return func_L00_004FAD28((gaddr)a0);
}

int func_L00_005E4298(int a0) {
    return func_L00_005E1090(a0);
}

int func_L01_0058E0D8(int a0) {
    return func_L00_005E1090(a0);
}

/* DrawFrame's per-frame scratchpad vertex lighting and GIF texture-packet patching passes
 * (1:1 equivalents of rac3-pal/host/render.c's TfragLighting/TfragGifs/TieColours/TieGifs/
 * ShrubLighting/ShrubGifs/MobyGifs): the extracted level carries its own vertex lighting
 * and textures, and the native renderers do not build console GIF/VU1 packets. */
int func_L00_0066F768(int a0) {
    (void)a0;
    return 0;
}

int func_L00_0066E598(void) {
    return 0;
}

int func_L00_00674160(void) {
    return 0;
}

void func_L00_006702E0(void) {}

int func_L00_00668B80(int a0) {
    (void)a0;
    return 0;
}

void func_L00_00666DF0(void) {}

int func_L00_005DE2A8(void) {
    return 0;
}

/* The loading screen between levels (the flight to Dreadzone Station after a New Game): the boot
 * program's func_004F5C80 runs once a frame while it shows, and nowhere else (PCSX2: 60 calls a
 * second over the flight, none in Boot Camp). Its mobys (the planet 7683 and the ship 10086 of
 * loading pack 1, at 0x00962580 in retail) are drawn by the boot program's own MobyProc,
 * func_00470BF0, with the boot program's globals: the level copy's camera rows 0x0022C9E0, view
 * context 0x0023C640 and moby groups 0x0023FC80 are 0x00229BE0, 0x00237240 and 0x0023A880 there
 * (its instructions against level 0's copy); the draw distance word is $gp's, the same. */
#define BOOT_CAMERA_ROWS 0x00229BE0u
#define BOOT_VIEW_CONTEXT 0x00237240u
#define BOOT_MOBY_GROUPS 0x0023A880u

int func_004F5C80__game(int a0);
int func_00470BF0__game(int a0, int a1, int a2, int a3);

static unsigned g_frame = 1;
static unsigned g_loading_frame = 0;

static void count_frames(unsigned frame) {
    g_frame = frame + 1;
}

void rac4_loading_install(void) {
    openrac_game_on_frame = count_frames;
}

/* Whether the loading screen showed this frame or the last. */
int rac4_loading_active(void) {
    return g_loading_frame != 0 && g_frame - g_loading_frame <= 1;
}

int func_004F5C80(int a0) {
    g_loading_frame = g_frame;
    return func_004F5C80__game(a0);
}

/* The boot program's MobyProc: over the loading screen, the mobys are the loading world's (level
 * 97, extracted from the pack) and drawn natively, as the levels' copy draws theirs; elsewhere the
 * game's own. */
int func_00470BF0(int a0, int a1, int a2, int a3) {
    /* Outside the loading screen the game's own MobyProc runs. */
    if (!rac4_loading_active()) {
        return func_00470BF0__game(a0, a1, a2, a3);
    }

    mark_drawn_mobys_at(
        (gaddr)a0, a2, BOOT_CAMERA_ROWS, BOOT_VIEW_CONTEXT, MOBY_MAX_DISTANCE, BOOT_MOBY_GROUPS
    );
    /* Its list ends at a moby whose state is -1 (a2 is -1: "to the end"); no level list holds it
     * for openrac_frame_world_mobys, so the mobys go to the frame by their count. */
    int count = a2;

    /* A count of -1 means the list runs to its end marker, so the records up to it are counted. */
    if (count < 0 && a0 != 0 && (gaddr)a0 < 0x02000000u) {
        count = 0;

        /* The count stops at the end marker (state -1), at 4096 records or at the end of main
         * memory. */
        while ((gaddr)a0 + 0x100u * (gaddr)(count + 1) <= 0x02000000u && count < 4096
               && (int8_t)GREF(uint8_t, (gaddr)a0 + 0x100u * (gaddr)count + 0x20u) != -1) {
            ++count;
        }
    }

    openrac_game_draw(OPENRAC_DRAW_MOBYS);
    openrac_frame_mobys((gaddr)a0, count);

    return a1;
}
