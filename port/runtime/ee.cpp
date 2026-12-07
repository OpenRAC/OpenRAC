// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The runtime's side of openrac/ee.h, and the scratchpad stop of openrac/ee_ops.h: the float mode,
// the vector unit's registers, the EE's cycle counter, and the reports of traps, lost jumps and
// scratchpad DMA registers the port does not copy.

#include "openrac/ee.h"

#include <cfenv>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <set>
#include <string>
#include <utility>

#include "common/env.h"
#include "common/log.h"

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <xmmintrin.h>
#define OPENRAC_EE_SSE 1
#endif

using openrac::log::warn;

// The EE's FPU and VU0 round every operation toward zero (they have no other mode) and have no
// denormals: one is read as zero and none is made. The game's code relies on both (a counter
// stepped by 0.1, the animation code's 12582912.0 that removes the fraction), so its thread runs
// so. Constants the compiler folds stay rounded to nearest, as the console's compiler folded
// them too.
extern "C" void openrac_ee_float_mode(int round_nearest, int keep_denormals) {
    // Round toward zero as the EE does, unless the player asked for the host's rounding.
    if (!round_nearest) {
        std::fesetround(FE_TOWARDZERO);
    }

    // Keeping denormals leaves the rest of the host's float mode as it is.
    if (keep_denormals) {
        return;
    }
#if defined(OPENRAC_EE_SSE)
    _mm_setcsr(_mm_getcsr() | 0x8040u);  // flush to zero (bit 15) and denormals are zero (bit 6)
#elif defined(__aarch64__) || defined(_M_ARM64)
    std::uint64_t fpcr;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));

    fpcr |= std::uint64_t{1} << 24;  // FZ: denormal inputs and results are zero
    __asm__ __volatile__("msr fpcr, %0" : : "r"(fpcr));
#endif
}

// vf0 reads (0, 0, 0, 1) and is never written.
extern "C" openrac_vu0_state openrac_vu0 =
    {{{0.0f, 0.0f, 0.0f, 1.0f}}, {}, {}, 0.0f, 0.0f, 0.0f, 0.0f, {}, 0u, 0u, 0u};

namespace {

// The places already reported, and the lock on them: any game thread may reach a trap.
struct SeenPlaces {
    // The lock on `places`.
    std::mutex lock;
    // The places already reported, as (function, address); guarded by `lock`.
    std::set<std::pair<std::string, uint32_t>> places;
};

// The places openrac_ee_break and openrac_ee_lost have reported, from any game thread, under its
// own lock.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): openrac_ee_break and openrac_ee_lost are C entry points that carry no pointer (11.4)
SeenPlaces g_seen;

// Returns true the first time `function` reports the place `at`, false after; any thread.
bool first(const char* function, uint32_t at) {
    const std::scoped_lock hold(g_seen.lock);

    return g_seen.places.emplace(function, at).second;
}
}  // namespace

extern "C" void openrac_ee_break(const char* function, uint32_t address) {
    // OPENRAC_STRICT stops the port at the first trap, to find where it came from.
    if (openrac::env::flag(openrac::env::Var::Strict)) {
        openrac::log::fatalf("{} reached the trap at {:08X}", function, address);
    }

    // One warning per place, so a trap in a loop does not fill the log.
    if (first(function, address)) {
        warn(
            "{} reached the trap at {:08X} (translated from its assembly); going on",
            function,
            address
        );
    }
}

extern "C" uint32_t openrac_ee_count(void) {
    using Clock = std::chrono::steady_clock;
    static const Clock::time_point start = Clock::now();

    const auto ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();

    // 294.912 MHz: 294912 cycles a millisecond.
    return static_cast<uint32_t>(static_cast<std::uint64_t>(ns) * 294912u / 1000000u);
}

extern "C" void openrac_ee_dma_register(const char* function, uint32_t at, uint32_t address) {
    openrac::log::fatalf(
        "{} at {:08X} reached the scratchpad DMA register {:08X} in a way the port does not copy "
        "(asm.spr_copies): there is no DMA controller",
        function,
        at,
        address
    );
}

extern "C" void openrac_ee_lost(const char* function, uint32_t target) {
    // One warning per place; the low bit keeps these apart from traps at the same address.
    if (first(function, target | 1u)) {
        warn(
            "{} jumped through a register to {:08X}, which its tables do not list; returning",
            function,
            target
        );
    }
}
