// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The simulated slow processor (slow_cpu.h): the factor, the per-thread count of processor time
// and the spin that pads it.

#include "common/slow_cpu.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <utility>

#if !defined(_WIN32)
#include <ctime>
#endif

#include "common/sampler.h"

namespace openrac::slow_cpu {
namespace {

// The simulation's shared state. `factor` is atomic and needs no lock: set from the menus through
// set_factor(), read by every thread that pads.
struct SlowCpuState {
    std::atomic<int> factor{1};  // The slowdown factor, 1 when off.
};

// The one state, behind the free functions of slow_cpu.h.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): slow_cpu.h's free functions
constinit SlowCpuState g_slow_cpu;

// This thread's processor time spent in an Unpadded since its last pad(), in seconds.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): per thread, no owner to pass
thread_local double tls_unpadded = 0.0;  // NOLINT(readability-identifier-naming): tls_, section 8

// This thread's processor time in seconds, or a negative value when it cannot be read.
double thread_seconds() {
#if defined(_WIN32)
    return -1.0;
#else
    timespec now{};

    // A system without a per-thread processor clock cannot be read.
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now) != 0) {
        return -1.0;
    }

    // Seconds and nanoseconds (1e-9 s each) as one count of seconds.
    return static_cast<double>(now.tv_sec) + static_cast<double>(now.tv_nsec) * 1e-9;
#endif
}

}  // namespace

bool available() {
    return thread_seconds() >= 0.0;
}

void set_factor(int factor) {
    // 8 times is the most allowed; the menus offer less. Where it cannot be simulated, it is off.
    g_slow_cpu.factor = available() ? std::clamp(factor, 1, 8) : 1;
}

int factor() {
    return g_slow_cpu.factor;
}

void pad() {
    // Each thread's processor time at the end of its last call: its work since then is padded.
    thread_local double last = -1.0;
    const int k = g_slow_cpu.factor;

    // Off: nothing read, and counting starts again from the next call once it is on.
    if (k <= 1) {
        last = -1.0;
        return;
    }

    const double now = thread_seconds();
    const double work = now - last - std::exchange(tls_unpadded, 0.0);

    // The first call after the simulation turns on only starts the count; later calls pad the work
    // done since the one before.
    if (last >= 0.0 && work > 0.0) {
        // Spun, not slept: a slower processor would be busy, and the scheduler sees it so.
        const auto until =
            std::chrono::steady_clock::now() + std::chrono::duration<double>(work * (k - 1));
        sampler::leave_out(true);  // a capture's hot functions are the work, not the spin

        // Busy-wait until the padded time has passed.
        while (std::chrono::steady_clock::now() < until) {
        }

        sampler::leave_out(false);
    }

    // The spin itself is not work to pad again.
    last = thread_seconds();
}

// Off, nothing is read: pad() counts nothing then either.
Unpadded::Unpadded() : m_from(g_slow_cpu.factor > 1 ? thread_seconds() : -1.0) {}

Unpadded::~Unpadded() {
    // Made while off, there is no start time to count from.
    if (m_from >= 0.0) {
        tls_unpadded += std::max(thread_seconds() - m_from, 0.0);
    }
}

}  // namespace openrac::slow_cpu
