/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Deadlocked's pad and sound wrappers against fakes of the host's calls: the pad packets they
 * write and the sound commands they pass on. Native API contracts only; no disc, SDK files,
 * window or IOP. The expected packets follow the pad protocol as the wrappers write it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "openrac/game_host.h"
#include "openrac/game_lib.h"
#include "openrac/guest.h"
#include "openrac/host_env.h"
#include "openrac/sound_engine.h"

/* The host's pad and sound wrappers for Deadlocked, at the game's function addresses. */
int func_0013B1D0(int);
int func_0013B460(void);
int func_0013B628(int, int, int);
int func_0013B810(int, int);
int func_0013BA20(int, int, int);
int func_0013BA98(int, int);
int func_0013BBD0(int, int);
int func_0013BC30(int, int, int, int);
int func_0013BD50(int, int, int, int);
int func_0013BE88(int, int, int, int);
int func_0013BF40(int, int, int);
int func_0013C008(int, int, int);
int func_0013C210(int, int);
int func_00158A30(int, int, int);
int func_00158C60(int, int, int, int, long long);
int func_00157F98(void);

/* Guest memory the packets and sound commands are written in. */
static uint8_t memory[128];
uint8_t* openrac_guest_base = memory;
/* The fake pad's state: buttons (active low), the four stick bytes and whether port 0 is in. */
static uint16_t sample_buttons = 0xFFFF;
static const uint8_t sample_sticks[4] = {17, 34, 51, 68};
static int sample_connected = 1;

/* Deadlocked's own sound command numbers the host handles in place. */
enum {
    RAC4_SND_SET_MASTER_VOLUME = 0x9,
    RAC4_SND_STOP_ALL_SOUNDS = 0x18
};

/* What the fakes saw: calls, the last command and its arguments, the last callback, the motors. */
static int sound_starts, sound_commands, shared_flushes;
static int volume_calls, stop_all_calls;
static int32_t last_volume_group, last_volume;
static uint32_t last_sound_command, last_sound_size;
static const void* last_sound_data;
static int callback_calls, callback_last_reply;
static long long callback_last_userdata;
static int motor_port = -1, motor_small = -1, motor_large = -1;

/* Stops the test with `line` when `ok` is false. */
static void check(int ok, int line) {
    /* A failure ends the test at once. */
    if (!ok) {
        fprintf(stderr, "RAC4 native I/O contract failed at line %d\n", line);
        exit(1);
    }
}

/* Checks `value` at the line it is written on. */
#define CHECK(value) check((value), __LINE__)

/* Fills in the pad's state; returns whether `port` is the connected port 0. */
int openrac_game_pad(int port, uint16_t* buttons, uint8_t analog[4]) {
    *buttons = sample_buttons;
    memcpy(analog, sample_sticks, sizeof sample_sticks);
    return port == 0 && sample_connected;
}

/* Records the motor speeds the game set for `port`. */
void openrac_game_set_motors(int port, int small, int large) {
    motor_port = port;
    motor_small = small;
    motor_large = large;
}

/* Takes the report after the mods with no change. */
void openrac_game_pad_after_mods(int port, uint8_t* report, int size) {
    (void)port;
    (void)report;
    (void)size;
}

/* Counts a start of the sound system. */
int openrac_lib_snd_StartSoundSystem(void) {
    sound_starts++;
    return 0;
}

/* Counts a flush of the shared sound commands. */
int openrac_lib_snd_FlushSoundCommands(void) {
    shared_flushes++;
    return 0;
}

/* Record the last guest callback arguments for the flush assertions. */
static void test_sound_callback(int reply, long long userdata) {
    callback_calls++;
    callback_last_reply = reply;
    callback_last_userdata = userdata;
}

/* Returns the test's sound callback, the only guest function the test hands out (at 0x200). */
openrac_host_fn openrac_guest_function(gaddr address) {
    CHECK(address == 0x200u);
    return (openrac_host_fn)test_sound_callback;
}

/* Records a sound command and returns a handle for the two commands that give one. */
uint32_t openrac_sound_command(uint32_t command, const void* data, uint32_t size) {
    CHECK(
        command == OPENRAC_SND_PLAY_VOL_PAN_PMPB || command == OPENRAC_SND_SET_SOUND_PARAMS
        || command == OPENRAC_SND_SET_REVERB_EX
    );
    last_sound_command = command;
    last_sound_data = data;
    last_sound_size = size;
    sound_commands++;
    /* The play and parameter commands answer with a handle; the reverb command with 0. */
    return (command == OPENRAC_SND_PLAY_VOL_PAN_PMPB || command == OPENRAC_SND_SET_SOUND_PARAMS)
               ? 0x12345678u
               : 0u;
}

/* Capture Deadlocked's direct calls to the mixer. */
void openrac_sound_set_master_volume(int32_t group, int32_t volume) {
    volume_calls++;
    last_volume_group = group;
    last_volume = volume;
}

/* Counts a stop of every sound. */
void openrac_sound_stop_all(void) {
    stop_all_calls++;
}

/* Takes a sound bank and loads nothing. */
uint32_t openrac_sound_load_bank(const void* data, size_t size) {
    (void)data;
    (void)size;
    return 0;
}

/* The environment sets nothing, so the input trace stays off. */
const char* openrac_env_string(const char* name) {
    (void)name;
    return NULL;
}

/* No disc: Astrm's directory is never read. */
int openrac_disc_read(uint64_t offset, void* dst, uint64_t size) {
    (void)offset;
    (void)dst;
    (void)size;
    return 0;
}

/* Takes a weapon's bank from the disc and loads nothing. */
uint32_t openrac_sound_load_bank_from_disc(uint32_t sector, uint32_t offset) {
    (void)sector;
    (void)offset;
    return 0;
}

/* Unloads nothing. */
void openrac_sound_unload_bank(uint32_t bank) {
    (void)bank;
}

/* Stops nothing. */
void openrac_sound_stop(uint32_t sound) {
    (void)sound;
}

/* No sound plays. */
int openrac_sound_playing(uint32_t sound) {
    (void)sound;
    return 0;
}

/* Pauses no group. */
void openrac_lib_snd_PauseAllSoundsInGroup(int groups) {
    (void)groups;
}

/* Continues no group. */
void openrac_lib_snd_ContinueAllSoundsInGroup(int groups) {
    (void)groups;
}

/* Starts no stream and answers no handle. */
uint32_t openrac_stream_play_stereo(
    uint32_t sector,
    uint32_t left_sector,
    int32_t volume,
    int32_t group,
    uint32_t queue_on,
    uint32_t flags
) {
    (void)sector;
    (void)left_sector;
    (void)volume;
    (void)group;
    (void)queue_on;
    (void)flags;

    return 0;
}

/* No stream is live. */
int openrac_stream_live(uint32_t stream) {
    (void)stream;
    return 0;
}

/* No stream has data buffered. */
int openrac_stream_buffered(uint32_t stream) {
    (void)stream;
    return 0;
}

/* No stream has time left. */
int32_t openrac_stream_remaining_ms(uint32_t stream) {
    (void)stream;
    return 0;
}

/* Stops no stream. */
void openrac_stream_stop(uint32_t stream) {
    (void)stream;
}

/* Pauses or continues no stream. */
void openrac_stream_pause(uint32_t stream, int paused) {
    (void)stream;
    (void)paused;
}

/* Checks the pad calls, the pressure and motor packets, the sound transport and Astrm requests. */
int main(void) {
    uint8_t* packet = memory + 16;

    CHECK(func_0013B1D0(0) == 1);
    CHECK(func_0013BA98(0, 0) == 99);
    CHECK(func_0013B628(-1, 0, 0) == 0);
    CHECK(func_0013B628(0, 1, 0) == 0);
    CHECK(func_0013B628(0, 0, 0) == 1);
    CHECK(func_0013BA98(0, 0) == 6);
    CHECK(func_0013BA98(0, 1) == 99);
    CHECK(func_0013BD50(0, 0, 4, -1) == 2);
    CHECK(func_0013BD50(0, 0, 4, 0) == 4);
    CHECK(func_0013BD50(0, 0, 4, 1) == 7);
    memset(memory, 0xA5, sizeof memory);
    CHECK(func_0013BA20(0, 0, 16) == 32);
    CHECK(packet[0] == 0 && packet[1] == 0x41);
    CHECK(packet[2] == 0xFF && packet[3] == 0xFF);
    CHECK(memory[15] == 0xA5 && memory[48] == 0xA5);
    CHECK(func_0013BE88(0, 0, 1, 3) == 1);
    CHECK(func_0013BBD0(0, 0) == 0);
    CHECK(func_0013BA20(0, 0, 16) == 32 && packet[1] == 0x73);
    CHECK(memcmp(packet + 4, sample_sticks, 4) == 0);

    /* The rest of the packet stays clear. */
    for (int i = 8; i < 32; i++) {
        CHECK(packet[i] == 0);
    }

    CHECK(func_0013C210(0, 0) == 1);
    /* Protocol pressure order: right, left, up, down, triangle, circle,
     * cross, square, L1, R1, L2, R2. Each pad bit is active low. */
    static const int pressure_bits[12] = {5, 7, 4, 6, 12, 13, 14, 15, 10, 11, 8, 9};

    /* Each button pressed alone. */
    for (int bit = 0; bit < 16; bit++) {
        sample_buttons = (uint16_t)(0xFFFFu ^ (1u << bit));
        CHECK(func_0013BA20(0, 0, 16) == 32 && packet[1] == 0x79);
        CHECK(packet[2] == (uint8_t)sample_buttons);
        CHECK(packet[3] == (uint8_t)(sample_buttons >> 8));

        /* Only the pressed button's pressure is full. */
        for (int i = 0; i < 12; i++) {
            CHECK(packet[8 + i] == (pressure_bits[i] == bit ? 0xFF : 0));
        }

        CHECK(memory[15] == 0xA5 && memory[48] == 0xA5);
    }
    /* The motors: two, aligned by the game, sent through the window. */
    CHECK(func_0013BC30(0, 0, -1, 0) == 2);
    CHECK(func_0013BC30(0, 0, 2, 0) == 0);
    static const uint8_t align[6] = {0, 1, 0xFF, 0xFF, 0xFF, 0xFF};

    memcpy(memory, align, sizeof align);
    CHECK(func_0013C008(0, 0, 0) == 0); /* no table */
    memcpy(memory + 8, align, sizeof align);
    CHECK(func_0013C008(0, 0, 8) == 1);
    static const uint8_t act[6] = {1, 200, 0, 0, 0, 0};

    memcpy(memory + 8, act, sizeof act);
    CHECK(func_0013BF40(0, 0, 8) == 1);
    CHECK(motor_port == 0 && motor_small == 1 && motor_large == 200);
    memset(memory + 8, 0, 6);
    CHECK(func_0013BF40(0, 0, 8) == 1);
    CHECK(motor_small == 0 && motor_large == 0);
    sample_connected = 0;
    memset(packet, 0xA5, 32);
    CHECK(func_0013BA98(0, 0) == 0 && func_0013BBD0(0, 0) == 1);
    CHECK(func_0013BA20(0, 0, 16) == 0 && packet[0] == 0xA5);
    CHECK(func_0013B810(0, 0) == 1 && func_0013BA98(0, 0) == 99);
    CHECK(func_0013B460() == 1);

    CHECK(func_00158A30(0, 8, 16) == 0 && sound_starts == 1);
    CHECK(func_00158A30(OPENRAC_SND_PLAY_VOL_PAN_PMPB, 8, 16) == 0x12345678);
    CHECK(last_sound_data == memory + 16 && last_sound_size == 8);
    CHECK(func_00158C60(OPENRAC_SND_SET_SOUND_PARAMS, 8, 16, 0x200, 0x1122334455667788LL) == 1);
    CHECK(sound_commands == 2 && callback_calls == 0);
    CHECK(func_00157F98() == 0 && callback_calls == 1 && callback_last_reply == 0x12345678);
    CHECK(callback_last_userdata == 0x1122334455667788LL && shared_flushes == 1);
    const int32_t volume[2] = {3, 725};

    memcpy(memory + 17, volume, sizeof volume);
    CHECK(func_00158C60(RAC4_SND_SET_MASTER_VOLUME, 4, 17, 0, 0) == 1 && volume_calls == 0);
    CHECK(func_00158C60(RAC4_SND_SET_MASTER_VOLUME, 8, 17, 0, 0) == 1 && volume_calls == 1);
    CHECK(last_volume_group == volume[0] && last_volume == volume[1]);
    CHECK(func_00158C60(RAC4_SND_STOP_ALL_SOUNDS, 0, 0, 0, 0) == 1 && stop_all_calls == 1);
    CHECK(sound_commands == 2);
    CHECK(func_00158C60(OPENRAC_SND_SET_REVERB_EX, 20, 16, 0, 0) == 1 && sound_commands == 3);
    CHECK(last_sound_command == OPENRAC_SND_SET_REVERB_EX);
    CHECK(func_00158C60(0xB, 4, 16, 0, 0) == 1);
    CHECK(func_00158C60(0x4E, 12, 16, 0, 0) == 1);
    CHECK(func_00158C60(0x60, 28, 16, 0, 0) == 1);
    CHECK(func_00158C60(0x64, 4, 16, 0, 0) == 1);
    CHECK(sound_commands == 3);
    /* Astrm requests of each kind, by their second word, and the waits that need a callback. */
    {
        uint32_t astrm[7] = {0xBFE87362u, 5u, 0u, 0u, 0u, 0u, 0u};
        memcpy(memory + 32, astrm, sizeof astrm);
        CHECK(func_00158A30(0x4C, 28, 32) == 0);
        astrm[1] = 0xBu;
        memcpy(memory + 32, astrm, sizeof astrm);
        CHECK(func_00158A30(0x4C, 28, 32) == 0);
        astrm[1] = 7u;
        memcpy(memory + 32, astrm, sizeof astrm);
        CHECK(func_00158C60(0x4C, 28, 32, 0, 0) == 1);
        astrm[1] = 9u;
        memcpy(memory + 32, astrm, sizeof astrm);
        CHECK(func_00158C60(0x4C, 28, 32, 0x200, 99LL) == 1);
        CHECK(
            func_00157F98() == 0 && callback_calls == 2 && callback_last_reply == 0
            && callback_last_userdata == 99LL
        );
        /* The transfer wait and streamed-bank slot both need a callback, even
         * though the host has no Astrm implementation. */
        const uint32_t requests[] = {8u, 0xCu};

        /* Each request is answered at the next flush, not at once. */
        for (unsigned int i = 0; i < sizeof requests / sizeof requests[0]; ++i) {
            astrm[1] = requests[i];
            memcpy(memory + 32, astrm, sizeof astrm);
            const int before = callback_calls;

            CHECK(func_00158C60(0x4C, 28, 32, 0x200, requests[i]) == 1);
            CHECK(callback_calls == before);
            CHECK(func_00157F98() == 0 && callback_calls == before + 1);
            CHECK(callback_last_reply == 0 && callback_last_userdata == requests[i]);
        }

        astrm[0] = 0x12345678u;
        memcpy(memory + 32, astrm, sizeof astrm);
        CHECK(func_00158C60(0x4C, 28, 32, 0, 0) == 0);
    }
    CHECK(func_00158A30(0x7F, 0, 0) == 0);
    CHECK(func_00158A30(0, -1, 16) == 0 && sound_starts == 1);
    CHECK(func_00158A30(OPENRAC_SND_PLAY_VOL_PAN_PMPB, 8, 0) == 0 && sound_commands == 3);
    puts("RAC4 native input packets and sound transport contracts passed");

    return 0;
}
