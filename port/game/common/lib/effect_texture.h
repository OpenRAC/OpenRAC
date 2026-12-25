/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Where an effect texture's pixels and CLUT are, for the TEX0 GetEffectTex gave it: its upload records
 * this frame (`count` of them at `records`; +0 the CLUT's address, +6 its block, +8 the pixels'
 * address, +0xE their block), which the game's texture paging turns into GS uploads; a TEX0 seen before
 * keeps the sources it had then (the game caches the word and records the upload only when it pages
 * the texture in). 1 when found in the records, 2 when remembered, 0 when neither.
 *
 * The last record of those blocks is the one: the game's paging cursor goes back to the same blocks
 * more than once a frame (Up Your Arsenal's boot program and levels reset it before their 2D, their
 * terrain and their mobys, not the count of records), so several textures of a frame can name the
 * same blocks, each upload over the last on the chip. Taking the first, the loading screen's planet
 * (PictureTex0, drawn at once by DrawWorldQuad) was another picture paged there earlier in the
 * frame: a planet other than the one the ship flew to.
 */
#pragma once

#include <stdint.h>

#include "openrac/guest.h"

/* Finds the pixels and CLUT of `tex0` as the file comment says: writes them to `pixels` and `clut`,
 * returns 1, 2 or 0. Each file that includes this keeps its own memory of TEX0 words. */
static inline uint32_t openrac_effect_texture(
    uint64_t tex0, int count, gaddr records, uint32_t* pixels, uint32_t* clut
) {
    /* The last 256 TEX0 words found in the records and their sources, reused oldest first. */
    static struct {
        uint64_t tex0;
        uint32_t pixels, clut;
    } known[256];

    static int next = 0; /* The slot of `known` the next new word goes into. */
    /* TEX0's TBP0 is bits 0 to 13 and its CBP bits 37 to 50 (documented: GS register TEX0). */
    const uint32_t tbp = (uint32_t)(tex0 & 0x3FFF);
    const uint32_t cbp = (uint32_t)((tex0 >> 37) & 0x3FFF);

    /* The records are read from the last back, at most the first 64, so the latest upload wins. */
    for (int i = (count < 64 ? count : 64) - 1; i >= 0; --i) {
        const uint8_t* r = (const uint8_t*)G(records + (gaddr)i * 16);

        /* A record whose pixel and CLUT blocks are the TEX0's is this texture's upload. */
        if (*(const uint16_t*)(r + 0xE) == tbp && *(const uint16_t*)(r + 6) == cbp) {
            *clut = *(const uint32_t*)(r + 0);
            *pixels = *(const uint32_t*)(r + 8);

            /* A word already known takes the new sources; a new one takes the next slot. */
            for (int k = 0; k < 256; ++k) {
                /* This slot holds the word. */
                if (known[k].tex0 == tex0) {
                    known[k].pixels = *pixels;
                    known[k].clut = *clut;
                    return 1;
                }
            }

            known[next].tex0 = tex0;
            known[next].pixels = *pixels;
            known[next].clut = *clut;
            next = (next + 1) & 255;
            return 1;
        }
    }

    /* With no record this frame, the sources the word had when it was last paged in. */
    for (int k = 0; k < 256; ++k) {
        /* This slot holds the word; a zero word is an empty slot, never a texture. */
        if (known[k].tex0 == tex0 && tex0 != 0) {
            *pixels = known[k].pixels;
            *clut = known[k].clut;
            return 2;
        }
    }

    return 0;
}

/* Whether `tex0` is one of GetEffectTex's copies of the frame, which hold no texture of the disc's:
 * its handles -1 and -2 give 256 x 256 texels, -3 and -4 64 x 64 (Going Commando and Up Your
 * Arsenal). */
static inline int openrac_effect_frame_copy(uint64_t tex0) {
    const uint64_t shape = tex0 & ~(uint64_t)0x3FFF; /* all but its block */

    return shape == 0x620210000ull || shape == 0x598204000ull;
}
