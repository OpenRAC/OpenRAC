/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * sceKernelGetSystemTimeLow (0x01E86280): the system time in microseconds, its low word.
 *
 * The matching C hands the software division and multiplication their second operand as the bits of a
 * double in an unsigned long long. On the console both travel in the same kind of register; here a
 * 64-bit integer given to a double parameter would be converted by value. The arithmetic is that of
 * sceKernelGetSystemTimeWide, which the compiler wrote from plain C: ticks of 147.456 MHz. */
extern unsigned long long GetTimerSystemTime(void);

int sceKernelGetSystemTimeLow__Fv(void) {
    unsigned long long ticks = GetTimerSystemTime();

    return (int)(unsigned long long)((double)ticks / 147456000.0 * 1000000.0);
}
