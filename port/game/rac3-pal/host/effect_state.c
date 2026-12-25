/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal: the blend its C sets for a flat box, as native values at each set
 * (effect_state.h). The registers are the graphics chip's ALPHA_1, FBA_1 and FRAME_1 (A+D addresses
 * 0x42, 0x4A, 0x4C); each value is read once, where VU1_addGSregister is given it, and kept in
 * openrac_material's terms. Nothing here walks the display list: what else
 * the list holds is known only by where it ends, and a gap there forgets what was known.
 */
#include "effect_state.h"

#include <string.h>

#include "../../common/lib/ui_state.h"
#include "openrac/frame.h"

/* The A+D addresses of the graphics chip's registers the capture keeps, as named in the file
 * comment. */
enum {
    kAlpha1 = 0x42,
    kFba1 = 0x4A,
    kFrame1 = 0x4C,
};

static void take_alpha(rac3_effect_state* s, uint64_t v) {
    /* Keeps ALPHA_1's blend in the state's terms; blend_valid is 0 for a reserved operand. */
    openrac_material m;

    memset(&m, 0, sizeof(m));
    s->blend_valid = (uint8_t)openrac_game_blend(v, &m);
    s->source_k = m.source_k;
    s->source_m = m.source_m;
    s->dest_k = m.dest_k;
    s->dest_m = m.dest_m;
    s->weight = m.weight;
    s->constant = m.constant;
}

/* FRAME_1: PSM (bits 24-29), FBMSK (32-63, a set bit keeps the target's). In 32-bit colour (PSM 0)
 * each byte of the mask is a channel, R first: a channel is written when its byte is clear, kept
 * when set; part of a byte, or another format, has no native form. */
static void take_frame(rac3_effect_state* s, uint64_t v) {
    /* Another pixel format has no per-channel write mask that maps to the material's. */
    if (((v >> 24) & 0x3Fu) != 0) {
        s->writes = RAC3_EFFECT_WRITES_PARTIAL;
        return;
    }

    uint8_t writes = 0;

    /* Each of the four bytes of FBMSK is one channel, R first. */
    for (unsigned k = 0; k < 4; ++k) {
        const unsigned mask = (unsigned)((v >> (32 + 8 * k)) & 0xFFu);

        /* A byte that keeps only some of its bits masks part of a channel, which has no native
         * form. */
        if (mask != 0 && mask != 0xFFu) {
            s->writes = RAC3_EFFECT_WRITES_PARTIAL;
            return;
        }

        writes |= mask == 0 ? (uint8_t)(1u << k) : 0;
    }

    s->writes = writes;
}

void rac3_effect_state_open(rac3_effect_state* s, uint32_t list, uint32_t at) {
    memset(s, 0, sizeof(*s));
    s->list = list;
    s->end = at;
}

void rac3_effect_state_close(rac3_effect_state* s) {
    memset(s, 0, sizeof(*s));
}

void rac3_effect_state_set(
    rac3_effect_state* s, uint32_t list, uint32_t before, uint32_t after, int reg, uint64_t value
) {
    /* A set outside the open DrawFrame's list is not part of the frame the capture follows. */
    if (s->list == 0 || list != s->list) {
        return;
    }

    /* A packet that starts past the last seen end follows something unseen, so every register is
     * unknown again. */
    if (before != s->end) {
        s->known = 0;
    }

    s->end = after;

    /* Each register the capture keeps is decoded into its native value and marked known. */
    switch (reg) {
        case kAlpha1:
            take_alpha(s, value);
            s->known |= RAC3_EFFECT_ALPHA;
            break;
        case kFba1:
            s->alpha_top = (uint8_t)(value & 1u);
            s->known |= RAC3_EFFECT_FBA;
            break;
        case kFrame1:
            take_frame(s, value);
            s->known |= RAC3_EFFECT_FRAME;
            break;
        default:
            /* Another register, alone in its packet: what is known stays known. */
            break;
    }
}

void rac3_effect_state_quad(rac3_effect_state* s) {
    s->known &= ~RAC3_EFFECT_ALPHA;
}

void rac3_effect_state_advance(
    rac3_effect_state* s, uint32_t list, uint32_t before, uint32_t after
) {
    /* An append that starts where the last seen one ended keeps the registers known. */
    if (s->list != 0 && list == s->list && before == s->end) {
        s->end = after;
    }
}

int rac3_effect_fill_blend(const rac3_effect_state* s, uint32_t list, uint32_t at) {
    /* The caller's ALPHA_1 set, with nothing appended to the open frame's list since. */
    if (s->list == 0 || list != s->list || at != s->end || (s->known & RAC3_EFFECT_ALPHA) == 0
        || !s->blend_valid || s->weight != OPENRAC_MATERIAL_WEIGHT_SOURCE_ALPHA || s->source_m != 0
        || s->dest_m != 1) {
        return -1;
    }
    /* A known FRAME_1 that keeps a colour channel, or FBA_1 that forces the alpha's top bit. */
    const uint8_t rgb =
        OPENRAC_MATERIAL_WRITE_RED | OPENRAC_MATERIAL_WRITE_GREEN | OPENRAC_MATERIAL_WRITE_BLUE;

    /* Writes that skip a colour channel, or force the alpha's top bit, change what the fill
     * shows. */
    if (((s->known & RAC3_EFFECT_FRAME) != 0
         && (s->writes == RAC3_EFFECT_WRITES_PARTIAL || (s->writes & rgb) != rgb))
        || ((s->known & RAC3_EFFECT_FBA) != 0 && s->alpha_top != 0)) {
        return -1;
    }

    /* The source weighted by its alpha and added to the destination is the additive blend. */
    if (s->source_k == 1 && s->dest_k == 0) {
        return OPENRAC_BLEND_ADD;
    }

    /* The destination minus the source weighted by its alpha is the subtractive blend. */
    if (s->source_k == -1 && s->dest_k == 0) {
        return OPENRAC_BLEND_SUBTRACT;
    }

    /* The destination scaled by one minus the source's alpha is the multiplying blend. */
    if (s->source_k == 0 && s->dest_k == -1) {
        return OPENRAC_BLEND_MULTIPLY;
    }

    return -1;
}
