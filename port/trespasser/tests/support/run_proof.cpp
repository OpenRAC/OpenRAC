// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

/**
 * The test program of run_proof.py: the functions of a translation against the disc's own code.
 *
 * The generated C is one shared library, and each call it makes to a game function reaches a stub
 * of this program instead (run_proof.py writes them, with the generated function tables). A trial
 * makes up arguments and memory, runs the disc's instructions in the test-only EE interpreter
 * (tools/interpreter) and the C from the same start, and compares the calls with their arguments,
 * the result and main memory. The disc's side runs twice with other values in the registers that
 * nobody set: what differs between these two runs is not the function's to say.
 *
 *   run_proof LIBRARY PROGRAMS TESTS TRIALS PART PARTS
 *
 * Runs every PARTS-th test from PART on, each in a process of its own, and prints a line for each.
 */

#include <algorithm>
#include <array>
#include <cfenv>
#include <chrono>
#include <cmath>
#include <csetjmp>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#include "programs.h"
#include "ps2/ee.h"
#include "ps2/memory.h"
#include "ps2/vu.h"

// What run_proof.py's stubs.c has: a stub for each game function, by its number.
extern "C" {
struct ProofStub {
    openrac_host_fn stub;
    const char* name;   // in the library
    const char* kinds;  // its parameters: w a word, q 64 bits, f a float, d a double
    char result;        // the same, or v for none
    int variadic;
    int twin;     // functions with the same code have the same number
    int unread;   // the parameters whose register its code never reads, as a set of bits
    char narrow;  // its result, or a short integer's kind: B b H h (Test's narrow)
    int helper;  // 1: no C calls it (the compiler's own arithmetic), so the disc's side runs it in place
};

extern const ProofStub proof_stubs[];
extern const int proof_stub_count;
unsigned long long proof_call(int number, const unsigned long long* arguments);
void* proof_real(int number);
int proof_passes(int number);
void openrac_game_register_functions(void);
void openrac_ee_float_mode(int round_nearest, int keep_denormals);
extern unsigned char openrac_vu0[];
}

namespace {

constexpr std::uint32_t kRam = GUEST_RAM_SIZE;
constexpr std::uint32_t kPage = 4096;
constexpr std::uint32_t kCode = 0x00100000u;   // Where the game's programs start.
constexpr std::uint32_t kArena = 0x01800000u;  // Where made-up pointers point.
constexpr std::uint32_t kArenaSize = 0x00100000u;
constexpr std::uint32_t kStack = 0x01F00000u;  // The disc side's stack pointer.
constexpr std::uint32_t kStackLow = 0x01E80000u;
constexpr std::uint32_t kFrames = 0x00020000u;  // The most of the C's stack that a function uses.
constexpr std::uint64_t kInstructions = 300'000;
constexpr std::size_t kMostCalls = 5000;
constexpr double kSeconds = 4.0;  // The longest that one function is tried.

// One line of the tests file: a function at a place.
struct Test {
    int program = 0;
    std::uint32_t at = 0, size = 0;
    int number = 0;                       // its stub
    std::string symbol;                   // the C under test, in the library
    std::string narrow;                   // per parameter: B b H h for a short integer, else -
    std::vector<std::uint32_t> globals;   // addresses that the C reads or writes
    std::vector<std::uint32_t> numbers;   // the constants its code compares with
    std::vector<int> passed;              // functions to run in place, not to note as a call
    std::vector<std::uint32_t> pointers;  // the parameters that are pointers, as a set of bits
    bool bare = false;                    // some returns of its C give no value
};

// A call that a side made.
struct Call {
    int number = -1;  // the function, or -1 for an address that is none
    std::uint32_t address = 0;
    std::vector<std::uint64_t> arguments;
};

// What one run left.
struct Outcome {
    std::vector<Call> calls;
    std::uint64_t result = 0;
    bool device = false;
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the state of one test, which signal handlers and C stubs reach
const Test* g_test;
void* g_library;
std::unordered_map<openrac_host_fn, int> g_numbers;
std::vector<bool> g_passed;
Outcome* g_running;
std::uint64_t g_seed;
std::uint64_t g_random = 0x9E3779B97F4A7C15ull;
sigjmp_buf g_escape;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

std::uint64_t next() {
    g_random ^= g_random << 13;
    g_random ^= g_random >> 7;
    g_random ^= g_random << 17;
    return g_random;
}

std::uint32_t below(std::uint32_t n) {
    return n != 0 ? static_cast<std::uint32_t>((next() >> 11) % n) : 0;
}

std::uint32_t bits(float value) {
    std::uint32_t out = 0;
    std::memcpy(&out, &value, sizeof out);
    return out;
}

float between(float low, float high) {
    return low + (high - low) * static_cast<float>(next() >> 11 & 0xFFFFFF) / 16777215.0f;
}

std::uint32_t made_pointer() {
    return kArena + 0x4000 + (below(kArenaSize - 0x8000) & ~15u);
}

// A word such as the function's own code compares with, or another likely one.
std::uint32_t made_word() {
    const auto& numbers = g_test->numbers;

    switch (below(6)) {
        case 0:
        case 1:
        case 2:
            return numbers.empty() ? below(4)
                                   : numbers[below(static_cast<std::uint32_t>(numbers.size()))]
                                         + (below(2) != 0 ? below(3) - 1 : 0);
        case 3:
            return below(8);
        case 4:
            return made_pointer();
        default:
            return below(2) != 0 ? 0 : bits(between(-10, 10));
    }
}

// Whether a word can be an address of the game, or a float of a usual size.
bool is_place(std::uint32_t word) {
    return word >= 0x00080000u && word < kRam;
}

bool is_single(std::uint32_t word) {
    const std::uint32_t exponent = word >> 23 & 0xFF;
    return exponent > 0x68 && exponent < 0x98;
}

std::uint32_t made_float() {
    constexpr std::array<std::uint32_t, 5> kUsual =
        {0, 0x80000000u, 0x3F800000u, 0xBF800000u, 0x40490FDBu};

    switch (below(6)) {
        case 0:
            return kUsual[below(kUsual.size())];
        case 1:
            return bits(between(-1, 1));
        case 2:
            return bits(between(-10, 10));
        default:
            return bits(between(-1000, 1000));
    }
}

// What a function that is only noted gives back: the same for the n-th call on both sides.
std::uint64_t made_result(std::size_t n, char kind) {
    const std::uint64_t kept = g_random;
    std::fenv_t mode;
    std::fegetenv(&mode);
    std::fesetround(FE_TOWARDZERO);
    g_random = (g_seed ^ (n * 0xD1342543DE82EF95ull) ^ 0x1234567) | 1;
    next();
    next();
    std::uint64_t out = 0;

    if (kind == 'f' || kind == 'd') {
        out = bits(between(-10, 10));
    } else if (kind != 'v') {
        const std::uint32_t word = below(3) == 0   ? made_word()
                                   : below(3) == 0 ? 0
                                   : below(2) != 0 ? below(8)
                                                   : made_pointer();
        out =
            static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(word)));
    }

    if (kind == 'd') {
        float narrow = 0;
        const auto word = static_cast<std::uint32_t>(out);
        std::memcpy(&narrow, &word, sizeof narrow);
        const double wide = narrow;
        std::memcpy(&out, &wide, sizeof out);
    }

    g_random = kept;
    std::fesetenv(&mode);
    return out;
}

// A value that a short integer of that kind can have.
std::uint32_t narrowed(char kind, std::uint32_t value) {
    switch (kind) {
        case 'B':
            return static_cast<std::uint8_t>(value);
        case 'b':
            return static_cast<std::uint32_t>(static_cast<std::int8_t>(value));
        case 'H':
            return static_cast<std::uint16_t>(value);
        case 'h':
            return static_cast<std::uint32_t>(static_cast<std::int16_t>(value));
        default:
            return value;
    }
}

// Notes a call and gives its result; ends the run when there are too many.
std::uint64_t note(Call call, char result, char narrow) {
    if (g_running->calls.size() >= kMostCalls) {
        siglongjmp(g_escape, SIGXCPU);
    }

    std::uint64_t out = made_result(g_running->calls.size(), result);

    if (narrow != result) {
        out = static_cast<std::uint64_t>(static_cast<std::int64_t>(
            static_cast<std::int32_t>(narrowed(narrow, static_cast<std::uint32_t>(out)))
        ));
    }

    g_running->calls.push_back(std::move(call));
    return out;
}

}  // namespace

extern "C" {

unsigned long long proof_call(int number, const unsigned long long* arguments) {
    const ProofStub& stub = proof_stubs[number];
    return note(
        {number, 0, {arguments, arguments + std::strlen(stub.kinds)}}, stub.result, stub.narrow
    );
}

int proof_passes(int number) {
    return g_passed[static_cast<std::size_t>(number)] ? 1 : 0;
}

void* proof_real(int number) {
    void* real = dlsym(g_library, (std::string(proof_stubs[number].name) + "__game").c_str());
    return real != nullptr ? real : dlsym(g_library, proof_stubs[number].name);
}
}

namespace {

// One side's main memory: which pages a run wrote, by write protection, so that only they are
// compared and put back.
class Watched {
public:
    void start(std::uint8_t* memory, const std::uint8_t* pristine) {
        memory_ = memory;
        pristine_ = pristine;
        mprotect(memory_, kRam, PROT_READ);
    }

    // Lets a fault at `at` pass, when it is this memory's first write to a page.
    bool fault(const void* at) {
        const auto offset =
            static_cast<std::uint64_t>(static_cast<const std::uint8_t*>(at) - memory_);

        if (memory_ == nullptr || offset >= kRam || written_[offset / kPage]) {
            return false;
        }

        written_[offset / kPage] = true;
        pages_[count_++] = static_cast<std::uint32_t>(offset / kPage);
        return mprotect(memory_ + offset / kPage * kPage, kPage, PROT_READ | PROT_WRITE) == 0;
    }

    void undo() {
        for (std::size_t i = 0; i < count_; ++i) {
            const std::uint32_t page = pages_[i];
            std::memcpy(memory_ + page * kPage, pristine_ + page * kPage, kPage);
            mprotect(memory_ + page * kPage, kPage, PROT_READ);
            written_[page] = false;
        }

        count_ = 0;
    }

    const std::uint32_t* begin() const { return pages_.data(); }

    const std::uint32_t* end() const { return pages_.data() + count_; }

private:
    std::uint8_t* memory_ = nullptr;
    const std::uint8_t* pristine_ = nullptr;
    std::array<bool, kRam / kPage> written_{};
    std::array<std::uint32_t, kRam / kPage> pages_{};
    std::size_t count_ = 0;
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the two memories, which the fault handler reaches
Watched g_disc_memory, g_c_memory;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

void on_signal(int number, siginfo_t* info, void*) {
    if (number == SIGSEGV
        && (g_disc_memory.fault(info->si_addr) || g_c_memory.fault(info->si_addr))) {
        return;
    }

    siglongjmp(g_escape, number);
}

void alarm_in(int milliseconds) {
    itimerval timer{};
    timer.it_value.tv_sec = milliseconds / 1000;
    timer.it_value.tv_usec = milliseconds % 1000 * 1000;
    setitimer(ITIMER_REAL, &timer, nullptr);
}

// The same words for both sides' vector registers.
std::uint32_t vector_word(int i) {
    return i < 4 ? (i == 3 ? 0x3F800000u : 0)
                 : bits(static_cast<float>((g_seed >> 8 ^ i * 2654435761u) % 200) - 100.0f);
}

// An argument in the registers, or on the stack, as the EE's compiler passes it.
class Registers {
public:
    explicit Registers(const char* kinds) : kinds_(kinds) {}

    // Calls `put(register, is_float, stack_slot)` for each parameter; register -1 for the stack.
    template <typename Put>
    void each(Put put) const {
        int whole = 4, single = 12, slot = 0;

        for (int i = 0; kinds_[i] != '\0'; ++i) {
            const bool is_float = kinds_[i] == 'f';
            int& at = is_float ? single : whole;
            const bool fits = at < (is_float ? 20 : 12);
            put(i, is_float, fits ? at++ : -1, fits ? 0 : slot++);
        }
    }

private:
    const char* kinds_;
};

// The disc's side: the interpreter with the calls out of the function noted.
class Disc {
public:
    Disc(ps2::GuestMemory& memory, const Test& test, std::uint32_t gp)
        : memory_(memory),
          test_(test),
          gp_(gp),
          marks_(kRam / 4, 1),
          cover_(test.size / 4 + 2),
          vu_({micro_.data(), 4096, data_.data(), 4096}),
          ee_(memory, vu_) {
        // Its first word stays marked: a call to itself is a call.
        std::fill_n(marks_.begin() + test.at / 4 + 1, test.size / 4 - 1, 0);
        ee_.native_marks = marks_.data();
        ee_.cover = cover_.data();
        ee_.cover_base = test.at;
        ee_.cover_bytes = test.size;
        ee_.on_native = [this](std::uint32_t at) {
            return called(at);
        };
        ee_.on_read = [](std::uint32_t, unsigned) {
            g_running->device = true;
            return std::uint64_t{0};
        };
        ee_.on_write = [](std::uint32_t, std::uint64_t, unsigned) {
            g_running->device = true;
        };
        ee_.on_write128 = [](std::uint32_t, std::uint64_t, std::uint64_t) {
            g_running->device = true;
        };
        ee_.on_syscall = [](std::uint32_t) {
            g_running->device = true;
        };
    }

    // Runs the function; false when it did not return, or read what only the console has.
    bool run(const std::vector<std::uint64_t>& arguments, std::uint64_t junk, Outcome& out) {
        g_running = &out;
        junk_ = junk | 1;
        ee_.mirrored = 0;
        ee_.unknown = 0;
        ee_.lost = false;

        for (std::size_t i = 1; i < 32; ++i) {
            ee_.gpr[i] = {unset(), unset()};
        }

        for (auto& f : ee_.fpr) {
            f = static_cast<std::uint32_t>(unset() >> 9) & 0x42FFFFFFu;
        }

        for (int i = 0; i < 128; ++i) {
            vu_.vf[static_cast<std::size_t>(i / 4)][static_cast<std::size_t>(i % 4)] =
                vector_word(i);
        }

        ee_.facc = 0;
        ee_.gpr[29] = {kStack, 0};
        ee_.gpr[28] = {gp_, 0};
        Registers(proof_stubs[test_.number].kinds)
            .each([&](int i, bool is_float, int at, int slot) {
                const std::uint64_t value = arguments[static_cast<std::size_t>(i)];

                if (at < 0) {
                    std::memcpy(
                        memory_.ram(kStack + 8 * static_cast<std::uint32_t>(slot)), &value, 8
                    );
                } else if (is_float) {
                    ee_.fpr[static_cast<std::size_t>(at)] = static_cast<std::uint32_t>(value);
                } else {
                    ee_.gpr[static_cast<std::size_t>(at)].lo = value;
                }
            });

        volatile bool returned = false;

        if (sigsetjmp(g_escape, 1) == 0) {
            alarm_in(2000);
            const auto call = ee_.begin_call(test_.at);
            returned = ee_.run_call(kInstructions);
            ee_.end_call(call);
        }

        alarm_in(0);
        const char kind = proof_stubs[test_.number].result;
        out.result = kind == 'f' ? ee_.fpr[0] : ee_.gpr[2].lo;
        return returned && !ee_.lost && !out.device && ee_.mirrored == 0 && ee_.unknown == 0;
    }

    int instructions_run() const {
        return static_cast<int>(std::count_if(cover_.begin(), cover_.end(), [](auto c) {
            return c != 0;
        }));
    }

private:
    // A register's value that nobody set.
    std::uint64_t unset() {
        junk_ ^= junk_ << 13;
        junk_ ^= junk_ >> 7;
        junk_ ^= junk_ << 17;
        return static_cast<std::uint64_t>(
            static_cast<std::int64_t>(static_cast<std::int32_t>(junk_))
        );
    }

    // The code reached `at`, outside the function: a call, unless the function runs it in place.
    bool called(std::uint32_t at) {
        // The run's own start, or a loop back to it: only a call leaves a return address in the code.
        const auto back = static_cast<std::uint32_t>(ee_.gpr[31].lo);

        if (at == test_.at && (back < test_.at || back > test_.at + test_.size)) {
            return false;
        }

        const auto found = g_numbers.find(openrac_guest_function(at));
        const int number = found != g_numbers.end() ? found->second : -1;

        if (number >= 0
            && (g_passed[static_cast<std::size_t>(number)] || proof_stubs[number].helper != 0)) {
            return false;
        }

        if (number < 0) {
            // Code that no table names: the compiler's arithmetic, or the inside of a function.
            if (at % 4 == 0 && at >= kCode && at < kArena) {
                return false;
            }

            // A made-up word called as a function: the C cannot note where it went.
            g_running->device = true;
        }

        Call call{number, at, {}};
        const char kind = number >= 0 ? proof_stubs[number].result : 'w';

        if (number >= 0) {
            Registers(proof_stubs[number].kinds).each([&](int, bool is_float, int reg, int slot) {
                std::uint64_t value = 0;

                if (reg < 0) {
                    const auto sp = static_cast<std::uint32_t>(ee_.gpr[29].lo);
                    std::memcpy(&value, memory_.ram(sp + 8 * static_cast<std::uint32_t>(slot)), 8);
                } else {
                    value = is_float ? ee_.fpr[static_cast<std::size_t>(reg)]
                                     : ee_.gpr[static_cast<std::size_t>(reg)].lo;
                }

                call.arguments.push_back(value);
            });
        }

        const char narrow = number >= 0 ? proof_stubs[number].narrow : kind;
        const std::uint64_t result = note(std::move(call), kind, narrow);

        // The callee may have used every register that is the caller's to save.
        for (std::size_t i = 2; i < 26; ++i) {
            if (i < 16 || i > 23) {
                ee_.gpr[i].lo = unset();
            }
        }

        for (std::size_t i = 0; i < 20; ++i) {
            ee_.fpr[i] = static_cast<std::uint32_t>(unset() >> 9) & 0x42FFFFFFu;
        }

        if (kind == 'f') {
            ee_.fpr[0] = static_cast<std::uint32_t>(result);
        } else if (kind != 'v') {
            ee_.gpr[2].lo = result;
        }

        return true;
    }

    ps2::GuestMemory& memory_;
    const Test& test_;
    std::uint32_t gp_;
    std::uint64_t junk_ = 1;
    std::vector<ps2::u8> marks_, cover_;
    std::vector<ps2::u8> micro_ = std::vector<ps2::u8>(4096), data_ = std::vector<ps2::u8>(4096);
    ps2::Vu vu_;
    ps2::Ee ee_;
};

// Calls the C under test. The host's calling convention puts integers and floats in registers of
// their own, whatever their order, so one type fits every function with up to 8 of each.
std::uint64_t call_c(
    openrac_host_fn fn, const char* kinds, char result, const std::vector<std::uint64_t>& given
) {
    using U = std::uint64_t;
    using D = double;
    std::array<U, 10> whole{};
    std::array<D, 8> single{};
    std::size_t wholes = 0, singles = 0;

    for (std::size_t i = 0; i < given.size(); ++i) {
        if (kinds[i] == 'f' || kinds[i] == 'd') {
            std::memcpy(&single[singles++], &given[i], 8);
        } else {
            whole[wholes++] = given[i];
        }
    }

    const auto& w = whole;
    const auto& s = single;

    if (result == 'f' || result == 'd') {
        const D out =
            reinterpret_cast<D (*)(U, U, U, U, U, U, D, D, D, D, D, D, D, D, U, U, U, U)>(fn)(
                w[0],
                w[1],
                w[2],
                w[3],
                w[4],
                w[5],
                s[0],
                s[1],
                s[2],
                s[3],
                s[4],
                s[5],
                s[6],
                s[7],
                w[6],
                w[7],
                w[8],
                w[9]
            );
        U raw = 0;
        std::memcpy(&raw, &out, sizeof raw);
        return result == 'f' ? static_cast<std::uint32_t>(raw) : raw;
    }

    return reinterpret_cast<U (*)(U, U, U, U, U, U, D, D, D, D, D, D, D, D, U, U, U, U)>(fn)(
        w[0],
        w[1],
        w[2],
        w[3],
        w[4],
        w[5],
        s[0],
        s[1],
        s[2],
        s[3],
        s[4],
        s[5],
        s[6],
        s[7],
        w[6],
        w[7],
        w[8],
        w[9]
    );
}

// An address of the function's own: its frame, or for the C also a string or a static.
bool own_place(std::uint64_t value) {
    const auto at = static_cast<std::uint32_t>(value);
    return (at >= kStackLow && at < kStack)
           || (at >= GUEST_PORT && at < GUEST_PORT + GUEST_PORT_SIZE);
}

// The same string at both addresses, each in its side's memory.
bool same_text(ps2::GuestMemory& memory, std::uint64_t disc, std::uint64_t c) {
    const auto there = static_cast<std::uint32_t>(disc), here = static_cast<std::uint32_t>(c);

    if (here < GUEST_STRINGS || here >= GUEST_STRINGS + GUEST_STRINGS_SIZE || there >= kRam - 256) {
        return false;
    }

    return std::strncmp(
               reinterpret_cast<const char*>(memory.ram(there)),
               static_cast<const char*>(G(here)),
               200
           )
           == 0;
}

// Two values that say the same: equal in the bits that the kind has, or the function's own places.
bool same_value(ps2::GuestMemory& memory, char kind, std::uint64_t disc, std::uint64_t c) {
    if (kind != 'q' && kind != 'd') {
        disc = static_cast<std::uint32_t>(disc);
        c = static_cast<std::uint32_t>(c);
    }

    return disc == c
           || (kind == 'w' && ((own_place(disc) && own_place(c)) || same_text(memory, disc, c)));
}

std::string text(const char* format, auto... values) {
    std::array<char, 300> out{};
    std::snprintf(out.data(), out.size(), format, values...);
    return out.data();
}

std::string function_name(const Call& call) {
    return call.number >= 0 ? proof_stubs[call.number].name : text("%08x", call.address);
}

// The first call in which the sides differ; empty when they make the same ones.
std::string compare_calls(
    ps2::GuestMemory& memory, const Outcome& disc, const Outcome& again, const Outcome& c
) {
    for (std::size_t i = 0; i < std::max(disc.calls.size(), c.calls.size()); ++i) {
        if (i >= disc.calls.size() || i >= c.calls.size()) {
            const bool more = i >= disc.calls.size();
            return text(
                "calls: disc %zu, C %zu; only %s calls %s",
                disc.calls.size(),
                c.calls.size(),
                more ? "C" : "disc",
                function_name(more ? c.calls[i] : disc.calls[i]).c_str()
            );
        }

        const Call &x = disc.calls[i], &y = c.calls[i];
        const bool same = x.number == y.number && (x.number >= 0 || x.address == y.address);
        const bool twins = x.number >= 0 && y.number >= 0
                           && proof_stubs[x.number].twin == proof_stubs[y.number].twin;

        if (!same && !twins) {
            return text(
                "call %zu: disc %s, C %s", i, function_name(x).c_str(), function_name(y).c_str()
            );
        }

        for (std::size_t k = 0; k < std::min(x.arguments.size(), y.arguments.size()); ++k) {
            const char kind = proof_stubs[x.number].kinds[k];
            const std::uint64_t a = x.arguments[k], b = y.arguments[k];

            // Not set by the disc's code: another value each time. Or nobody reads it.
            if ((proof_stubs[x.number].unread >> k & 1) != 0
                || !same_value(memory, kind, a, again.calls[i].arguments[k])) {
                continue;
            }

            if (!same_value(memory, kind, a, b)) {
                return text(
                    "call %zu to %s argument %zu %c: disc %llx, C %llx",
                    i,
                    function_name(x).c_str(),
                    k,
                    kind,
                    static_cast<unsigned long long>(a),
                    static_cast<unsigned long long>(b)
                );
            }
        }
    }

    return {};
}

// The first word of main memory that differs; empty when none does.
std::string compare_memory(ps2::GuestMemory& memory) {
    for (const Watched* side : {&g_disc_memory, &g_c_memory}) {
        for (const std::uint32_t page : *side) {
            const std::uint8_t *x = memory.ram(page * kPage),
                               *y = openrac_guest_base + page * kPage;

            if (std::memcmp(x, y, kPage) == 0) {
                continue;
            }

            for (std::uint32_t at = page * kPage; at < (page + 1) * kPage; at += 4) {
                std::uint32_t a = 0, b = 0;
                std::memcpy(&a, x + at % kPage, 4);
                std::memcpy(&b, y + at % kPage, 4);

                if (a != b && (at < kStackLow || at >= kStack + 0x100)
                    && !(own_place(a) && own_place(b))) {
                    return text("memory %08x w: disc %x, C %x", at, a, b);
                }
            }
        }
    }

    return {};
}

// The arguments of a trial.
std::vector<std::uint64_t> made_arguments(const Test& test, const char* kinds) {
    std::vector<std::uint64_t> out;

    for (std::size_t i = 0; kinds[i] != '\0'; ++i) {
        std::uint32_t value = 0;

        if (kinds[i] == 'f' || kinds[i] == 'd') {
            value = made_float();
        } else if (i < test.pointers.size() && test.pointers[i] != 0) {
            value = made_pointer();
        } else {
            value = below(3) == 0   ? made_word()
                    : below(4) == 0 ? made_pointer()
                    : below(8) != 0 ? below(12)
                                    : below(600) - 100;
        }

        value = narrowed(i < test.narrow.size() ? test.narrow[i] : '-', value);

        if (kinds[i] == 'd') {
            float narrow = 0;
            std::memcpy(&narrow, &value, sizeof narrow);
            const double wide = narrow;
            std::uint64_t raw = 0;
            std::memcpy(&raw, &wide, sizeof raw);
            out.push_back(raw);
        } else if (kinds[i] == 'f') {
            out.push_back(value);
        } else {
            out.push_back(
                static_cast<std::uint64_t>(
                    static_cast<std::int64_t>(static_cast<std::int32_t>(value))
                )
            );
        }
    }

    return out;
}

// Runs the C; the signal that stopped it, or 0.
int run_c(
    const Test& test, openrac_host_fn fn, const std::vector<std::uint64_t>& arguments, Outcome& out
) {
    const ProofStub& stub = proof_stubs[test.number];
    g_running = &out;
    openrac_guest_sp = GUEST_STACK_TOP;
    // The frames of the last trial: the disc's side has its stack put back too.
    std::memset(G(GUEST_STACK_TOP - kFrames), 0, kFrames);
    openrac_guest_last_entry = test.at;
    openrac_guest_last_fn = stub.stub;

    for (int i = 0; i < 128; ++i) {
        const std::uint32_t word = vector_word(i);
        std::memcpy(openrac_vu0 + 4 * i, &word, sizeof word);
    }

    volatile int stopped = sigsetjmp(g_escape, 1);

    if (stopped == 0) {
        std::fenv_t mode;
        std::fegetenv(&mode);
        openrac_ee_float_mode(0, 0);
        alarm_in(500);
        out.result = call_c(fn, stub.kinds, stub.result, arguments);
        std::fesetenv(&mode);
    }

    alarm_in(0);
    std::fesetround(FE_TOWARDZERO);
    return stopped;
}

// Fills the arena: pointers into it, floats, and numbers the function's code knows.
void fill_arena(std::uint8_t* memory) {
    for (std::uint32_t at = 0; at < kArenaSize; at += 4) {
        const std::uint32_t kind = below(8);
        const std::uint32_t value = kind < 2   ? made_pointer()
                                    : kind < 3 ? made_word()
                                    : kind < 6 ? bits(between(-100, 100))
                                    : kind < 7 ? below(64)
                                               : static_cast<std::uint32_t>(next());
        std::memcpy(memory + kArena + at, &value, sizeof value);
    }
}

// A function's result without what a short one leaves in the rest of the register.
std::uint64_t whole(const ProofStub& stub, std::uint64_t result) {
    return stub.narrow == stub.result ? result
                                      : narrowed(stub.narrow, static_cast<std::uint32_t>(result));
}

// The trials of one function; prints its line.
void run_test(
    const Test& test,
    ps2::GuestMemory& memory,
    std::vector<std::uint8_t>& pristine,
    std::uint32_t gp,
    int trials
) {
    const ProofStub& stub = proof_stubs[test.number];
    g_test = &test;
    g_random ^= test.at * 0x2545F4914F6CDD1Dull;
    g_passed.assign(static_cast<std::size_t>(proof_stub_count), false);

    for (const int number : test.passed) {
        g_passed[static_cast<std::size_t>(number)] = true;
    }

    const auto fn = reinterpret_cast<openrac_host_fn>(dlsym(g_library, test.symbol.c_str()));

    if (fn == nullptr) {
        std::printf("%d\t%08x\t%s\tno C\n", test.program, test.at, stub.name);
        return;
    }

    fill_arena(pristine.data());
    std::memcpy(memory.ram(kArena), pristine.data() + kArena, kArenaSize);
    std::memcpy(openrac_guest_base + kArena, pristine.data() + kArena, kArenaSize);
    g_disc_memory.start(memory.ram(0), pristine.data());
    g_c_memory.start(openrac_guest_base, pristine.data());
    Disc disc(memory, test, gp);
    const auto began = std::chrono::steady_clock::now();
    const auto seconds = [&] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    };
    int same = 0, differs = 0, not_run = 0;
    std::string first;

    for (int trial = 0; trial < trials && differs < 3 && seconds() < kSeconds; ++trial) {
        g_seed = next() | 1;
        const std::vector<std::uint64_t> arguments = made_arguments(test, stub.kinds);
        std::vector<std::pair<std::uint32_t, std::uint32_t>> pokes;

        for (const std::uint32_t global : test.globals) {
            // The words after it too: a table, or what the C reads when its address is wrong.
            for (std::uint32_t at = global; at < global + 16 && at < kRam; at += 4) {
                std::uint32_t now = 0;
                std::memcpy(&now, pristine.data() + at, sizeof now);

                // A word that starts as zero is set by the game while it runs. A word after a
                // global can be a number that the C has as a literal: that one keeps its value.
                if (now == 0 ? below(2) != 0 : at == global && !is_place(now) && below(4) == 0) {
                    pokes.emplace_back(at, is_single(now) ? bits(between(-10, 10)) : made_word());
                }
            }
        }

        const auto poke = [&](std::uint8_t* to) {
            for (const auto& [at, value] : pokes) {
                std::memcpy(to + at, &value, sizeof value);
            }
        };
        Outcome once, again, c;
        poke(memory.ram(0));
        bool ran = disc.run(arguments, g_seed * 0x9E3779B97F4A7C15ull, once);

        if (ran) {
            g_disc_memory.undo();
            poke(memory.ram(0));
            ran = disc.run(arguments, ~g_seed * 0xBF58476D1CE4E5B9ull, again)
                  && once.calls.size() == again.calls.size();
        }

        for (std::size_t i = 0; ran && i < once.calls.size(); ++i) {
            ran = once.calls[i].address == again.calls[i].address;
        }

        if (!ran) {
            ++not_run;
            g_disc_memory.undo();
            continue;
        }

        poke(openrac_guest_base);
        const int stopped = run_c(test, fn, arguments, c);
        std::string what = stopped != 0 ? text("the C stopped, signal %d", stopped)
                                        : compare_calls(memory, again, once, c);

        if (what.empty() && stub.result != 'v' && !(test.bare && c.result == 0)
            && same_value(memory, stub.result, once.result, again.result)
            && !same_value(memory, stub.result, whole(stub, again.result), whole(stub, c.result))) {
            what = text(
                "result %c: disc %llx, C %llx",
                stub.result,
                static_cast<unsigned long long>(again.result),
                static_cast<unsigned long long>(c.result)
            );
        }

        if (what.empty()) {
            what = compare_memory(memory);
        }

        ++(what.empty() ? same : differs);
        first = first.empty() ? what : first;
        g_disc_memory.undo();
        g_c_memory.undo();
    }

    std::printf(
        "%d\t%08x\t%s\t%u\t%d\t%d\t%d\t%d\t%.2f\t%s\n",
        test.program,
        test.at,
        stub.name,
        test.size / 4,
        disc.instructions_run(),
        same,
        differs,
        not_run,
        seconds(),
        first.c_str()
    );
}

// A list of numbers with commas; - for none.
std::vector<std::uint32_t> read_list(const std::string& cell, int base) {
    std::vector<std::uint32_t> out;
    std::stringstream in(cell);

    for (std::string item; cell != "-" && std::getline(in, item, ',');) {
        out.push_back(static_cast<std::uint32_t>(std::stoul(item, nullptr, base)));
    }

    return out;
}

// The tests, in the order of their programs.
std::vector<Test> read_tests(const char* path) {
    std::vector<Test> out;
    std::ifstream file(path);

    for (std::string line; std::getline(file, line);) {
        std::stringstream in(line);
        Test t;
        std::string at, globals, numbers, passed, pointers;
        in >> t.program >> at >> t.size >> t.number >> t.symbol >> t.narrow >> pointers >> globals
            >> numbers >> passed >> t.bare;
        t.at = static_cast<std::uint32_t>(std::stoul(at, nullptr, 16));
        t.pointers = read_list(pointers, 10);
        t.globals = read_list(globals, 16);
        t.numbers = read_list(numbers, 16);

        for (const std::uint32_t number : read_list(passed, 10)) {
            t.passed.push_back(static_cast<int>(number));
        }

        out.push_back(std::move(t));
    }

    return out;
}

void catch_signals() {
    struct sigaction action{};

    action.sa_sigaction = on_signal;
    action.sa_flags = SA_NODEFER | SA_SIGINFO;

    for (const int number : {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGALRM, SIGABRT, SIGTRAP}) {
        sigaction(number, &action, nullptr);
    }
}

}  // namespace

int main(int argc, char** argv) {
    // Six arguments, and both files.
    if (argc != 7 || (g_library = dlopen(argv[1], RTLD_LAZY | RTLD_LOCAL)) == nullptr
        || (proof::g_in = std::fopen(argv[2], "rb")) == nullptr) {
        std::fprintf(
            stderr,
            "run_proof: %s\n",
            argc == 7 && g_library == nullptr ? dlerror() : "bad arguments"
        );
        return 2;
    }

    const std::vector<Test> tests = read_tests(argv[3]);
    const int trials = std::atoi(argv[4]);
    const std::size_t part = std::stoul(argv[5]), parts = std::stoul(argv[6]);
    openrac::runtime::Memory::create();
    const std::uint32_t gp = proof::read_setup();
    openrac_game_register_functions();
    const std::vector<proof::Program> programs = proof::read_programs();

    for (int i = 0; i < proof_stub_count; ++i) {
        g_numbers.emplace(proof_stubs[i].stub, i);
    }

    catch_signals();
    std::fesetround(FE_TOWARDZERO);

    // Each program is loaded once; a test runs in a copy of the process.
    for (const auto& program : programs) {
        ps2::GuestMemory memory;
        std::vector<std::uint8_t> pristine(kRam);
        proof::load(programs.front(), pristine.data());
        proof::load(program, pristine.data());
        std::memcpy(memory.ram(0), pristine.data(), kRam);
        std::memcpy(openrac_guest_base, pristine.data(), kRam);

        for (std::size_t i = part; i < tests.size(); i += parts) {
            if (tests[i].program != program.level) {
                continue;
            }

            std::fflush(stdout);
            const pid_t child = fork();

            if (child == 0) {
                run_test(tests[i], memory, pristine, gp, trials);
                std::fflush(stdout);
                _exit(0);
            }

            int status = 0;
            waitpid(child, &status, 0);

            if (status != 0) {
                std::printf(
                    "%d\t%08x\t%s\tstopped %d\n",
                    tests[i].program,
                    tests[i].at,
                    proof_stubs[tests[i].number].name,
                    status
                );
            }
        }
    }

    return 0;
}
