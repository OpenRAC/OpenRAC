/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Native counterpart to the retail ELF startup at 0x001574E8.
 *
 * The port owns the EE thread and memory, so the retail kernel syscalls and
 * thread hand-off are not run. Keep the user-mode initialization that precedes
 * the retail main loop, then pass it the same argc/argv block as the ELF.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "openrac/guest.h"

/* The game's own startup steps and main loop, which this file calls (the decompilation's names). */
int func_0012D690(void);
void func_00126E20(int cache);
int func_0011EAD0(int callback);
int func_00157C58(int count, int entries);

/* Writes the startup step `step` to stderr at once, so a hang shows the last step reached. */
static void trace_boot(const char* step) {
    fprintf(stderr, "BOOT: %s\n", step);
    fflush(stderr);
}

/* func_0012D690 is part of the retail entry path. These two steps inspect
 * or program PS2-only kernel state; the port supplies its system calls and
 * drives timing from the host frame loop instead. Preserve the other work
 * in the initializer. */
int func_0012D580(void) {
    trace_boot("skip retail kernel syscall-table patch");
    return 0;
}

/* Leaves out the retail EE interrupt-controller setup; the host frame loop drives timing. */
int func_0012DD90(void) {
    trace_boot("skip retail EE interrupt-controller setup");
    return 0;
}

/* Leaves out the retail EE interrupt-controller setup for one source, `which`. */
int func_0012DC30(int which) {
    (void)which;
    trace_boot("skip retail EE interrupt-controller setup");
    return 0;
}

/* Answers that EE interrupts are enabled: 0. */
int func_001275F0(void) {
    /* The retail helper returns whether EE interrupts are disabled (CP0
     * Status bit 0). The host frame loop has no EE interrupt mask. */
    return 0;
}

/* Runs the retail startup's user-mode steps, then the main loop with crt0's argument block. Returns
 * what the main loop returns. */
int func_001574E8(void) {
    uint32_t argc;

    trace_boot("func_0012D690");
    func_0012D690();
    trace_boot("func_00126E20");
    func_00126E20(0);
    trace_boot("func_0011EAD0");
    /* 0x00131960 is the game function the retail startup registers here (assumed). */
    func_0011EAD0(0x00131960);

    /* crt0's argument block: argc at 0x001CD300, argv right after it (assumed). */
    memcpy(&argc, G(0x001CD300u), sizeof argc);

    return func_00157C58((int)argc, 0x001CD304);
}
