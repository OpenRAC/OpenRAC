/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Native counterpart to Up Your Arsenal's loader and start-up.
 *
 * The disc boots SCES_524.56, a small loader linked at 0x00800000 (i5bootn's code) whose
 * read-only data holds the game itself, WAD-compressed at file offset 0x7080: a list of records
 * (load address, size, type, entry; then the bytes), the format level programs use
 * (extractor/formats.py, overlay_sections). The loader unpacks it and jumps to its entry,
 * 0x0013ADA8, the payload's crt0 (hand-written, rac3-decomp asm/boot_elf/handwritten): it clears
 * core.bss, makes the main thread and the heap ($gp 0x001DC8B0, stack below 0x01FFC000, heap end
 * 0x01FF8000), calls _InitSys (0x00124B90) and FlushCache(0), runs _init (0x0012A940, empty),
 * registers the finaliser through atexit (0x00116FD0) and calls main (0x0013B330) with the
 * argument block at 0x0015C040.
 *
 * NTSC-U's loader (SCUS_973.53) carries its game at the same file offset, in the same records.
 *
 * The port's loader (main.cpp) placed SCES_524.56 as it is; this does the unpacking, then the
 * user-mode steps of crt0. The port owns the thread, the stack and the heap, and the payload's
 * bss records are zeros. LoadExecPS2 comes back here to start the multiplayer executable, or this
 * one again (exec.c).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "exec.h"
#include "mp_bot.h"
#include "openrac/game_host.h"
#include "openrac/game_lib.h"
#include "openrac/guest.h"
#include "pal60_data.h"
#include "rac3_version.h"
#include "textures.h"

int func_00124B90(void);              /* _InitSys */
void func_0011F0A0(int a0);           /* FlushCache */
void func_0013B330(int a0, gaddr a1); /* main */
void rac3_install_tools(void);        /* tools.c */
void rac3_install_camera_latch(void); /* camera_latch.c */
void openrac_game_register_functions(void);
void rac3_program_set_overlay(int overlay); /* program.c */
void rac3_sound_reset(void);                /* sound.c */

#define RAC3_ARGUMENTS 0x0015C040u /* crt0's argument block: argc, then argv */

/* Reads the 32-bit word at `p`, which may be unaligned. */
static uint32_t word_at(const uint8_t* p) {
    uint32_t v;

    memcpy(&v, p, sizeof v);
    return v;
}

/* The loader's work, at the first boot: the boot program's records copied to their addresses
 * (exec.c: the extractor unpacked them from the loader's packed game). */
static void unpack_payload(void) {
    /* Without the game's crt0 in place the disc is not Up Your Arsenal's, so the port stops. */
    if (rac3_exec_load_program(RAC3_BOOT_FILE) == 0
        || word_at((const uint8_t*)G(0x0013ADA8u)) == 0) {
        fprintf(stderr, "rac3: %s holds no game (not Up Your Arsenal's?)\n", RAC3_BOOT_FILE);
        exit(1);
    }
}

/* Back to the boot program from the multiplayer one (its LoadExecPS2 of SCES_524.56): its
 * records copied over memory again, the images the multiplayer program handed over let go with its
 * memory (textures.c) and the window's last frame of multiplayer with them, its functions in place
 * of the multiplayer program's, the arguments it was started with in crt0's block. */
void rac3_program_forget_levels(void); /* program.c */

/* Reloads the boot program over the multiplayer program's memory, as described above. */
static void reload_boot_program(void) {
    memset(G(0x00100000u), 0, 0x02000000u - 0x00100000u);
    rac3_textures_forget();
    openrac_game_program_replaced();
    openrac_guest_unregister_all();
    openrac_game_kernel_reset();
    rac3_sound_reset();
    openrac_guest_clear_level_programs();
    rac3_program_forget_levels();
    openrac_game_register_functions();
    rac3_program_set_overlay(OPENRAC_OVERLAY_EXE);

    /* A boot program that cannot be loaded leaves nothing to run, so the port stops. */
    if (rac3_exec_load_program(RAC3_BOOT_FILE) == 0) {
        fprintf(stderr, "rac3: %s holds no game\n", RAC3_BOOT_FILE);
        exit(1);
    }

    rac3_exec_write_arguments(RAC3_ARGUMENTS);
}

/* InitSystemCallTableAddress (libkernl's initsys, called from _InitSys; rac2-ntsc's
 * func_0011F718): it patches two kernel routines through SetSyscall, then scans kernel memory with
 * FindAddress until two searches meet, to record where the kernel's table of system calls is. The
 * port has no kernel memory, so the scan would never end; there is nothing for it to find. */
void func_00124A80(void) {}

void rac3_menu_log_install(void);  /* menu_log.c */
void rac3_hero_log_install(void);  /* hero_log.c */
void rac3_install_play(void);      /* play.c */
void rac3_install_play_host(void); /* play.c */

/* The mods' play table is the port's before the game runs: the mods load before crt0 (main.cpp,
 * load_mods) and keep the table they find then, so one installed only from crt0 left Up Your
 * Arsenal's mods with none (no overlay phase: on_overlay never ran). A constructor in this file,
 * which the link keeps (the entry point is named), as Going Commando's entry.c installs its own;
 * crt0 installs it again, the same, and chains the frame hook. */
__attribute__((constructor)) static void install_play_early(void) {
    rac3_install_play_host();
}

/* LoadExecPS2's wrapper (0x00124ED8: the argument block 0x00124DB8 builds, then syscall 6): the
 * multiplayer executable, or the boot program again (exec.c). */
void func_00124ED8(unsigned int path, int argc, unsigned int argv) {
    rac3_load_exec(path, argc, argv);
}

/* Runs the payload's crt0 (0x0013ADA8): its user-mode steps, then main. LoadExecPS2 lands here
 * again. */
int func_0013ADA8(void) {
    static gaddr stack;
    uint32_t argc;

    rac3_install_tools();
    rac3_install_play();
    rac3_install_camera_latch();
    rac3_pal60_install();
    unpack_payload();
    rac3_menu_log_install();
    rac3_hero_log_install();
    openrac_game_draw(0);
    stack = openrac_guest_sp;

    /* LoadExecPS2 comes back here, the stack of the program that called it dropped. */
    if (setjmp(*rac3_exec_jump()) != 0) {
        openrac_guest_sp = stack;

        /* A LoadExecPS2 of the multiplayer executable runs it; any other starts the boot program
         * again. */
        if (rac3_exec_program() == RAC3_EXEC_MULTIPLAYER) {
            rac3_mp_run();
            return 0;
        }

        reload_boot_program();
    }

    /* A bot has nothing to do in the main menu: its game is the multiplayer executable alone. */
    if (mp_bot()) {
        mp_bot_install();
        rac3_exec_set_program(RAC3_EXEC_MULTIPLAYER);
        rac3_mp_run();
        return 0;
    }

    func_00124B90();  /* _InitSys */
    func_0011F0A0(0); /* FlushCache(0) */
    memcpy(&argc, G(RAC3_ARGUMENTS), sizeof argc);
    func_0013B330((int)argc, RAC3_ARGUMENTS + 4u);

    return 0;
}
