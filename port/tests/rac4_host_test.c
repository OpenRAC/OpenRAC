/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Pins Deadlocked's host C (game/rac4-ntsc/host) for its conventions refactor: the VIF0 and VIF1
 * sends of dma.c, the program break of heap.c, the startup of entry.c and the VU0 sine of trig.c.
 * The guest memory is a small array, the game's own functions are stand-ins that record their
 * calls, and no disc is read. The expected values are the addresses and words the files write,
 * and for trig.c the C library's sine within the series' error.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "openrac/frame.h"
#include "openrac/game_host.h"
#include "openrac/game_lib.h"
#include "openrac/guest.h"

/* The functions under test, by the names hostgen binds them by. */
int func_004E7450(int address);
int func_00139DA0(gaddr channel, gaddr chain);
gaddr func_00126B80(void);
gaddr func_00127298(int increment);
int func_0012D580(void);
int func_0012DD90(void);
int func_0012DC30(int which);
int func_001275F0(void);
int func_001574E8(void);
float func_00453928(float angle);
float func_00453940(float angle);

/* Guest memory up to just past the display-list buffer words at 0x00221E18 and 0x00221E1C. */
static uint8_t memory[0x00222000];
uint8_t* openrac_guest_base = memory;
/* The whole array is RAM, so every address the test uses is direct. */
uint32_t openrac_guest_ram_size = sizeof memory;

/* The guest words the files read and write, as dma.c, heap.c and entry.c name them. */
#define WAIT_MASK 0x002206E8u
#define LAST_CHAIN 0x002206ECu
#define BREAK 0x0016468Cu
#define REENT 0x00163E74u
#define ERRNO_AT 0x00100000u
#define ARGUMENTS 0x001CD300u
#define LIST_BUFFER0 0x00221E18u
#define LIST_BUFFER1 0x00221E1Cu

/* The heap's end: SetupHeap(0x01F38000, 0xC6500) in heap.c's file comment. */
#define HEAP_END (0x01F38000u + 0x000C6500u)

/* Fails the program with the line of the check that did not hold. */
static void check(int ok, int line) {
    /* The first failure ends the run, so the line printed is the one to look at. */
    if (!ok) {
        fprintf(stderr, "rac4 host check failed at line %d\n", line);
        exit(1);
    }
}

#define CHECK(value) check((value), __LINE__)

/* Reads the guest word at `address`. */
static uint32_t word(gaddr address) {
    uint32_t value = 0;

    memcpy(&value, memory + address, sizeof value);
    return value;
}

/* Writes `value` to the guest word at `address`. */
static void set_word(gaddr address, uint32_t value) {
    memcpy(memory + address, &value, sizeof value);
}

/* The sends dma.c made: how many, and the last channel and chain. */
static int sends;
static gaddr sent_channel, sent_chain;

/* Records a send instead of running a DMA channel. */
void openrac_lib_sceDmaSend(gaddr channel, gaddr chain) {
    ++sends;
    sent_channel = channel;
    sent_chain = chain;
}

/* No level program is loaded: dma.c reads the boot program's words. */
int openrac_game_loaded_overlay(void) {
    return OPENRAC_OVERLAY_EXE;
}

/* Returns `address` as is: no level program moves the words. */
gaddr openrac_relocate_level_data(int from, gaddr address) {
    (void)from;
    return address;
}

/* The VU0 blocks dma.c handed over and the VIF1 sends that probed the program: how many, and the
 * last block. */
static int vif0_blocks, program_probes;
static uint32_t last_vif0_block;

/* Records the VU0 block of a VIF0 send instead of running it. */
void rac4_vu0_set_vif0_block(uint32_t ee_block_addr) {
    ++vif0_blocks;
    last_vif0_block = ee_block_addr;
}

/* Counts a probe of the loaded program. */
void rac4_program_probe(void) {
    ++program_probes;
}

/* The display-list buffers dma.c began a recording for: how many, and the last root. */
static int list_begins;
static gaddr begun_root;

/* Records the start of a display-list recording instead of opening one. */
void openrac_frame_list_begin(gaddr root) {
    ++list_begins;
    begun_root = root;
}

/* The order entry.c ran the game's startup steps in, one letter a step, and their arguments. */
static char steps[8];
static int step_count;
static int cache_argument = -1, callback_argument = -1;
static int main_count = -1, main_entries = -1;

/* Records a step of the startup in `steps`. */
static void record_step(char step) {
    /* The array keeps the first seven steps and its terminator. */
    if (step_count < (int)sizeof steps - 1) {
        steps[step_count++] = step;
    }
}

/* The level copies of func_0050E440 entry.c registered: how many, and the first one's level and
 * address. */
static int registrations;
static int first_registered_overlay = -2;
static gaddr first_registered_address;

/* Records a level's function table instead of keeping it. */
void openrac_guest_register(int overlay, const openrac_fn_entry* entries, size_t count) {
    CHECK(count == 1);

    /* The first registration is kept for the check. */
    if (registrations++ == 0) {
        first_registered_overlay = overlay;
        first_registered_address = entries[0].address;
    }
}

/* Stands in for the levels' function that entry.c registers; never called here. */
int func_0050E440(int a0, int a1) {
    (void)a0;
    (void)a1;
    return 0;
}

/* Stands in for the front end's install, the startup's first step. */
void rac4_install_front_end(void) {
    record_step('f');
}

/* Stands in for the game's first startup step. */
int func_0012D690(void) {
    record_step('a');
    return 0;
}

/* Stands in for the game's cache step, recording `cache`. */
void func_00126E20(int cache) {
    record_step('b');
    cache_argument = cache;
}

/* Stands in for the game's callback registration, recording `callback`. */
int func_0011EAD0(int callback) {
    record_step('c');
    callback_argument = callback;
    return 0;
}

/* Stands in for the game's main loop, recording its arguments; returns a value to pass through. */
int func_00157C58(int count, int entries) {
    record_step('d');
    main_count = count;
    main_entries = entries;
    return 0x5A;
}

/* A VIF0 chain goes out once with its segment bits dropped, retires bit 0 of the wait mask and is
 * kept; the same chain again is not sent and returns its own address. */
static void test_vif0_send(void) {
    const gaddr chain = 0x80123450u;

    /* Before the first send the kept word is not trusted, even when it matches. */
    set_word(LAST_CHAIN, chain);
    set_word(WAIT_MASK, 0x3u);
    CHECK(func_004E7450((int)chain) == 0);
    CHECK(sends == 1 && sent_channel == 0x10008000u && sent_chain == 0x00123450u);
    CHECK(word(WAIT_MASK) == 0x2u && word(LAST_CHAIN) == chain);

    set_word(WAIT_MASK, 0x3u);
    CHECK(func_004E7450((int)chain) == (int)chain);
    CHECK(sends == 1 && word(WAIT_MASK) == 0x3u);

    CHECK(func_004E7450(0x00200000) == 0);
    CHECK(sends == 2 && sent_chain == 0x00200000u);
    CHECK(word(WAIT_MASK) == 0x2u && word(LAST_CHAIN) == 0x00200000u);

    /* Every call hands its chain to VU0, the repeat too, without the segment bits. */
    CHECK(vif0_blocks == 3 && last_vif0_block == 0x00200000u);
}

/* A VIF1 send probes the program and retires all five of its waits (bits 0-4); a send on another
 * channel leaves the mask alone, and one on VIF0 hands its chain to VU0. */
static void test_vif1_send(void) {
    set_word(WAIT_MASK, 0x3Fu);
    CHECK(func_00139DA0(0x10009000u, 0x00300000u) == 0);
    CHECK(sends == 3 && sent_channel == 0x10009000u && sent_chain == 0x00300000u);
    CHECK(word(WAIT_MASK) == 0x20u && program_probes == 1);

    set_word(WAIT_MASK, 0x7u);
    CHECK(func_00139DA0(0x1000A000u, 0x00300000u) == 0);
    CHECK(sends == 4 && sent_channel == 0x1000A000u && word(WAIT_MASK) == 0x7u);
    CHECK(program_probes == 1 && vif0_blocks == 3);

    CHECK(func_00139DA0(0x10008000u, 0x80310000u) == 0);
    CHECK(sends == 5 && vif0_blocks == 4 && last_vif0_block == 0x00310000u);
    CHECK(list_begins == 0);
}

/* A VIF1 send of one display-list buffer begins the recording of the other; a send on another
 * channel and a buffer that is not set begin none. */
static void test_list_flip(void) {
    set_word(LIST_BUFFER0, 0x00300000u);
    set_word(LIST_BUFFER1, 0x00310000u);

    CHECK(func_00139DA0(0x10009000u, 0x00300000u) == 0);
    CHECK(list_begins == 1 && begun_root == 0x00310000u);

    CHECK(func_00139DA0(0x10009000u, 0x00310000u) == 0);
    CHECK(list_begins == 2 && begun_root == 0x00300000u);

    CHECK(func_00139DA0(0x1000A000u, 0x00300000u) == 0);
    CHECK(list_begins == 2);

    set_word(LIST_BUFFER1, 0u);
    CHECK(func_00139DA0(0x10009000u, 0x00300000u) == 0);
    CHECK(list_begins == 2);
}

/* The break moves by the increment and returns the old break, up to the heap's end and no
 * further; a refused move sets errno to 12 and returns all ones. */
static void test_program_break(void) {
    CHECK(func_00126B80() == HEAP_END);

    set_word(BREAK, 0x01F00000u);
    CHECK(func_00127298(0x100) == 0x01F00000u && word(BREAK) == 0x01F00100u);
    CHECK(func_00127298(-0x100) == 0x01F00100u && word(BREAK) == 0x01F00000u);

    set_word(BREAK, HEAP_END - 0x10u);
    CHECK(func_00127298(0x10) == HEAP_END - 0x10u && word(BREAK) == HEAP_END);

    set_word(REENT, ERRNO_AT);
    set_word(ERRNO_AT, 0);
    CHECK(func_00127298(1) == UINT32_MAX);
    CHECK(word(BREAK) == HEAP_END && word(ERRNO_AT) == 12u);
}

/* The startup registers the levels' copies of func_0050E440 and installs the front end, runs the
 * game's three steps in order, then its main loop with crt0's argc and argv,
 * and returns what the loop returns; the left-out kernel steps answer 0. */
static void test_startup(void) {
    set_word(ARGUMENTS, 3u);
    CHECK(func_001574E8() == 0x5A);
    CHECK(strcmp(steps, "fabcd") == 0);
    CHECK(registrations == 13);
    CHECK(first_registered_overlay == 1 && first_registered_address == 0x00663098u);
    CHECK(cache_argument == 0 && callback_argument == 0x00131960);
    CHECK(main_count == 3 && main_entries == 0x001CD304);

    CHECK(func_0012D580() == 0 && func_0012DD90() == 0);
    CHECK(func_0012DC30(5) == 0 && func_001275F0() == 0);
    CHECK(strcmp(steps, "fabcd") == 0);
}

/* The VU0 sine and cosine follow the C library's within the series' error over [-pi, pi], the
 * sine of 0 is 0 exactly, and an angle well past pi is not brought back into range. */
static void test_sine(void) {
    /* The angles: both ends, the quarter turns and points between them. */
    static const float angles[] =
        {-3.14159f, -2.5f, -1.5707963f, -0.75f, 0.0f, 0.3f, 1.0f, 1.5707963f, 2.0f, 3.0f};

    CHECK(func_00453940(0.0f) == 0.0f);

    /* Each angle against the C library's sine and cosine. */
    for (size_t i = 0; i < sizeof angles / sizeof angles[0]; ++i) {
        const float angle = angles[i];

        /* 1e-5 is above the error of the four-term series and the PS2's float rounding. */
        CHECK(fabsf(func_00453940(angle) - sinf(angle)) < 1e-5f);

        CHECK(fabsf(func_00453928(angle) - cosf(angle)) < 1e-5f);
    }

    /* Past the range the series is not reduced: the cosine of 7 comes out below -1 (measured). */
    CHECK(func_00453928(7.0f) < -1.0f);
}

int main(void) {
    test_vif0_send();
    test_vif1_send();
    test_list_flip();
    test_program_break();
    test_startup();
    test_sine();

    return 0;
}
