// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The crash handler that openrac/memory.h declares: the program's fatal faults. An access to game
// memory that is not mapped (with the game address and the kind of access), an illegal
// instruction, a trap, an arithmetic fault, an abort, and on Windows the structured exceptions that
// are these; and a C++ exception nobody caught. Each writes a crash report (common/crash.h) and
// ends the program with status 3.
//
// Two debugging aids live here too, POSIX only: OPENRAC_GUARD's write guard (guard_writes) and
// OPENRAC_SOFT_FAULTS, which maps a missing page instead of ending the program.
//
// Sources for the (documented) facts: Microsoft's EXCEPTION_RECORD and AddVectoredExceptionHandler
// pages and the PE format, Intel's Software Developer's Manual volume 3 (the page fault error code,
// EFLAGS.TF) and Arm's Architecture Reference Manual (ESR_EL1's WnR bit).

#include "common/crash.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>

#include "common/env.h"
#include "openrac/guest.h"
#include "openrac/memory.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <csignal>
#else
#include <csignal>
#include <cstring>
#include <dlfcn.h>
#include <execinfo.h>
#include <sys/mman.h>
#include <sys/ucontext.h>
#include <unistd.h>
#if defined(__linux__)
#include <ucontext.h>
#endif
#endif

namespace openrac::runtime {
namespace {

// The fault's words, built without allocating, then the report; the program ends here.
[[noreturn]] void report(const void* host, const char* what, crash::Kind kind) {
    crash::Text reason;
    gaddr address = 0;

    // An address inside the reservation is named as the game's; any other as the host's; none for
    // a fault that has no address (an abort).
    if (host != nullptr && Memory::get().contains(host, &address)) {
        reason.str(what).str(" at game address ").hex(address, 8).str(", which is not mapped");
    } else if (host != nullptr) {
        reason.str(what).str(" at host address ").hex(reinterpret_cast<std::uintptr_t>(host));
    } else {
        reason.str(what);
    }

    // _Exit skips atexit handlers and destructors, which may not run safely after a fault.
    crash::report(reason.c_str(), kind);
    std::_Exit(3);
}

// std::terminate: a C++ exception nobody caught (or a noexcept one broken).
[[noreturn]] void on_terminate() {
    crash::Text reason;

    reason.str("a C++ exception nobody caught");

    // std::terminate may run with no exception in flight; when there is one, its what() goes in
    // the report.
    if (const std::exception_ptr e = std::current_exception()) {
        // Rethrowing is the only way to read the exception's type.
        try {
            std::rethrow_exception(e);
        } catch (const std::exception& x) {
            reason.str(": ").str(x.what());
            // NOLINTNEXTLINE(bugprone-empty-catch): any other exception has no text to add
        } catch (...) {
            // Not a std::exception: it has no text to add.
        }
    }

    crash::report(reason.c_str(), crash::Kind::Exception);
    std::_Exit(3);
}

#if defined(_WIN32)

// The code the program never catches a fault in: its own image (the .exe) and the libraries it
// loads itself (add_own_library). Read by the handler on any thread, so each range is atomic.
struct CodeRange {
    std::atomic<std::uintptr_t> low{0};   // The image's first address, or 0 for a free slot.
    std::atomic<std::uintptr_t> high{0};  // The address past its last.
};

// The most images the program tracks as its own: the .exe and the libraries it loads.
constexpr int kOwnRanges = 128;

// The program's own images; a range with `low` 0 is free. Written by add_own_library and
// remove_own_library, read by on_exception on any thread. Lock-free and constinit, for the handler.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): read by the exception handler, which carries no pointer; fixed-size and lock-free (11.4)
constinit CodeRange g_own[kOwnRanges];

// Sets `low` and `high` to the range of addresses the loaded image at `module` spans, read from its
// PE headers so the handler makes no call into the system.
void image_range(const void* module, std::uintptr_t& low, std::uintptr_t& high) {
    const auto* base = static_cast<const std::uint8_t*>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);

    // SizeOfImage is the image's size as loaded, from its base (documented: PE format).
    low = reinterpret_cast<std::uintptr_t>(base);
    high = low + nt->OptionalHeader.SizeOfImage;
}

// Returns whether `address` lies in one of the program's own images. Lock-free, for the handler.
bool in_own_code(const void* address) {
    const auto at = reinterpret_cast<std::uintptr_t>(address);

    // Every slot is checked: a freed one is 0 and skipped.
    for (const CodeRange& range : g_own) {
        const std::uintptr_t low = range.low.load(std::memory_order_acquire);

        // `low` is loaded first: a slot being filled has its `high` stored after it.
        if (low != 0 && at >= low && at < range.high.load(std::memory_order_acquire)) {
            return true;
        }
    }

    return false;
}

// Names the exception in `record` and writes the report; the program ends here.
[[noreturn]] void report_exception(const EXCEPTION_RECORD& record) {
    const DWORD code = record.ExceptionCode;

    // An access fault carries its kind and its address as the first two parameters (documented:
    // EXCEPTION_RECORD).
    if ((code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR)
        && record.NumberParameters >= 2) {
        const auto kind = record.ExceptionInformation[0];
        const auto* host = reinterpret_cast<const void*>(record.ExceptionInformation[1]);

        // The kind is 0 for a read, 1 for a write and 8 for executing a page that may not run
        // (documented: EXCEPTION_RECORD).
        report(
            host,
            kind == 1   ? "write"
            : kind == 8 ? "execution"
                        : "read",
            crash::Kind::Exception
        );
    }

    const char* what = nullptr;

    // The other faults have no data address: the report gives the instruction's.
    switch (code) {
        case EXCEPTION_ILLEGAL_INSTRUCTION:
            what = "illegal instruction";
            break;
        case EXCEPTION_PRIV_INSTRUCTION:
            what = "privileged instruction";
            break;
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
            what = "integer division by zero";
            break;
        case EXCEPTION_STACK_OVERFLOW:
            what = "stack overflow";
            break;
        case EXCEPTION_DATATYPE_MISALIGNMENT:
            what = "misaligned access";
            break;
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
            what = "array bounds exceeded";
            break;
        // Any other code is named by its number.
        default: {
            crash::Text text;
            text.str("an unhandled exception, code ").hex(code, 8);
            report(record.ExceptionAddress, text.c_str(), crash::Kind::Exception);
        }
    }

    report(record.ExceptionAddress, what, crash::Kind::Exception);
}

// Returns whether `code` is a hardware fault: the exceptions report_exception names.
bool is_fault(DWORD code) {
    // The same codes report_exception names, the access faults included.
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION:
        case EXCEPTION_IN_PAGE_ERROR:
        case EXCEPTION_ILLEGAL_INSTRUCTION:
        case EXCEPTION_PRIV_INSTRUCTION:
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
        case EXCEPTION_STACK_OVERFLOW:
        case EXCEPTION_DATATYPE_MISALIGNMENT:
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
            return true;
        // A software exception (a C++ throw, a debugger's message) is not a fault.
        default:
            return false;
    }
}

// A first look at every exception, before any handler; any thread. Only a hardware fault in the
// program's own code is reported here: the program never catches one. A fault in another library
// (an overlay such as RivaTuner's, which Discord's screen share wakes, or a driver) is often a
// probe that library catches itself, so it goes on; if nothing catches it, on_unhandled reports
// it. Returns EXCEPTION_CONTINUE_SEARCH for every exception it lets pass.
LONG WINAPI on_exception(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD& record = *info->ExceptionRecord;

    // Anything else goes on to the handlers after this one.
    if (!is_fault(record.ExceptionCode) || !in_own_code(record.ExceptionAddress)) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    report_exception(record);
}

// Reports any exception nothing handled; the program ends here.
LONG WINAPI on_unhandled(EXCEPTION_POINTERS* info) {
    report_exception(*info->ExceptionRecord);
}

// SIGABRT's handler: abort() raises a signal on Windows, not a structured exception.
void on_abort(int) {
    report(nullptr, "the program aborted (abort)", crash::Kind::Signal);
}

#else

// How many pairs, and how many open pages a tick, the soft-fault tables hold.
constexpr unsigned kSoftFaults = 512;

// The state the signal handlers read and write. Fixed-size, lock-free and constinit: a handler
// cannot allocate or lock, and may run before any constructor.
struct FaultState {
    // OPENRAC_GUARD (guard_writes): the guarded range and the pages it lies in, read-only while
    // armed, and the writes into the range still to let through. Set by guard_writes on the game
    // thread, read by the signal handlers.
    gaddr guard_low = 0;
    gaddr guard_high = 0;
    std::uint8_t* guard_page = nullptr;
    std::size_t guard_span = 0;
    std::uint32_t guard_skip = 0;
    // True once guard_writes has made on_step SIGTRAP's handler; game thread only.
    bool stepping = false;

    // OPENRAC_SOFT_FAULTS: the page and function pairs seen, and the pages opened this tick. Fixed
    // tables: the signal handler cannot allocate. Filled by soft_fault in the handler on the
    // faulting thread; read by soft_fault_at and emptied by rearm_soft_faults on the game thread.
    SoftFault soft_faults[kSoftFaults]{};
    unsigned soft_fault_count = 0;
    std::uint8_t* soft_open[kSoftFaults]{};
    unsigned soft_open_count = 0;
    // Set once by install_crash_handler from OPENRAC_SOFT_FAULTS.
    bool soft_faults_on = false;
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): read by the signal handlers, which carry no pointer; constinit, fixed-size and lock-free (11.4)
constinit FaultState g_faults;

// SIGTRAP's handler while the guard is on. After a write the guard let through, the pages are
// read-only again once that one instruction ran (x86-64 Linux: the trap flag single-steps it).
// Elsewhere it does nothing, and the pages stay open until guard_writes runs again.
void on_step(int, siginfo_t*, void* context) {
#if defined(__linux__) && defined(__x86_64__)
    auto* uc = static_cast<ucontext_t*>(context);

    // Clears the trap flag, EFLAGS bit 8, so the instructions after it run at full speed
    // (documented: Intel SDM).
    uc->uc_mcontext.gregs[REG_EFL] &= ~0x100LL;

    // The guard may have been taken down since the write.
    if (g_faults.guard_page != nullptr) {
        mprotect(g_faults.guard_page, g_faults.guard_span, PROT_READ);
    }
#else
    (void)context;
#endif
}

// Returns whether the access that faulted was a write, read from the signal's `context` where the
// system gives it; false where it does not.
bool fault_was_write(void* context) {
// The bit differs by CPU: arm64's syndrome register has WnR at bit 6 (documented: Arm ARM),
// x86-64's page fault error code has its write bit at bit 1 (documented: Intel SDM).
#if defined(__APPLE__) && defined(__aarch64__)
    return (static_cast<ucontext_t*>(context)->uc_mcontext->__es.__esr & (1u << 6)) != 0;  // WnR
#elif defined(__APPLE__) && defined(__x86_64__)
    return (static_cast<ucontext_t*>(context)->uc_mcontext->__es.__err & 2u) != 0;
#elif defined(__linux__) && defined(__x86_64__)
    return (static_cast<ucontext_t*>(context)->uc_mcontext.gregs[REG_ERR] & 2) != 0;
#else
    // Other systems: the kind of access is not known.
    (void)context;
    return false;
#endif
}

// Returns the name of the innermost translated function on the stack, or null when none is found
// in the frames it looks at. The game's functions are named func_ or FUN_.
const char* faulting_function() {
    // The 12 innermost frames: the handler's own and the nearest callers of the code that faulted.
    void* frames[12];
    const int count = backtrace(frames, 12);

    // Innermost first: the first game function found is the one that made the access.
    for (int i = 0; i < count; ++i) {
        Dl_info info{};

        // A frame with no symbol (a static function, a stripped library) has no name to test.
        if (dladdr(frames[i], &info) != 0 && info.dli_sname != nullptr) {
            const char* name = info.dli_sname;

            name += name[0] == '_' ? 1 : 0;  // macOS's names

            // Only the game's translated functions count; 5 and 4 are the prefixes' lengths.
            if (std::strncmp(name, "func_", 5) == 0 || std::strncmp(name, "FUN_", 4) == 0) {
                return name;
            }
        }
    }

    return nullptr;
}

// Opens the page of the game address `at` that is not mapped and counts the access, with the
// signal's `context` saying whether it was a write. False when OPENRAC_SOFT_FAULTS is off, the
// fault is not in game memory, or the table of open pages is full: the fault is then fatal. Runs
// in the signal handler, so it does not allocate.
bool soft_fault(std::uint8_t* at, void* context) {
    gaddr address = 0;

    // Only a fault in game memory is softened, and only while there is room to record the page.
    if (!g_faults.soft_faults_on || !Memory::get().contains(at, &address)
        || g_faults.soft_open_count >= kSoftFaults) {
        return false;
    }

    const auto size = static_cast<std::uintptr_t>(sysconf(_SC_PAGESIZE));

    // The page size is a power of two, so the mask gives the offset in the page; less it is the
    // page's start.
    std::uint8_t* page = at - (reinterpret_cast<std::uintptr_t>(at) & (size - 1));

    // A page the system will not open stays a fatal fault.
    if (mprotect(page, size, PROT_READ | PROT_WRITE) != 0) {
        return false;
    }

    // The page is kept to close at the next rearm_soft_faults; the pair is the game page and the
    // function.
    g_faults.soft_open[g_faults.soft_open_count++] = page;
    const gaddr game_page = address & ~static_cast<gaddr>(size - 1);
    const char* function = faulting_function();

    // A pair seen before counts one more hit.
    for (unsigned i = 0; i < g_faults.soft_fault_count; ++i) {
        SoftFault& f = g_faults.soft_faults[i];

        // A pair matches on the page and the function both.
        if (f.page == game_page && f.function == function) {
            ++f.hits;
            f.write = f.write || fault_was_write(context);
            return true;
        }
    }

    // A new pair; once the table is full, new pairs go uncounted but the page is still opened.
    if (g_faults.soft_fault_count < kSoftFaults) {
        g_faults.soft_faults[g_faults.soft_fault_count++] =
            {game_page, fault_was_write(context), function, 1};
    }

    return true;
}

// SIGSEGV's and SIGBUS's handler, on the thread that faulted and on its alternate stack. A soft
// fault or a write the guard lets through returns, and the instruction runs again; anything else
// is reported, and the program ends.
void on_signal(int sig, siginfo_t* info, void* context) {
    auto* at = static_cast<std::uint8_t*>(info->si_addr);

    // OPENRAC_SOFT_FAULTS opened the page: run the access again.
    if (soft_fault(at, context)) {
        return;
    }

    // A write into a page the guard made read-only.
    if (g_faults.guard_page != nullptr && at >= g_faults.guard_page
        && at < g_faults.guard_page + g_faults.guard_span) {
        gaddr address = 0;

        // A write into the guarded range itself, past the ones to skip, is the one looked for.
        if (Memory::get().contains(at, &address) && address >= g_faults.guard_low
            && address < g_faults.guard_high && g_faults.guard_skip-- == 0) {
            crash::Text reason;

            reason.str("OPENRAC_GUARD: a write into the guarded range, at game address ")
                .hex(address, 8);
            // _exit, not exit: only async-signal-safe calls are allowed in the handler.
            crash::report(reason.c_str(), crash::Kind::Signal);
            _exit(3);
        }

        // Another write to the page: let this one through, then guard again (on_step).
        mprotect(g_faults.guard_page, g_faults.guard_span, PROT_READ | PROT_WRITE);
#if defined(__linux__) && defined(__x86_64__)
        // Sets the trap flag, EFLAGS bit 8: SIGTRAP comes after the write's one instruction
        // (documented: Intel SDM).
        static_cast<ucontext_t*>(context)->uc_mcontext.gregs[REG_EFL] |= 0x100LL;
#else
        // Elsewhere there is no single step: the pages stay writable until guard_writes runs.
        (void)context;
#endif
        return;
    }

    // The host functions on the way there are in the report's backtrace (the translated game code
    // is named after the game's). The report names which of the two signals came.
    report(
        info->si_addr, sig == SIGBUS ? "access (SIGBUS)" : "access (SIGSEGV)", crash::Kind::Signal
    );
}

// SIGILL's, SIGFPE's, SIGABRT's and SIGTRAP's handler: the other faults, with no game address to
// give. Reports `sig` and the address of the instruction; the program ends here.
void on_fault(int sig, siginfo_t* info, void*) {
    const char* what = "a fatal signal";

    // Names the signal for the report.
    switch (sig) {
        case SIGILL:
            what = "illegal instruction (SIGILL)";
            break;
        case SIGFPE:
            what = "arithmetic fault (SIGFPE)";
            break;
        case SIGABRT:
            what = "the program aborted (SIGABRT)";
            break;
        case SIGTRAP:
            // A trap instruction: __builtin_trap, a failed check the compiler turned into one, or a
            // breakpoint left in (brk on arm64, ud2 and int3 on x86-64 raise SIGILL and SIGTRAP).
            what = "a trap instruction (SIGTRAP)";
            break;
        // Only the four above are installed; any other keeps the plain name.
        default:
            break;
    }

    // An abort has no faulting address; si_addr means nothing for it.
    report(sig == SIGABRT ? nullptr : info->si_addr, what, crash::Kind::Signal);
}

#endif

}  // namespace

void rearm_soft_faults() {
#if !defined(_WIN32)
    const auto size = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));

    // Closes the pages last opened first, until the list is empty; the next access faults again.
    while (g_faults.soft_open_count > 0) {
        mprotect(g_faults.soft_open[--g_faults.soft_open_count], size, PROT_NONE);
    }
#endif
}

const SoftFault* soft_fault_at(unsigned index) {
#if !defined(_WIN32)
    // Past the last pair, null ends the caller's walk.
    return index < g_faults.soft_fault_count ? &g_faults.soft_faults[index] : nullptr;
#else
    (void)index;
    return nullptr;
#endif
}

void guard_writes(gaddr address, std::uint32_t bytes, std::uint32_t skip) {
#if !defined(_WIN32)
    const auto page = static_cast<std::uintptr_t>(sysconf(_SC_PAGESIZE));

    std::uint8_t* const start = openrac_guest_base + address;
    // The first and last pages the range touches; the page size is a power of two.
    const auto first = reinterpret_cast<std::uintptr_t>(start) & ~(page - 1);

    const auto last =
        reinterpret_cast<std::uintptr_t>(openrac_guest_base + address + bytes - 1) & ~(page - 1);

    // The writes to skip are counted from the first call only; later calls move the range.
    if (g_faults.guard_high == 0) {
        g_faults.guard_skip = skip;
    }

    g_faults.guard_low = address;
    g_faults.guard_high = address + bytes;
    // The first page's start: the range's start less its offset in the page.
    g_faults.guard_page = start - (reinterpret_cast<std::uintptr_t>(start) - first);
    g_faults.guard_span = last - first + page;

    // The single step's SIGTRAP handler replaces on_fault's, once.
    if (!g_faults.stepping) {
        g_faults.stepping = true;
        struct sigaction step{};
        step.sa_sigaction = on_step;
        step.sa_flags = SA_SIGINFO;
        sigemptyset(&step.sa_mask);
        sigaction(SIGTRAP, &step, nullptr);
    }

    // Armed: the next write to these pages faults into on_signal.
    mprotect(g_faults.guard_page, g_faults.guard_span, PROT_READ);
#else
    (void)address;
    (void)bytes;
    (void)skip;
#endif
}

void add_own_library(const void* module) {
#if defined(_WIN32)
    // A module that failed to load has nothing to add.
    if (module == nullptr) {
        return;
    }

    std::uintptr_t low = 0;
    std::uintptr_t high = 0;

    image_range(module, low, high);

    // The first free slot takes it, unless a slot has it already.
    for (CodeRange& range : g_own) {
        std::uintptr_t free = 0;

        // A library loaded twice is kept once.
        if (range.low.load(std::memory_order_relaxed) == low) {
            return;  // already in
        }

        // Claims the slot if it is free; `high` is stored after, so the handler sees no half range.
        if (range.low.compare_exchange_strong(free, low, std::memory_order_acq_rel)) {
            range.high.store(high, std::memory_order_release);
            return;
        }
    }

    // All taken: its faults are still reported by on_unhandled.
#else
    (void)module;
#endif
}

void remove_own_library(const void* module) {
#if defined(_WIN32)
    const auto low = reinterpret_cast<std::uintptr_t>(module);

    // Frees the slot whose image starts at the module's base: `high` first, so the handler never
    // sees a range open at its top.
    for (CodeRange& range : g_own) {
        // A null module matches no slot, even a free one.
        if (low != 0 && range.low.load(std::memory_order_relaxed) == low) {
            range.high.store(0, std::memory_order_release);
            range.low.store(0, std::memory_order_release);
        }
    }
#else
    (void)module;
#endif
}

void install_crash_handler() {
    std::set_terminate(on_terminate);
#if defined(_WIN32)
    // The .exe is the first of the program's own images. on_exception goes first in the chain (1,
    // documented: AddVectoredExceptionHandler), on_unhandled last.
    add_own_library(GetModuleHandleW(nullptr));
    AddVectoredExceptionHandler(1, on_exception);
    SetUnhandledExceptionFilter(on_unhandled);
    std::signal(SIGABRT, on_abort);
#else
    // This thread gets its alternate stack, which SA_ONSTACK runs the handlers on, so a stack
    // overflow can still be reported.
    crash::prepare_thread();
    g_faults.soft_faults_on = env::flag(env::Var::SoftFaults);
    struct sigaction action{};

    action.sa_sigaction = on_signal;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    sigaction(SIGSEGV, &action, nullptr);
    sigaction(SIGBUS, &action, nullptr);
    action.sa_sigaction = on_fault;
    sigaction(SIGILL, &action, nullptr);
    sigaction(SIGFPE, &action, nullptr);
    sigaction(SIGABRT, &action, nullptr);
    sigaction(SIGTRAP, &action, nullptr);  // OPENRAC_GUARD replaces it with its single step
#endif
}

}  // namespace openrac::runtime
