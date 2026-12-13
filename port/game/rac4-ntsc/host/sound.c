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

#include "openrac/game_host.h"
#include "openrac/game_lib.h"
#include "openrac/guest.h"
#include "openrac/sound_engine.h"

/* The 989snd command numbers this file answers itself (assumed: from the game's calls). */
#define RAC4_SND_UNLOAD_BANK 0x6u   /* snd_UnloadBank(handle) */
#define RAC4_SND_RESOLVE_BANKS 0x8u /* no payload, after a bank change */
#define RAC4_SND_SET_MASTER_VOLUME 0x9u
#define RAC4_SND_SET_PLAYBACK_MODE 0xBu
#define RAC4_SND_STOP_SOUND 0x15u      /* snd_StopSound(handle) */
#define RAC4_SND_PAUSE_GROUPS 0x16u    /* snd_PauseAllSoundsInGroup(mask) (func_00158868) */
#define RAC4_SND_CONTINUE_GROUPS 0x17u /* snd_ContinueAllSoundsInGroup(mask) (func_00158898) */
#define RAC4_SND_STOP_ALL_SOUNDS 0x18u
#define RAC4_SND_STILL_PLAYING 0x19u   /* snd_SoundIsStillPlaying_CB(handle) */
#define RAC4_SND_STREAM_START 0x2Cu    /* snd_PlayVAGStreamByLoc, 8 words */
#define RAC4_SND_STREAM_PAUSE 0x2Du    /* snd_PauseSound(handle) */
#define RAC4_SND_STREAM_CONTINUE 0x2Eu /* snd_ContinueSound(handle) */
#define RAC4_SND_STREAM_REMAINING                                                                  \
    0x32u /* snd_GetVAGStreamTimeRemaining_CB(handle) (func_00159368) */
#define RAC4_SND_CUSTOM_USER_CMD 0x4Cu
#define RAC4_SND_SET_GROUP_VOICE_RANGE 0x4Eu
#define RAC4_SND_STREAM_BUFFERED 0x4Fu /* snd_IsVAGStreamBuffered_CB(handle) */
#define RAC4_SND_PREALLOC_REVERB 0x51u /* snd_PreAllocReverbWorkArea (func_00159638) */
#define RAC4_SND_EFFECT_SETTINGS 0x60u
#define RAC4_SND_VOICE_MODE 0x64u
#define RAC4_SND_ASTRM_BLOCK                                                                       \
    0x68u /* Astrm's synchronous command with a data block (func_00159948) */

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

/* The weapons' banks: Astrm's stream archive (its sector handed to the init, func_00439810) holds one
 * bank per weapon. It starts with its directory, 0x248 bytes: {u32 first bank offset, u32 0} and 48
 * entries {u32 tag, u32 offset, u32 size}, the tag a weapon's moby class (0x1094 the Dual Vipers, bank
 * at 0x248, 0x3610 bytes), -1 past the last. The retail IOP returns that directory into the EE at
 * 0x0020BA10, where func_00439D28 looks a weapon up: a class missing from it needs no bank, so with it
 * empty the player's weapon code (func_L00_006B9DC8) never asks for one. The ask (func_00439B00) has
 * the stream manager (func_00439B28) send subcommand 0xC; the bank's handle answers it, and the
 * callback (func_004396F0) points the weapon's sounds at its stream slot and the handle into
 * 0x001D2290. */
#define RAC4_ASTRM_DIRECTORY 0x0020BA10u
#define RAC4_ASTRM_DIRECTORY_BYTES 0x248u
#define RAC4_ASTRM_DIRECTORY_ENTRIES 48u

/* The archive's first sector, from the init; 0 until then. */
static uint32_t rac4_astrm_sector;

/* The weapons' banks loaded so far: the class and the bank's handle. */
static struct {
    uint32_t tag;
    uint32_t handle;
} rac4_weapon_banks[RAC4_ASTRM_DIRECTORY_ENTRIES];

/* The command's `i`th word. */
static uint32_t rac4_word(const void* data, int i) {
    uint32_t w;

    memcpy(&w, (const char*)data + 4 * i, sizeof w);
    return w;
}

/* Reads the archive's directory from the disc into the EE, where the game looks its weapons up. */
static void rac4_astrm_read_directory(void) {
    uint8_t directory[RAC4_ASTRM_DIRECTORY_BYTES];

    /* No archive yet, or an unreadable one, leaves the game's empty directory. */
    if (rac4_astrm_sector == 0
        || !openrac_disc_read((uint64_t)rac4_astrm_sector * 2048u, directory, sizeof directory)) {
        return;
    }

    memcpy(G(RAC4_ASTRM_DIRECTORY), directory, sizeof directory);
}

/* Subcommand 0xC's bank: the directory's entry for the weapon class `tag`, loaded once and kept (the
 * retail IOP streams it again into whichever of its three slots is free). 0 when the class has none. */
static uint32_t rac4_astrm_weapon_bank(uint32_t tag) {
    /* Before the init has named the archive there is no bank to give. */
    if (rac4_astrm_sector == 0) {
        return 0;
    }

    /* A bank loaded before answers again. */
    for (uint32_t i = 0; i < RAC4_ASTRM_DIRECTORY_ENTRIES; i++) {
        /* A slot that holds this class with a handle is the bank loaded before; its handle
         * answers. */
        if (rac4_weapon_banks[i].tag == tag && rac4_weapon_banks[i].handle != 0) {
            return rac4_weapon_banks[i].handle;
        }
    }

    /* Else the directory's entry for the class, loaded from the archive and noted. */
    for (uint32_t i = 0; i < RAC4_ASTRM_DIRECTORY_ENTRIES; i++) {
        const gaddr entry = RAC4_ASTRM_DIRECTORY + 8u + i * 12u;
        const uint32_t entry_tag = rac4_word(G(entry), 0);

        /* A tag of -1 ends the directory, so the class has no entry. */
        if (entry_tag == 0xFFFFFFFFu) {
            break;
        }

        /* An entry of another weapon class is passed over. */
        if (entry_tag != tag) {
            continue;
        }

        const uint32_t handle =
            openrac_sound_load_bank_from_disc(rac4_astrm_sector, rac4_word(G(entry), 1));

        /* The bank is noted in the first free slot of the table, so the next ask for this class
         * finds it. */
        for (uint32_t j = 0; j < RAC4_ASTRM_DIRECTORY_ENTRIES; j++) {
            /* A slot with no handle is free. */
            if (rac4_weapon_banks[j].handle == 0) {
                rac4_weapon_banks[j].tag = tag;
                rac4_weapon_banks[j].handle = handle;
                break;
            }
        }

        return handle;
    }

    return 0;
}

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

    /* The synchronous form answers the stream system's init, the idle poll and the teardown. */
    if (is_sync) {
        /* The init (func_00439810): 1 enables the stream manager (0x20B9C0 bit 0). */
        if (subcmd == 0xAu) {
            *reply_out = 1;
            return 1;
        }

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
        case 0xCu: /* a weapon's bank into a stream slot (func_00439B28): class, slot; the handle answers */
            *reply_out = rac4_astrm_weapon_bank(words[2] & 0xFFFFu);
            return 1;
        case 8u: /* sync-waited transfer (func_004F2530): must answer callback to avoid *result == -1 hang */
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
        case RAC4_SND_STREAM_START: {
            /* A voice line (func_005B77C0 -> 00158C60(0x2C), callback func_005B7C48): 989snd's
             * snd_PlayVAGStreamByLoc(loc1, loc2, vol<<16 | off1, pan<<16 | off2, group, queue_on,
             * sub_group, flags), the locations a mono VAG file's disc sectors (loc2 0 for
             * dialogue). The callback takes the reply as the stream's handle; 0 is its "could not
             * start" path, which frees the dialogue slot. The dialogue then polls 0x4F (buffered)
             * and 0x19 (still playing) and holds the tutorial until 0x19 answers 0: the line's real
             * length. */
            if (is_sync || bytes < 0x20) {
                return 0;
            }

            const uint32_t loc1 = rac4_word(host_data, 0);
            const uint32_t loc2 = rac4_word(host_data, 1);
            const int32_t volume = (int32_t)(rac4_word(host_data, 2) >> 16);
            const int32_t group = (int32_t)rac4_word(host_data, 4);
            const uint32_t queue_on = rac4_word(host_data, 5);
            const uint32_t flags = rac4_word(host_data, 7);

            *reply_out =
                loc1 != 0 ? openrac_stream_play_stereo(loc1, loc2, volume, group, queue_on, flags)
                          : 0;
            return 1;
        }
        case RAC4_SND_STREAM_BUFFERED:
            /* Whether a stream has its first data in. */
            if (bytes < 4) {
                return 0;
            }

            *reply_out = (uint32_t)openrac_stream_buffered(rac4_word(host_data, 0));
            return 1;
        case RAC4_SND_STREAM_REMAINING:
            /* The milliseconds left in a stream (func_004894D8): its callback func_00489E80 stores
             * them and, for a flagged line, moves the state at 0x00206948 from 1 to 2 with that
             * time. */
            if (bytes < 4) {
                return 0;
            }

            *reply_out = (uint32_t)openrac_stream_remaining_ms(rac4_word(host_data, 0));
            return 1;
        case RAC4_SND_PREALLOC_REVERB:
            /* Two words, at a level's sound setup: the host's reverb needs no IOP memory. */
            *reply_out = 0;
            return 1;
        case RAC4_SND_STREAM_CONTINUE:
        case RAC4_SND_STREAM_PAUSE:
            /* A stream's handle, paused or let go on. */
            if (bytes < 4) {
                return 0;
            }

            openrac_stream_pause(rac4_word(host_data, 0), command == RAC4_SND_STREAM_PAUSE);
            *reply_out = 0;
            return 1;
        case RAC4_SND_STILL_PLAYING: {
            /* The handle while it plays, 0 once it ended (the dialogue frees its slot on 0). */
            if (bytes < 4) {
                return 0;
            }

            const uint32_t handle = rac4_word(host_data, 0);
            const int live = (handle & OPENRAC_STREAM_TAG) != 0 ? openrac_stream_live(handle)
                                                                : openrac_sound_playing(handle);

            *reply_out = handle != 0 && live ? handle : 0;
            return 1;
        }
        case RAC4_SND_STOP_SOUND: {
            /* A sound's or a stream's handle, stopped. */
            if (bytes < 4) {
                return 0;
            }

            const uint32_t handle = rac4_word(host_data, 0);

            /* A handle with the stream tag names a stream; any other non-zero handle names a
             * sound. */
            if ((handle & OPENRAC_STREAM_TAG) != 0) {
                openrac_stream_stop(handle);
            } else if (handle != 0) {
                openrac_sound_stop(handle);
            }

            *reply_out = 0;
            return 1;
        }
        case RAC4_SND_PAUSE_GROUPS:
        case RAC4_SND_CONTINUE_GROUPS:
            /* A mask of volume groups: the game pauses the music (1) and continues the effects
             * (0xCD) or the music around its menus; rejected, nothing was ever paused. */
            if (bytes < 4) {
                return 0;
            }

            /* The same mask goes to the pause or to the continue call of the library. */
            if (command == RAC4_SND_PAUSE_GROUPS) {
                openrac_lib_snd_PauseAllSoundsInGroup((int)rac4_word(host_data, 0));
            } else {
                openrac_lib_snd_ContinueAllSoundsInGroup((int)rac4_word(host_data, 0));
            }

            *reply_out = 0;
            return 1;
        case RAC4_SND_UNLOAD_BANK:
            /* snd_UnloadBank(handle) (func_001585C8, with a callback): a level change unloads the
             * front end's common bank (handle 1, the weapons' sounds) and loads it again into slot 0
             * of 0x001D2290 once the unload has answered. Rejected, its callback never ran, the
             * bank was never loaded again and the weapons fired without a sound. */
            if (bytes < 4) {
                return 0;
            }

            /* Handle 0 names no bank, so there is nothing to unload. */
            if (rac4_word(host_data, 0) != 0) {
                openrac_sound_unload_bank(rac4_word(host_data, 0));
            }

            *reply_out = 0;
            return 1;
        case RAC4_SND_RESOLVE_BANKS:
            /* No payload (func_00158568), after a bank change: nothing to resolve natively. */
            *reply_out = 0;
            return 1;
        case RAC4_SND_ASTRM_BLOCK: {
            /* Astrm's synchronous command with a data block: handler, subcommand, size, data. */
            uint32_t head[3];

            /* The command is answered only when it is synchronous and holds its three header
             * words. */
            if (!is_sync || bytes < (int)sizeof head) {
                return 0;
            }

            memcpy(head, host_data, sizeof head);

            /* A request for another IOP handler than Astrm's is not answered here. */
            if (head[0] != RAC4_ASTRM_HANDLER_ID) {
                return 0;
            }

            /* The stream system's init (func_00439810) names the weapons' archive: its directory is
             * read, and 1 lets the game enable the slot manager (0x20B9C0 bit 0). */
            if (head[1] == 0xAu) {
                rac4_astrm_sector = rac4_word(host_data, 8);
                rac4_astrm_read_directory();
                *reply_out = 1;
                return 1;
            }

            return 0;
        }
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

/* The retail asynchronous bank load: 989snd's snd_BankLoadByLoc_CB(sector, offset, callback,
 * userdata), the bank read from the disc at that sector (func_00488E18 adds two TOC words: sector
 * 0x12D847 for Dreadzone Station's effects) by IOP RPC function 3 with no wait; the RPC's end hands
 * the bank's handle to the callback. A level's load (func_004636C8 state 8, request type 1 at
 * 0x00163A28) waits for that callback (0x00163960) to write the handle over -1 at 0x001D229C, and the
 * loading screen stays up until it does. Read as an EE address, the sector found no bank ("a bad
 * header") and the levels had music and voices but no sound effects. Load it from the disc, and give
 * the callback its handle at the next command flush. */
int func_001582A8(int sector, int offset, int callback_arg, long long userdata) {
    const uint32_t handle = openrac_sound_load_bank_from_disc((uint32_t)sector, (uint32_t)offset);

    rac4_queue_callback((gaddr)callback_arg, (int)handle, userdata);
    return 1;
}
