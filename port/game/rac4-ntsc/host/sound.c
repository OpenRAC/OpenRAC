/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Native boundary for Deadlocked's 989snd command submission.
 * The IOP is not present in the native port, so commands supported by the
 * native sound engine run on submission, with callbacks delivered at flush.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "openrac/game_lib.h"
#include "openrac/guest.h"
#include "openrac/sound_engine.h"

/* The 989snd command numbers this file answers itself (assumed: from the game's calls). */
#define RAC4_SND_SET_MASTER_VOLUME 0x9u
#define RAC4_SND_SET_PLAYBACK_MODE 0xBu
#define RAC4_SND_STOP_ALL_SOUNDS 0x18u
#define RAC4_SND_CUSTOM_USER_CMD 0x4Cu
#define RAC4_SND_SET_GROUP_VOICE_RANGE 0x4Eu
#define RAC4_SND_EFFECT_SETTINGS 0x60u
#define RAC4_SND_VOICE_MODE 0x64u

/* The first word of an Astrm request: its IOP handler's id (seen in game code). */
#define RAC4_ASTRM_HANDLER_ID 0xBFE87362u
/* The callbacks held until a flush; a full queue is delivered early. */
#define RAC4_CALLBACK_CAPACITY 256u

/* The low 16 bits hold the command or Astrm subcommand number. */
#define RAC4_WARN_SYNC_ASTRM_REJECTED 0x4C0000u
#define RAC4_WARN_ASYNC_ASTRM_STUBBED 0x4C10000u
#define RAC4_WARN_ASYNC_ASTRM_REJECTED 0x4C20000u
#define RAC4_WARN_SYNC_COMMAND_REJECTED 0x10000000u
#define RAC4_WARN_ASYNC_COMMAND_REJECTED 0x20000000u
#define RAC4_WARN_COMMAND_MASK 0xFFFFu

/* A command's callback, waiting for the next flush. */
typedef struct Rac4PendingCallback {
    gaddr callback;     /* The game's function to call. */
    int reply;          /* The command's reply, its first argument. */
    long long userdata; /* The caller's value, its second argument. */
} Rac4PendingCallback;

/* The callbacks queued since the last flush, and how many. Only the game's thread touches them. */
static Rac4PendingCallback rac4_callbacks[RAC4_CALLBACK_CAPACITY];
static unsigned int rac4_callback_count;

/* Log each command and warning kind once. */
static void rac4_warn_once_key(uint32_t key, const char* fmt, unsigned int val) {
    /* The keys warned about so far. Past 64 keys a new one is printed each time. */
    static uint32_t warned[64];
    static unsigned int warned_count;

    /* Look for the key among those already warned about. */
    for (unsigned int i = 0; i < warned_count; ++i) {
        /* A key warned about before prints nothing. */
        if (warned[i] == key) {
            return;
        }
    }

    /* A full table keeps its keys and still prints the new one. */
    if (warned_count < (sizeof warned / sizeof warned[0])) {
        warned[warned_count++] = key;
    }

    fprintf(stderr, fmt, val);
}

/* Clear each batch before invoking it so a callback can enqueue more replies. */
static void rac4_drain_callbacks(void) {
    /* Ends when a batch's callbacks queue nothing new. */
    while (rac4_callback_count != 0) {
        Rac4PendingCallback batch[RAC4_CALLBACK_CAPACITY];
        const unsigned int count = rac4_callback_count;

        memcpy(batch, rac4_callbacks, count * sizeof batch[0]);
        rac4_callback_count = 0;

        /* Each callback in the order it was queued. */
        for (unsigned int i = 0; i < count; ++i) {
            /* A null callback is passed over. */
            if (batch[i].callback != 0) {
                GFN(void (*)(int, long long), batch[i].callback)(batch[i].reply, batch[i].userdata);
            }
        }
    }
}

/* Keep the retail argument pair until the next flush. */
static void rac4_queue_callback(gaddr callback, int reply, long long userdata) {
    /* A command sent with no callback has nothing to deliver. */
    if (callback == 0) {
        return;
    }

    /* A full queue is delivered before the new callback joins it. */
    if (rac4_callback_count >= RAC4_CALLBACK_CAPACITY) {
        /* Retail can flush a full command ring during submission. Only drain
         * previous requests here, so the new request still completes later. */
        rac4_drain_callbacks();
    }

    rac4_callbacks[rac4_callback_count++] = (Rac4PendingCallback){
        .callback = callback,
        .reply = reply,
        .userdata = userdata,
    };
}

/* Handles Insomniac's Astrm custom IOP plugin (handler ID 0xBFE87362) via 989snd cmd 0x4c. */
static int rac4_handle_astrm(int bytes, const void* host_data, int is_sync, uint32_t* reply_out) {
    /* The request's seven words: handler id, subcommand, then its arguments (assumed). */
    uint32_t words[7];

    /* A request shorter than the seven words is not an Astrm one. */
    if (bytes < (int)(sizeof words) || host_data == NULL) {
        return 0;
    }

    memcpy(words, host_data, sizeof words);

    /* A custom command for another IOP handler is not answered. */
    if (words[0] != RAC4_ASTRM_HANDLER_ID) {
        return 0;
    }

    const unsigned int subcmd = (unsigned int)words[1];

    /* The synchronous form answers only the idle poll and the teardown. */
    if (is_sync) {
        /* Both answer 0 at once: no stream is ever busy. */
        if (subcmd == 5u || subcmd == 0xBu) { /* poll idle (0) or teardown */
            *reply_out = 0;
            return 1;
        }

        rac4_warn_once_key(
            RAC4_WARN_SYNC_ASTRM_REJECTED | (subcmd & RAC4_WARN_COMMAND_MASK),
            "[warning] RAC4 synchronous Astrm subcommand %#x is unsupported; rejected without "
            "IOP\n",
            subcmd
        );
        return 0;
    }

    /* The asynchronous subcommands the game sends (assumed: seen in its calls). */
    switch (subcmd) {
        case 7u: /* stop/reset streams */
        case 9u: /* per-frame dual-channel poll -> 0 (idle) */
            *reply_out = 0;
            return 1;
        case 8u: /* sync-waited transfer (func_004F2530): must answer callback to avoid *result == -1 hang */
        case 0xCu: /* streamed bank slot request (func_00439B28): 0 resets slot state cleanly at flush */
            rac4_warn_once_key(
                RAC4_WARN_ASYNC_ASTRM_STUBBED | (subcmd & RAC4_WARN_COMMAND_MASK),
                "[warning] RAC4 Astrm subcommand %#x is stubbed without IOP; answering 0\n",
                subcmd
            );
            *reply_out = 0;
            return 1;
        default:
            rac4_warn_once_key(
                RAC4_WARN_ASYNC_ASTRM_REJECTED | (subcmd & RAC4_WARN_COMMAND_MASK),
                "[warning] RAC4 Astrm subcommand %#x is unsupported; rejected without IOP\n",
                subcmd
            );
            return 0;
    }
}

/* Validate the guest payload and report whether the command has a native reply. */
static int rac4_dispatch_command(
    unsigned int command, int bytes, gaddr data, int is_sync, uint32_t* reply_out
) {
    /* A size past the command buffer's 0xFFC bytes, or a payload with no address, is refused. */
    if (bytes < 0 || bytes > 0xFFC || (bytes != 0 && data == 0)) {
        return 0;
    }

    const void* host_data = data != 0 ? G(data) : NULL;

    /* Command 0 sent synchronously starts the sound system. */
    if (is_sync && command == 0u) { /* sound-system startup; host audio owns the device */
        *reply_out = (uint32_t)openrac_lib_snd_StartSoundSystem();
        return 1;
    }

    /* The commands the native sound engine answers; any other is refused. */
    switch (command) {
        case RAC4_SND_SET_MASTER_VOLUME: {
            /* Deadlocked sends two signed words: the group index and its volume. */
            int32_t volume[2];

            /* A shorter payload is answered and changes nothing. */
            if (bytes >= (int)sizeof volume) {
                memcpy(volume, host_data, sizeof volume);
                openrac_sound_set_master_volume(volume[0], volume[1]);
            }

            *reply_out = 0;
            return 1;
        }
        case RAC4_SND_STOP_ALL_SOUNDS:
            openrac_sound_stop_all();
            *reply_out = 0;
            return 1;
        case OPENRAC_SND_PLAY_VOL_PAN_PMPB:
        case OPENRAC_SND_SET_SOUND_PARAMS:
        case OPENRAC_SND_SET_REVERB_EX:
            *reply_out = openrac_sound_command(command, host_data, (uint32_t)bytes);
            return 1;
        case RAC4_SND_SET_PLAYBACK_MODE:
        case RAC4_SND_EFFECT_SETTINGS:
        case RAC4_SND_VOICE_MODE:
            /* These take one word at least; the port has nothing to set for them. */
            if (bytes < 4) {
                return 0;
            }

            *reply_out = 0;
            return 1;
        case RAC4_SND_SET_GROUP_VOICE_RANGE:
            /* Three words at least: group and voice range (assumed); nothing to set either. */
            if (bytes < 12) {
                return 0;
            }

            *reply_out = 0;
            return 1;
        case RAC4_SND_CUSTOM_USER_CMD:
            return rac4_handle_astrm(bytes, host_data, is_sync, reply_out);
        default:
            return 0;
    }
}

/* The retail snd_BankLoadFromEE copies the bank through an IOP RPC (function
 * 0x57) and waits for the IOP to return a handle. There is no IOP in the native
 * port, so load the same EE bank through OpenRAC's sound engine. The bank's
 * own header determines its size, as in the shared BankLoadFromEE_CB path. */
int func_00158400(int bank_arg) {
    const gaddr bank = (gaddr)bank_arg;

    /* A null bank loads nothing. */
    if (bank == 0) {
        return 0;
    }

    /* The bank may run to the end of the 32 MiB of EE RAM; its header gives its real size. */
    return (int)openrac_sound_load_bank(G(bank), 0x02000000u - (bank & 0x01FFFFFFu));
}

/* The synchronous command returns the reply's value (receive buffer +4).
 * Its retail implementation waits for the IOP even after a failed request.
 * Keep the caller's EE-side initialization and answer at the native API. */
int func_00158A30(int command_arg, int bytes, int data_arg) {
    const unsigned int command = (unsigned int)command_arg;
    const gaddr data = (gaddr)data_arg;
    uint32_t reply = 0;

    /* An answered command returns its reply; a refused one warns once and returns 0. */
    if (rac4_dispatch_command(command, bytes, data, 1, &reply)) {
        return (int)reply;
    }

    rac4_warn_once_key(
        RAC4_WARN_SYNC_COMMAND_REJECTED | (command & RAC4_WARN_COMMAND_MASK),
        "[warning] RAC4 synchronous sound command %#x is unsupported; rejected without IOP\n",
        command
    );

    return 0;
}

/* Submit a sound command and queue its callback with the original userdata. */
int func_00158C60(
    int command_arg, int bytes, int data_arg, int callback_arg, long long callback_userdata
) {
    const unsigned int command = (unsigned int)command_arg;
    const gaddr data = (gaddr)data_arg;
    const gaddr callback = (gaddr)callback_arg;
    uint32_t reply = 0;

    /* An answered command queues its callback and returns 1; a refused one warns once and returns
     * 0. */
    if (rac4_dispatch_command(command, bytes, data, 0, &reply)) {
        rac4_queue_callback(callback, (int)reply, callback_userdata);
        return 1;
    }

    rac4_warn_once_key(
        RAC4_WARN_ASYNC_COMMAND_REJECTED | (command & RAC4_WARN_COMMAND_MASK),
        "[warning] RAC4 sound command %#x is unsupported; rejected without IOP\n",
        command
    );

    return 0;
}

/* Deliver Deadlocked command replies and the shared deferred disc completions. */
int func_00157F98(void) {
    rac4_drain_callbacks();
    return openrac_lib_snd_FlushSoundCommands();
}
