// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The sampler (sampler.h): a processor-time timer per noted thread that sends SIGPROF, a handler
// that stores the interrupted address, and the report built from the addresses at stop(). Only
// Linux and Android on aarch64 and x86-64 sample; elsewhere every call is empty.

#include "common/sampler.h"

// The sampler reads the interrupted registers, which it knows on these two processors only.
#if defined(__linux__) && (defined(__aarch64__) || defined(__x86_64__))
#define OPENRAC_SAMPLER 1
#endif

#if defined(OPENRAC_SAMPLER)
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cxxabi.h>
#include <dlfcn.h>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <signal.h>
#include <string>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

// glibc before 2.35 names the thread of SIGEV_THREAD_ID only by its union member.
#if !defined(sigev_notify_thread_id)
// NOLINTNEXTLINE(readability-identifier-naming): glibc's own name, kept as it spells it
#define sigev_notify_thread_id _sigev_un._tid
#endif
#endif

namespace openrac::sampler {

#if defined(OPENRAC_SAMPLER)
namespace {

constexpr std::size_t kThreads = 4;           // threads sampled at once, at most
constexpr std::uint32_t kSamples = 1u << 18;  // a thread's samples kept: over four minutes
constexpr long kIntervalNs = 1'000'000;       // one sample a millisecond of processor time
constexpr std::size_t kShown = 30;            // functions listed per thread

// One sampled thread. The signal handler finds its slot by the thread's id and appends the
// interrupted instruction's address and the return address register's (aarch64; 0 elsewhere);
// everything else happens outside the handler.
//
// The handler reads `tid` and `left_out` and writes `count`, `pcs` and `returns`; the rest is
// written under the sampler's `mutex` only.
struct Slot {
    std::atomic<pid_t> tid{0};                  // The sampled thread's id; 0 for a free slot.
    const char* name = nullptr;                 // The name note_thread gave; a literal.
    timer_t timer{};                            // The thread's processor-time timer.
    std::atomic<bool> left_out{false};          // True while leave_out() drops its samples.
    std::atomic<std::uint32_t> count{0};        // Samples taken, kept or not.
    std::unique_ptr<std::uintptr_t[]> pcs;      // The interrupted addresses, `kSamples` of them.
    std::unique_ptr<std::uintptr_t[]> returns;  // Each sample's return address register, or 0.
};

// The sampler's state, one object reached through `g_sampler` by the free functions of sampler.h
// and by the SIGPROF handler, which has no user pointer.
//
// `slots`: see Slot for what the handler touches; the rest is written under `mutex`. `running`:
// atomic, written under `mutex`, read by any thread and the handler. `epoch`: atomic, a new one
// each start, read by every thread in note_thread. `mutex`: taken by start, stop and arming, never
// by the handler.
struct Sampler {
    std::array<Slot, kThreads> slots;  // The sampled threads.
    std::atomic<bool> running{false};  // True between start() and stop().
    std::atomic<unsigned> epoch{0};    // A new one each start: threads arm again.
    std::mutex mutex;                  // Guards start, stop and arming, never the handler.
};

// Never destroyed: a timer's signal can still arrive while the program's statics go at exit, and
// the handler would then write through a sample buffer already freed.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the free-function API
Sampler& g_sampler = *new Sampler;

// Returns the calling thread's system id, the one a SIGEV_THREAD_ID timer is aimed at.
pid_t thread_id() {
    return static_cast<pid_t>(syscall(SYS_gettid));
}

// Returns the address of the instruction the signal interrupted, from the handler's `context`.
std::uintptr_t interrupted_pc(void* context) {
    const auto* uc = static_cast<const ucontext_t*>(context);
#if defined(__aarch64__)
    return static_cast<std::uintptr_t>(uc->uc_mcontext.pc);
#else
    return static_cast<std::uintptr_t>(uc->uc_mcontext.gregs[REG_RIP]);
#endif
}

// Where the interrupted function returns to, when the processor keeps it in a register: a leaf
// function's caller (memcpy's, say). 0 where it is on the stack instead.
std::uintptr_t interrupted_return(void* context) {
#if defined(__aarch64__)
    // x30 is aarch64's link register, which holds the return address.
    return static_cast<std::uintptr_t>(
        static_cast<const ucontext_t*>(context)->uc_mcontext.regs[30]
    );
#else
    (void)context;
    return 0;
#endif
}

// Stores one sample for the interrupted thread, if it is sampled and not left out. Runs as the
// SIGPROF handler on that thread.
// Async-signal-safe: atomics, a system call and a store into memory made beforehand.
void on_signal(int, siginfo_t*, void* context) {
    // A signal that arrives after stop() is dropped.
    if (!g_sampler.running.load(std::memory_order_relaxed)) {
        return;
    }

    const pid_t tid = thread_id();

    // Find the interrupted thread's slot; a thread with none is not sampled.
    for (Slot& slot : g_sampler.slots) {
        // Only the slot of the thread the timer interrupted takes the sample.
        if (slot.tid.load(std::memory_order_relaxed) == tid) {
            // The thread is in a spin that is not the game's work.
            if (slot.left_out.load(std::memory_order_relaxed)) {
                return;
            }

            const std::uint32_t at = slot.count.fetch_add(1, std::memory_order_relaxed);

            // A full buffer keeps counting, so the report can say how many were not kept.
            if (at < kSamples) {
                slot.pcs[at] = interrupted_pc(context);
                slot.returns[at] = interrupted_return(context);
            }

            return;
        }
    }
}

// The handler stays installed once it is: a late signal after stop() must not end the program,
// which SIGPROF's default action would.
// Installs on_signal as the SIGPROF handler, the first time it is called.
void install_handler() {
    static const bool installed = [] {
        struct sigaction action{};
        action.sa_sigaction = on_signal;
        action.sa_flags = SA_SIGINFO | SA_RESTART;
        sigemptyset(&action.sa_mask);
        return sigaction(SIGPROF, &action, nullptr) == 0;
    }();
    (void)installed;
}

// A function's name for the report: demangled, or the library and offset when it has no symbol.
std::string function_name(std::uintptr_t pc) {
    Dl_info info{};

    // An address in no loaded library has no name to give. The address came from the interrupted
    // registers as an integer; dladdr takes it as a pointer.
    // NOLINTNEXTLINE(performance-no-int-to-ptr): the signal context hands the address as an integer
    if (dladdr(reinterpret_cast<void*>(pc), &info) == 0) {
        return "(unknown)";
    }

    // The library's file name without its folder, or "?" when the system gives none.
    std::string library = info.dli_fname != nullptr ? info.dli_fname : "?";

    library = library.substr(library.find_last_of('/') + 1);

    // An address with no symbol near it is named by its library only.
    if (info.dli_sname == nullptr) {
        return std::format("({} without a symbol)", library);
    }

    int status = 0;

    const std::unique_ptr<char, decltype(&std::free)> demangled(
        abi::__cxa_demangle(info.dli_sname, nullptr, nullptr, &status), &std::free
    );
    // The demangled name, or the symbol as it is when it is not a C++ name.
    std::string name = status == 0 && demangled ? demangled.get() : info.dli_sname;

    // Template and argument lists make lines too long to read; the name says enough. Past 70
    // characters, the first 67 are kept and three dots end it.
    if (name.size() > 70) {
        name = name.substr(0, 67) + "...";
    }

    return std::format("{} ({})", name, library);
}

// Each address's function name, looked up once per stop().
using Names = std::unordered_map<std::uintptr_t, std::string>;
// Function names with their samples, most first.
using Ranked = std::vector<std::pair<std::string, std::uint32_t>>;

// Returns the name of `pc`'s function, looked up once and kept in `names`.
const std::string& name_of(Names& names, std::uintptr_t pc) {
    auto found = names.find(pc);

    // An address not seen before is looked up and kept.
    if (found == names.end()) {
        found = names.emplace(pc, function_name(pc)).first;
    }

    return found->second;
}

// Counts the first `taken` samples of `slot` under their function's names. Each sample goes to its
// function's name; a function without a symbol (a library's memcpy, one of the port's static
// functions) also by the function it returns to, which names the work.
std::map<std::string, std::uint32_t> count_by_name(
    const Slot& slot, std::uint32_t taken, Names& names
) {
    std::map<std::string, std::uint32_t> by_name;

    // Count every kept sample under its name.
    for (std::uint32_t i = 0; i < taken; ++i) {
        const std::string& name = name_of(names, slot.pcs[i]);

        // A function without a symbol is named by its caller too, when the caller is known.
        if (slot.returns[i] != 0 && name.ends_with("without a symbol)")) {
            ++by_name[std::format("{} from {}", name, name_of(names, slot.returns[i]))];
        } else {
            ++by_name[name];
        }
    }

    return by_name;
}

// Returns the functions of `by_name` ranked by their samples, most first.
Ranked rank(const std::map<std::string, std::uint32_t>& by_name) {
    Ranked ranked(by_name.begin(), by_name.end());

    std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        return a.second > b.second;
    });

    return ranked;
}

// Returns one thread's list for the report: its heading, then its hottest functions.
std::string thread_list(
    const char* name, std::uint32_t taken, std::uint32_t lost, const Ranked& ranked
) {
    // The thread's heading: its name ("?" if it gave none), the samples kept and any not kept.
    std::string out = std::format(
        "\n{} thread, {} samples{}:\n\n```\n",
        name != nullptr ? name : "?",
        taken,
        lost > 0 ? std::format(" ({} more not kept)", lost) : std::string()
    );

    // The hottest `kShown` functions, each with its percentage of the thread's kept samples.
    for (std::size_t k = 0; k < std::min(kShown, ranked.size()); ++k) {
        out += std::format(
            "{:>6.1f}%  {}\n",
            100.0 * static_cast<double>(ranked[k].second) / static_cast<double>(taken),
            ranked[k].first
        );
    }

    out += "```\n";

    return out;
}

}  // namespace

bool available() {
    return true;
}

void start() {
    const std::lock_guard lock(g_sampler.mutex);

    // A sampling already running goes on as it is.
    if (g_sampler.running) {
        return;
    }

    install_handler();

    // Every slot starts empty; its buffers are made once and kept for later runs.
    for (Slot& slot : g_sampler.slots) {
        // Only the first run makes the buffers.
        if (!slot.pcs) {
            slot.pcs = std::make_unique<std::uintptr_t[]>(kSamples);
            slot.returns = std::make_unique<std::uintptr_t[]>(kSamples);
        }

        slot.count = 0;
        slot.left_out = false;
        slot.tid = 0;
        slot.name = nullptr;
    }

    // The new epoch makes every thread arm again at its next note_thread.
    ++g_sampler.epoch;
    g_sampler.running = true;
}

void note_thread(const char* name) {
    // Nothing to arm while sampling is off; this is checked each frame, so it stays cheap.
    if (!g_sampler.running.load(std::memory_order_relaxed)) {
        return;
    }

    // The epoch this thread last armed in; it arms once per start().
    thread_local unsigned armed = 0;
    const unsigned epoch = g_sampler.epoch.load();

    // This thread is already armed for this run.
    if (armed == epoch) {
        return;
    }

    const std::lock_guard lock(g_sampler.mutex);

    armed = epoch;

    // stop() may have run between the check above and the lock.
    if (!g_sampler.running) {
        return;
    }

    // Take a free slot and this thread's processor-time clock.
    const auto free =
        std::find_if(g_sampler.slots.begin(), g_sampler.slots.end(), [](const Slot& s) {
            return s.tid == 0;
        });
    clockid_t clock{};

    // With every slot taken, or no clock for the thread, this thread is not sampled.
    if (free == g_sampler.slots.end() || pthread_getcpuclockid(pthread_self(), &clock) != 0) {
        return;
    }

    // A timer on the thread's own processor time that sends SIGPROF to this thread.
    sigevent event{};

    event.sigev_notify = SIGEV_THREAD_ID;
    event.sigev_signo = SIGPROF;
    event.sigev_notify_thread_id = thread_id();
    timer_t timer{};

    // A timer the system will not make leaves this thread unsampled.
    if (timer_create(clock, &event, &timer) != 0) {
        return;
    }

    // Fill the slot; the thread id goes last, since the handler takes a slot by it.

    free->name = name;
    free->timer = timer;
    free->tid = thread_id();  // the handler counts from here
    // Fire every `kIntervalNs` of the thread's processor time, the first time too.
    itimerspec every{};

    every.it_interval.tv_nsec = kIntervalNs;
    every.it_value.tv_nsec = kIntervalNs;
    timer_settime(timer, 0, &every, nullptr);
}

void leave_out(bool out) {
    // Nothing is sampled while sampling is off.
    if (!g_sampler.running.load(std::memory_order_relaxed)) {
        return;
    }

    const pid_t tid = thread_id();

    // Find the calling thread's slot; a thread with none is not sampled.
    for (Slot& slot : g_sampler.slots) {
        // Mark only the calling thread's slot.
        if (slot.tid.load(std::memory_order_relaxed) == tid) {
            slot.left_out.store(out, std::memory_order_relaxed);
            return;
        }
    }
}

std::string stop() {
    const std::lock_guard lock(g_sampler.mutex);

    // A sampler that is not running has no report.
    if (!g_sampler.running) {
        return {};
    }

    // The handler drops signals from here on.
    g_sampler.running = false;
    std::string out;
    Names names;

    // Each sampled thread adds its own list to the report.
    for (Slot& slot : g_sampler.slots) {
        // A free slot sampled no thread.
        if (slot.tid == 0) {
            continue;
        }

        // Stop the timer, count what was kept and what the full buffer dropped, and free the slot.
        timer_delete(slot.timer);
        const std::uint32_t taken = std::min(slot.count.load(), kSamples);
        const std::uint32_t lost = slot.count.load() - taken;

        slot.tid = 0;

        // A thread armed but never interrupted has nothing to list.
        if (taken == 0) {
            continue;
        }

        const Ranked ranked = rank(count_by_name(slot, taken, names));

        // The section's heading comes once, before the first thread's list.
        if (out.empty()) {
            out += "\n## Hot functions (the processor time in each function itself, sampled once "
                   "a millisecond of the thread's own time)\n";
        }

        out += thread_list(slot.name, taken, lost, ranked);
    }

    return out;
}

#else

bool available() {
    return false;
}

void start() {}

void note_thread(const char*) {}

void leave_out(bool) {}

std::string stop() {
    return {};
}

#endif

}  // namespace openrac::sampler
