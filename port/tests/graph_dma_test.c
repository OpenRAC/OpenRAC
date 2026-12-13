/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Native DMA hand-off contract, with synthetic registers and no game data. sceDmaSend of
 * game/common/lib/graph.c hands each chain to the window with the channel's registers set as the
 * DMAC would, then completes it; sceGsSetDefLoadImage sizes its IMAGE tag by the pixel format. The
 * expected register values follow graph.c's comments; the quadword counts are worked out by hand.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "openrac/game_host.h"
#include "openrac/game_lib.h"

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "DMA contract failed at line %d: %s\n", __LINE__, #condition);         \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

/* The address of VIF0's registers, the first of the three channels the test sends on (documented:
 * EE DMAC registers). */
#define FIRST_CHANNEL 0x10008000u
/* The three channels' registers as the code leaves them, and as the test wants them. */
static uint8_t registers[0x3000], expected[sizeof registers];
static gaddr expected_channel, expected_tag; /* The send the hand-off should see. */
/* The channel's index for its handlers, and how far the send has got: 0 before the hand-off, 1
 * after it, 2 after the handlers. */
static int expected_channel_id, stage;

/* Keep the production API and implementation, mapping its register addresses
 * to a small fixture instead of reserving the full guest address space. */
static void* test_guest(gaddr address) {
    CHECK(address >= FIRST_CHANNEL && address - FIRST_CHANNEL < sizeof registers);
    return registers + (address - FIRST_CHANNEL);
}

#undef G
#define G(address) test_guest((gaddr)(address))
#include "../game/common/lib/graph.c"

/* Returns the register word at `address` of `bank`. */
static uint32_t word(const uint8_t* bank, gaddr address) {
    uint32_t value;

    memcpy(&value, bank + address - FIRST_CHANNEL, sizeof value);
    return value;
}

/* Sets the register word at `address` of `bank`. */
static void set_word(uint8_t* bank, gaddr address, uint32_t value) {
    memcpy(bank + address - FIRST_CHANNEL, &value, sizeof value);
}

/* The window's hand-off: checks the channel is started (CHCR's STR, 0x100) with its registers set,
 * then works out the registers completion should leave. */
void openrac_game_dma_send(gaddr channel, gaddr tag) {
    CHECK(stage == 0);
    CHECK(channel == expected_channel && tag == expected_tag);
    CHECK((word(registers, channel) & 0x100u) != 0);
    CHECK(memcmp(registers, expected, sizeof registers) == 0);
    /* A renderer-side change must survive the completion bookkeeping. */
    set_word(registers, channel, word(registers, channel) ^ 0x40000000u);
    set_word(expected, channel, word(expected, channel) ^ 0x40000000u);
    uint32_t completed = word(expected, channel) & ~0x100u;

    /* VIF1 also shows the completion bits the console's DMAC sets (seen in game code: graph.c). */
    if (channel == 0x10009000u) {
        completed = (completed & ~0x03FF0000u) | 0x02010000u;
    }

    set_word(expected, channel, completed);
    stage = 1;
}

/* The DMAC handlers: run once after the hand-off, with the channel stopped and completed. */
void openrac_game_run_dmac_handlers(int channel) {
    CHECK(stage == 1 && channel == expected_channel_id);
    CHECK((word(registers, expected_channel) & 0x100u) == 0);
    CHECK(memcmp(registers, expected, sizeof registers) == 0);
    stage = 2;
}

/* Other graphics entry points share the source file but are not exercised. */
int openrac_game_vsync(void) {
    CHECK(0);
    return 0;
}

/* Not reached by the calls this test makes. */
void openrac_game_run_vsync_handlers(void) {
    CHECK(0);
}

/* Not reached by the calls this test makes. */
void openrac_game_tick_boundary(void) {
    CHECK(0);
}

/* Not reached by the calls this test makes. */
void openrac_game_set_video_mode(int a, int b, int c) {
    (void)a;
    (void)b;
    (void)c;
    CHECK(0);
}

/* Not reached by the calls this test makes. */
void openrac_game_set_display(const openrac_game_display* display) {
    (void)display;
    CHECK(0);
}

/* Not reached by the calls this test makes. */
void openrac_game_load_image(const openrac_game_image* image) {
    (void)image;
    CHECK(0);
}

/* Not reached by the calls this test makes. */
void openrac_game_store_image(const openrac_game_image* image) {
    (void)image;
    CHECK(0);
}

/* Sends on each channel with each kind of tag address, then checks the IMAGE tag's sizes. */
int main(void) {
    /* VIF0, VIF1 and GIF (documented: EE DMAC registers). */
    static const gaddr channels[] = {0x10008000u, 0x10009000u, 0x1000A000u};
    /* A main memory tag, a scratchpad one (0x7...) and an uncached one (0xA...). */
    static const gaddr tags[] = {0x00123450u, 0x70001230u, 0xA0123450u};

    /* Every channel with every tag. */
    for (unsigned i = 0; i < sizeof channels / sizeof channels[0]; ++i) {
        /* Each kind of tag address. */
        for (unsigned j = 0; j < sizeof tags / sizeof tags[0]; ++j) {
            /* With an ordinary TADR, then the all-ones one that is left as it is. */
            for (int sentinel = 0; sentinel < 2; ++sentinel) {
                const gaddr channel = channels[i];
                const uint32_t initial_chcr = 0xA5FE0088u;
                const uint32_t initial_tadr = sentinel ? UINT32_MAX : 0x00555550u;

                /* Filler everywhere; CHCR, QWC (+0x20) and TADR (+0x30) set. The send should
                 * leave CHCR in chain mode from memory and started (0x105), QWC 0, and TADR the
                 * tag, the scratchpad one at its 0x8... alias. */
                memset(registers, 0xA5, sizeof registers);
                set_word(registers, channel, initial_chcr);
                set_word(registers, channel + 0x20u, 73);
                set_word(registers, channel + 0x30u, initial_tadr);
                memcpy(expected, registers, sizeof expected);
                expected_channel = channel;
                expected_channel_id = (int)i;
                expected_tag = j == 1 ? 0x80001230u : tags[j];
                set_word(expected, channel, (initial_chcr & ~0xCu) | 0x105u);
                set_word(expected, channel + 0x20u, 0);
                set_word(expected, channel + 0x30u, sentinel ? UINT32_MAX : expected_tag);
                stage = 0;
                openrac_lib_sceDmaSend(channel, tags[j]);
                CHECK(stage == 2);
                CHECK(memcmp(registers, expected, sizeof registers) == 0);
            }
        }
    }

    /* The IMAGE tag after sceGsSetDefLoadImage's registers takes the rectangle's size in
     * quadwords at the format's own bits a pixel (8 for T8H, 4 for T4HL and T4HH). */
    static const struct {
        short psm;
        uint64_t qwords;
    } sizes[] = {
        {0x00, 4096},
        {0x01, 3072},
        {0x02, 2048},
        {0x13, 1024},
        {0x1B, 1024},
        {0x14, 512},
        {0x24, 512},
        {0x2C, 512},
        {0x31, 3072},
        {0x3A, 2048},
    };

    /* A 128 x 128 rectangle in each format; the tag is at +80 of the packet. */
    for (unsigned i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
        const gaddr transfer = FIRST_CHANNEL + 0x1000u;

        openrac_lib_sceGsSetDefLoadImage(transfer, 100, 2, sizes[i].psm, 0, 0, 128, 128);
        uint64_t image_tag;

        memcpy(&image_tag, registers + 0x1000u + 80u, sizeof image_tag);
        CHECK((image_tag & 0x7FFFu) == sizes[i].qwords);
    }

    puts("Native DMA submission and idle completion contracts passed");

    return 0;
}
