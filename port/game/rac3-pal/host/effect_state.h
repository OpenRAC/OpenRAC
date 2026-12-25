/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal: the blend the game's C sets for the flat boxes of its 2D layer, kept as native values
 * where it sets it (effect_state.c, docs/port/TEXTURES.md section 4). The capture follows one
 * display list through one DrawFrame: each VU1_addGSregister call is a set of one register, and the
 * capture knows a register only while nothing it did not see was appended to the list since that
 * register's set. Plain C over values: render.c reads the list pointer and calls these. */
#ifndef RAC3_EFFECT_STATE_H
#define RAC3_EFFECT_STATE_H

#include <stdint.h>

#include "openrac/material.h"

#ifdef __cplusplus
extern "C" {
#endif

/* rac3_effect_state::known: the registers set since the last append the capture did not see. */
#define RAC3_EFFECT_ALPHA 0x01u
#define RAC3_EFFECT_FBA 0x02u
#define RAC3_EFFECT_FRAME 0x04u

/* rac3_effect_state::writes when FRAME_1 masks part of a channel, or its format is not 32-bit
 * colour: no native write mask says that. */
#define RAC3_EFFECT_WRITES_PARTIAL 0xFFu

/* The GS registers the capture has seen the game set in the open DrawFrame, as native values. */
typedef struct rac3_effect_state {
    /* The address of the list pointer the open DrawFrame appends through (0: none open), and where
     * in the list the last set the capture saw ends. */
    uint32_t list;
    uint32_t end;
    /* The RAC3_EFFECT_* bits of the registers set since the last append the capture did not see. */
    uint32_t known;
    /* ALPHA_1 as openrac_material's blend terms; 0 in blend_valid when it uses a reserved operand. */
    uint8_t blend_valid;
    int8_t source_k;
    uint8_t source_m;
    int8_t dest_k;
    uint8_t dest_m;
    uint8_t weight;
    uint8_t constant;
    /* FBA_1: 1 when every written alpha has its top bit set. */
    uint8_t alpha_top;
    /* FRAME_1: the channels written (OPENRAC_MATERIAL_WRITE_*), or RAC3_EFFECT_WRITES_PARTIAL. */
    uint8_t writes;
} rac3_effect_state;

/* DrawFrame starts with the list pointer at `list` reading `at`: nothing is known, whatever the
 * last frame set (its first packets, the frame's draw environment, are data the capture does not
 * read). */
void rac3_effect_state_open(rac3_effect_state* s, uint32_t list, uint32_t at);
/* DrawFrame has returned: nothing is known until the next opens. */
void rac3_effect_state_close(rac3_effect_state* s);
/* VU1_addGSregister(reg, value) appended its packet to the list at `list`, from `before` to
 * `after`. A packet that does not start where the last one the capture saw ended follows something
 * it did not see: every register is unknown again before this one is kept. */
void rac3_effect_state_set(
    rac3_effect_state* s, uint32_t list, uint32_t before, uint32_t after, int reg, uint64_t value
);
/* A DrawWorldQuad was drawn: the console's routine sends its record's ALPHA_1 with it. */
void rac3_effect_state_quad(rac3_effect_state* s);

/* The strip routine (the levels' func_003D3A24) or its setup appended `before` to `after` through
 * `list`: neither sets a register, so what was known stays known when the append starts where the
 * last one the capture saw ended. */
void rac3_effect_state_advance(
    rac3_effect_state* s, uint32_t list, uint32_t before, uint32_t after
);

/*
 * The blend of a flat box the 2D layer draws now through `list` (the word at `list` reads `at`),
 * from the ALPHA_1 its caller set right before with nothing appended since: OPENRAC_BLEND_ADD
 * ((Cs - 0) As + Cd: the Nitro blast's flash), OPENRAC_BLEND_SUBTRACT or OPENRAC_BLEND_MULTIPLY.
 * -1 when ALPHA_1 is not known there, mixes by the source's alpha (the 2D layer's own blend) or has
 * no such form, or a known FRAME_1 or FBA_1 changes what is written.
 */
int rac3_effect_fill_blend(const rac3_effect_state* s, uint32_t list, uint32_t at);

/* rac3_effect_fill_blend for the levels' DrawFrame open now, at its list's place (render.c). */
int rac3_flat_box_blend(void);

#ifdef __cplusplus
}
#endif

#endif
