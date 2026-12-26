// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

/**
 * The test program of discdiff.py: one function's hand C against the disc's own instructions.
 *
 * discdiff.py writes `discdiff_case.inc` (the function's place, its parameters, what it calls),
 * compiles this file with it and links the C hostgen wrote from the hand C. Each trial fills the
 * same memory for both sides, runs the disc's instructions in the test-only EE interpreter
 * (tools/interpreter), then the C, and compares the result, main memory, the scratchpad, the
 * hardware registers, VU0's memory and every call out of the function with its arguments.
 */

#include <algorithm>
#include <array>
#include <cfenv>
#include <csetjmp>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

#include "ps2/ee.h"
#include "ps2/memory.h"
#include "ps2/vu.h"

// What the C's runtime headers expect of the program (runtime/include/openrac/guest.h).
extern "C" {
uint8_t* openrac_guest_base;
uint32_t openrac_guest_ram_size = 0x02000000u;
uint32_t openrac_guest_sp, openrac_relocate_low, openrac_relocate_high, openrac_guest_last_entry;
unsigned long long openrac_guest_hi_args[4];
int openrac_guest_hi_pending;
void* openrac_guest_last_fn;
extern unsigned char openrac_vu0[];
void openrac_ee_float_mode(int round_nearest, int keep_denormals);
char openrac_literal_is[4096];  // the numbers discdiff.py --search tries in the C, by literal
double openrac_literal[4096];
int openrac_no_result;  // the C only returned: it says nothing of the result (discdiff.py)

// Which place of a folded function a level takes is the loaded program's to say (runtime/guest.cpp):
// here only the function's own level is there, so its name's place.
uint32_t openrac_folded_address(
    const uint32_t* places, int count, uint32_t caller, uint32_t size, int k, uint32_t fallback
) {
    (void)places, (void)count, (void)caller, (void)size, (void)k;
    return fallback;
}
}

namespace {

constexpr uint32_t kRam = 0x02000000u;
constexpr uint32_t kStack = 0x01F00000u, kStackLow = 0x01EC0000u;
constexpr uint32_t kStackArguments = 0x100u;  // the caller's frame: the arguments past the eighth
constexpr uint32_t kStatics = 0x01EA0000u;    // where the C's function statics live
constexpr uint32_t kScratchpad = 0x70000000u, kScratchpadBytes = 0x4000u;
constexpr uint32_t kHardware = 0x10000000u, kHardwareBytes = 0x20000u;
constexpr uint32_t kVu0Memory = 0x11004000u, kVu0Bytes = 0x1000u;
constexpr uint32_t kArena = 0x01800000u, kArenaBytes = 0x00100000u;  // fresh in each trial
constexpr uint32_t kFromSpr = 0x1000D000u, kToSpr = 0x1000D400u;     // the scratchpad's DMA

/** A function outside the tested code: its address, its parameters' kinds and its result's. */
struct Callee {
    uint32_t at;
    const char* kinds;
    char result;
};

#include "discdiff_case.inc"
// After the case, which says whose C it is (DECOMPILED).
#include "discdiff_calls.h"

std::vector<Call> calls[2];  // the disc's, the C's
// For the decompilation's C the disc's side runs twice, with other junk in the registers the function did not set. What then
// differs is undefined in the original (an argument its C leaves out, which the callee's
// declaration has): it is not compared. The argument registers it is called with are the same both times,
// so an argument the C does not know of still shows.
std::vector<Call> again;
uint64_t result_again;
// A trial of the decompilation's C whose data led to an address no game pointer has: where the two
// sides agree it counts, where they differ it says nothing (the port has no such memory).
bool senseless;

template <typename... Args>
void say(const char* format, Args... args) {
    if (!senseless) {
        printf(format, args...);
    }
}

int side;
uint64_t rng = 0x9E3779B97F4A7C15ull, trial_seed;
sigjmp_buf escape;

uint64_t next64() {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}

uint32_t fbits(float f) {
    uint32_t b;
    memcpy(&b, &f, 4);
    return b;
}

// Helpers for a check's seed file: they write the memory both sides start from.

uint8_t* mem(uint32_t a) {
    return openrac_guest_base + a;
}

uint32_t rnd(uint32_t n) {
    return n ? static_cast<uint32_t>((next64() >> 11) % n) : 0;
}

float rndf(float lo, float hi) {
    return lo + (hi - lo) * static_cast<float>((next64() >> 11) & 0xFFFFFF) / 16777215.0f;
}

uint32_t arena(uint32_t align = 16) {
    return kArena + 0x1000 + (rnd(kArenaBytes - 0x4000) & ~(align - 1));
}

[[maybe_unused]] void W32(uint32_t a, uint32_t v) {
    memcpy(mem(a), &v, 4);
}

[[maybe_unused]] void W16(uint32_t a, uint32_t v) {
    memcpy(mem(a), &v, 2);
}

[[maybe_unused]] void W8(uint32_t a, uint32_t v) {
    *mem(a) = static_cast<uint8_t>(v);
}

[[maybe_unused]] void WF(uint32_t a, float v) {
    memcpy(mem(a), &v, 4);
}

[[maybe_unused]] uint32_t R32(uint32_t a) {
    uint32_t v;
    memcpy(&v, mem(a), 4);
    return v;
}

/** A word for the decompilation's C to branch on: a number its code compares with or one next to it, a
 *  small one, a pointer. */
uint32_t spice() {
#ifdef WIDE
    constexpr uint32_t small = 18;  // the players' slots of a wide room, and past them
#else
    constexpr uint32_t small = 8;
#endif

    switch (rnd(6)) {
        case 0:
        case 1:
            return CONSTANTS.empty() ? rnd(4) : CONSTANTS[rnd(CONSTANTS.size())] + rnd(3) - 1;
        case 2:
            return CONSTANTS.empty() ? rnd(4) : CONSTANTS[rnd(CONSTANTS.size())];
        case 3:
            return rnd(small);
        case 4:
            return arena();
        default:
            return rnd(2) ? 0 : fbits(rndf(-10, 10));
    }
}

/** A float of a wide spread: zeros, denormals, the EE's huge values, small and plain numbers. */
uint32_t pick_float() {
    static const uint32_t special[] =
        {0,
         0x80000000u,
         0x3F800000u,
         0xBF800000u,
         0x00000001u,
         0x007FFFFFu,
         0x7F800000u,
         0xFF800000u,
         0x7FFFFFFFu,
         0x7F7FFFFFu,
         0x00800000u,
         0x40490FDBu};

    switch (rnd(8)) {
        case 0:
            return special[rnd(12)];
        case 1:
            return static_cast<uint32_t>(next64());
        case 2:
        case 3:
            return fbits(rndf(-1, 1));
        case 4:
            return fbits(rndf(-10, 10));
        default:
            return fbits(rndf(-1000, 1000));
    }
}

/**
 * One side's main memory, which knows the blocks written since watch(): they cannot be written until
 * the first write to each faults. A trial copies and compares those alone, not all 32 MB.
 */
struct Watched {
    static constexpr uint32_t kBlock = 65'536;
    uint8_t* ram = nullptr;
    std::array<bool, kRam / kBlock> written{};

    /** Starts over: no block is written. */
    void watch() {
        for (uint32_t b = 0; b < written.size(); ++b) {
            if (written[b]) {
                written[b] = false;
                mprotect(ram + size_t{b} * kBlock, kBlock, PROT_READ);
            }
        }
    }

    /** Every block counts as written: a write through another segment's address does not fault here. */
    void all() {
        written.fill(true);
        mprotect(ram, kRam, PROT_READ | PROT_WRITE);
    }

    /** Whether a fault was the first write to a block, which can now be written. */
    bool first_write(const void* at) {
        const auto offset =
            static_cast<uint64_t>(static_cast<const uint8_t*>(at) - ram);  // huge when before it

        if (ram == nullptr || offset >= kRam || written[offset / kBlock]) {
            return false;
        }

        written[offset / kBlock] = true;
        return mprotect(ram + offset / kBlock * kBlock, kBlock, PROT_READ | PROT_WRITE) == 0;
    }
};

Watched watched[2];  // the disc's, the C's

#ifdef WIDE
#include "discdiff_wide.h"
#endif

#ifdef SEED_FILE
#include SEED_FILE
#endif

#ifndef TAKES_NOTHING  // a seed file names the functions whose arguments nobody reads
#define TAKES_NOTHING(at) false
#endif

#ifndef WRITES  // and what a call puts in the memory of the side it is on
#define WRITES(at, n, args, ram) (void)0
#endif

#include "discdiff_guide.h"

/** An argument of a kind (discdiff.py --args). */
uint32_t pick(char kind) {
    if (DECOMPILED && (kind == '?' || kind == 'i') && rnd(3) == 0) {
        return spice();
    }

    switch (kind) {
        case 'p':
            return arena();
        case 'i':
            return rnd(8) ? rnd(12) : rnd(600) - 100;
        case 'w':
            return static_cast<uint32_t>(next64());
        case 'f':
            return pick_float();
        default:
            return rnd(3) == 0 ? arena()
                   : rnd(2)    ? rnd(600) - 100
                               : static_cast<uint32_t>(next64());
    }
}

/** What the `n`th call returns: the same on both sides. */
uint32_t result_of(uint32_t at, size_t n, char kind) {
    if (const auto given = guide.results.find(n); given != guide.results.end()) {
        return given->second;
    }

    const uint64_t save = rng;
    fenv_t mode;  // the two sides call with other rounding modes
    fegetenv(&mode);
    fesetround(FE_TOWARDZERO);
    rng = trial_seed ^ (at * 0x9E3779B97F4A7C15ull) ^ (n * 0xD1342543DE82EF95ull) ^ 0x1234567;
    next64();
    next64();
#ifdef RETURNS
    const uint32_t v = RETURNS(at, n, kind);
#else
    const uint32_t v = kind == 'f'                 ? fbits(rndf(-10, 10))
                       : DECOMPILED && rnd(3) == 0 ? spice()
                       : rnd(3) == 0               ? 0
                       : rnd(2)                    ? rnd(8)
                                                   : arena();
#endif
    rng = save;
    fesetenv(&mode);
    guide.gave(n, v);
    return v;
}

/** Copies the blocks that either side wrote (or one side did) from one memory to another. */
void copy_written(uint8_t* to, const uint8_t* from, bool of_disc, bool of_c) {
    for (uint32_t b = 0; b < watched[0].written.size(); ++b) {
        if ((of_disc && watched[0].written[b]) || (of_c && watched[1].written[b])) {
            memcpy(
                to + size_t{b} * Watched::kBlock,
                from + size_t{b} * Watched::kBlock,
                Watched::kBlock
            );
        }
    }
}

void on_signal(int s, siginfo_t* info, void*) {
    if (s == SIGSEGV
        && (watched[0].first_write(info->si_addr) || watched[1].first_write(info->si_addr))) {
        return;
    }

    siglongjmp(escape, s);
}

/**
 * Prints where two memories differ (six words of it) and returns how many words do. Of main memory
 * (base 0) only what a side wrote can: both start the same.
 */
int differs(
    const char* what, const uint8_t* disc, const uint8_t* c, uint32_t base, uint32_t bytes
) {
    int n = 0;

    for (uint32_t i = 0; i < bytes; i += 4) {
        const uint32_t at = base + i;
        const uint32_t block = i / Watched::kBlock;

        if (base == 0 && !watched[0].written[block] && !watched[1].written[block]) {
            i += Watched::kBlock - 4;
            continue;
        }

        // The stack below the caller's is dead once the call returns.
        if (memcmp(disc + i, c + i, 4) == 0
            || (base == 0 && at >= kStackLow && at < kStack + kStackArguments)) {
            continue;
        }

        if (n++ < 6) {
            uint32_t x, y;
            memcpy(&x, disc + i, 4);
            memcpy(&y, c + i, 4);
            say("  %s at %08x: disc %08x, C %08x\n", what, at, x, y);
        }
    }

    return n;
}

/** The first and last address of the routines that run for real. */
uint32_t run_start() {
    uint32_t start = UINT32_MAX;

    for (const auto& r : RUN) {
        start = std::min(start, r[0]);
    }

    return start;
}

uint32_t run_end() {
    uint32_t end = 0;

    for (const auto& r : RUN) {
        end = std::max(end, r[0] + r[1]);
    }

    return end;
}

/** The words that are no code of the case: reaching one is a call out. */
std::vector<uint8_t> outside_of_run() {
    std::vector<uint8_t> marks(kRam / 4, 1);

    for (const auto& r : RUN) {
        memset(&marks[r[0] / 4], 0, r[1] / 4);
    }

    return marks;
}

/** The disc's side: the interpreter, its memories and the hardware registers it sees. */
struct Disc {
    ps2::GuestMemory memory;
    std::vector<uint8_t> micro = std::vector<uint8_t>(kVu0Bytes),
                         vu_data = std::vector<uint8_t>(kVu0Bytes);
    std::vector<uint8_t> hardware = std::vector<uint8_t>(kHardwareBytes);
    ps2::Vu vu0{ps2::Vu::Memory{micro.data(), kVu0Bytes, vu_data.data(), kVu0Bytes}};
    ps2::Ee ee{memory, vu0};
    std::vector<uint8_t> outside = outside_of_run(),
                         cover = std::vector<uint8_t>((run_end() - run_start()) / 4 + 1);
    std::map<uint32_t, const Callee*> callees;
    const std::vector<uint8_t> elsewhere = outside;  // without the marks on the function's own code
#ifdef WIDE
    Edits edits;
#endif
    bool lost = false;
    bool wild = false;  // it read or wrote where the console has nothing: senseless data
    uint64_t junk = 1;  // what the registers that say nothing are filled from

    uint64_t next_junk() {
        junk ^= junk << 13;
        junk ^= junk >> 7;
        junk ^= junk << 17;
        return junk;
    }

    void spoil();
    Disc();
    uint8_t* hardware_at(uint32_t p);
    void write(uint32_t p, uint64_t v, unsigned bytes);
    void scratchpad_dma(uint32_t channel, uint32_t control);
    bool call(uint32_t at);
    bool run(const uint32_t* args);
    size_t reached() const;
    size_t whole() const;
};

/** What a call leaves in the registers a callee need not keep: junk. */
void Disc::spoil() {
    const auto general = [this] {
        return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(next_junk())));
    };

    for (int i = 2; i < 26; ++i) {
        if (i < 16 || i > 23) {
            ee.gpr[i].lo = general();
        }
    }

    for (int i = 0; i < 20; ++i) {
        ee.fpr[i] = static_cast<uint32_t>(next_junk() >> 9) & 0x42FFFFFFu;
    }
}

/** Answers the call the disc's code makes to a function outside the tested code. */
bool Disc::call(uint32_t at) {
    std::vector<uint32_t> args;
    char kind = 'w';

    if (const auto c = callees.find(at); c != callees.end()) {
        int general = 4, single = 12, on_stack = 0;
        kind = c->second->result;

        for (const char* k = c->second->kinds; *k != '\0'; ++k) {
            // Eight of each kind are in registers, the rest in the caller's frame, 8 bytes each.
            if (*k == 'f' ? single < 20 : general < 12) {
                args.push_back(
                    *k == 'f'   ? ee.fpr[single++]
                    : *k == 'd' ? static_cast<uint32_t>(ee.gpr[general++].lo >> 32)
                                : static_cast<uint32_t>(ee.gpr[general++].lo)
                );
            } else {
                uint32_t word;
                const uint32_t at_word = 8 * on_stack++ + (*k == 'd' ? 4 : 0);
                memcpy(&word, memory.ram(static_cast<uint32_t>(ee.gpr[29].lo) + at_word), 4);
                args.push_back(word);
            }
        }
    }

    if (calls[0].size() > 100'000) {
        lost = true;
        ee.stop();
    }

    if (TAKES_NOTHING(at)) {
        args.clear();
    }

    const uint32_t v = result_of(at, calls[0].size(), kind);
    WRITES(at, calls[0].size(), args, memory.ram(0));
    note(calls[0], at, std::move(args), memory.ram(0));

    if (DECOMPILED) {
        spoil();
    }

    if (kind == 'f') {
        ee.fpr[0] = v;
    } else if (kind == 'd') {
        const double number = a_double(v);
        memcpy(&ee.gpr[2].lo, &number, 8);
    } else if (kind != 'v' || !DECOMPILED) {
        ee.gpr[2].lo = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v)));
    }

    return true;
}

uint8_t* Disc::hardware_at(uint32_t p) {
    if (p >= kHardware && p + 16 <= kHardware + kHardwareBytes) {
        return &hardware[p - kHardware];
    }

    return p >= kVu0Memory && p < kVu0Memory + kVu0Bytes ? &vu_data[p - kVu0Memory] : nullptr;
}

/** The scratchpad's DMA copies at once: the hand C has a loop there, and no register writes. */
void Disc::scratchpad_dma(uint32_t channel, uint32_t control) {
    static bool said = false;
    uint8_t* registers = &hardware[channel - kHardware];
    uint32_t address, count, scratchpad;
    memcpy(&address, registers + 0x10, 4);
    memcpy(&count, registers + 0x20, 4);
    memcpy(&scratchpad, registers + 0x80, 4);
    count &= 0xFFFF;

    if (((control >> 2) & 3) != 0 && !said) {
        printf("  note: a scratchpad DMA in mode %u is not modelled\n", (control >> 2) & 3);
        said = true;
    }

    for (uint32_t i = 0; i < count; ++i) {
        uint8_t* ram = memory.ram((address + 16 * i) & ~15u);
        uint8_t* spr = memory.scratchpad((scratchpad + 16 * i) & ~15u);
        memcpy(channel == kFromSpr ? ram : spr, channel == kFromSpr ? spr : ram, 16);
    }

    const uint32_t zero = 0;
    control &= ~0x100u;
    address += 16 * count;
    scratchpad += 16 * count;
    memcpy(registers, &control, 4);
    memcpy(registers + 0x10, &address, 4);
    memcpy(registers + 0x20, &zero, 4);
    memcpy(registers + 0x80, &scratchpad, 4);
}

void Disc::write(uint32_t p, uint64_t v, unsigned bytes) {
    if (uint8_t* q = hardware_at(p)) {
        memcpy(q, &v, bytes);
    } else {
        wild = true;
    }

    if ((p == kFromSpr || p == kToSpr) && (v & 0x100) != 0) {
        scratchpad_dma(p, static_cast<uint32_t>(v));
    }
}

Disc::Disc()
#ifdef WIDE
    : edits(ee, memory, outside)
#endif
{
    for (const Callee& c : CALLEES) {
        callees[c.at] = &c;
    }

    for (const auto& r : RUN) {
        memset(&outside[r[0] / 4], GUIDED, GUIDED ? r[1] / 4 : 0);
    }

    ee.cover = cover.data();
    ee.cover_base = run_start();
    ee.cover_bytes = run_end() - run_start();
    ee.native_marks = outside.data();
    ee.on_native = [this](uint32_t at) {
#ifdef WIDE
        edits.step(at);
#endif

        if (at < kRam && elsewhere[at / 4] == 0) {
            uint32_t op;
            memcpy(&op, memory.ram(at), 4);
            guide.step(ee, memory, op);
            return false;
        }

        return call(at);
    };
    ee.on_read = [this](uint32_t p, unsigned bytes) {
        uint64_t v = 0;

        if (const uint8_t* q = hardware_at(p)) {
            memcpy(&v, q, bytes);
        } else {
            wild = true;
        }

        return v;
    };
    ee.on_write = [this](uint32_t p, uint64_t v, unsigned bytes) {
        write(p, v, bytes);
    };
    ee.on_write128 = [this](uint32_t p, uint64_t lo, uint64_t hi) {
        if (uint8_t* q = hardware_at(p)) {
            memcpy(q, &lo, 8);
            memcpy(q + 8, &hi, 8);
        }
    };
}

/** Runs the disc's function; false for senseless input: it never returned, or wrote over its own code. */
bool Disc::run(const uint32_t* args) {
    // Random data makes the decompilation's functions loop for ever more often than hand C's own seeds.
#ifndef LONGEST  // a seed file can give a long loop more
#define LONGEST (DECOMPILED ? 400'000 : 3'000'000)
#endif
    constexpr uint64_t longest = LONGEST;

    // Registers the function may not count on hold junk: C that depends on one differs. The
    // argument registers past its parameters hold the same both times (see `again`).
    const uint64_t save = rng;

    if (DECOMPILED) {
        rng = trial_seed ^ 0x5DEECE66Dull;
    }

    for (int i = 1; i < 32; ++i) {
        const bool argument = !DECOMPILED || (i >= 4 && i < 12);
        const uint64_t low = argument ? next64() : next_junk();
        const uint64_t high = argument ? next64() : next_junk();
        ee.gpr[i] = {static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(low))), high};
    }

    for (int i = 0; i < 32; ++i) {
        ee.fpr[i] = !DECOMPILED || (i >= 12 && i < 20)
                        ? fbits(rndf(-100, 100))
                        : static_cast<uint32_t>(next_junk() >> 9) & 0x42FFFFFFu;
    }

    if (DECOMPILED) {
        rng = save;
    }

    ee.facc = 0;
    ee.gpr[29] = {kStack, 0};
    ee.gpr[28] = {GP, 0};

    for (int i = 0, general = 4, single = 12, on_stack = 0; KINDS[i] != '\0'; ++i) {
        // A 64-bit one fills its register or slot, sign-extended as the C has it; the rest of a word's slot is junk.
        const double number = a_double(args[i]);
        int64_t wide = static_cast<int32_t>(args[i]);

        if (KINDS[i] == 'd') {
            memcpy(&wide, &number, 8);
        }

        if (KINDS[i] == 'f' ? single == 20 : general == 12) {
            const size_t bytes = KINDS[i] == 'q' || KINDS[i] == 'd' ? 8 : 4;
            memcpy(memory.ram(kStack + 8 * on_stack++), &wide, bytes);
        } else if (KINDS[i] == 'f') {
            ee.fpr[single++] = args[i];
        } else {
            ee.gpr[general++].lo = static_cast<uint64_t>(wide);
        }
    }

#ifdef WIDE
    rooms.start();
    edits.after.clear();
    uint8_t* const own = openrac_guest_base;
#endif
    lost = ee.lost = false;
    const std::vector<uint8_t> before = cover;
    bool returned = false;

    if (sigsetjmp(escape, 1) == 0) {
        alarm(20);
        const auto c = ee.begin_call(ENTRY);
        returned = ee.run_call(longest);
        ee.end_call(c);
    }

    alarm(0);
#ifdef WIDE
    openrac_guest_base = own;
    edits.step(ps2::Ee::kReturnAddress);  // what a site in the return's delay slot left
#endif

    for (const auto& r : RUN) {
        lost |= memcmp(memory.ram(r[0]), mem(r[0]), r[1]) != 0;
    }

    if (!returned || lost || ee.lost) {
        std::copy(before.begin(), before.end(), cover.begin());
        return false;
    }

    return true;
}

/** What the trials have run so far: instructions, and sites past the game's slots. */
size_t Disc::reached() const {
    size_t n = std::count(cover.begin(), cover.end(), 1);
#ifdef WIDE
    n += edits.moved.size() - std::count(edits.moved.begin(), edits.moved.end(), 0u);
#endif
    return n;
}

/** What there is to run. */
size_t Disc::whole() const {
    size_t n = 0;

    for (const auto& r : RUN) {
        n += r[1] / 4;
    }

#ifdef WIDE
    n += EDITS.size();
#endif
    return n;
}

/** Fills what changes from trial to trial: the arena, the scratchpad, VU0, the hardware (idle). */
void fill(Disc& disc) {
    // Every other trial has pointers among the numbers, for code that follows them.
    const bool pointers = DECOMPILED && rnd(2) != 0;

    for (uint32_t i = 0; i < kArenaBytes; i += 4) {
        W32(kArena + i,
            pointers && rnd(2)          ? arena()
            : DECOMPILED && rnd(3) == 0 ? spice()
            : rnd(2)                    ? fbits(rndf(-100, 100))
            : rnd(4)                    ? rnd(64)
                                        : static_cast<uint32_t>(next64()));
    }

    // The globals its code names: other values in most trials, those of the disc's data in the rest.
    for (const uint32_t at : GLOBALS) {
        for (uint32_t i = 0; rnd(4) && i < 32; i += 4) {
            W32((at & ~3u) + i, spice());
        }
    }

    for (uint32_t i = 0; i < kScratchpadBytes; i += 4) {
        W32(kScratchpad + i, rnd(2) ? fbits(rndf(-100, 100)) : static_cast<uint32_t>(next64()));
    }

    // One word all over the dead stack: a local variable read before it is set is the same on both
    // sides, wherever each has it.
    const uint32_t unset = !DECOMPILED ? 0 : rnd(2) ? fbits(rndf(-10, 10)) : rnd(16);
    stack_unset = unset;

    for (uint32_t p = kStackLow; DECOMPILED && p < kStack; p += 4) {
        W32(p, unset);
    }

#ifdef WIDE
    rooms.fill();
#endif
    memset(mem(kHardware), 0, kHardwareBytes);

    for (uint32_t i = 0; i < kVu0Bytes; i += 4) {
        W32(kVu0Memory + i, fbits(rndf(-10, 10)));
    }

    for (int i = 1; i < 32; ++i) {
        for (int c = 0; c < 4; ++c) {
            disc.vu0.vf[i][c] = fbits(rndf(-100, 100));
        }
    }

    disc.vu0.vf[0] = {0, 0, 0, 0x3F800000u};

    for (int i = 1; i < 16; ++i) {
        disc.vu0.vi[i] = static_cast<uint16_t>(rnd(256));
    }

    for (uint32_t& a : disc.vu0.acc) {
        a = fbits(rndf(-100, 100));
    }

    disc.vu0.q = fbits(rndf(-10, 10));
    disc.vu0.clip = disc.vu0.mac = disc.vu0.status = 0;
}

/** Compares what the two sides left; prints the differences and returns how many there are. */
int compare(Disc& disc, uint64_t result) {
    int n = 0;
    const uint64_t v0 = disc.ee.gpr[2].lo;
    const uint64_t back = RESULT == 'f'                    ? disc.ee.fpr[0]
                          : RESULT == 'q' || RESULT == 'd' ? v0
                                                           : static_cast<uint32_t>(v0);
    const bool same_result = RESULT == 'v'          ? true
                             : openrac_no_result    ? true
                             : back != result_again ? true
                             : RESULT == 'f' ? static_cast<uint32_t>(result) == disc.ee.fpr[0]
                             : RESULT == 'q' || RESULT == 'd'
                                 ? result == v0
                                 : static_cast<uint32_t>(result) == static_cast<uint32_t>(v0);

    if (!same_result) {
        say("  result: disc %llx, C %llx\n",
            static_cast<unsigned long long>(RESULT == 'f' ? disc.ee.fpr[0] : v0),
            static_cast<unsigned long long>(result));
        n++;
    }

    for (size_t i = 0; i < calls[0].size() || i < calls[1].size(); ++i) {
        const bool both = i < calls[0].size() && i < calls[1].size();

        std::vector<bool> undefined;

        for (size_t k = 0; both && k < calls[0][i].args.size(); ++k) {
            undefined.push_back(calls[0][i].args[k] != again[i].args[k]);
        }

        if (both && same_call(calls[0][i], calls[1][i], undefined)) {
            continue;
        }

        for (int s = 0; s < 2; ++s) {
            say("  call %zu, %s:", i, s ? "C" : "disc");

            if (i < calls[s].size()) {
                say(" %08x(", calls[s][i].at);

                for (const uint32_t v : calls[s][i].args) {
                    say(" %x", v);
                }

                say(" )");

                for (const uint32_t v : calls[s][i].locals) {
                    say(" [%x]", v);
                }
            }

            say("\n");
        }

        n++;
        break;
    }

    // The scratchpad channels' registers are the copy's own.
    memcpy(mem(kFromSpr), &disc.hardware[kFromSpr - kHardware], 0x500);
    n += differs("RAM", disc.memory.ram(0), openrac_guest_base, 0, kRam);
    n += differs(
        "scratchpad", disc.memory.scratchpad(0), mem(kScratchpad), kScratchpad, kScratchpadBytes
    );
    n += differs("hardware", disc.hardware.data(), mem(kHardware), kHardware, kHardwareBytes);
    n += differs("VU0 memory", disc.vu_data.data(), mem(kVu0Memory), kVu0Memory, kVu0Bytes);

    return n;
}

/** Main memory before the trials: random words and floats, with the disc's programs over them. */
bool load(int argc, char** argv) {
    uint8_t* ram = openrac_guest_base;

    for (uint32_t i = 0; i < kRam; i += 4) {
        W32(i, i % 12 == 0 ? fbits(rndf(-100, 100)) : static_cast<uint32_t>(next64()));
    }

    // Records of address, size and bytes (discdiff.py's image and patch files).
    for (int i = 3; i < argc; ++i) {
        FILE* f = fopen(argv[i], "rb");
        uint32_t head[2];

        while (f != nullptr && fread(head, 4, 2, f) == 2) {
            if (head[0] > kRam || head[1] > kRam - head[0]
                || fread(ram + head[0], 1, head[1], f) != head[1]) {
                return false;
            }
        }

        if (f == nullptr) {
            return false;
        }

        fclose(f);
    }

    return true;
}

/** What of a routine ran: the instructions, and the ranges that never did as text. */
struct Coverage {
    uint32_t ran = 0;
    std::string missed;
};

Coverage coverage(const Disc& disc, uint32_t at, uint32_t bytes) {
    const uint8_t* cover = &disc.cover[(at - run_start()) / 4];
    const uint32_t n = bytes / 4;
    Coverage out;

    for (uint32_t i = 0; i < n; ++i) {
        out.ran += cover[i];

        if (cover[i] == 0 && (i == 0 || cover[i - 1] != 0)) {
            uint32_t end = i;

            while (end + 1 < n && cover[end + 1] == 0) {
                ++end;
            }

            char text[40];
            snprintf(text, sizeof text, " +%X..+%X", i * 4, end * 4);
            out.missed += text;
        }
    }

    return out;
}

/** Says how much of the function ran, and what never did; so for each routine it runs with. */
void report(const Disc& disc, int same, int bad, int skipped) {
    const Coverage own = coverage(disc, ENTRY, SIZE);
    printf(
        "%s: %s, %d trials same, %d differ, %d skipped, %u/%u instructions run\n",
        NAME,
        bad    ? "DIFFERS"
        : same ? "SAME"
               : "NOTHING RUN",
        same,
        bad,
        skipped,
        own.ran,
        SIZE / 4
    );

    if (!own.missed.empty()) {
        printf("  never run:%s\n", own.missed.substr(0, 600).c_str());
    }

#ifdef WIDE
    disc.edits.report();
#endif

    for (const auto& r : RUN) {
        const Coverage helper = coverage(disc, r[0], r[1]);

        if (&r < &RUN[OWN] && r[0] != ENTRY && helper.ran != 0 && !helper.missed.empty()) {
            printf("  in %08X, never run:%s\n", r[0], helper.missed.substr(0, 600).c_str());
        }
    }
}

// discdiff.py --search: which of GROUPS' numbers are in the C now (OPENRAC_LITERAL).
void put(const std::vector<bool>& chosen) {
    memset(openrac_literal_is, 0, sizeof openrac_literal_is);

    for (size_t g = 0; g < GROUPS.size(); ++g) {
        for (const auto& [k, value] : GROUPS[g]) {
            if (chosen[g]) {
                openrac_literal_is[k] = 1;
                openrac_literal[k] = value;
            }
        }
    }
}

}  // namespace

extern "C" {

/** Every stub of a function the C calls comes here (discdiff.py writes them). */
uint64_t discdiff_call(uint32_t at, char kind, int n, const uint32_t* args) {
    if (calls[side].size() > 200'000) {
        siglongjmp(escape, SIGALRM);
    }

    if (TAKES_NOTHING(at)) {
        n = 0;
    }

    const uint32_t v = result_of(at, calls[side].size(), kind);
    std::vector<uint32_t> given(args, args + n);
    WRITES(at, calls[side].size(), given, openrac_guest_base);
    note(calls[side], at, std::move(given), openrac_guest_base);
    return v;
}

uint32_t openrac_guest_frame(uint32_t size) {
    openrac_guest_sp = (openrac_guest_sp - size) & ~15u;
    return openrac_guest_sp;
}

uint32_t openrac_guest_static_site(uint32_t, uint64_t, int* fresh) {
    *fresh = 0;
    return kStatics;
}

uint64_t openrac_guest_cache_generation(void) {
    return 0;
}

void openrac_ee_dma_register(const char*, uint32_t, uint32_t) {}

/** A text of the C: where the function's own code keeps it (rac3-decomp's DNAS_STRING). */
uint32_t openrac_guest_string(const char* text, size_t size) {
    for (uint32_t at = ENTRY; at + size <= ENTRY + SIZE; at += 4) {
        if (memcmp(mem(at), text, size) == 0) {
            return at;
        }
    }

    printf("%s: the disc keeps the text \"%s\" outside the function\n", NAME, text);
    exit(1);
}

/** A call through a pointer to a function the case does not know: only where it goes is compared. */
namespace {
uint32_t pointer_called;

uint64_t through_pointer() {
    return discdiff_call(pointer_called, 'w', 0, nullptr);
}
}  // namespace

void* openrac_guest_function(uint32_t a) {
    for (const At& p : POINTERS) {
        if (p.at == a) {
            return reinterpret_cast<void*>(p.function);
        }
    }

    pointer_called = a;
    return reinterpret_cast<void*>(through_pointer);
}

uint64_t openrac_guest_call_regs(
    uint32_t a, const uint64_t* general, const float* single, float* r, int
) {
    std::vector<uint32_t> args;
    char kind = 'w';

    for (const Callee& c : CALLEES) {
        if (c.at != a) {
            continue;
        }

        kind = c.result;
        int integers = 0, floats = 0;

        for (const char* k = c.kinds; *k != '\0' && integers < 8 && floats < 8; ++k) {
            args.push_back(
                *k == 'f' ? fbits(single[floats++]) : static_cast<uint32_t>(general[integers++])
            );
        }

        break;
    }

    const uint64_t v = discdiff_call(a, kind, static_cast<int>(args.size()), args.data());

    if (r != nullptr) {
        const uint32_t bits = kind == 'f' ? static_cast<uint32_t>(v) : 0;
        memcpy(r, &bits, 4);
    }

    return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v)));
}

// The copy that runs is the one the C was written from.
uint32_t openrac_code_in_copy(int, uint32_t, uint32_t, uint32_t, uint32_t target) {
    return target;
}

uint32_t openrac_call_in_copy(int, uint32_t, uint32_t, uint32_t, uint32_t target) {
    return target;
}

uint32_t openrac_data_in_copy(int, uint32_t, uint32_t, uint32_t, uint32_t target) {
    return target;
}

uint32_t openrac_link(const uint32_t* targets, int count) {
    for (int i = 0; i < count; ++i) {
        if (static_cast<int>(targets[i] >> 24) - 1 == LEVEL) {
            return targets[i] & 0xFFFFFF;
        }
    }

    return targets[0] & 0xFFFFFF;
}

uint32_t openrac_link_copy(
    const uint32_t* copies, const uint32_t* targets, int count, uint32_t self
) {
    int found = 0;

    for (int i = count - 1; i >= 0; --i) {
        if (static_cast<int>(copies[i] >> 24) - 1 == LEVEL) {
            found = i;

            if ((copies[i] & 0xFFFFFF) == self) {
                break;
            }
        }
    }

    return targets[found];
}

// As the runtime does, from the disc's code: the k-th call the caller makes to one of the places.
uint32_t openrac_folded_call(
    const uint32_t* places, int count, uint32_t caller, uint32_t size, int k
) {
    uint32_t last = count > 0 ? places[0] & 0xFFFFFF : 0;

    for (uint32_t p = caller; p < caller + size; p += 4) {
        const uint32_t word = R32(p);
        const uint32_t target = (word & 0x03FFFFFF) << 2;

        for (int i = 0; word >> 26 == 3 && i < count; ++i) {
            const int level = static_cast<int>(places[i] >> 24) - 1;

            // Another level's place can have the address of another function of this one.
            if ((places[i] & 0xFFFFFF) == target && (level == LEVEL || level == -1)) {
                last = target;

                if (k-- == 0) {
                    return target;
                }

                break;
            }
        }
    }

    return last;
}

uint32_t openrac_level_call(uint32_t, uint32_t, uint32_t callee) {
    return callee;
}

uint32_t openrac_relocate_code(uint32_t a) {
    return a;
}

// Where another level's address is in the one that is loaded (discdiff.py Disc.moved_from).
uint32_t openrac_relocate_level_data(uint32_t level, uint32_t a) {
    for (const Moved& m : MOVED) {
        if (m.level == static_cast<int>(level) && m.from == a) {
            return m.to;
        }
    }

    return a;
}

uint32_t openrac_relocate_level_code(uint32_t level, uint32_t a) {
    return openrac_relocate_level_data(level, a);
}

void openrac_guest_reach_first(void*) {}

uint32_t openrac_relocate_data(uint32_t a) {
    return a;
}
}

namespace {

/** The memories a trial starts from, to run the C on again. */
struct Start {
    const uint8_t* ram = nullptr;
    std::vector<uint8_t> scratchpad, hardware, vu;

    void keep(const std::vector<uint8_t>& before) {
        ram = before.data();
        scratchpad.assign(mem(kScratchpad), mem(kScratchpad) + kScratchpadBytes);
        hardware.assign(mem(kHardware), mem(kHardware) + kHardwareBytes);
        vu.assign(mem(kVu0Memory), mem(kVu0Memory) + kVu0Bytes);
    }

    void restore() const {
        copy_written(openrac_guest_base, ram, false, true);
        memcpy(mem(kScratchpad), scratchpad.data(), kScratchpadBytes);
        memcpy(mem(kHardware), hardware.data(), kHardwareBytes);
        memcpy(mem(kVu0Memory), vu.data(), kVu0Bytes);
    }
};

/** Looks for the numbers with which the C does what the disc's code does: trial by trial, the
 *  groups that would bring it nearer are counted, and one that only ever does is taken. */
struct Search {
    std::vector<bool> now = std::vector<bool>(GROUPS.size());
    std::vector<int> nearer = std::vector<int>(GROUPS.size()), farther = nearer;
    std::vector<bool> told = now;  // changing it back shows
    Start start;
    int clean = 0, changes = 0;

    /** How far the C is from the disc with some numbers: 0 the same, less the later they part. */
    static uint64_t distance(
        Disc& disc, const Start& start, const uint32_t* args, const std::vector<bool>& chosen
    ) {
        start.restore();
        put(chosen);
        calls[1].clear();
        side = 1;
        senseless = true;  // quiet
        openrac_guest_sp = kStack;
        static uint64_t result;

        if (sigsetjmp(escape, 1) != 0) {
            alarm(0);
            return 2'000'000'000;
        }

        alarm(2);
        fenv_t mode;
        fegetenv(&mode);
        openrac_ee_float_mode(0, 0);
        result = call_c(args);
        fesetenv(&mode);
        alarm(0);
        size_t i = 0;

        while (i < calls[0].size() && i < calls[1].size()) {
            std::vector<bool> undefined;

            for (size_t k = 0; k < calls[0][i].args.size(); ++k) {
                undefined.push_back(calls[0][i].args[k] != again[i].args[k]);
            }

            if (!same_call(calls[0][i], calls[1][i], undefined)) {
                break;
            }

            ++i;
        }

        const bool all = i == calls[0].size() && i == calls[1].size();
        return (all ? 0 : 1'000'000'000 - std::min<uint64_t>(i, 100'000) * 1000)
               + std::min(compare(disc, result), 900);
    }

    void trial(Disc& disc, const uint32_t* args) {
        const uint64_t base = distance(disc, start, args, now);
        clean = base == 0 ? clean + 1 : 0;

        for (size_t g = 0; g < GROUPS.size(); ++g) {
            if (base == 0 && told[g]) {
                continue;
            }

            std::vector<bool> other = now;
            other[g] = !other[g];

            for (size_t h = 0; other[g] && h < GROUPS.size(); ++h) {  // one number for a literal
                if (h != g && other[h]) {
                    for (const auto& [k, v] : GROUPS[g]) {
                        for (const auto& [l, w] : GROUPS[h]) {
                            other[h] = other[h] && k != l;
                        }
                    }
                }
            }

            const uint64_t d = distance(disc, start, args, other);
            nearer[g] += d < base;
            farther[g] += d > base;
            told[g] = told[g] || (base == 0 && d > 0);
        }

        size_t best = GROUPS.size();

        for (size_t g = 0; g < GROUPS.size(); ++g) {
            const bool good = nearer[g] >= 3 && nearer[g] > 4 * farther[g];

            if (good
                && (best == GROUPS.size()
                    || nearer[g] - farther[g] > nearer[best] - farther[best])) {
                best = g;
            }
        }

        if (best < GROUPS.size() && changes++ < 200) {
            for (size_t h = 0; !now[best] && h < GROUPS.size(); ++h) {
                for (const auto& [k, v] : GROUPS[best]) {
                    for (const auto& [l, w] : GROUPS[h]) {
                        now[h] = now[h] && k != l;
                    }
                }
            }

            now[best] = !now[best];
            clean = 0;
            std::fill(nearer.begin(), nearer.end(), 0);
            std::fill(farther.begin(), farther.end(), 0);
            std::fill(told.begin(), told.end(), false);
        }
    }

    void report(const Disc& disc) const {
        const auto list = [&](const char* what, auto wanted) {
            printf("  %s:", what);

            for (size_t g = 0; g < GROUPS.size(); ++g) {
                if (wanted(g)) {
                    for (const auto& [k, v] : GROUPS[g]) {
                        printf(" #%d>%.9g", k, v);
                    }

                    printf(";");
                }
            }

            printf("\n");
        };
        printf("%s: search: %d trials the same in a row, %d changes\n", NAME, clean, changes);
        list("taken", [&](size_t g) { return now[g]; });
        list("taken but not told", [&](size_t g) { return now[g] && !told[g]; });
        list("left and told", [&](size_t g) { return !now[g] && told[g]; });
        list("not told", [&](size_t g) { return !now[g] && !told[g]; });
        printf("  patched words never run:");

        for (const uint32_t at : PATCHED) {
            if (disc.cover[(ENTRY - run_start() + at) / 4] == 0) {
                printf(" +%X", at);
            }
        }

        printf("\n");
    }
};

}  // namespace

int main(int argc, char** argv) {
    constexpr int shown = 3;  // the trials that differ to print before giving up
    const int trials = atoi(argv[1]);
    rng ^= strtoull(argv[2], nullptr, 0) * 0x2545F4914F6CDD1Dull;
    void* space = mmap(
        nullptr,
        0x100000000ull,
        PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
        -1,
        0
    );

    if (space == MAP_FAILED) {
        return 2;
    }

    openrac_guest_base = static_cast<uint8_t*>(space);
    fesetround(FE_TOWARDZERO);  // the interpreter's VU counts on the host's mode

    if (!load(argc, argv)) {
        return 2;
    }

#ifdef WIDE
    rooms.begin();
#endif

    struct sigaction action{};
    action.sa_sigaction = on_signal;
    action.sa_flags = SA_NODEFER | SA_SIGINFO;

    for (const int s : {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGALRM, SIGABRT}) {
        sigaction(s, &action, nullptr);
    }

    static Disc disc;
    static std::vector<uint8_t> before(openrac_guest_base, openrac_guest_base + kRam);
    memcpy(disc.memory.ram(0), before.data(), kRam);
    watched[0].ram = disc.memory.ram(0);
    watched[1].ram = openrac_guest_base;

    for (Watched& w : watched) {
        w.written.fill(true);
        w.watch();
    }

    static int same = 0, bad = 0, skipped = 0;
    static Search search;

    const time_t began = time(nullptr);
    guide.begin(before, strtoull(argv[2], nullptr, 0));

    for (int t = 0; t < trials && bad < shown; ++t) {
        if (DECOMPILED && time(nullptr) - began > (!GROUPS.empty() ? 600 : GUIDED ? 90 : 40)) {
            break;  // most of its data makes it loop: what ran says enough
        }

        if (GUIDED && same >= 300 && disc.reached() == disc.whole()) {
            break;
        }

        if (GUIDED) {
            guide.start();
        }

        uint32_t args[64] = {};
        trial_seed = next64() | 1;
        fill(disc);

        for (size_t i = 0; i < strlen(KINDS); ++i) {
            const char kind = i < strlen(ARGS) ? ARGS[i] : '?';
            args[i] = pick(kind == '?' && (KINDS[i] == 'f' || KINDS[i] == 'd') ? 'f' : kind);
        }

#ifdef SEED
        SEED(args);
#endif

        if (GUIDED) {
            guide.apply(args);
        }

        // A caller hands a char or short on as the register holds it: extended.
        for (size_t i = 0; i < strlen(NARROW); ++i) {
            args[i] = NARROW[i] == 'B'   ? static_cast<uint8_t>(args[i])
                      : NARROW[i] == 'b' ? static_cast<uint32_t>(static_cast<int8_t>(args[i]))
                      : NARROW[i] == 'H' ? static_cast<uint16_t>(args[i])
                      : NARROW[i] == 'h' ? static_cast<uint32_t>(static_cast<int16_t>(args[i]))
                                         : args[i];
        }

#ifdef VU0_BEFORE
        VU0_BEFORE(disc.vu0.vf);
#endif
        for (size_t b = 0; b < guide.dirty.size(); ++b) {
            guide.dirty[b] |= watched[1].written[b];
        }

        copy_written(before.data(), openrac_guest_base, false, true);
        copy_written(disc.memory.ram(0), before.data(), true, true);
        watched[0].watch();
        watched[1].watch();
        memcpy(disc.memory.scratchpad(0), mem(kScratchpad), kScratchpadBytes);
        memcpy(disc.hardware.data(), mem(kHardware), kHardwareBytes);
        memcpy(disc.vu_data.data(), mem(kVu0Memory), kVu0Bytes);
        calls[0].clear();
        calls[1].clear();
        side = 0;
        disc.junk = trial_seed * 0x9E3779B97F4A7C15ull | 1;
        disc.wild = false;
        disc.ee.mirrored = 0;
        const auto vu0_before = disc.vu0.vf;
        const auto vi_before = disc.vu0.vi;
        const auto acc_before = disc.vu0.acc;
        const uint32_t q_before = disc.vu0.q;
        // The disc's side as it was before its run.
        const auto rewind = [&] {
            if (disc.ee.mirrored != 0) {
                watched[0].all();
            }

            copy_written(disc.memory.ram(0), before.data(), true, false);
            watched[0].watch();
            memcpy(disc.memory.scratchpad(0), mem(kScratchpad), kScratchpadBytes);
            memcpy(disc.hardware.data(), mem(kHardware), kHardwareBytes);
            memcpy(disc.vu_data.data(), mem(kVu0Memory), kVu0Bytes);
            disc.vu0.vf = vu0_before;
            disc.vu0.vi = vi_before;
            disc.vu0.acc = acc_before;
            disc.vu0.q = q_before;
            disc.vu0.clip = disc.vu0.mac = disc.vu0.status = 0;
        };
        bool ran = disc.run(args);

        while (GUIDED && guide.mend(ran)) {
            rewind();
            calls[0].clear();
            disc.junk = trial_seed * 0x9E3779B97F4A7C15ull | 1;
            disc.wild = false;
            disc.ee.mirrored = 0;
            guide.change_last(args, {openrac_guest_base, before.data(), disc.memory.ram(0)});
            ran = disc.run(args);
        }

        if (GUIDED && ran) {
            guide.learn(disc.reached(), calls[0].size());
        }

        if (ran && !DECOMPILED) {
            again = calls[0];
            result_again = RESULT == 'f' ? disc.ee.fpr[0]
                           : RESULT == 'q' || RESULT == 'd'
                               ? disc.ee.gpr[2].lo
                               : static_cast<uint32_t>(disc.ee.gpr[2].lo);
        } else if (ran) {
            again = std::move(calls[0]);
            calls[0].clear();
            result_again = RESULT == 'f' ? disc.ee.fpr[0]
                           : RESULT == 'q' || RESULT == 'd'
                               ? disc.ee.gpr[2].lo
                               : static_cast<uint32_t>(disc.ee.gpr[2].lo);
            rewind();
            ran = disc.run(args) && again.size() == calls[0].size();

            for (size_t i = 0; ran && i < again.size(); ++i) {
                ran = again[i].at == calls[0][i].at;
            }
        }

        if (disc.ee.mirrored != 0) {
            watched[0].all();
        }

        if (!ran) {
            skipped++;
            copy_written(openrac_guest_base, before.data(), false, true);
            watched[1].watch();
            continue;
        }

#ifdef AFTER_DISC
        AFTER_DISC(disc.memory.ram(0), disc.vu0.vf);
#endif
        if (!GROUPS.empty()) {
            if (!disc.wild && disc.ee.mirrored == 0) {
                search.start.keep(before);
                search.trial(disc, args);
            }

            copy_written(openrac_guest_base, before.data(), false, true);

            if (search.clean >= 400) {
                break;
            }

            continue;
        }

        side = 1;
        senseless = DECOMPILED && (disc.wild || disc.ee.mirrored != 0);
        openrac_guest_sp = kStack;
        static uint64_t result;
        const int stopped = sigsetjmp(escape, 1);

        if (stopped == 0) {
            alarm(DECOMPILED ? 2 : 20);
            // As on the game's thread: toward zero, no denormals. The interpreter has a mode of its own.
            fenv_t mode;
            fegetenv(&mode);
            openrac_ee_float_mode(0, 0);
            openrac_no_result = 0;
#ifdef WIDE
            rooms.start();
#endif
            result = call_c(args);
            fesetenv(&mode);
        }

        alarm(0);

        if (stopped != 0) {
            say("  the C stopped with signal %d\n", stopped);
        }

        if (compare(disc, result) != 0 || stopped != 0) {
            say("  trial %d, arguments:", t);

            for (size_t i = 0; i < strlen(KINDS); ++i) {
                say(" %08x", args[i]);
            }

            say("\n");

            if (GUIDED && !senseless && stopped == 0 && guide.without_denormals()) {
                say("  the next is trial %d with a zero for each denormal it loaded\n", t);
                skipped++;
            } else {
                (senseless ? skipped : bad)++;
            }
        } else {
            same++;
        }

        copy_written(openrac_guest_base, before.data(), false, true);
        watched[1].watch();
    }

    bad += guide.repeat;  // a trial differed, and none was left to say why

    if (!GROUPS.empty()) {
        search.report(disc);
        report(disc, search.clean, 0, skipped);
        return search.clean == 0;
    }

    report(disc, same, bad, skipped);
    return bad != 0 || same == 0;
}
