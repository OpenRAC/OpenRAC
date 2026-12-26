/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's multiplayer executable (I5BOOTN.ELF): its start, the program loader's hook, and
 * the host side of the library rows of mp/libraries.tsv that bind to this game's own host C. What
 * it leaves out: the maps' renderers (mp_maps.c), the stock-bug fixes (mp_fixes.c), the net
 * (mp_net.c) and the pad (pad.c, which holds the libpad state machine this file forwards to).
 *
 * I5BOOTN.ELF is the boot executable's loader again (rac3-decomp's src/i5bootn) carrying another
 * game: an engine core at 0x00100000-0x00241A00 whose libraries are the boot program's SDK build at
 * other addresses, the 2D layer and front end the boot program has at 0x0038xxxx at 0x0027B100,
 * and the multiplayer levels' programs loaded at 0x00241A00 (level 39, the multiplayer menus, and
 * the maps 40 to 55). hostgen builds it from its C (mp/hostgen.json, every name with mp_ before it),
 * and exec.c starts it as the console's LoadExecPS2 does.
 *
 * Its crt0 (0x00192D18, hand-written) sets $gp to 0x00247FC0, the stack below 0x01FFC000 and the
 * heap end at 0x01F48000 by system call, then: _InitSys (0x0012CFD0), FlushCache(0) (0x001264E0),
 * _init (0x001330F0, empty), atexit (0x00118ED0) of the finaliser, main (0x001932A0) with the
 * argument block at 0x001EBE00, and exit. main (rac3-decomp's src/mp_core/mp/startup.c) reads its
 * arguments (BOPT=, the boot program's options; gooey) and runs the loaded program's entry
 * (0x0027B1C0 first) and then the next program's (0x00192F68 copies it over the last: a level's),
 * for ever, flushing the instruction and data caches after each (seen in game code). */
#include <math.h>
#include <rac3_version.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "exec.h"
#include "frame_list_owner.h"
#include "game/common/lib/guest_format.h"
#include "game/common/lib/wad_routine.h"
#include "mp/game_protos.h"
#include "mp_custom_map.h"
#include "mp_log.h"
#include "mp_ping.h"
#include "mp_room.h"
#include "mp_wide.h"
#include "openrac/game_host.h"
#include "openrac/game_lib.h"
#include "openrac/guest.h"
#include "pal60_data.h"
#include "rac3_coll_line.h"
#include "rac3_screen.h"
#include "textures.h"
#include "trig.h"

/* Registers the multiplayer executable's translated functions (its generated binding). */
void mp_openrac_game_register_functions(void);

/* Program tracking (program.c): which program's functions the code addresses are. */
void rac3_program_set_overlay(int overlay);
void rac3_program_keep_level(int level, gaddr buffer_word);
void rac3_program_forget_levels(void);
void rac3_program_set_range(gaddr gp, gaddr low, gaddr high);

/* Drops the sound state of the program that is replaced (sound.c). */
void rac3_sound_reset(void);

/* mp_link.c reads OPENRAC_RAC3_NET_LOG once for the whole session. */
int mp_net_log(void);
void mp_net_loading(int active);

/* ---- Memory the loader uses ---- */

/* crt0's argument block: argc, then argv (seen in game code: main). */
#define MP_ARGUMENTS RAC3_MADDR(0x001EBE00u)

/* The executable's own front end: its program's low and high ends, which an entry in them marks. */
#define MP_FRONT_END_LOW RAC3_MADDR(0x0027B100u)
#define MP_FRONT_END_HIGH RAC3_MADDR(0x002A0A38u)

/* Level 39's program's entry: the multiplayer menus. */
#define MP_MENU_ENTRY RAC3_LADDR(39, 0x00575CC8u)

/* The level whose program is loaded or being loaded: 39 the menus, 40 and up a map. The
 * executable's loader copies the level asked for here before it reads the program (seen in game
 * code: src/mp_core/transition/run_level_transition.c, the 0x00294560 loader). */
#define MP_LEVEL RAC3_MADDR(0x002412DCu)

/* Where the next program was read (the boot program's 0x001D4B50): a header word, its records. */
#define MP_PROGRAM_BUFFER RAC3_MADDR(0x00240290u)

/* crt0's $gp, the same in every program the executable loads (hostgen.json "gp"). */
#ifdef RAC3_NTSC
#define MP_GP 0x00248140u
#else
#define MP_GP 0x00247FC0u
#endif

/* What a program replaces: level 39's records up to the top of the memory a program may fill. */
#define MP_PROGRAMS_LOW RAC3_MADDR(0x00241A00u)
#define MP_PROGRAMS_HIGH 0x00700000u

/* func_L39_006C4448 adds ten to 40..45 for split screen on both discs. PAL's catalogue
 * currently stops at 53. Keep the requested ID, as 54 and 55 have distinct code addresses. */
#define MP_MAPS_FIRST 40
#define MP_MAPS_LAST 55

/* The level number of the multiplayer menus. */
#define MP_MENUS_LEVEL 39

/* The engine core's first byte and the end of the console's memory: what a restart clears. */
#define MP_CORE_BEGIN 0x00100000u
#define MP_MEMORY_END 0x02000000u

/* ---- Loading the executable ---- */

/* Starts the multiplayer executable, in the place of LoadExecPS2("cdrom0:\I5BOOTN.ELF;1", ...),
 * which came back to the boot program's func_0013ADA8 (rac3-decomp's src/i5bootn).
 *
 * The multiplayer program's records are copied over memory (exec.c), the images the boot program
 * handed over let go with its memory (textures.c), the window's last frame of the campaign with
 * them (the loading screens between the menus and a map showed it), its functions are put in
 * place of the boot program's, and its crt0 is run. */
void rac3_mp_run(void) {
    memset(G(MP_CORE_BEGIN), 0, MP_MEMORY_END - MP_CORE_BEGIN);
    rac3_textures_forget();
    openrac_game_program_replaced();
    openrac_guest_unregister_all();
    openrac_game_kernel_reset();
    rac3_sound_reset();
    openrac_guest_clear_level_programs();
    rac3_program_forget_levels();
    mp_openrac_game_register_functions();
    rac3_program_set_overlay(OPENRAC_OVERLAY_EXE);
    rac3_mp_wide_program_reset(OPENRAC_OVERLAY_EXE);
    const uint32_t entry = rac3_exec_load_program("I5BOOTN.ELF");

    /* A multiplayer game that starts elsewhere is not this release's, so the port stops. */
    if (entry != RAC3_MADDR(0x00192D18u)) {
        fprintf(
            stderr, "rac3: I5BOOTN.ELF's game starts at 0x%08x, not this disc's 0x00192d18\n", entry
        );
        exit(1);
    }

    rac3_pal60_program(RAC3_PAL60_MP_BOOT);
    rac3_exec_write_arguments(MP_ARGUMENTS);
    mp_func_00192D18();
}

/* Runs crt0's user-mode steps (the port owns the thread, the stack and the heap): the system
 * initialisation, a cache flush, then main with the argument block, and exit when main returns.
 * main never returns while the executable runs. */
int mp_func_00192D18(void) {
    uint32_t argc;

    mp_func_0012CFD0();  /* _InitSys */
    mp_func_001264E0(0); /* FlushCache(0) */
    memcpy(&argc, G(MP_ARGUMENTS), sizeof argc);
    mp_func_001932A0((int)argc, MP_ARGUMENTS + 4u);
    exit(0);
}

/* Stands in for the executable's LoadExecPS2 wrapper: back to the boot program (leaving
 * multiplayer), or on to another program. */
void mp_func_0012D318(unsigned int path, int argc, unsigned int argv) {
    rac3_load_exec(path, argc, argv);
}

/* Replaces the loader's step from the executable's main loop (0x00192F68, the boot program's
 * 0x0013AFF8): copies the next program's records over the last one's and returns its entry. The
 * game's own version is mp_func_00192F68__game.
 *
 * Which program that is says which functions its code addresses are (the overlay hook, program.c):
 * the executable's own front end, level 39's (the multiplayer menus), or a map's (40 and up),
 * whose number the menus leave in MP_LEVEL before they end. Level 39's and the map's programs are
 * kept as read, so that level 39's copies of the engine pair with the map's (OPENRAC_LDATA(39,
 * ...): mp_maps.c, render.c's level 39 copies). */
unsigned int mp_func_00192F68(void) {
    const int level = GREF(int32_t, MP_LEVEL);

    /* func_00192F68 can also reload the same map or return to the menus.
     * Cover the blocking copy even if there was no new START transition. */
    mp_net_loading(1);

    rac3_program_set_range(MP_GP, MP_PROGRAMS_LOW, MP_PROGRAMS_HIGH);

    /* Level 39's and the maps' programs are kept as read, so their copies of the engine pair. */
    if (level >= MP_MENUS_LEVEL && level <= MP_MAPS_LAST) {
        rac3_program_keep_level(level, MP_PROGRAM_BUFFER);
    }

    const unsigned int entry = mp_func_00192F68__game();
    int overlay = OPENRAC_OVERLAY_EXE;

    /* The entry says which program is loaded: the menus, a map, or the executable's own front
     * end. */
    if (entry == MP_MENU_ENTRY) {
        overlay = MP_MENUS_LEVEL;
    } else if (level >= MP_MAPS_FIRST && level <= MP_MAPS_LAST
               && (entry < MP_FRONT_END_LOW || entry >= MP_FRONT_END_HIGH)) {
        overlay = level;
    } else if (entry < MP_FRONT_END_LOW || entry >= MP_FRONT_END_HIGH) {
        fprintf(
            stderr,
            "[warning] rac3: multiplayer: a program at 0x%08x, not one the port has\n",
            entry
        );
    }

    rac3_program_set_overlay(overlay);
    rac3_mp_wide_program_reset(overlay);
    mp_custom_level(overlay);

    if (overlay < MP_MAPS_FIRST) {
        mp_net_loading(0);
    }

    rac3_pal60_program(overlay == OPENRAC_OVERLAY_EXE ? RAC3_PAL60_MP_BOOT : overlay);

    /* Look up the entry after selecting the overlay, before func_001932A0 calls it. The
     * speed flag is the one func_L39_005A12B8 will see when it loads the level. */
    if (overlay >= MP_MENUS_LEVEL && mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: mp overlay client=%d requested=%d overlay=%d entry=0x%08x "
            "registered=%d fifty=%d\n",
            rac3_room_my_client(),
            level,
            overlay,
            entry,
            openrac_guest_function_name(entry) != NULL,
            GREF(int32_t, RAC3_LADDR(39, 0x001A5810u))
        );
    }

    fprintf(stderr, "[info] rac3: multiplayer: next program %d, entry 0x%08x\n", overlay, entry);

    return entry;
}

/* ---- The IOP and the DMA ---- */

/* The DMA channel register block of VIF0 (documented: the EE's memory map), and the mask that
 * turns a chain's address into the physical one the channel takes (seen in game code:
 * KickVif0Chain). */
#define MP_VIF0_CHANNEL 0x10008000u
#define MP_PHYSICAL_MASK 0x0FFFFFFFu

/* Opens a file of the disc, as the boot program's shared file client does, with no optional mode.
 * The generated fallback for a variadic call would return a valid descriptor. */
int mp_func_0012AA38(gaddr path, int flags, ...) {
    return openrac_lib_sceOpen(path, flags);
}

/* Stands in for InitSystemCallTableAddress: the port has no kernel to scan (entry.c's
 * func_00124A80 does the same). */
void mp_func_0012CEC0(void) {}

/* 1 when interrupts are off, which they never are here (kernel.c, func_0011F860). */
int mp_func_00126CF0(void) {
    return 0;
}

/* The heap's end, which newlib's malloc moves. */
#define MP_HEAP_END RAC3_MADDR(0x0019DCFCu)
#define NOT_ENOUGH_MEMORY 12 /* newlib's ENOMEM */

/* newlib's sbrk, as the boot program's (kernel.c, func_0011F4F0): moves the heap's end and returns
 * the old one, or sets errno and returns -1 when the new one would pass EndOfHeap. */
int mp_func_00126958(int increment) {
    const gaddr end = GREF(uint32_t, MP_HEAP_END);
    const gaddr next = end + (uint32_t)increment;

    /* malloc sees a full heap as ENOMEM (seen in game code: func_00126958). */
    if (openrac_lib_EndOfHeap() < next) {
        GREF(int32_t, (gaddr)mp_func_0011A6E0()) = NOT_ENOUGH_MEMORY;
        return -1;
    }

    GREF(uint32_t, MP_HEAP_END) = next;

    return (int)end;
}

/* A store made in kernel mode, as the boot program's (kernel.c, func_00125090). */
void mp_func_0012D4D0(unsigned int address, int value) {
    GREF(uint32_t, address & 0x1FFFFFFFu) = (uint32_t)value;
}

/* The words DME's random numbers start from (0x001528C8 adds the hardware timers to them). The
 * console sums the processor's cycle count, its random index and whatever its registers hold; here
 * the host's clock gives the first word, and the words' addresses make the others differ. */
#define SEED_WORDS 14u

void mp_func_00152840(unsigned int words) {
    uint32_t sum = (uint32_t)mp_func_0012DCB0();

    /* Each word is the sum so far, as on the console (seen in game code: func_00152840). */
    for (unsigned int i = 0; i < SEED_WORDS; i++) {
        GREF(uint32_t, words + i * 4u) = sum;
        sum += words + i * 4u;
    }
}

/* The boot program's sceDmaSend (dma.c), which this program's DMA entry points forward to. */
void func_0012D938(gaddr channel, gaddr tag);

/* Sends a DMA chain through the boot program's sceDmaSend. */
void mp_func_0013AE38(unsigned int channel, unsigned int tag) {
    func_0012D938(channel, tag);
}

/* Sends a VIF0 chain as the boot program's KickVif0Chain does. */
void mp_func_00298D70(unsigned int chain) {
    func_0012D938(MP_VIF0_CHANNEL, (gaddr)chain & MP_PHYSICAL_MASK);
}

/* The boot program's sceVu0UnitMatrix (vu0.c). */
void func_0012FF40(gaddr m);

/* Sets `m` to the identity, as the boot program's sceVu0UnitMatrix does. */
void mp_func_0013D5C0(gaddr m) {
    func_0012FF40(m);
}

/* ---- Sound ---- */

/* Answers 989snd's start-up check (sound.c): this program's copies of the boot program's client
 * are replaced the same way, and the port's sound is always ready. */
int mp_func_00193788(void) {
    return 1;
}

int func_0013C348(int command, int bytes, int data);

/* Forwards this program's snd_SendCommandSync to the boot program's answer. */
int mp_func_00193F90(int command, int bytes, int data) {
    return func_0013C348(command, bytes, data);
}

int func_0013C578(int command, int bytes, int data, int callback, long long argument);

/* Forwards this program's snd_QueueCommandToRing to the boot program's answer. */
int mp_func_001941C0(int command, int bytes, int data, int callback, long long argument) {
    return func_0013C578(command, bytes, data, callback, argument);
}

/* The boot program's replaced client calls (sound.c), which this program's copies forward to. */
int func_0013B3F8(int options);
int func_0013CA30(int a, int b, int c, int d);
int func_0013C200(int handle, int callback, long long argument);
int func_0013CC70(int handle, int callback, long long argument);
int func_0013CAE8(void);
int func_0013BF68(int value, gaddr settings);
int func_0013C028(int a, int b, int c);
int func_0013C068(int mode);
int func_0013CF80(int a, int b, int c, int d, int e);
int func_0013D080(int a, int b, int c, int d, int e, int f);
int func_0013D0F8(void);
int func_0013D120(int a, int b, int c, int d, int e);
int func_0013D158(void);
int rac3_snd_stop_request(int handle);

/* Forwards snd_StartSoundSystem to the boot program's replacement. */
int mp_func_00193368(int options) {
    return func_0013B3F8(options);
}

/* Forwards snd_InitVAGStreamingEx to the boot program's replacement. */
int mp_func_00194678(int a, int b, int c, int d) {
    return func_0013CA30(a, b, c, d);
}

/* Forwards snd_SoundIsStillPlaying_CB to the boot program's replacement. */
int mp_func_00193E80(int handle, int callback, long long argument) {
    return func_0013C200(handle, callback, argument);
}

/* Forwards the music tick's question of a stream's track count to the boot program's replacement. */
int mp_func_001948B8(int handle, int callback, long long argument) {
    return func_0013CC70(handle, callback, argument);
}

/* Forwards snd_StopAllStreams to the boot program's replacement. */
int mp_func_00194730(void) {
    return func_0013CAE8();
}

/* Takes snd_StopSound as a request, as the boot program's library does. */
int mp_func_00193D98(int handle) {
    return rac3_snd_stop_request(handle);
}

/* Forwards the mixer's block of effect settings to the boot program's replacement. */
int mp_func_00193BE8(int value, gaddr settings) {
    return func_0013BF68(value, settings);
}

/* Forwards the voice ranges to the boot program's replacement. */
int mp_func_00193CA8(int a, int b, int c) {
    return func_0013C028(a, b, c);
}

/* Forwards the voice allocation mode to the boot program's replacement. */
int mp_func_00193CE8(int mode) {
    return func_0013C068(mode);
}

/* Forwards snd_SetReverbEx to the boot program's replacement. */
int mp_func_00194BC8(int a, int b, int c, int d, int e) {
    return func_0013CF80(a, b, c, d, e);
}

/* Forwards the movie's 0x0013D080 sound request to the boot program's replacement. */
int mp_func_00194CC8(int a, int b, int c, int d, int e, int f) {
    return func_0013D080(a, b, c, d, e, f);
}

/* Forwards the movie's 0x0013D0F8 sound request to the boot program's replacement. */
int mp_func_00194D40(void) {
    return func_0013D0F8();
}

/* Forwards the movie's 0x0013D120 sound request to the boot program's replacement. */
int mp_func_00194D68(int a, int b, int c, int d, int e) {
    return func_0013D120(a, b, c, d, e);
}

/* Forwards the movie's 0x0013D158 sound request to the boot program's replacement. */
int mp_func_00194DA0(void) {
    return func_0013D158();
}

/* ---- VU0's sine and cosine ---- */

/* Returns VU0's cosine of `angle` (trig.c). */
float mp_func_00280498(float angle) {
    return rac3_cos(angle);
}

/* Returns VU0's sine of `angle`. */
float mp_func_002804B0(float angle) {
    return rac3_sin(angle);
}

/* ---- libpad ---- */

/* The executable's pad update still runs libpad's state machine (pad.c, "The multiplayer
 * executable's libpad"), so these forward to it; scePadEnd is the boot program's. */
int rac3_mp_pad_init(int mode);
int func_0012EF10(void);
int rac3_mp_pad_port_open(int port, int slot, int work);
int rac3_mp_pad_read(int port, int slot, int data);
void rac3_local_players_say(void); /* mp_maps.c */
int rac3_mp_pad_get_state(int port, int slot);
int rac3_mp_pad_get_req_state(int port, int slot);
int rac3_mp_pad_info_act(int port, int slot, int actno, int term);
int rac3_mp_pad_info_mode(int port, int slot, int term, int offs);
int rac3_mp_pad_set_main_mode(int port, int slot, int offs, int lock);
int rac3_mp_pad_set_act_direct(int port, int slot, int data);
int rac3_mp_pad_set_act_align(int port, int slot, int data);
int rac3_mp_pad_info_press_mode(int port, int slot);
int rac3_mp_pad_enter_press_mode(int port, int slot);

/* Forwards scePadInit to the executable's libpad (pad.c). */
int mp_func_0013C268(int mode) {
    return rac3_mp_pad_init(mode);
}

/* Forwards scePadEnd to the boot program's. */
int mp_func_0013C4E8(void) {
    return func_0012EF10();
}

/* Forwards scePadPortOpen to the executable's libpad. */
int mp_func_0013C690(int port, int slot, int work) {
    return rac3_mp_pad_port_open(port, slot, work);
}

/* Forwards scePadRead to the executable's libpad. */
int mp_func_0013CA88(int port, int slot, int data) {
    /* Once a frame, with the first player's. */
    if (port == 0) {
        rac3_local_players_say();
        mp_pause_pads();
    }

    return rac3_mp_pad_read(port, slot, data);
}

/* Forwards scePadGetState to the executable's libpad. */
int mp_func_0013CB00(int port, int slot) {
    return rac3_mp_pad_get_state(port, slot);
}

/* Forwards scePadGetReqState to the executable's libpad. */
int mp_func_0013CC38(int port, int slot) {
    return rac3_mp_pad_get_req_state(port, slot);
}

/* Forwards scePadInfoAct to the executable's libpad. */
int mp_func_0013CC98(int port, int slot, int actno, int term) {
    return rac3_mp_pad_info_act(port, slot, actno, term);
}

/* Forwards scePadInfoMode to the executable's libpad. */
int mp_func_0013CDB8(int port, int slot, int term, int offs) {
    return rac3_mp_pad_info_mode(port, slot, term, offs);
}

/* Forwards scePadSetMainMode to the executable's libpad. */
int mp_func_0013CEF0(int port, int slot, int offs, int lock) {
    return rac3_mp_pad_set_main_mode(port, slot, offs, lock);
}

/* Forwards scePadSetActDirect to the executable's libpad. */
int mp_func_0013CFA8(int port, int slot, int data) {
    return rac3_mp_pad_set_act_direct(port, slot, data);
}

/* Forwards scePadSetActAlign to the executable's libpad. */
int mp_func_0013D070(int port, int slot, int data) {
    return rac3_mp_pad_set_act_align(port, slot, data);
}

/* Forwards scePadInfoPressMode to the executable's libpad. */
int mp_func_0013D2A8(int port, int slot) {
    return rac3_mp_pad_info_press_mode(port, slot);
}

/* Forwards scePadEnterPressMode to the executable's libpad. */
int mp_func_0013D308(int port, int slot) {
    return rac3_mp_pad_enter_press_mode(port, slot);
}

/* ---- The WAD decompressor, sprintf and the IOP's modules ---- */

/* Unpacks a WAD stream (wad.c): the executable's copy of the decompressor. */
int mp_func_0028BBE0(int source, int destination) {
    return openrac_wad_routine(source, destination, "Up Your Arsenal");
}

/* Formats like sprintf, by the port's formatter (print.c). */
int mp_func_00120048(unsigned int buffer, unsigned int format, ...) {
    int n;
    va_list args;

    va_start(args, format);
    n = openrac_guest_vsprintf(buffer, (const char*)G(format), args);
    va_end(args);

    return n;
}

/* Answers sceSifLoadModule (0x0012C528) with a module handle. The game loads a module of the disc
 * on the IOP (the network adapter's driver, cdrom0:\DEV9.IRX, which its start-up retries until it
 * loads). The port has no IOP, so every module counts as loaded, as kernel.c answers
 * sceSifLoadModuleBuffer. */
int mp_func_0012C528(unsigned int path, int size, unsigned int args) {
    (void)path;
    (void)size;
    (void)args;
    return 1;
}

/* The boot program's snd_BankLoadAsync (sound.c): loads the bank at a place of the disc and tells
 * its handle to the callback. This program's copy is 0x00193888. The loader of the menus waits for
 * it (its state 3, 0x0028795C: the handle at 0x001FE0B0) (seen in game code). */
void func_0013BAB8(int sector, int offset, int callback, long long argument);

/* Forwards snd_BankLoadAsync to the boot program's replacement. */
void mp_func_00193888(int sector, int offset, int callback, long long argument) {
    func_0013BAB8(sector, offset, callback, argument);
}

/* ---- Level 39's copies of the engine ---- */

/* Sends a VIF0 chain for level 39's copy of KickVif0Chain (the catalogue's frontbin row
 * func_003A8F90 at 39:005FCB98), as the boot program's levels do (dma.c). */
void mp_func_L39_005FCB98(unsigned int chain) {
    func_0012D938(MP_VIF0_CHANNEL, (gaddr)chain & MP_PHYSICAL_MASK);
}

/* The display list's reset and swap, announced to the recorder after the game's own: the core's
 * (the instructions of the boot program's func_003A94C0 and func_003A9508; the list cursor
 * 0x002446A8) and level 39's (the catalogue's rows func_003A9108 and func_003A9150 at 39:005FCD30
 * and 39:005FCD78; its cursor 0x0024CAD0). The maps' are in mp_maps.c. */
#define MP_CORE_LIST_CURSOR RAC3_MADDR(0x002446A8u)
#define MP_MENUS_LIST_CURSOR RAC3_LADDR(39, 0x0024CAD0u)
void mp_func_00298F08__game(void);
void mp_func_00298F50__game(void);
void mp_func_L39_005FCD30__game(void);
void mp_func_L39_005FCD78__game(void);

/* Initializes the core's two list buffers. */
void mp_func_00298F08(void) {
    rac3_frame_list_rebuilt(mp_func_00298F08__game, MP_CORE_LIST_CURSOR, 0);
}

/* Swaps the core's list buffers. */
void mp_func_00298F50(void) {
    rac3_frame_list_rebuilt(mp_func_00298F50__game, MP_CORE_LIST_CURSOR, 1);
}

/* Initializes level 39's two list buffers. */
void mp_func_L39_005FCD30(void) {
    rac3_frame_list_rebuilt(mp_func_L39_005FCD30__game, MP_MENUS_LIST_CURSOR, 0);
}

/* Swaps level 39's list buffers. */
void mp_func_L39_005FCD78(void) {
    rac3_frame_list_rebuilt(mp_func_L39_005FCD78__game, MP_MENUS_LIST_CURSOR, 1);
}

/* The game's own level 39 coll_line (the catalogue's row func_003D3CB0, at 39:00580220). */
int mp_func_L39_00580220__game(int from, int to, int flags, int moby, int x);

/* Level 39 and the maps return a miss if the full cast would overflow the gather. */
int mp_func_L39_00580220(int from, int to, int flags, int moby, int x) {
    return rac3_coll_line(MP_MENUS_LEVEL, mp_func_L39_00580220__game, from, to, flags, moby, x);
}

/* Unpacks a WAD stream for level 39's copy of the decompressor (the catalogue's row func_003A0760
 * at 39:005A9AA0), as the boot program's levels do (wad.c). A gameplay file's 50 Hz numbers
 * become NTSC-U's. */
int mp_func_L39_005A9AA0(int source, int destination) {
    const int written = openrac_wad_routine(source, destination, "Up Your Arsenal");

    rac3_pal60_settings((gaddr)source, (gaddr)destination, RAC3_PAL60_MP_BUFFER);

    return written;
}

/* Level 39's copies of the screen glow (the catalogue's func_L01_004DE670, func_L01_004DE6F0 and
 * func_L01_004DF310 at 39:0060DFC8, 39:0060E048 and 39:0060EC68), drawn natively as the
 * single-player levels' are (screen.c), from level 39's globals: the glow word (at $gp - 0x240C),
 * the blur byte 0x24 after it, and the list pointer. */
static const Rac3Glow kMenusGlow =
    {RAC3_LADDR(39, 0x00245BB4u), RAC3_LADDR(39, 0x00245BD8u), RAC3_LADDR(39, 0x0024CAD0u)};

/* Starts level 39's screen glow for the frame. */
int mp_func_L39_0060DFC8(void) {
    return rac3_screen_glow(&kMenusGlow);
}

/* Ends level 39's screen glow for the frame. */
int mp_func_L39_0060E048(void) {
    return rac3_screen_glow_end(&kMenusGlow);
}

/* Draws level 39's second screen effect. */
int mp_func_L39_0060EC68(void) {
    return rac3_screen_soften(kMenusGlow.list, RAC3_LADDR(39, 0x0025D6C0u));
}
