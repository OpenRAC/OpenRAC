/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Size Matters' start: what the executable's entry (0x01E62508) and the compiler's call at the top of
 * main do before the C of main runs.
 *
 * The entry clears the .bss, sets the stack and the heap, patches the console's kernel (_InitSys) and
 * calls main. The port owns memory and the kernel's work, so two steps are left: the semaphores of
 * malloc (supplement_crt0, which _InitSys calls) and the static constructors. main's machine code
 * calls __main first, which runs them; the matching C does not show that call, as GCC adds it. */
#include "game_protos.h"
#include "threads.h"

/* Runs the start-up steps, then the game's main with no arguments. Returns what main returns. */
static int start(void) {
    game_supplement_crt0();
    game___main();

    return game_main(0, 0);
}

/* The entry: the game starts as the first of its threads (threads.c). */
int game__start(void) {
    return rac5_threads_run(start);
}
