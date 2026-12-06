// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A slower processor, simulated for testing on a fast device (the drawer's and the Developer menu's
// "Simulate slow CPU"): each thread that asks spins, where its work ends, for (factor - 1) times
// the processor time it used since it last asked, so its work takes `factor` times as long, as on
// a device that much slower, and the frame pacing, the ticks' catching up and a capture behave as
// they would there. Every part slows alike; a weak device's caches and memory differ, and the GPU
// is not slowed. Only where a thread's processor time can be read (Linux, Android, macOS).

#pragma once

namespace openrac::slow_cpu {

// Returns whether this system can simulate it; set_factor does nothing elsewhere.
bool available();

// Sets how many times slower the processor seems: 1 is off (the default), 2 or more that many
// times slower. Clamped to 1 to 8, and held at 1 where the system cannot simulate it.
void set_factor(int factor);
// Returns the factor in use, 1 when off.
int factor();

// Spins for (factor - 1) times this thread's processor time since its last call (none the first
// time, or while off). Called on the window thread and the render thread where their work ends,
// at least once a frame.
void pad();

// Leaves this thread's processor time while it lives out of what pad() pads: a wait that spins to
// its deadline (common/precise_wait.h) is no work a slower processor would take longer at.
//
// Not copyable. Lives on the stack of the thread whose time it leaves out.
class Unpadded {
public:
    // Reads this thread's processor time, when the simulation is on.
    Unpadded();
    // Adds this thread's processor time since the constructor to what the next pad() leaves out.
    ~Unpadded();
    Unpadded(const Unpadded&) = delete;
    Unpadded& operator=(const Unpadded&) = delete;

private:
    // This thread's processor time in seconds when the object was made; negative when off.
    double m_from;
};

}  // namespace openrac::slow_cpu
