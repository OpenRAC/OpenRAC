// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The coverage counts of draw_coverage.h: one Coverage for the run, made on the first call when
// OPENRAC_DRAW_COVERAGE names a file, counted on the game's thread and written as JSON every
// kWriteEvery ticks and when the program ends.

#include "game/common/frontend/draw_coverage.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "common/env.h"

namespace openrac::frontend::draw_coverage {
namespace {

// Ticks between two writes of the file.
constexpr std::uint64_t kWriteEvery = 300;
// Unpacks a signature lists at most (a batch's layout repeats past them).
constexpr std::size_t kLayoutUnpacks = 12;

// Returns the 64-bit FNV-1a hash of `bytes`: its offset basis, then a xor and a multiply by its
// prime per byte.
std::uint64_t fnv(std::span<const std::uint8_t> bytes) {
    std::uint64_t h = 0xCBF29CE484222325ull;

    // Each byte goes into the hash in turn.
    for (const std::uint8_t b : bytes) {
        h = (h ^ b) * 0x100000001B3ull;
    }

    return h;
}

// A VU1 program as a signature: how it was started, its entry, its microcode and the layout of its
// data. Ordered so it can key a map.
struct Program {
    // The VIF command that started it (MSCAL, MSCALF or MSCNT), and its entry: 0 for MSCNT, which
    // has none.
    std::uint32_t command, entry;
    std::uint64_t code;  // the hash of the microcode loaded where the entry is, 0 for none seen
    // The unpacks of its batch, as unpack() writes them (address and format, at most
    // kLayoutUnpacks).
    std::string layout;
    auto operator<=>(const Program&) const = default;
};

// How often a level started one Program, and what its first start looked like.
struct ProgramCount {
    // Starts counted, starts a renderer of the port reads, ticks with a start, and the last such
    // tick (UINT64_MAX before the first).
    std::uint64_t calls = 0, drawn = 0, ticks = 0, last_tick = UINT64_MAX;
    std::uint32_t ram = 0;  // where the first batch's data came from
    // The GS ALPHA, TEST and TEX0 registers at the first start.
    std::uint64_t alpha = 0, test = 0, tex0 = 0;
    std::string sample;  // the first 64 bytes of that data, in hex
};

// How a level's particles of one type fared in particle_quads.
struct ParticleCount {
    // Particles drawn.
    std::uint64_t drawn = 0;
    // Particles left out, by the reason particle_quads gave.
    std::map<std::string, std::uint64_t, std::less<>> left_out;
    // The function that updates particles of this type, and its name.
    std::string update;
};

// A program start with the GS state it draws with: the program, ALPHA, TEST and the format bits of
// TEX0 (PSM, TCC, TFX, CPSM, CSM), the PS2 side of the renderer tests' coverage
// (docs/port/RENDER_ORACLE.md). The texture's address is left out: it changes as pages move.
struct State {
    // The VIF command and entry (0 for MSCNT), as in Program.
    std::uint32_t command, entry;
    // The microcode's hash, ALPHA, TEST, and TEX0's format bits alone (kTexFormat).
    std::uint64_t code, alpha, test, tex;
    auto operator<=>(const State&) const = default;
};

// How often a level started a program with one State, and how often a renderer read it.
struct StateCount {
    // Starts counted, and starts a renderer of the port reads.
    std::uint64_t calls = 0, drawn = 0;
};

// TEX0's format bits: PSM (20-25), TCC (34), TFX (35-36), CPSM (51-54), CSM (55).
constexpr std::uint64_t kTexFormat = (0x3Full << 20) | (0x7ull << 34) | (0x1Full << 51);

// What one level drew, over every tick it ran.
struct Level {
    // Ticks the level ran.
    std::uint64_t ticks = 0;
    // Program starts, by signature.
    std::map<Program, ProgramCount> programs;
    // Program starts, by GS state.
    std::map<State, StateCount> states;
    // Particles, by type.
    std::map<unsigned, ParticleCount> particles;
};

// Returns the name of the VIF command that started a program: 0x14 is MSCAL, 0x15 MSCALF,
// anything else MSCNT (assumed).
const char* command_name(std::uint32_t command) {
    // MSCAL.
    if (command == 0x14) {
        return "MSCAL";
    }

    // MSCALF; any other command is MSCNT.
    return command == 0x15 ? "MSCALF" : "MSCNT";
}

// Returns a level's programs as JSON array entries: undrawn first, the most called first.
std::string programs_json(const Level& l) {
    std::vector<std::pair<const Program*, const ProgramCount*>> rows;

    rows.reserve(l.programs.size());

    // The programs are listed through pointers, so they can be sorted without a copy.
    for (const auto& [p, c] : l.programs) {
        rows.emplace_back(&p, &c);
    }

    // Undrawn first, the most called first.
    std::ranges::sort(rows, [](const auto& a, const auto& b) {
        const auto left = [](const ProgramCount& c) {
            return c.calls - c.drawn;
        };
        return std::tuple(left(*b.second), b.second->calls)
               < std::tuple(left(*a.second), a.second->calls);
    });
    std::string out;
    bool first = true;

    // One entry per program signature, in the sorted order.
    for (const auto& [p, c] : rows) {
        out += std::format(
            "{}\n  {{\"command\": \"{}\", \"entry\": \"{:#x}\", \"code\": \"{:016x}\", "
            "\"layout\": \"{}\", \"calls\": {}, \"drawn\": {}, \"ticks\": {}, "
            "\"ram\": \"{:#x}\", \"alpha\": \"{:#x}\", \"test\": \"{:#x}\", "
            "\"tex0\": \"{:#x}\", \"sample\": \"{}\"}}",
            first ? "" : ",",
            command_name(p->command),
            p->entry,
            p->code,
            p->layout,
            c->calls,
            c->drawn,
            c->ticks,
            c->ram,
            c->alpha,
            c->test,
            c->tex0,
            c->sample
        );
        first = false;
    }

    return out;
}

// Returns a level's GS states as JSON array entries, and how often each drew.
std::string states_json(const Level& l) {
    std::string out;
    bool first = true;

    // One entry per GS state the level drew with, and how often.
    for (const auto& [st, c] : l.states) {
        out += std::format(
            "{}\n  {{\"entry\": \"{:#x}\", \"code\": \"{:016x}\", \"alpha\": \"{:#x}\", "
            "\"test\": \"{:#x}\", \"tex\": \"{:#x}\", \"calls\": {}, \"drawn\": {}}}",
            first ? "" : ",",
            st.entry,
            st.code,
            st.alpha,
            st.test,
            st.tex,
            c.calls,
            c.drawn
        );
        first = false;
    }

    return out;
}

// Returns a level's particle types as JSON array entries, with the reasons each was left out.
std::string particles_json(const Level& l) {
    std::string out;
    bool first = true;

    // One entry per particle type, with the reasons it was left out.
    for (const auto& [type, c] : l.particles) {
        std::string left;

        // Each reason a particle was left out, with its count.
        for (const auto& [reason, n] : c.left_out) {
            left += std::format("{}\"{}\": {}", left.empty() ? "" : ", ", reason, n);
        }

        out += std::format(
            "{}\n  {{\"type\": {}, \"update\": \"{}\", \"drawn\": {}, "
            "\"left_out\": {{{}}}}}",
            first ? "" : ",",
            type,
            c.update,
            c.drawn,
            left
        );
        first = false;
    }

    return out;
}

// Returns level `number`'s object, `first` for the first level (no comma before it).
std::string level_json(int number, const Level& l, bool first) {
    std::string out = std::format(
        "{}\n \"{}\": {{\"ticks\": {}, \"programs\": [", first ? "" : ",", number, l.ticks
    );

    out += programs_json(l);
    out += "], \"states\": [";
    out += states_json(l);
    out += "], \"particles\": [";
    out += particles_json(l);
    out += "]}";

    return out;
}

// Writes `text` to `path`, beside it first and moved in place: a run stopped half way leaves the
// last whole file. A file that cannot be opened is skipped; the next write tries again.
void replace_file(const std::string& path, const std::string& text) {
    // Written beside and moved in place: a run stopped half way leaves the last whole file.
    const std::string part = path + ".part";

    // A file that cannot be opened is skipped; the next write tries again.
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): closed four lines down
    if (std::FILE* f = std::fopen(part.c_str(), "wb")) {
        const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();

        // Only a whole file replaces the last one.
        if (std::fclose(f) == 0 && ok) {  // NOLINT(cppcoreguidelines-owning-memory): opened above
            std::remove(path.c_str());
            std::rename(part.c_str(), path.c_str());
        }
    }
}

// The run's coverage: the counts per level, and what the tick read so far.
struct Coverage {
    // The file the counts are written to.
    std::string path;
    // The counts, by level number.
    std::map<int, Level> levels;
    // Microcode by its VU1 load address, kept across ticks: the game loads it when it changes.
    std::map<std::uint32_t, std::uint64_t> code;
    // The level of the tick read now; points into `levels`, whose nodes stay put.
    Level* level = nullptr;
    // The tick read now, as begin_tick() named it, and the ticks begun since the run started.
    std::uint64_t tick = 0, ticks = 0;
    // The batch since the last program start.
    std::string layout;
    // The batch's unpacks so far.
    std::size_t unpacks = 0;
    // Where the batch's first data came from in game memory.
    std::optional<std::uint32_t> ram;
    // The first 64 bytes of that data, in hex.
    std::string sample;

    Coverage() = default;
    Coverage(const Coverage&) = delete;
    Coverage& operator=(const Coverage&) = delete;
    Coverage(Coverage&&) = delete;
    Coverage& operator=(Coverage&&) = delete;

    // Writes the file a last time when the program ends.
    ~Coverage() { write(); }

    // Starts a new batch: the data unpacked from now on belongs to the next program start.
    void new_batch() {
        layout.clear();
        unpacks = 0;
        ram.reset();
        sample.clear();
    }

    // Writes the counts to `path` as JSON, sorted for reading. Does nothing before a level is
    // counted.
    void write() const {
        // No file was asked for, or nothing was counted yet.
        if (path.empty() || levels.empty()) {
            return;
        }

        std::string out = "{\"levels\": {";
        bool first_level = true;

        // One object per level, with its programs, states and particles.
        for (const auto& [number, l] : levels) {
            out += level_json(number, l, first_level);
            first_level = false;
        }

        out += "\n}}\n";
        replace_file(path, out);
    }
};

// Returns the bits of one field of an UNPACK of size `vl`: vl 0 to 3 are 32, 16, 8 and 5 bits a
// field (assumed).
unsigned field_bits(unsigned vl) {
    // vl 0: 32 bits.
    if (vl == 0) {
        return 32;
    }

    // vl 1: 16 bits.
    if (vl == 1) {
        return 16;
    }

    // vl 2: 8 bits; vl 3, the only other value of the 2-bit field, 5 bits.
    return vl == 2 ? 8 : 5;
}

// Returns the run's coverage, made on the first call; null when OPENRAC_DRAW_COVERAGE names no
// file.
Coverage* coverage() {
    // The coverage lives until the program ends, so the file is written from its destructor.
    // NOLINTNEXTLINE(misc-const-correctness): the callers change the coverage it points to
    static Coverage* c = [] {
        const std::optional<std::string_view> path = env::value(env::Var::DrawCoverage);

        // No file was named: nothing is counted.
        if (!path || path->empty()) {
            return static_cast<Coverage*>(nullptr);
        }

        static Coverage owned;
        owned.path = std::string(*path);
        return &owned;
    }();

    return c;
}

}  // namespace

bool armed() {
    return coverage() != nullptr;
}

void begin_tick(int level, std::uint64_t tick) {
    Coverage* c = coverage();

    // Nothing is counted without a file.
    if (c == nullptr) {
        return;
    }

    // Every kWriteEvery ticks the file is written, so a run that crashes still leaves counts.
    if (++c->ticks % kWriteEvery == 0) {
        c->write();
    }

    c->level = &c->levels[level];
    c->level->ticks++;
    c->tick = tick;
    c->new_batch();
}

void program(std::uint32_t at, std::span<const std::uint8_t> code) {
    // Only counted when a file was named.
    if (Coverage* c = coverage()) {
        c->code[at] = fnv(code);
        // What was unpacked before belongs to the program before, which started no draw with it.
        c->new_batch();
    }
}

// NOLINTNEXTLINE(readability-function-size): six parameters, the VIF walk's in frame.cpp
void unpack(
    std::uint32_t address,
    unsigned vn,
    unsigned vl,
    unsigned count,
    std::uint32_t ram,
    std::span<const std::uint8_t> data
) {
    Coverage* c = coverage();

    // Nothing is counted without a file, or before the first tick names its level.
    if (c == nullptr || c->level == nullptr) {
        return;
    }

    // The batch's first unpack says where its data came from, and gives a sample of it.
    if (!c->ram) {
        c->ram = ram;

        // At most the first 64 bytes of the data.
        for (std::size_t i = 0; i < std::min<std::size_t>(data.size(), 64); ++i) {
            c->sample += std::format("{:02x}", data[i]);
        }
    }

    // Past kLayoutUnpacks the layout repeats, so the rest is not listed.
    if (c->unpacks++ < kLayoutUnpacks) {
        // V<n>-<bits>, with the count only for a single quadword (headers, GIF tags).
        const unsigned bits = field_bits(vl);

        c->layout += std::format(
            "{}{:x}:V{}-{}{}",
            c->layout.empty() ? "" : " ",
            address,
            // vl 3 (V4-5) always has four fields; else vn + 1 (assumed).
            vl == 3 ? 4 : vn + 1,
            bits,
            count == 1 ? "x1" : ""
        );
    }
}

// NOLINTNEXTLINE(readability-function-size): six parameters, the VIF walk's in frame.cpp
void start(
    std::uint32_t command,
    std::uint32_t entry,
    bool drawn,
    std::uint64_t alpha,
    std::uint64_t test,
    std::uint64_t tex0
) {
    Coverage* c = coverage();

    // Nothing is counted without a file, or before the first tick names its level.
    if (c == nullptr || c->level == nullptr) {
        return;
    }

    std::uint64_t code = 0;

    // The microcode loaded at the highest address at or below the entry is the program's.
    if (auto it = c->code.upper_bound(entry); it != c->code.begin()) {
        code = std::prev(it)->second;
    }

    // MSCNT (0x17) has no entry of its own, so its entry counts as 0 (assumed).
    ProgramCount& n =
        c->level->programs[Program{command, command == 0x17 ? 0 : entry, code, c->layout}];

    // The first start of a program keeps its GS state and data sample.
    if (n.calls == 0) {
        n.ram = c->ram.value_or(0);
        n.alpha = alpha;
        n.test = test;
        n.tex0 = tex0;
        n.sample = c->sample;
    }

    n.calls++;
    n.drawn += drawn ? 1 : 0;
    // The state keeps TEX0's format bits alone; MSCNT counts with entry 0 as above.
    StateCount& state =
        c->level->states
            [State{command, command == 0x17 ? 0 : entry, code, alpha, test, tex0 & kTexFormat}];
    state.calls++;
    state.drawn += drawn ? 1 : 0;

    // A program's ticks count each tick it starts in once.
    if (n.last_tick != c->tick) {
        n.last_tick = c->tick;
        n.ticks++;
    }

    c->new_batch();
}

void particle(unsigned type, std::string_view reason, std::string_view update) {
    const Coverage* c = coverage();

    // Nothing is counted without a file, or before the first tick names its level.
    if (c == nullptr || c->level == nullptr) {
        return;
    }

    ParticleCount& n = c->level->particles[type];

    // The first particle of a type names the function that updates it.
    if (n.update.empty()) {
        n.update = std::string(update);
    }

    // A particle with no reason was drawn; else its reason is counted, added the first time.
    if (reason.empty()) {
        n.drawn++;
    } else if (auto it = n.left_out.find(reason); it != n.left_out.end()) {
        it->second++;
    } else {
        n.left_out.emplace(std::string(reason), 1);
    }
}

}  // namespace openrac::frontend::draw_coverage
