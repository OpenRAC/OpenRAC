/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The world quad routine of rac1/host/effect_quad.c, built here without a game: the quad record is
 * handed to the window as it was read, its corners go through the matrix when one is given, and the
 * texture's pixels and CLUT come from the upload of the frame or the cache after it. The expected
 * values are the record and matrix the test writes, worked out by hand.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../game/rac1/host/effect_quad.c"
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)
/* Guest memory: the first 4 MB at their addresses. */
static unsigned char ram[0x400000];
uint8_t* openrac_guest_base = ram;
gaddr openrac_relocate_low = 0x100000, openrac_relocate_high = 0x200000;

/* Moves a data address up by 1 MB: the stand-in for the game's relocation. */
gaddr openrac_relocate_data(gaddr a) {
    return a + 0x100000;
}

static openrac_game_quad captured; /* The last quad the routine handed to the window. */
static int submitted;              /* How many quads it has handed over. */

/* Keeps the quad the routine hands to the window, and counts it. */
void openrac_game_effect_quad(const openrac_game_quad* q) {
    captured = *q;
    ++submitted;
}

/* Runs both entry points of the routine on one quad record and checks what reaches the window. */
int main(void) {
    openrac_game_quad input = {0};
    float matrix[16] = {2, 0, 0, 0, 0, 3, 0, 0, 0, 0, 4, 0, 7, 11, 13, 1};

    /* Each corner, colour and ST pair gets values of its own, so a swap shows. */
    for (int k = 0; k < 4; ++k) {
        /* The corner's x, y, z and w. */
        for (int j = 0; j < 4; ++j) {
            input.corner[k][j] = (float)(k * 4 + j + 1);
        }

        input.rgba[k] = 0x81234560u + (unsigned)k;
        input.st[k][0] = (float)k / 4;
        input.st[k][1] = (float)k / 8;
    }

    /* The GS words of the quad, each with bits set so a lost or moved byte shows. */
    input.tex0 = 0x8123456000000123ULL;
    input.clamp = 0x1122334455667788ULL;
    input.tex1 = 0xFF9000000260ULL;
    input.alpha = 0x8000000049ULL;
    /* The 0x90-byte quad record at 0x1000 and the matrix at 0x2000. */
    memcpy(ram + 0x1000, &input, 0x90);
    memcpy(ram + 0x2000, matrix, sizeof(matrix));
    /* One upload record this frame at 0x18D140 (relocated): the CLUT's address and block (+0, +6),
     * then the pixels' (+8, +0xE), the blocks those of the quad's TEX0. */
    GREF(int, 0x25F558) = 1;
    GREF(uint16_t, 0x28D14E) = (uint16_t)(input.tex0 & 0x3FFF);
    GREF(uint16_t, 0x28D146) = (uint16_t)((input.tex0 >> 37) & 0x3FFF);
    GREF(uint32_t, 0x28D140) = 0x345000;
    GREF(uint32_t, 0x28D148) = 0x346000;
    func_L00_001FD1D8__game(0x1000, 0, 0);
    CHECK(submitted == 1 && !memcmp(&input, &captured, 0x90));
    /* RAC1's quads do not opt into the physical attachment contract. */
    CHECK(captured.attachment == 0);
    CHECK(captured.pixels == 0x346000 && captured.clut == 0x345000 && captured.source == 1);
    /* The texture is cached after its upload frame. No upload records now, and the matrix given. */
    GREF(int, 0x25F558) = 0;
    func_L00_001FD1D8__game(0x1000, 0x2000, 0);
    CHECK(
        submitted == 2 && captured.pixels == 0x346000 && captured.clut == 0x345000
        && captured.source == 2
    );

    /* The matrix scales x, y and z by 2, 3 and 4 and adds w times its last row. */
    for (int k = 0; k < 4; ++k) {
        CHECK(captured.corner[k][0] == 2 * input.corner[k][0] + 7 * input.corner[k][3]);
        CHECK(captured.corner[k][1] == 3 * input.corner[k][1] + 11 * input.corner[k][3]);
        CHECK(captured.corner[k][2] == 4 * input.corner[k][2] + 13 * input.corner[k][3]);
        CHECK(captured.corner[k][3] == input.corner[k][3]);
    }

    CHECK(!memcmp(captured.rgba, input.rgba, 0x50));
    CHECK(!memcmp(ram + 0x1000, &input, 0x90));
    /* The executable's entry point reads the same record. */
    func_001F7EF8(0x1000, 0, 0);
    CHECK(submitted == 3 && !memcmp(&input, &captured, 0x90));
    /* A TEX0 never uploaded or seen has no source. */
    input.tex0 = 0x5678;
    memcpy(ram + 0x1000, &input, 0x90);
    func_L00_001FD1D8__game(0x1000, 0, 0);
    CHECK(submitted == 4 && captured.pixels == 0 && captured.clut == 0 && captured.source == 0);
    puts("effect quad: OK");

    return 0;
}
