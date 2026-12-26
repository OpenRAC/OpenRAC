// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The runtime side of guest.h: the game stack, string literals, statics and the mods' blocks in
// game memory (and their map in a snapshot), the table of functions by code address, the list of
// functions the game called that have no C yet, the reach file, and the relocation of addresses
// between a level's program and the copies of its code the other levels and the executable hold.
//
// Sources: the MIPS instruction encodings it decodes are the R5900's (documented: the MIPS IV
// instruction set).

#include "openrac/guest.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "openrac/foreign.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <execinfo.h>
#endif

#include "common/c_boundary.h"
#include "common/env.h"
#include "common/log.h"
#include "common/result.h"
#include "openrac/memory.h"

extern "C" {
gaddr openrac_guest_sp = GUEST_STACK_TOP;
}

namespace {

using openrac::log::error;
using openrac::log::fatalf;
using openrac::log::info;
using openrac::log::warn;

// ---- Answers kept per thread ----
//
// The relocation and folded-call lookups remember each answer in a table under a lock, and the
// translated code asks them on every access to a global: each thread keeps the answers it was
// given, so asking again takes no lock. Only answers that never change are kept: those the tables
// remember for good, worked out from the functions registered, the programs' code and the level
// programs. Registering more of those forgets every thread's answers.
// g_answer_generation counts those resets: a thread's table empties itself when it moves. Any
// thread moves and reads it, relaxed (it orders nothing else).
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): guest.h's C API
constinit std::atomic<unsigned> g_answer_generation{0};

// What each thread keeps of its own: the last unknown call, the last leaf's constant and the
// program a pair map's copies are read from. Only its own thread touches it, so it needs no lock.
struct ThisThread {
    // The code address the last unknown call on this thread went to, for unknown_function's log.
    gaddr unknown_target = 0;
    // What a callback that is only `jr ra` with a constant put in v0 returns: the constant of the
    // leaf the call was last looked up for (openrac_guest_function sets it before the call).
    std::uint64_t leaf_value = 0;
    // The program a pair map's copies are read from when it is not the one in memory
    // (level_pair_map: an imported class's level paired with the level of another, both from the
    // disc).
    std::uint32_t (*copies_reader)(gaddr at) = nullptr;
    // The level CopiesFrom made the copies' program; -1 for none.
    int copies_level = -1;
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): guest.h's C API
constinit thread_local ThisThread g_this_thread;

// Makes every thread drop its kept answers at its next lookup. Any thread may call it.
void forget_answers() {
    g_answer_generation.fetch_add(1, std::memory_order_relaxed);
}

// A thread's table of kept answers, for keys made of `Parts`: one slot per hash of the key, the
// last key to land there kept.
//
// Meant to be thread_local, so it takes no lock. It empties itself when g_answer_generation moves.
// It has 2 to the power `SlotBits` slots.
template <int SlotBits, typename... Parts>
class AnswerCache {
public:
    using Key = std::tuple<Parts...>;

    // The answer kept for `key`, else find()'s, kept.
    template <typename Find>
    gaddr remember(const Key& key, Find&& find) {
        const unsigned generation = g_answer_generation.load(std::memory_order_relaxed);

        // Functions were registered since this table was filled: its answers may be stale now.
        if (generation != m_generation) {
            m_entries.fill(Entry{});
            m_generation = generation;
        }

        Entry& e = m_entries[slot(key)];

        // The slot holds this key, so its answer is kept.
        if (e.used && e.key == key) {
            return e.result;
        }

        const gaddr result = find();

        e = Entry{key, result, true};

        return result;
    }

private:
    // One slot: a key and the answer found for it.
    struct Entry {
        Key key{};          // The key asked.
        gaddr result = 0;   // The answer found for it.
        bool used = false;  // True once the slot holds an answer.
    };

    // Returns the slot `key` hashes to.
    static std::size_t slot(const Key& key) {
        std::uint64_t h = 0;

        // Mix in each part, multiplying by 2^64 over the golden ratio (Fibonacci hashing).
        std::apply(
            [&h](const auto&... part) {
                ((h = (h ^ static_cast<std::uint64_t>(part)) * 0x9E3779B97F4A7C15ull), ...);
            },
            key
        );

        // The top bits are the best mixed, so they pick the slot.
        return static_cast<std::size_t>(h >> (64 - SlotBits));
    }

    std::array<Entry, std::size_t{1} << SlotBits> m_entries{};  // The slots.
    unsigned m_generation = 0;  // The g_answer_generation the slots were filled under.
};

// 1024 slots hold the folded calls of a frame.
constexpr int kCallSlotBits = 10;

// Answers kept for good, by `Key`. Not locked: each user guards its table with a lock it names.
template <typename Key>
class KeptAnswers {
public:
    // Returns the answer kept for `key`, else find()'s, kept.
    template <typename Find>
    gaddr remember(const Key& key, Find&& find) {
        // Asked before: the answer kept.
        if (auto it = m_found.find(key); it != m_found.end()) {
            return it->second;
        }

        const gaddr result = find();

        m_found.emplace(key, result);

        return result;
    }

private:
    std::map<Key, gaddr> m_found;  // Each answer, by its key.
};

// ---- String literals ----

// The ends of the statics region, between which the translated statics are placed.
constexpr gaddr kStaticSitesBegin = GUEST_STATICS;
constexpr gaddr kStaticSitesEnd = GUEST_STATICS + GUEST_STATICS_SIZE;

// Where one call site's translated static sits, and its size in bytes.
struct StaticSite {
    gaddr address;       // Its first byte.
    std::uint32_t size;  // Its size in bytes.
};

// The end of the mods' blocks' region, and the least alignment of a block: a DMA transfer moves
// quadwords of 16 bytes (documented: the EE's DMA controller).
constexpr gaddr kBlocksEnd = GUEST_MOD_BLOCKS + GUEST_MOD_BLOCKS_SIZE;
constexpr gaddr kBlockAlign = 16;

// The longest name and the largest alignment of a block (openrac_mod.h, guest_block).
constexpr std::size_t kBlockNameMax = 63;
constexpr gaddr kBlockAlignMax = 4096;

// The most refused blocks the log tells of in a run.
constexpr std::size_t kBlockRefusalsMax = 100;

// Where a mod's block sits, and the size in bytes it was made with.
struct Block {
    gaddr address;       // Its first byte.
    std::uint32_t size;  // Its size in bytes.
};

// The string literals, statics and mods' blocks put in game memory, and the regions' allocations,
// from the string and block regions' starts and the statics region's ends. Any thread may put one
// in game memory: `lock` guards every member but the two counters, which are atomic and relaxed
// (each counts on its own and orders nothing else).
struct Allocations {
    std::mutex lock;                                 // Guards the members below but the counters.
    std::unordered_map<std::string, gaddr> strings;  // Each literal's address, by its bytes.
    gaddr strings_next = GUEST_STRINGS;              // Where the next literal goes.
    gaddr statics_next = GUEST_STATICS;              // Where the next static goes, filling upward.
    // The lowest translated static, the region's end before the first; they fill downward.
    gaddr static_sites_begin = GUEST_STATICS + GUEST_STATICS_SIZE;
    // Each translated static, by its call-site id.
    std::map<std::uint64_t, StaticSite> static_sites;
    // Each mod's block, by its owner's id, a NUL and its name.
    std::map<std::string, Block> blocks;
    gaddr blocks_next = GUEST_MOD_BLOCKS;  // Where the next block goes, filling upward.
    std::set<std::string> block_refusals;  // The refused blocks' log lines, each said once.
    // Counts the allocations in the regions (a diagnostic).
    std::atomic<std::uint64_t> generation{0};
    // Counts the times the maps were replaced by a snapshot's, which makes every GSTR and static
    // call site look its address up again.
    std::atomic<std::uint64_t> cache_generation{0};
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): guest.h's C API
Allocations g_allocations;

// The head of a snapshot's allocation map, followed by `strings_count` StringMetadata records, each
// followed by its bytes, then `sites_count` SiteMetadata records, then `blocks_count` BlockMetadata
// records, each followed by its key. Read and written whole with memcpy, so the snapshot only loads
// in a build of the same layout.
struct AllocationMetadataHeader {
    char magic[8];
    std::uint32_t version;
    std::uint32_t strings_count;
    std::uint32_t sites_count;
    std::uint32_t blocks_count;
    std::uint32_t used;
    openrac_guest_allocation_state allocations;
};

// A string literal in the map: where it sits and how many bytes follow the record.
struct StringMetadata {
    gaddr address;
    std::uint32_t size;
};

// A translated static in the map: its call-site id, where it sits, its size.
struct SiteMetadata {
    std::uint64_t id;
    gaddr address;
    std::uint32_t size;
};

// A mod's block in the map: where it sits, its size, and the bytes of its key after the record.
struct BlockMetadata {
    gaddr address;
    std::uint32_t size;
    std::uint32_t key_size;
};

// The map's magic and version, and the most bytes it may take in a snapshot (4 MiB, room for far
// more literals and statics than a game has).
constexpr char kAllocationMetadataMagic[8] = {'O', 'R', 'A', 'C', 'A', 'L', '1', '\0'};
constexpr std::uint32_t kAllocationMetadataVersion = 2;
constexpr std::size_t kAllocationMetadataCapacity = std::size_t{4} * 1024 * 1024;

// ---- Functions by address ----

// A function of the port by the game's code address: its host function and its name.
struct Entry {
    openrac_host_fn fn;
    const char* name;
};

// The functions of one program, by code address.
using Table = std::unordered_map<gaddr, Entry>;

// Not -1: that is the executable's overlay number (OPENRAC_OVERLAY_EXE).
constexpr int kSeveral = INT_MIN;

// The port's functions by the game's code address, and the overlay loaded now. No lock guards it:
// the game's thread registers the functions, looks them up and changes the overlay.
struct FunctionTable {
    // The executable's functions, and each level overlay's, by overlay number.
    Table exe;
    std::map<int, Table> overlays;
    // Functions registered at two or more addresses of one program: tiny functions the catalogue
    // folded into one name (their bytes are the same but for the address they call), each place a
    // different function. A call through one of their addresses goes where its code calls.
    std::unordered_map<openrac_host_fn, int> ambiguous;
    // Functions registered in two or more programs, by the overlay that registered them first: Up
    // Your Arsenal's catalogue folds its one-call wrappers across the levels by a fingerprint
    // without the call's address, so one name stands for each level's own wrapper (kSeveral: seen
    // in several).
    std::unordered_map<openrac_host_fn, int> folded;
    // Each game function's thunk (openrac_guest_call_regs), by its host function.
    std::unordered_map<openrac_host_fn, openrac_regs_thunk> thunks;
    // The overlay loaded now, which picks the table a lookup searches.
    int overlay = OPENRAC_OVERLAY_EXE;
    // Returns the overlay loaded now, when the game's loader has said how to know it; else null
    // and `overlay` is used.
    int (*overlay_source)(void) = nullptr;
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): guest.h's C API
FunctionTable g_functions;

// Where what the functions of several relocatable modules use is in each (openrac_guest_set_module_places). Set when the
// functions are registered and only read after that, by the game's thread.
struct ModulePlaces {
    // Each module's row of the table, by its overlay number; the places are the generated code's.
    std::unordered_map<int, openrac_module_places> rows;
    // Each place's entry in its module's row, for OPENRAC_LDATA and OPENRAC_LCODE.
    std::unordered_map<std::uint64_t, std::uint32_t> entries;
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): guest.h's C API
ModulePlaces g_modules;

// Returns the key of `address` in module `overlay` in ModulePlaces::entries.
std::uint64_t place_key(int overlay, gaddr address) {
    return static_cast<std::uint64_t>(static_cast<std::uint32_t>(overlay)) << 32 | address;
}

// Returns where module `loaded` has what is at `address` in module `from`.
gaddr module_place(int from, gaddr address, int loaded) {
    const auto row = g_modules.rows.find(loaded);

    // In its own module, and with none loaded, an address is the place itself.
    if (loaded == from || row == g_modules.rows.end()) {
        return address;
    }

    const auto entry = g_modules.entries.find(place_key(from, address));
    const gaddr place = entry != g_modules.entries.end() ? row->second.places[entry->second] : 0;

    // The port's own C asks only for what every module that runs it has.
    if (place == 0) {
        fatalf("module {} has nothing for {:#010x} of module {}", loaded, address, from);
    }

    return place;
}

// Returns true when OPENRAC_STRICT asks for an unknown code address to stop the port.
bool strict() {
    return openrac::env::flag(openrac::env::Var::Strict);
}

// Returns the function at the game's code address `address` in the loaded overlay, else in the
// executable; null when neither has one. Updates g_functions.overlay from
// g_functions.overlay_source.
const Entry* find(gaddr address) {
    // The loader knows the overlay loaded now better than the last openrac_guest_set_overlay.
    if (g_functions.overlay_source != nullptr) {
        g_functions.overlay = g_functions.overlay_source();
    }

    // A level's own functions come before the executable's.
    if (g_functions.overlay != OPENRAC_OVERLAY_EXE) {
        auto level = g_functions.overlays.find(g_functions.overlay);

        // This overlay has functions registered.
        if (level != g_functions.overlays.end()) {
            auto it = level->second.find(address);

            // This overlay has a function at the address.
            if (it != level->second.end()) {
                return &it->second;
            }
        }
    }

    auto it = g_functions.exe.find(address);

    return it == g_functions.exe.end() ? nullptr : &it->second;
}

// Stands in for a callback that is only `jr ra`: does nothing and returns 0 in v0.
std::uint64_t returns_nothing() {
    return 0;
}

// Returns the constant g_this_thread.leaf_value holds for the leaf this thread looked up last.
std::uint64_t returns_leaf_value() {
    return g_this_thread.leaf_value;
}

// The calls to code addresses no function has, by address (the reach file reports them). Any
// thread that calls an unknown address counts here, under `lock`.
struct UnknownCalls {
    std::mutex lock;             // Guards `calls`.
    std::map<gaddr, int> calls;  // Each unknown address's calls.
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): guest.h's C API
UnknownCalls g_unknown;

// What a call through an unknown code address runs instead: logs the call and returns, so bring-up
// can go on (OPENRAC_STRICT=1 stops in openrac_guest_function instead). The first call is an error
// with its callers; later ones are verbose lines at 10, 100, 1000... calls.
void unknown_function() {
    const std::scoped_lock hold(g_unknown.lock);
    const int calls = ++g_unknown.calls[g_this_thread.unknown_target];

    // [verbose log] It goes on being called: said again at 10, 100, 1000... calls.
    if (calls >= 10 && openrac::log::verbose_on()) {
        int n = calls;

        // Strip the zeros: the count is a power of ten when one remains.
        while (n % 10 == 0) {
            n /= 10;
        }

        // A count of 1 followed by zeros: say it again.
        if (n == 1) {
            openrac::log::verbose(
                "call to code address {:#010x} again: {} calls (overlay {})",
                g_this_thread.unknown_target,
                calls,
                g_functions.overlay
            );
        }
    }

    // The first call to this address says what it is and who made it.
    if (calls == 1) {
        error(
            "call to code address {:#010x}, which no function of the port has (overlay {})",
            g_this_thread.unknown_target,
            g_functions.overlay
        );

        // Who made the call: the translated functions above this one.
        for (int depth = 0; depth < 4; ++depth) {
            char who[256];

            openrac_host_caller(depth, who, sizeof(who));
            error("  from {}", who);
        }
    }
}

// ---- Missing functions ----

// The functions the game called that have no C yet, with their call counts, whether the first such
// call stops the port, and the sites hostgen's C counts in. Any thread that calls one reports here:
// `lock` guards every member but `stop`, which the game's start sets before its code runs.
struct MissingCalls {
    std::mutex lock;                             // Guards the members below but `stop`.
    std::map<std::string, unsigned long> calls;  // Each function without C's calls, by name.
    bool stop = false;                           // The first call to one stops the port.
    // The sites hostgen's C counts in (guest.h, openrac_reach_site), each once called; a stub's by
    // name too, since its calls are on the site from the second on (`calls` has the first).
    openrac_reach_site* reached = nullptr;
    std::map<std::string, const openrac_reach_site*> stub_sites;
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): guest.h's C API
MissingCalls g_missing;

// A function's calls without C: openrac_guest_missing's count, and its stub's site's after the
// first (which openrac_guest_missing counted).
// Returns the calls of `name` without C: `direct` from openrac_guest_missing plus its stub site's.
unsigned long missing_count(const std::string& name, unsigned long direct) {
    const auto it = g_missing.stub_sites.find(name);

    // The stub's site counts the first call too, which `direct` already has.
    return it == g_missing.stub_sites.end() ? direct : direct - 1 + it->second->calls;
}

// Writes `s` to `f` as a JSON string. Control characters become spaces; null writes "".
void json_string(std::FILE* f, const char* s) {
    std::fputc('"', f);

    // Copy each character, escaped as JSON needs.
    for (; s != nullptr && *s != 0; ++s) {
        // Quotes and backslashes take a backslash before them.
        if (*s == '"' || *s == '\\') {
            std::fputc('\\', f);
        }

        // JSON allows no raw control characters.
        std::fputc(static_cast<unsigned char>(*s) < 0x20 ? ' ' : *s, f);
    }

    std::fputc('"', f);
}

// What a mod asks openrac_guest_block for. The two names are the caller's, for the call only.
struct BlockRequest {
    std::string_view owner;  // The mod's id.
    std::string_view name;   // The block's name, the mod's own.
    std::uint32_t size;      // The bytes asked for.
    std::uint32_t align;     // The alignment asked for.
};

// Fails when `request` has no usable name, size or alignment, saying what the mod has to change.
openrac::Result<void> check_block(const BlockRequest& request) {
    // The name is the block's key, and a savestate holds it.
    if (request.name.empty() || request.name.size() > kBlockNameMax) {
        return openrac::unexpected(
            {std::format("the name must have 1 to {} bytes", kBlockNameMax)}
        );
    }

    // A block of nothing has no address of its own.
    if (request.size == 0) {
        return openrac::unexpected({"the size must not be 0"});
    }

    // The place is worked out with a mask, which only a power of two gives.
    if (!std::has_single_bit(request.align) || request.align > kBlockAlignMax) {
        return openrac::unexpected({std::format(
            "the alignment must be a power of two up to {}, not {}", kBlockAlignMax, request.align
        )});
    }

    // More than the whole region never fits, whatever the other mods take.
    if (request.size > GUEST_MOD_BLOCKS_SIZE) {
        return openrac::unexpected({std::format(
            "{} bytes asked, more than the {} all mods share", request.size, GUEST_MOD_BLOCKS_SIZE
        )});
    }

    return {};
}

// Returns the bytes each owner's blocks take, as "mod-a 4096, mod-b 512", to say who fills the
// region. The caller holds g_allocations.lock.
std::string blocks_in_use() {
    std::map<std::string, std::uint64_t> totals;

    // A key starts with its owner's id, up to the NUL.
    for (const auto& [key, block] : g_allocations.blocks) {
        totals[key.substr(0, key.find('\0'))] += block.size;
    }

    std::string text;

    // Each owner, after a comma but for the first.
    for (const auto& [owner, bytes] : totals) {
        text += std::format("{}{} {}", text.empty() ? "" : ", ", owner, bytes);
    }

    return text;
}

// Returns the address of the block `request` names, making it when it is new; fails with the reason
// when it cannot be given. The caller holds g_allocations.lock.
openrac::Result<gaddr> place_block(const BlockRequest& request) {
    // A request no region could serve is refused before any block is looked at.
    if (auto checked = check_block(request); !checked) {
        return openrac::unexpected(std::move(checked).error());
    }

    // No id or name holds a NUL, so two owners' blocks never share a key.
    std::string key = std::format("{}{}{}", request.owner, '\0', request.name);
    const gaddr mask = std::max(request.align, kBlockAlign) - 1;

    // The owner has a block of this name: the same one again, unless it falls short.
    if (const auto found = g_allocations.blocks.find(key); found != g_allocations.blocks.end()) {
        const Block& kept = found->second;

        // A block never moves or grows: the mod holds its address.
        if (request.size > kept.size || (kept.address & mask) != 0) {
            return openrac::unexpected({std::format(
                "it was made with {} bytes at {:#x}, and now asks for {} bytes aligned to {}: "
                "a block keeps its first size, so ask for the most it needs the first time",
                kept.size,
                kept.address,
                request.size,
                request.align
            )});
        }

        return kept.address;
    }

    const gaddr address = (g_allocations.blocks_next + mask) & ~mask;

    // No room left for this block; a smaller one may still fit.
    if (address > kBlocksEnd || request.size > kBlocksEnd - address) {
        return openrac::unexpected({std::format(
            "no room left, not an error in this mod: {} bytes asked, {} of the {} all mods share "
            "are free (in use: {})",
            request.size,
            kBlocksEnd - g_allocations.blocks_next,
            GUEST_MOD_BLOCKS_SIZE,
            blocks_in_use()
        )});
    }

    g_allocations.blocks.emplace(std::move(key), Block{address, request.size});
    g_allocations.blocks_next = address + request.size;
    g_allocations.generation.fetch_add(1, std::memory_order_relaxed);
    std::memset(G(address), 0, request.size);
    info(
        "[mod {}] guest_block \"{}\": {} bytes at {:#x}, {} left for all mods",
        request.owner,
        request.name,
        request.size,
        address,
        kBlocksEnd - g_allocations.blocks_next
    );

    return address;
}

// Logs why `request` got no block, once for each reason: a mod may ask again every frame. The
// caller holds g_allocations.lock.
void tell_block_refused(const BlockRequest& request, const std::string& reason) {
    // One byte past the longest name shows that it is cut.
    std::string line = std::format(
        "[mod {}] guest_block \"{}\" gives 0: {}",
        request.owner,
        request.name.substr(0, kBlockNameMax + 1),
        reason
    );

    // Said before, or a mod that makes up names has used up the lines.
    if (g_allocations.block_refusals.size() >= kBlockRefusalsMax
        || g_allocations.block_refusals.contains(line)) {
        return;
    }

    warn("{}", line);
    g_allocations.block_refusals.insert(std::move(line));
}

}  // namespace

extern "C" {

gaddr openrac_guest_frame(uint32_t size) {
    // The game stack grows down; each frame starts 16-byte aligned, so quadword stores to it work.
    const gaddr sp = (openrac_guest_sp - size) & ~0xFu;

    // Below the stack's floor, or wrapped past zero.
    if (sp < GUEST_STACK_BOTTOM || sp > openrac_guest_sp) {
        fatalf("the game stack is full ({} bytes asked)", size);
    }

    openrac_guest_sp = sp;

    return sp;
}

gaddr openrac_guest_static(uint32_t size) {
    const std::scoped_lock hold(g_allocations.lock);
    const gaddr at = g_allocations.statics_next;

    // The statics fill upward and must not reach the translated statics, which fill downward.
    if (at + size > g_allocations.static_sites_begin) {
        fatalf("the statics region is full");
    }

    // Each static starts 16-byte aligned, so it can hold a quadword.
    g_allocations.statics_next = (at + size + 15) & ~15u;
    g_allocations.generation.fetch_add(1, std::memory_order_relaxed);

    return at;
}

void openrac_guest_get_allocation_state(openrac_guest_allocation_state* state) {
    // No state to fill.
    if (state == nullptr) {
        return;
    }

    const std::scoped_lock hold(g_allocations.lock);

    state->strings_end = g_allocations.strings_next;
    state->statics_end = g_allocations.statics_next;
    state->static_sites_begin = g_allocations.static_sites_begin;
    state->blocks_end = g_allocations.blocks_next;
}

gaddr openrac_guest_static_site(uint32_t size, uint64_t site, int* fresh) {
    // Hostgen gives every static a non-zero site id and size; anything else is a bug in its C.
    if (site == 0 || size == 0 || fresh == nullptr) {
        fatalf("a translated static has an invalid call-site id or size");
    }

    const std::scoped_lock hold(g_allocations.lock);
    const auto found = g_allocations.static_sites.find(site);

    // The site has its static already, from this run or from a snapshot.
    if (found != g_allocations.static_sites.end()) {
        // One site always asks for one size; a change means the C and the map disagree.
        if (found->second.size != size) {
            fatalf("a translated static call-site changed size");
        }

        *fresh = 0;
        return found->second.address;
    }

    // Translated statics are 16-byte aligned too, and placed from the region's top down.
    const gaddr aligned = (size + 15u) & ~15u;

    // No room left below the lowest translated static.
    if (g_allocations.static_sites_begin > kStaticSitesEnd
        || aligned > g_allocations.static_sites_begin - kStaticSitesBegin) {
        fatalf("the translated statics region is full");
    }

    const gaddr at = (g_allocations.static_sites_begin - aligned) & ~15u;

    // The new static would reach the statics openrac_guest_static placed upward.
    if (at < kStaticSitesBegin || at < g_allocations.statics_next) {
        fatalf("the translated statics region overlaps host statics");
    }

    g_allocations.static_sites_begin = at;
    g_allocations.static_sites.emplace(site, StaticSite{at, size});
    g_allocations.generation.fetch_add(1, std::memory_order_relaxed);
    *fresh = 1;

    return at;
}

uint64_t openrac_guest_cache_generation(void) {
    return g_allocations.cache_generation.load(std::memory_order_relaxed);
}

uint64_t openrac_guest_allocation_generation(void) {
    return g_allocations.generation.load(std::memory_order_relaxed);
}

gaddr openrac_guest_string(const char* s, size_t size) {
    const std::scoped_lock hold(g_allocations.lock);
    std::string key(s, size);
    auto it = g_allocations.strings.find(key);

    // One literal is put in game memory once, and every use shares its address.
    if (it != g_allocations.strings.end()) {
        return it->second;
    }

    const gaddr at = g_allocations.strings_next;

    // No room left in the string region.
    if (at + size > GUEST_STRINGS + GUEST_STRINGS_SIZE) {
        fatalf("the string region is full");
    }

    std::memcpy(G(at), s, size);
    // The next literal starts 4-byte aligned, so it can be read a word at a time.
    g_allocations.strings_next = (at + static_cast<gaddr>(size) + 3) & ~3u;
    g_allocations.strings.emplace(std::move(key), at);
    g_allocations.generation.fetch_add(1, std::memory_order_relaxed);

    return at;
}

gaddr openrac_guest_block(const char* owner, const char* name, uint32_t size, uint32_t align) {
    // A block belongs to a mod; the port always names one.
    if (owner == nullptr || *owner == '\0') {
        return 0;
    }

    return openrac::c_boundary::call("guest_block", 0, [&]() -> gaddr {
        const BlockRequest request{owner, name != nullptr ? name : "", size, align};
        const std::scoped_lock hold(g_allocations.lock);
        const openrac::Result<gaddr> address = place_block(request);

        // The mod only sees 0, so the log says why.
        if (!address) {
            tell_block_refused(request, address.error().message);
            return 0;
        }

        return *address;
    });
}

}  // extern "C"

namespace {

// Returns the bytes the allocation map takes in a snapshot; nothing when a literal's size does not
// fit its record's 32-bit field. The caller holds g_allocations.lock.
std::optional<std::size_t> metadata_bytes() {
    std::size_t required =
        sizeof(AllocationMetadataHeader) + g_allocations.static_sites.size() * sizeof(SiteMetadata);

    // Each literal adds its record and its bytes; a record holds its size in 32 bits.
    for (const auto& [text, address] : g_allocations.strings) {
        (void)address;

        // Each literal's size must fit its record's 32-bit field.
        if (text.size() > UINT32_MAX) {
            return std::nullopt;
        }

        required += sizeof(StringMetadata) + text.size();
    }

    // Each mod's block adds its record and its key.
    for (const auto& [key, block] : g_allocations.blocks) {
        (void)block;
        required += sizeof(BlockMetadata) + key.size();
    }

    return required;
}

// Writes the map's records into `bytes` (`capacity` bytes) from `at`: the literals, each record
// followed by its bytes, the translated statics, then the mods' blocks. Returns where they end;
// nothing when they would pass `capacity`. The caller holds g_allocations.lock.
std::optional<std::size_t> write_metadata_records(
    std::uint8_t* bytes, std::size_t capacity, std::size_t at
) {
    // The literals, each record followed by its bytes.
    for (const auto& [text, address] : g_allocations.strings) {
        const StringMetadata item{address, static_cast<std::uint32_t>(text.size())};

        // Stop before writing past the buffer.
        if (at + sizeof(item) + text.size() > capacity) {
            return std::nullopt;
        }

        std::memcpy(bytes + at, &item, sizeof(item));
        at += sizeof(item);
        // The literal's bytes without a terminator: the record holds their size.
        std::copy_n(text.data(), text.size(), bytes + at);
        at += text.size();
    }

    // Then the translated statics.
    for (const auto& [id, site] : g_allocations.static_sites) {
        const SiteMetadata item{id, site.address, site.size};

        // Stop before writing past the buffer.
        if (at + sizeof(item) > capacity) {
            return std::nullopt;
        }

        std::memcpy(bytes + at, &item, sizeof(item));
        at += sizeof(item);
    }

    // Then the mods' blocks, each record followed by its key.
    for (const auto& [key, block] : g_allocations.blocks) {
        const BlockMetadata item{block.address, block.size, static_cast<std::uint32_t>(key.size())};

        // Stop before writing past the buffer.
        if (at + sizeof(item) + key.size() > capacity) {
            return std::nullopt;
        }

        std::memcpy(bytes + at, &item, sizeof(item));
        at += sizeof(item);
        std::copy_n(key.data(), key.size(), bytes + at);
        at += key.size();
    }

    return at;
}

// Returns true when the map's header `header` is this build's, of exactly `size` bytes, its region
// ends inside their regions, and its allocation state the one the snapshot's game memory was saved
// with (`expected`).
bool metadata_header_valid(
    const AllocationMetadataHeader& header,
    std::size_t size,
    const openrac_guest_allocation_state& expected
) {
    const openrac_guest_allocation_state& a = header.allocations;

    return std::memcmp(header.magic, kAllocationMetadataMagic, sizeof(kAllocationMetadataMagic))
               == 0
           && header.version == kAllocationMetadataVersion && header.used == size
           && a.strings_end >= GUEST_STRINGS && a.strings_end <= GUEST_STRINGS + GUEST_STRINGS_SIZE
           && a.statics_end <= GUEST_STATICS + GUEST_STATICS_SIZE && a.statics_end >= GUEST_STATICS
           && a.statics_end <= a.static_sites_begin && a.static_sites_begin >= kStaticSitesBegin
           && a.static_sites_begin <= kStaticSitesEnd && a.blocks_end >= GUEST_MOD_BLOCKS
           && a.blocks_end <= kBlocksEnd && std::memcmp(&a, &expected, sizeof(expected)) == 0;
}

// A snapshot's allocation map as it is read: its bytes and how far the reading has come.
struct MetadataReader {
    const std::uint8_t* bytes;  // The map.
    std::size_t size;           // Its size in bytes.
    std::size_t at;             // The next byte to read.
};

// Reads the map's `header.strings_count` literals from `in` into `strings`; returns false when the
// map is damaged.
bool read_metadata_strings(
    MetadataReader& in,
    const AllocationMetadataHeader& header,
    std::unordered_map<std::string, gaddr>& strings
) {
    // Read each literal's record and its bytes.
    for (std::uint32_t i = 0; i < header.strings_count; ++i) {
        // The record must lie inside the buffer.
        if (in.at + sizeof(StringMetadata) > in.size) {
            return false;
        }

        StringMetadata item{};

        std::memcpy(&item, in.bytes + in.at, sizeof(item));
        in.at += sizeof(item);

        // A literal must be non-empty, lie inside the string region below its saved end, and have
        // its bytes in the buffer.
        if (item.size == 0 || item.address < GUEST_STRINGS
            || item.size > GUEST_STRINGS + GUEST_STRINGS_SIZE - item.address
            || item.address + item.size > header.allocations.strings_end
            || in.at + item.size > in.size) {
            return false;
        }

        // The literal's bytes, read as the chars a std::string holds.
        std::string text(reinterpret_cast<const char*>(in.bytes + in.at), item.size);

        in.at += item.size;

        // Two records for one literal mean the map is damaged.
        if (!strings.emplace(std::move(text), item.address).second) {
            return false;
        }
    }

    return true;
}

// Reads the map's `header.sites_count` translated statics from `in` into `sites`; returns false
// when the map is damaged.
bool read_metadata_sites(
    MetadataReader& in,
    const AllocationMetadataHeader& header,
    std::map<std::uint64_t, StaticSite>& sites
) {
    // Read each translated static's record.
    for (std::uint32_t i = 0; i < header.sites_count; ++i) {
        // The record must lie inside the buffer.
        if (in.at + sizeof(SiteMetadata) > in.size) {
            return false;
        }

        SiteMetadata item{};

        std::memcpy(&item, in.bytes + in.at, sizeof(item));
        in.at += sizeof(item);

        // A static must have a site id and a size, lie between the saved lowest static and the
        // region's end, and be the only one of its site.
        if (item.id == 0 || item.size == 0 || item.address < header.allocations.static_sites_begin
            || item.address > kStaticSitesEnd || item.size > kStaticSitesEnd - item.address
            || item.address + item.size > kStaticSitesEnd
            || !sites.emplace(item.id, StaticSite{item.address, item.size}).second) {
            return false;
        }
    }

    return true;
}

// Reads the `header.blocks_count` mods' blocks from `in` into `blocks`; returns false when the map
// is damaged.
bool read_metadata_blocks(
    MetadataReader& in, const AllocationMetadataHeader& header, std::map<std::string, Block>& blocks
) {
    // Read each block's record and its key.
    for (std::uint32_t i = 0; i < header.blocks_count; ++i) {
        // The record must lie inside the buffer.
        if (sizeof(BlockMetadata) > in.size - in.at) {
            return false;
        }

        BlockMetadata item{};

        std::memcpy(&item, in.bytes + in.at, sizeof(item));
        in.at += sizeof(item);

        // A block needs a size, its key in the buffer and an aligned place below the saved end.
        if (item.size == 0 || item.key_size == 0 || item.key_size > in.size - in.at
            || item.address < GUEST_MOD_BLOCKS || item.address % kBlockAlign != 0
            || item.address > header.allocations.blocks_end
            || item.size > header.allocations.blocks_end - item.address) {
            return false;
        }

        // The key's bytes, read as the chars a std::string holds.
        std::string key(reinterpret_cast<const char*>(in.bytes + in.at), item.key_size);

        in.at += item.key_size;

        // Two records for one block mean the map is damaged.
        if (!blocks.emplace(std::move(key), Block{item.address, item.size}).second) {
            return false;
        }
    }

    return true;
}

// Returns true when no two of `ranges` (start, end) overlap; sorts them by start.
bool disjoint(std::vector<std::pair<gaddr, gaddr>>& ranges) {
    std::sort(ranges.begin(), ranges.end());

    // Compare each range with the one before it.
    for (std::size_t i = 1; i < ranges.size(); ++i) {
        // Sorted by start, each range must end before the next one begins.
        if (ranges[i - 1].second > ranges[i].first) {
            return false;
        }
    }

    return true;
}

// Returns true when no two of `places` (the translated statics or the mods' blocks) overlap.
template <typename Key, typename Place>
bool places_disjoint(const std::map<Key, Place>& places) {
    std::vector<std::pair<gaddr, gaddr>> ranges;

    ranges.reserve(places.size());

    // Each one's range, start to end.
    for (const auto& [key, place] : places) {
        (void)key;
        ranges.emplace_back(place.address, place.address + place.size);
    }

    return disjoint(ranges);
}

// Returns true when no two literals of `strings` overlap and none passes `strings_end`, the string
// region's saved end.
bool strings_disjoint(const std::unordered_map<std::string, gaddr>& strings, gaddr strings_end) {
    std::vector<std::pair<gaddr, gaddr>> ranges;

    ranges.reserve(strings.size());

    // Each literal's range, start to end.
    for (const auto& [text, address] : strings) {
        ranges.emplace_back(address, address + static_cast<gaddr>(text.size()));
    }

    // The ranges are sorted, so the last one must end by the saved end.
    return disjoint(ranges) && (ranges.empty() || ranges.back().second <= strings_end);
}

// The maps a snapshot's records give, read before any replaces the process's own.
struct MetadataMaps {
    std::unordered_map<std::string, gaddr> strings;  // Each literal's address, by its bytes.
    std::map<std::uint64_t, StaticSite> sites;       // Each translated static, by its site id.
    std::map<std::string, Block> blocks;             // Each mod's block, by its key.
};

// Reads the records after the map's `header` from `in` into `maps`; returns false when the map is
// damaged. The records must fill the buffer exactly, and no two places may overlap.
bool read_metadata_records(
    MetadataReader& in, const AllocationMetadataHeader& header, MetadataMaps& maps
) {
    return read_metadata_strings(in, header, maps.strings)
           && read_metadata_sites(in, header, maps.sites)
           && read_metadata_blocks(in, header, maps.blocks) && in.at == in.size
           && places_disjoint(maps.sites) && places_disjoint(maps.blocks)
           && strings_disjoint(maps.strings, header.allocations.strings_end);
}

}  // namespace

extern "C" {

size_t openrac_guest_snapshot_metadata_capacity(void) {
    return kAllocationMetadataCapacity;
}

size_t openrac_guest_snapshot_metadata_size(void) {
    const std::scoped_lock hold(g_allocations.lock);

    // 0 for a map that cannot be saved.
    return metadata_bytes().value_or(0);
}

int openrac_guest_snapshot_metadata_save(void* output, size_t capacity, size_t* used) {
    // The caller needs a buffer and a place to put the size, and room for the header at least.
    if (output == nullptr || used == nullptr || capacity < sizeof(AllocationMetadataHeader)) {
        return -1;
    }

    const std::scoped_lock hold(g_allocations.lock);
    const std::optional<std::size_t> required = metadata_bytes();

    // The map must fit the buffer and the snapshot's limit, and each count and size fits its
    // 32-bit field.
    if (!required || *required > capacity || *required > kAllocationMetadataCapacity
        || g_allocations.strings.size() > UINT32_MAX
        || g_allocations.static_sites.size() > UINT32_MAX) {
        return -1;
    }

    auto* bytes = static_cast<std::uint8_t*>(output);
    AllocationMetadataHeader header{};

    std::memcpy(header.magic, kAllocationMetadataMagic, sizeof(kAllocationMetadataMagic));
    header.version = kAllocationMetadataVersion;
    header.strings_count = static_cast<std::uint32_t>(g_allocations.strings.size());
    header.sites_count = static_cast<std::uint32_t>(g_allocations.static_sites.size());
    header.blocks_count = static_cast<std::uint32_t>(g_allocations.blocks.size());
    header.used = static_cast<std::uint32_t>(*required);
    header.allocations =
        {g_allocations.strings_next,
         g_allocations.statics_next,
         g_allocations.static_sites_begin,
         g_allocations.blocks_next};
    const std::optional<std::size_t> at = write_metadata_records(bytes, capacity, sizeof(header));

    // The records did not fit the buffer.
    if (!at) {
        return -1;
    }

    // The header goes in last, with the size written.
    header.used = static_cast<std::uint32_t>(*at);
    std::memcpy(bytes, &header, sizeof(header));
    *used = *at;

    return 0;
}

int openrac_guest_snapshot_metadata_load(
    const void* input, size_t size, const openrac_guest_allocation_state* expected
) {
    // Too small for a header, or larger than a map can be.
    if (input == nullptr || expected == nullptr || size < sizeof(AllocationMetadataHeader)
        || size > kAllocationMetadataCapacity) {
        return -1;
    }

    AllocationMetadataHeader header{};

    std::memcpy(&header, input, sizeof(header));

    // The map must be this build's and match the snapshot's game memory.
    if (!metadata_header_valid(header, size, *expected)) {
        return -1;
    }

    MetadataMaps maps;
    MetadataReader in{static_cast<const std::uint8_t*>(input), size, sizeof(header)};

    // Read the records into new maps, so a bad snapshot leaves the current ones as they were.
    if (!read_metadata_records(in, header, maps)) {
        return -1;
    }

    // A cold restore may replace a process that has already allocated more
    // guest statics than the saved process had. The saved address map and
    // allocator boundary are authoritative; cache generations below make
    // translated call sites refresh their host-side cached addresses.
    const std::scoped_lock hold(g_allocations.lock);

    g_allocations.strings = std::move(maps.strings);
    g_allocations.static_sites = std::move(maps.sites);
    g_allocations.blocks = std::move(maps.blocks);
    g_allocations.strings_next = header.allocations.strings_end;
    g_allocations.statics_next = header.allocations.statics_end;
    g_allocations.static_sites_begin = header.allocations.static_sites_begin;
    g_allocations.blocks_next = header.allocations.blocks_end;
    g_allocations.generation.fetch_add(1, std::memory_order_relaxed);
    g_allocations.cache_generation.fetch_add(1, std::memory_order_relaxed);

    return 0;
}

void openrac_guest_register(int overlay, const openrac_fn_entry* entries, size_t count) {
    forget_answers();
    Table& table = overlay == OPENRAC_OVERLAY_EXE ? g_functions.exe : g_functions.overlays[overlay];
    std::unordered_map<openrac_host_fn, int> places;

    // Find the functions registered at two places of this program, or by two programs.
    for (size_t i = 0; i < count; i++) {
        // A second place in this program: a folded tiny function (g_functions.ambiguous).
        if (++places[entries[i].fn] == 2) {
            g_functions.ambiguous[entries[i].fn] = 1;
        }

        // A second program registering it: a wrapper folded across the levels (g_functions.folded).
        if (auto [it, added] = g_functions.folded.emplace(entries[i].fn, overlay);
            !added && it->second != overlay) {
            it->second = kSeveral;
        }
    }

    // Then add each function at its address.
    for (size_t i = 0; i < count; i++) {
        auto [it, added] = table.emplace(entries[i].address, Entry{entries[i].fn, entries[i].name});

        // A second, different function at one address keeps the first. Two names of one routine do
        // this (rac1 NTSC's FUN_0020dc20 and func_0020DC20); hostgen's abicheck reports them when
        // their code differs, so this is only a verbose line.
        if (!added && it->second.fn != entries[i].fn) {
            openrac::log::verbose(
                "two functions at {:#010x} in overlay {}: {} and {}; keeping the first",
                entries[i].address,
                overlay,
                it->second.name,
                entries[i].name
            );
        }
    }
}

void openrac_guest_set_module_places(
    const openrac_module_places* rows, size_t modules, size_t count
) {
    g_modules = {};

    // Each module's row, and where each of its places is in it.
    for (size_t m = 0; m < modules; m++) {
        g_modules.rows[rows[m].overlay] = rows[m];

        for (size_t i = 0; i < count; i++) {
            // 0: the module does not have it. Of two entries for one place, the first.
            if (rows[m].places[i] != 0) {
                g_modules.entries.emplace(
                    place_key(rows[m].overlay, rows[m].places[i]), static_cast<std::uint32_t>(i)
                );
            }
        }
    }

    // A row to read before the first module is loaded.
    openrac_module_row = modules != 0 ? rows[0].places : nullptr;
}

gaddr openrac_guest_module_base(int overlay) {
    const auto row = g_modules.rows.find(overlay);

    return row != g_modules.rows.end() ? row->second.base : 0;
}

void openrac_guest_unregister_all(void) {
    forget_answers();
    g_modules = {};
    g_functions.exe.clear();
    g_functions.overlays.clear();
    g_functions.ambiguous.clear();
    g_functions.folded.clear();
    g_functions.thunks.clear();
    g_functions.overlay = OPENRAC_OVERLAY_EXE;
    g_allocations.cache_generation.fetch_add(1, std::memory_order_relaxed);
}

void openrac_guest_register_thunks(const openrac_thunk_entry* entries, size_t count) {
    // Add each game function's thunk; a function keeps the first one registered for it.
    for (size_t i = 0; i < count; i++) {
        g_functions.thunks.emplace(entries[i].fn, entries[i].thunk);
    }
}

uint64_t openrac_guest_call_regs(
    gaddr address, const uint64_t* ints, const float* floats, float* result, int float_result
) {
    const openrac_host_fn fn = openrac_guest_function(address);

    *result = 0.0f;

    // A game function has a thunk that loads its arguments from the registers.
    if (auto it = g_functions.thunks.find(fn); it != g_functions.thunks.end()) {
        return it->second(ints, floats, result);
    }

    // The port's own function (a library replacement, a stub): by the cast, as on System V.
    using F8 = float;
    using U8 = uint64_t;

    // The two casts differ in the return register: f0 or v0.
    if (float_result) {
        *result = reinterpret_cast<
            float (*)(U8, U8, U8, U8, U8, U8, U8, U8, F8, F8, F8, F8, F8, F8, F8, F8)>(fn)(
            ints[0],
            ints[1],
            ints[2],
            ints[3],
            ints[4],
            ints[5],
            ints[6],
            ints[7],
            floats[0],
            floats[1],
            floats[2],
            floats[3],
            floats[4],
            floats[5],
            floats[6],
            floats[7]
        );
        return 0;
    }

    return reinterpret_cast<
        U8 (*)(U8, U8, U8, U8, U8, U8, U8, U8, F8, F8, F8, F8, F8, F8, F8, F8)>(fn)(
        ints[0],
        ints[1],
        ints[2],
        ints[3],
        ints[4],
        ints[5],
        ints[6],
        ints[7],
        floats[0],
        floats[1],
        floats[2],
        floats[3],
        floats[4],
        floats[5],
        floats[6],
        floats[7]
    );
}

void openrac_guest_set_overlay(int overlay) {
    g_functions.overlay = overlay;

    // What the functions that several modules have look up is this module's from here on. The executable's own code
    // looks nothing up, so with no module loaded the last row stays.
    if (const auto row = g_modules.rows.find(overlay); row != g_modules.rows.end()) {
        openrac_module_row = row->second.places;
    }
}

int openrac_guest_overlay(void) {
    return g_functions.overlay;
}

}  // extern "C"

namespace {

// The end of the console's 32 MB of main memory: code is read below it.
constexpr gaddr kMainMemoryEnd = 0x02000000u;

// While another level's update runs (openrac_guest_foreign_enter), only that level's data is in
// memory, not its code: what reads code (the folded calls, the pair maps) reads it from its image.
// Only the game's thread runs a foreign call, sets this and reads it (code_word), so no lock.
struct ForeignCode {
    gaddr low = 0;                        // The image's first code address.
    gaddr high = 0;                       // Past its last code address.
    const std::uint8_t* image = nullptr;  // Its bytes from `low`; null when none is swapped in.
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): guest.h's C API
constinit ForeignCode g_foreign_code;

// Returns the code word at `at`: from another level's image while openrac_guest_foreign_enter has
// it swapped in, else from game memory.
std::uint32_t code_word(gaddr at) {
    std::uint32_t w = 0;

    // The address is in the swapped-out level's code: read its image.
    if (at >= g_foreign_code.low && at + 4 <= g_foreign_code.high) {
        std::memcpy(&w, g_foreign_code.image + (at - g_foreign_code.low), 4);
    } else {
        std::memcpy(&w, G(at), 4);
    }

    return w;
}

// Returns where the loaded program's copy of `address` is, while another level's update runs; 0
// when no other level's update runs or the pair map does not have it.
gaddr foreign_code_of(gaddr address);

// Returns where the jal `w` at `at` goes: its 26-bit word index, in the caller's 256 MB segment.
gaddr jal_target(gaddr at, std::uint32_t w) {
    return (at & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2);
}

// Returns whether `e` can be a folded wrapper: only a function registered at two places, or by
// several programs, can.
bool can_be_wrapper(const Entry& e) {
    const auto folded = g_functions.folded.find(e.fn);

    return g_functions.ambiguous.count(e.fn) != 0
           || (folded != g_functions.folded.end() && folded->second == kSeveral);
}

// Returns where the folded wrapper at `address` (the function `e` names) goes: the target of its
// jal, read from the program in memory. Nothing when `e` cannot be a folded wrapper or the code
// at `address` is not one.
std::optional<gaddr> wrapper_target(gaddr address, const Entry& e) {
    const bool ambiguous = g_functions.ambiguous.count(e.fn) != 0;

    // This one's code tells nothing.
    if (!can_be_wrapper(e)) {
        return std::nullopt;
    }

    std::array<std::uint32_t, 7> w{};

    // The wrapper's shape is seven words.
    for (std::size_t i = 0; i < w.size(); ++i) {
        w[i] = code_word(address + static_cast<gaddr>(i) * 4u);
    }

    const bool quad = ambiguous && w[1] == 0x7FBF0000u && w[4] == 0x7BBF0000u;  // sq/lq ra
    const bool dword = w[1] == 0xFFBF0000u && w[4] == 0xDFBF0000u;              // sd/ld ra

    // Not the wrapper's shape (jal is opcode 3): this place is the function itself.
    if (w[0] != 0x27BDFFF0u || !(quad || dword) || (w[2] >> 26) != 3 || w[3] != 0
        || w[5] != 0x03E00008u || w[6] != 0x27BD0010u) {
        return std::nullopt;
    }

    return jal_target(address, w[2]);
}

// Returns the function a call to `address` (the function `e` names) runs: a folded wrapper (addiu
// sp, -16; sq ra; jal T; nop; lq ra; jr ra; addiu sp, 16) goes to this place's own target, read
// from the program in memory. Up Your Arsenal's compiler saves ra with sd/ld, and its catalogue
// folds such wrappers across the levels: Starship Phoenix's place of func_L01_00451FB8
// (0x00434898) calls func_0038DBD8's copy, not the HUD message Veldin's calls (seen in game code:
// func_L01_00451FB8). A wrapper may call another; four are followed at most. Notes the place it
// settles on in openrac_guest_last_entry and openrac_guest_last_fn.
openrac_host_fn follow_wrappers(gaddr address, const Entry* e) {
    // Follow each wrapper to its target.
    for (int depth = 0; depth < 4; ++depth) {
        const std::optional<gaddr> target = wrapper_target(address, *e);

        // Not a folded wrapper: this place is the function itself.
        if (!target) {
            break;
        }

        const Entry* t = find(*target);

        // The port has no function at the target: keep the wrapper itself.
        if (t == nullptr) {
            break;
        }

        address = *target;
        e = t;
    }

    openrac_guest_last_entry = address;
    openrac_guest_last_fn = e->fn;

    return e->fn;
}

// Returns what a leaf that only returns stands in as, else null. A leaf that only returns (jr ra;
// and in its delay slot nothing, or v0 = 0) is the tail of another function, which the game points
// at as a callback that does nothing. Its two words must be word-aligned and inside main memory.
openrac_host_fn leaf_function(gaddr address) {
    // Outside main memory, or not word-aligned: no leaf.
    if (address + 8 > kMainMemoryEnd || (address & 3) != 0) {
        return nullptr;
    }

    std::array<std::uint32_t, 2> w{};

    std::memcpy(w.data(), G(address), sizeof(w));
    const bool returns_zero =
        w[1] == 0 || w[1] == 0x0000102Du || w[1] == 0x00001025u || w[1] == 0x00001021u;

    // The delay slot is a nop or v0 = zero (daddu, or, addu).
    if (w[0] == 0x03E00008u && returns_zero) {
        return reinterpret_cast<openrac_host_fn>(&returns_nothing);
    }

    // Or one that returns a constant (jr ra; addiu or ori v0, zero, k): Up Your Arsenal's
    // Veldin points at func_L01_0051F7F0's tail, `return 2`, as a callback.
    if (w[0] == 0x03E00008u && ((w[1] >> 16) == 0x2402u || (w[1] >> 16) == 0x3402u)) {
        // The constant is the instruction's low 16 bits.
        const std::uint32_t k = w[1] & 0xFFFFu;

        // addiu sign-extends its constant; ori does not.
        g_this_thread.leaf_value =
            (w[1] >> 16) == 0x2402u ? static_cast<std::uint64_t>(static_cast<std::int16_t>(k)) : k;
        return reinterpret_cast<openrac_host_fn>(&returns_leaf_value);
    }

    return nullptr;
}

// Returns the overlay loaded now, from g_functions.overlay_source when there is one, without
// noting it in g_functions.overlay.
int loaded_overlay() {
    return g_functions.overlay_source != nullptr ? g_functions.overlay_source()
                                                 : g_functions.overlay;
}

// Returns the overlay loaded now, noting it in g_functions.overlay (defined below).
int current_overlay();

// One place this thread called by its address, and the function a call there runs.
struct KeptCall {
    gaddr address = 0;        // The place called; 0 while the slot is empty.
    int overlay = 0;          // The overlay loaded then.
    unsigned generation = 0;  // The g_answer_generation it was found under.
    bool wrapper = false;     // Whether it can be a folded wrapper, so its code matters.
    // Such a code's first, third and fifth word then, which tell a wrapper and where it goes.
    // Others now mean that the program was not in memory yet.
    std::array<std::uint32_t, 3> words{};
    gaddr entry = 0;               // The place of the function that runs.
    openrac_host_fn fn = nullptr;  // That function.
};

// The slots for the calls of a frame.
constexpr std::size_t kKeptCalls = 2048;

// Returns this thread's slot for a call to `address`. Code addresses are word-aligned.
KeptCall& kept_call(gaddr address) {
    thread_local std::array<KeptCall, kKeptCalls> calls{};

    return calls[(address >> 2) % kKeptCalls];
}

// Returns the words of the code at `address` that KeptCall keeps.
std::array<std::uint32_t, 3> wrapper_words(gaddr address) {
    return {code_word(address), code_word(address + 8), code_word(address + 16)};
}

}  // namespace

extern "C" {

openrac_host_fn openrac_guest_function(gaddr address) {
    KeptCall& kept = kept_call(address);
    const unsigned generation = g_answer_generation.load(std::memory_order_relaxed);

    // Called before with the same program: no table to search.
    if (kept.fn != nullptr && kept.address == address && kept.generation == generation
        && kept.overlay == current_overlay()
        && (!kept.wrapper || kept.words == wrapper_words(address))) {
        openrac_guest_last_entry = kept.entry;
        openrac_guest_last_fn = kept.fn;

        return kept.fn;
    }

    // The port has a function at this address: it, or where its folded wrapper goes.
    if (const Entry* e = find(address)) {
        const openrac_host_fn fn = follow_wrappers(address, e);

        const bool wrapper = can_be_wrapper(*e);

        kept = KeptCall{
            address,
            g_functions.overlay,
            generation,
            wrapper,
            wrapper ? wrapper_words(address) : std::array<std::uint32_t, 3>{},
            openrac_guest_last_entry,
            fn
        };

        return fn;
    }

    // In another level's update (openrac_guest_foreign_enter), a callback the loaded program set
    // (its sound stream's, its interrupt's) still names the loaded program's place: that
    // function's copy in the program swapped in runs instead.
    if (const gaddr there = foreign_code_of(address);
        there != 0 && there != address && find(there) != nullptr) {
        return openrac_guest_function(there);
    }

    // A leaf that only returns, or returns a constant: its stand-in.
    if (const openrac_host_fn leaf = leaf_function(address)) {
        return leaf;
    }

    // OPENRAC_STRICT stops at the first unknown address instead of going on.
    if (strict()) {
        fatalf(
            "call to code address {:#010x}, which no function of the port has (overlay {})",
            address,
            g_functions.overlay
        );
    }

    g_this_thread.unknown_target = address;

    return unknown_function;
}

gaddr openrac_link(const uint32_t* targets, int count) {
    const int program = loaded_overlay();

    // The programs mostly follow one another: the target is where the first one's number says.
    const int guess = program + 1 - static_cast<int>(targets[0] >> 24);
    const auto is_program = [&](int i) {
        return static_cast<int>(targets[i] >> 24) == program + 1;
    };

    if (guess >= 0 && guess < count && is_program(guess)) {
        return targets[guess] & 0x00FFFFFFu;
    }

    for (int i = 0; i < count; ++i) {
        if (is_program(i)) {
            return targets[i] & 0x00FFFFFFu;
        }
    }

    // The caller has no copy in this program (another level's code that a mod runs here).
    const int home = static_cast<int>(targets[0] >> 24) - 1;
    const gaddr address = targets[0] & 0x00FFFFFFu;

    return home < 0 ? OPENRAC_CODE(address) : openrac_relocate_level_code(home, address);
}

int openrac_link_has(const uint32_t* targets, int count) {
    const auto program = static_cast<std::uint32_t>(loaded_overlay() + 1);

    return std::any_of(targets, targets + count, [program](std::uint32_t target) {
        return target >> 24 == program;
    });
}

gaddr openrac_link_copy(const uint32_t* copies, const uint32_t* targets, int count, gaddr self) {
    const int program = loaded_overlay();
    int first = -1;

    for (int i = 0; i < count; ++i) {
        // Another program's copy.
        if (static_cast<int>(copies[i] >> 24) != program + 1) {
            continue;
        }

        if ((copies[i] & 0x00FFFFFFu) == self) {
            return targets[i];
        }

        first = first < 0 ? i : first;
    }

    if (first >= 0) {
        return targets[first];
    }

    // As openrac_link.
    const int home = static_cast<int>(copies[0] >> 24) - 1;

    return home < 0 ? OPENRAC_CODE(targets[0]) : openrac_relocate_level_code(home, targets[0]);
}

gaddr openrac_guest_nearest(const uint32_t* places, int count, gaddr caller) {
    // places: (overlay + 1) << 24 | address; the loaded program's place nearest the caller (the
    // caller and the copy it calls come from one object file, so they sit together).
    const int overlay = loaded_overlay();
    gaddr best = 0;
    gaddr fallback = 0;

    // Each place holds its overlay plus one in its top byte, its address below.
    for (int i = 0; i < count; ++i) {
        const int o = static_cast<int>(places[i] >> 24) - 1;
        const gaddr a = places[i] & 0x00FFFFFFu;

        // The executable's place, else the first listed, is the fallback.
        if (fallback == 0 || o == OPENRAC_OVERLAY_EXE) {
            fallback = a;
        }

        // Of the loaded program's places, the one nearest the caller wins.
        if (o == overlay) {
            const auto distance = [caller](gaddr x) {
                return x > caller ? x - caller : caller - x;
            };

            // Keep the nearest so far.
            if (best == 0 || distance(a) < distance(best)) {
                best = a;
            }
        }
    }

    // No place in the loaded program: the fallback.
    return best != 0 ? best : fallback;
}

}  // extern "C"

namespace {

// A translated folded call or address asking which place of its family it means (guest.h's
// openrac_folded_call and openrac_folded_address).
struct FoldedQuery {
    const uint32_t* places;  // The family's places: (overlay + 1) << 24 | address.
    int count;               // How many places there are.
    gaddr caller;            // Where the caller's code starts.
    std::uint32_t size;      // The caller's code's size in bytes.
    int k;                   // Which of the family's calls or addresses in the caller's code.
};

// Returns true when the caller's code is not in main memory, so there is nothing to read.
bool caller_unread(const FoldedQuery& q) {
    return q.size == 0 || q.caller == 0 || q.caller + q.size > kMainMemoryEnd;
}

// Returns true when `address` is a place of `q`'s family in overlay `overlay`'s program or the
// executable.
bool in_family(const FoldedQuery& q, int overlay, gaddr address) {
    // Look for the address among the places.
    for (int p = 0; p < q.count; ++p) {
        const int o = static_cast<int>(q.places[p] >> 24) - 1;

        // A place of this program or the executable is in the family.
        if ((q.places[p] & 0x00FFFFFFu) == address && (o == overlay || o == OPENRAC_OVERLAY_EXE)) {
            return true;
        }
    }

    return false;
}

// Returns the place the `q.k`th call to the family in the caller's code goes to; 0 when the code's
// calls do not say.
gaddr kth_call(const FoldedQuery& q, int overlay) {
    gaddr result = 0;
    int seen = 0;
    gaddr only = 0;  // the one place every call in the caller's code goes to, if they agree
    bool several = false;

    // Count the calls to the places in the caller's code, in order, until the `k`th.
    for (std::uint32_t i = 0; i * 4 < q.size && result == 0; ++i) {
        const std::uint32_t w = code_word(q.caller + i * 4);

        // Only jal (opcode 3) calls a place; a place of this program or the executable is a call
        // to the family.
        if ((w >> 26) != 3 || !in_family(q, overlay, jal_target(q.caller, w))) {
            continue;
        }

        const gaddr target = jal_target(q.caller, w);

        // This is the call asked for.
        if (seen++ == q.k) {
            result = target;
        }

        several = several || (only != 0 && only != target);
        only = target;
    }

    // The compiler merges the same code at the ends of several branches (cross-jumping), so the
    // caller's code can have fewer calls than its C: a call past the last one goes where they all
    // go when they agree (rac1: level 10's swoop flyer bobs with the place its other calls use).
    if (result == 0 && only != 0 && !several) {
        result = only;
    }

    return result;
}

// A folded call's or address's key in the answers kept for good: the overlay, the caller, the
// family's first place, how many places, and which call or address.
using FoldedKey = std::tuple<int, gaddr, std::uint32_t, int, int>;

// Returns `q`'s key in overlay `overlay`.
FoldedKey folded_key(const FoldedQuery& q, int overlay) {
    return std::make_tuple(overlay, q.caller, q.places[0], q.count, q.k);
}

// Returns kth_call's answer, else, when the code's calls do not say, the nearest place.
gaddr call_or_nearest(const FoldedQuery& q, int overlay) {
    const gaddr result = kth_call(q, overlay);

    // The code's calls do not say: the nearest place.
    if (result == 0) {
        return openrac_guest_nearest(q.places, q.count, q.caller);
    }

    return result;
}

// Returns the place of the family the `q.k`th call to them in the caller's code goes to (see
// openrac_folded_call in guest.h). Remembers each answer for good, under its own lock.
gaddr folded_call(const FoldedQuery& q) {
    const int overlay = loaded_overlay();

    // Without the caller's code in main memory, the nearest place is the best answer.
    if (caller_unread(q)) {
        return openrac_guest_nearest(q.places, q.count, q.caller);
    }

    static std::mutex lock;
    // The places come in a compound literal (automatic storage): keyed by content, not address.
    static KeptAnswers<FoldedKey> found;
    const std::scoped_lock hold(lock);

    return found.remember(folded_key(q, overlay), [&] { return call_or_nearest(q, overlay); });
}

// What the caller's code forms, read in order: the family's address asked for, the first other
// function's address, and whether it calls one of the places.
struct FormedScan {
    gaddr result = 0;     // the `k`th address of the family formed; 0 for none
    gaddr other = 0;      // a function's address the code forms that is none of the places
    bool called = false;  // the code calls one of the places
};

// Returns what the caller's code forms, following each register's lui and the addiu or ori that
// completes it, in order.
FormedScan scan_formed(const FoldedQuery& q, int overlay) {
    // The upper halves the code's lui instructions put in each register, as it reads in order.
    std::array<std::uint32_t, 32> high{};
    std::array<bool, 32> known{};
    FormedScan scan;
    int seen = 0;

    // Follow each register's lui and the addiu or ori that completes it, in order.
    for (std::uint32_t i = 0; i * 4 < q.size && scan.result == 0; ++i) {
        const std::uint32_t w = code_word(q.caller + i * 4);
        const std::uint32_t op = w >> 26;
        const std::uint32_t rs = (w >> 21) & 31;
        const std::uint32_t rt = (w >> 16) & 31;

        // jal: a C calling through the address calls one of them.
        if (op == 0x03 && !scan.called) {
            const gaddr target = jal_target(q.caller, w);

            // Look for the target among the places.
            for (int p = 0; p < q.count && !scan.called; ++p) {
                scan.called = (q.places[p] & 0x00FFFFFFu) == target;
            }

            continue;
        }

        // lui sets a register's upper half.
        if (op == 0x0F) {
            high[rt] = (w & 0xFFFFu) << 16;
            known[rt] = true;
            continue;
        }

        // Only addiu and ori complete an address, and only from a known upper half.
        if ((op != 0x09 && op != 0x0D) || !known[rs]) {
            continue;
        }

        // addiu adds its sign-extended constant; ori puts in the constant as it is.
        const gaddr formed =
            op == 0x09
                ? high[rs] + static_cast<std::uint32_t>(static_cast<std::int16_t>(w & 0xFFFFu))
                : high[rs] | (w & 0xFFFFu);
        const bool family = in_family(q, overlay, formed);

        // A place of this program or the executable: this is the address asked for when it is
        // the `k`th.
        if (family && seen++ == q.k) {
            scan.result = formed;
        }

        // The first address of another function the code forms, for folded_address's warning.
        if (!family && scan.other == 0 && find(formed) != nullptr) {
            scan.other = formed;
        }
    }

    return scan;
}

// Returns what scan_formed finds the caller's code forms; `fallback` when it forms none of the
// places, with a warning when it forms another function's address instead.
gaddr formed_or_fallback(const FoldedQuery& q, int overlay, gaddr fallback) {
    const FormedScan scan = scan_formed(q, overlay);

    // The code forms one of the places.
    if (scan.result != 0) {
        return scan.result;
    }

    // The copy forms no address of the family but another function's: it takes a function of
    // its own (Gaspar's lava draw was one), which the fallback is not. A place for
    // split_places.tsv. (A C that calls through the address, where the code has a jal to one of
    // them, gets a copy of the same function: nothing to say.)
    if (scan.other != 0 && !scan.called) {
        warn(
            "the copy at {:#010x} (overlay {}) takes {:#010x}, not one its C names; it gets "
            "{:#010x}",
            q.caller,
            overlay,
            scan.other,
            fallback
        );
    }

    return fallback;
}

// Returns the address of the family the caller's code forms the `q.k`th time (see
// openrac_folded_address in guest.h); `fallback` when it forms none or its code is not known.
// Remembers each answer for good, under its own lock.
gaddr folded_address(const FoldedQuery& q, gaddr fallback) {
    const int overlay = loaded_overlay();

    // Without the caller's code in main memory, there is nothing to read.
    if (caller_unread(q)) {
        return fallback;
    }

    static std::mutex lock;
    static KeptAnswers<FoldedKey> found;
    const std::scoped_lock hold(lock);

    return found.remember(folded_key(q, overlay), [&] {
        return formed_or_fallback(q, overlay, fallback);
    });
}

}  // namespace

extern "C" {

// Each translated folded call asks again every time it runs, so the answers are kept per thread
// (folded_call and folded_address remember them for good, by the caller's place).
gaddr openrac_folded_call(const uint32_t* places, int count, gaddr caller, uint32_t size, int k) {
    const FoldedQuery q{places, count, caller, size, k};

    // Without the caller's code in main memory, there is nothing to keep.
    if (caller_unread(q)) {
        return folded_call(q);
    }

    const int overlay = loaded_overlay();
    thread_local AnswerCache<kCallSlotBits, int, gaddr, std::uint32_t, int, int> answers;

    return answers.remember({overlay, caller, places[0], count, k}, [&] { return folded_call(q); });
}

// NOLINTNEXTLINE(readability-function-size): guest.h's C API fixes its six parameters
gaddr openrac_folded_address(
    const uint32_t* places, int count, gaddr caller, uint32_t size, int k, gaddr fallback
) {
    const FoldedQuery q{places, count, caller, size, k};

    // Without the caller's code in main memory, there is nothing to read.
    if (caller_unread(q)) {
        return fallback;
    }

    const int overlay = loaded_overlay();
    thread_local AnswerCache<kCallSlotBits, int, gaddr, std::uint32_t, int, int, gaddr> answers;

    return answers.remember({overlay, caller, places[0], count, k, fallback}, [&] {
        return folded_address(q, fallback);
    });
}

const char* openrac_guest_function_name(gaddr address) {
    const Entry* e = find(address);

    return e == nullptr ? nullptr : e->name;
}

openrac_host_fn openrac_guest_function_named(const char* name) {
    // A null name finds nothing.
    if (name == nullptr) {
        return nullptr;
    }

    std::string_view want(name);

    // The C side may name it with the port's prefix; the table has the game's name.
    if (want.starts_with("game_")) {
        want.remove_prefix(5);
    }

    // Returns the function of `table` named `want`, else null.
    auto search = [&](const Table& table) -> openrac_host_fn {
        // The table is keyed by address, so search it all.
        for (const auto& [address, e] : table) {
            // An entry may have no name.
            if (e.name != nullptr && want == e.name) {
                return e.fn;
            }
        }

        return nullptr;
    };

    // The executable's functions come first, then each level's.
    if (openrac_host_fn fn = search(g_functions.exe)) {
        return fn;
    }

    // Then each level's, in overlay order.
    for (const auto& [overlay, table] : g_functions.overlays) {
        // The first level that has the name wins.
        if (openrac_host_fn fn = search(table)) {
            return fn;
        }
    }

    return nullptr;
}

void openrac_guest_missing(const char* name) {
    {
        const std::scoped_lock hold(g_missing.lock);

        // Only the first call to a function is reported; later ones are counted.
        if (g_missing.calls[name]++ != 0) {
            return;
        }
    }

    // OPENRAC_TRACE_MISSING: the host stack of the first call to each function without C.
    if (openrac::env::flag(openrac::env::Var::TraceMissing)) {
        void* frames[16];

        warn("first call to {}:", name);
#if defined(_WIN32)
        const auto count = CaptureStackBackTrace(0, 16, frames, nullptr);

        // Print each frame's address; Windows has no symbols without the debugger's library.
        for (unsigned i = 0; i < count; ++i) {
            std::fprintf(stderr, "%p\n", frames[i]);
        }
#else
        const int count = backtrace(frames, 16);

        backtrace_symbols_fd(frames, count, 2);
#endif
    }

    // A run told to stop on missing C stops at the first call to one.
    if (g_missing.stop) {
        error("the game called {}, which has no C in the port yet; stopping here", name);
        std::exit(2);
    }

    warn("{} has no C in the port yet; it does nothing", name);

    // [verbose log] Who called it first.
    if (openrac::log::verbose_on()) {
        // Name the first four translated callers.
        for (int depth = 0; depth < 4; ++depth) {
            char who[256];

            openrac_host_caller(depth, who, sizeof(who));
            openrac::log::verbose("  from {}", who);
        }
    }
}

unsigned long openrac_guest_missing_calls(unsigned* functions) {
    const std::scoped_lock hold(g_missing.lock);
    unsigned long calls = 0;

    // Add up each function's calls.
    for (const auto& [name, count] : g_missing.calls) {
        calls += missing_count(name, count);
    }

    // The caller may not want the count of functions.
    if (functions != nullptr) {
        *functions = static_cast<unsigned>(g_missing.calls.size());
    }

    return calls;
}

const char* openrac_guest_missing_at(unsigned index, unsigned long* calls) {
    const std::scoped_lock hold(g_missing.lock);

    // An index past the list has no function.
    if (index >= g_missing.calls.size()) {
        return nullptr;
    }

    auto it = g_missing.calls.begin();

    std::advance(it, index);

    // The caller may not want the call count.
    if (calls != nullptr) {
        *calls = missing_count(it->first, it->second);
    }

    return it->first.c_str();  // a map's keys do not move
}

void openrac_guest_reach_first(openrac_reach_site* site) {
    // A stub is a site of any kind but zero-args: a function without C.
    const bool stub = site->kind != nullptr && std::strcmp(site->kind, "zero-args") != 0;

    {
        const std::scoped_lock hold(g_missing.lock);
        site->next = g_missing.reached;
        g_missing.reached = site;

        // A stub's later calls are counted on its site; note it so missing_count adds them.
        if (stub) {
            g_missing.stub_sites.emplace(site->name, site);
        }
    }

    // The first call to a stub is reported as missing C, once.
    if (stub) {
        openrac_guest_missing(site->name);  // logged, counted once, the stop on missing
    }
}

}  // extern "C"

namespace {

// Starts the next entry of the reach file's list in `f`; `first` says whether it is the list's
// first, and is false after.
void begin_entry(std::FILE* f, bool& first) {
    std::fputs(first ? "\n  {\"name\": " : ",\n  {\"name\": ", f);
    first = false;
}

// Writes each reached site of hostgen's C, newest first, then each function C called
// openrac_guest_missing for with no site of hostgen's, to the reach file `f`. The caller holds
// g_missing.lock; `first` is begin_entry's.
void write_missing(std::FILE* f, bool& first) {
    // Each reached site of hostgen's C, newest first.
    for (const openrac_reach_site* s = g_missing.reached; s != nullptr; s = s->next) {
        begin_entry(f, first);
        json_string(f, s->name);
        std::fputs(", \"kind\": ", f);
        json_string(f, s->kind);

        // Only some sites carry a detail.
        if (s->detail != nullptr) {
            std::fputs(", \"detail\": ", f);
            json_string(f, s->detail);
        }

        std::fprintf(f, ", \"calls\": %lu}", s->calls);
    }

    // Hand C's own calls to openrac_guest_missing, with no site of hostgen's.
    for (const auto& [name, count] : g_missing.calls) {
        // A stub's calls were written with its site above.
        if (g_missing.stub_sites.count(name) != 0) {
            continue;
        }

        begin_entry(f, first);
        json_string(f, name.c_str());
        std::fprintf(f, ", \"kind\": \"missing\", \"calls\": %lu}", count);
    }
}

// Writes each unknown code address the game called to the reach file `f`; `first` is
// begin_entry's.
void write_unknown_calls(std::FILE* f, bool& first) {
    const std::scoped_lock unknown(g_unknown.lock);

    // Each unknown code address the game called.
    for (const auto& [address, calls] : g_unknown.calls) {
        begin_entry(f, first);
        std::fprintf(f, "\"0x%08X\", \"kind\": \"unknown-call\", \"calls\": %d}", address, calls);
    }
}

// Writes the list of accesses to memory that is not there (OPENRAC_SOFT_FAULTS) to the reach file
// `f`, after closing the list of sites.
void write_soft_faults(std::FILE* f) {
    // Accesses to memory that is not there (OPENRAC_SOFT_FAULTS).
    std::fputs("\n], \"faults\": [", f);
    bool first = true;

    // Then each soft fault, until soft_fault_at runs out.
    for (unsigned i = 0;; ++i) {
        const openrac::runtime::SoftFault* fault = openrac::runtime::soft_fault_at(i);

        // No more faults.
        if (fault == nullptr) {
            break;
        }

        std::fprintf(
            f,
            "%s\n  {\"page\": \"0x%08X\", \"write\": %s, \"name\": ",
            first ? "" : ",",
            fault->page,
            fault->write ? "true" : "false"
        );
        first = false;
        json_string(f, fault->function != nullptr ? fault->function : "(unnamed)");
        std::fprintf(f, ", \"hits\": %lu}", fault->hits);
    }
}

// Moves the whole report `part` over `path`; returns 1 when it moved, else 0.
int replace_report(const std::string& part, const char* path) {
#if defined(_WIN32)
    // The Windows CRT's rename refuses an existing destination. Replace it in one operation, so a
    // failed move keeps the last whole report.
    return MoveFileExA(part.c_str(), path, MOVEFILE_REPLACE_EXISTING) != 0 ? 1 : 0;
#else
    return std::rename(part.c_str(), path) == 0 ? 1 : 0;
#endif
}

}  // namespace

extern "C" {

int openrac_guest_write_reach(const char* path, const char* game, long frames) {
    // Written beside and moved in place: a run stopped half way through leaves the last whole one.
    const std::string part = std::string(path) + ".part";
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): fclose below closes it on every path
    std::FILE* f = std::fopen(part.c_str(), "w");

    // No file, no report; the last one stays.
    if (f == nullptr) {
        return 0;
    }

    const std::scoped_lock hold(g_missing.lock);

    std::fputs("{\"game\": ", f);
    json_string(f, game);
    std::fprintf(f, ", \"frames\": %ld, \"sites\": [", frames);
    bool first = true;

    write_missing(f, first);
    write_unknown_calls(f, first);
    write_soft_faults(f);
    std::fputs("\n]}\n", f);
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): the fopen above's file, closed once here
    const bool ok = std::fclose(f) == 0;

    // A report not written whole is not moved over the last one.
    if (!ok) {
        return 0;
    }

    return replace_report(part, path);
}

void openrac_guest_stop_on_missing(int stop) {
    g_missing.stop = stop != 0;
}

void openrac_host_caller(int depth, char* text, size_t size) {
    // No room for even the terminator.
    if (size == 0) {
        return;
    }

    std::snprintf(text, size, "?");
    void* frames[16];

    // backtrace's buffer holds 16 frames, two of them this function and its caller.
    if (depth < 0 || depth > 13) {
        return;
    }

    // Frame 0 is this function, 1 its caller, 2 who called that (depth 0).
    const int want = depth + 2;
#if defined(_WIN32)
    // The stack is not that deep.
    if (CaptureStackBackTrace(static_cast<DWORD>(want), 1, frames, nullptr) != 1) {
        return;
    }

    // Symbols need the debugger's library; the module and the offset in it are the same from
    // run to run, and a symbolizer names them with the program's PDB.
    HMODULE module = nullptr;
    char path[MAX_PATH];

    // Name the frame by its module and the offset in it, else by its address.
    if (GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            static_cast<LPCSTR>(frames[0]),
            &module
        ) != 0
        && GetModuleFileNameA(module, path, static_cast<DWORD>(sizeof(path))) != 0) {
        const char* file = std::strrchr(path, '\\');

        const auto offset = static_cast<std::size_t>(
            static_cast<const char*>(frames[0]) - reinterpret_cast<const char*>(module)
        );
        std::snprintf(text, size, "%s+%#zx", file != nullptr ? file + 1 : path, offset);
    } else {
        std::snprintf(text, size, "%p", frames[0]);
    }
#else
    // The stack is not that deep.
    if (backtrace(frames, want + 1) <= want) {
        return;
    }

    char** names = backtrace_symbols(frames + want, 1);

    // Without symbols the text stays "?".
    if (names != nullptr) {
        std::snprintf(text, size, "%s", names[0]);
        // backtrace_symbols' array is malloc'd for its caller to free.
        // NOLINTNEXTLINE(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory): libc's array
        std::free(static_cast<void*>(names));
    }
#endif
}

void openrac_guest_set_overlay_source(int (*current)(void)) {
    g_functions.overlay_source = current;
}

void openrac_guest_report_missing(void) {
    const std::scoped_lock hold(g_missing.lock);

    // Nothing to report.
    if (g_missing.calls.empty()) {
        return;
    }

    std::vector<std::pair<std::string, unsigned long>> calls;

    calls.reserve(g_missing.calls.size());

    // Most called first.
    for (const auto& [name, count] : g_missing.calls) {
        calls.emplace_back(name, missing_count(name, count));
    }

    std::sort(calls.begin(), calls.end(), [](const auto& a, const auto& b) {
        return a.second > b.second;
    });
    warn("{} functions without C were called:", calls.size());

    // One line per function: its calls, then its name.
    for (const auto& [name, count] : calls) {
        warn("  {:>8}  {}", count, name);
    }
}

}  // extern "C"

// ---- Per-level relocation (guest.h) ----

namespace {

// The map from the executable's addresses to one level program's copies of them, built from the
// pairs of places the two programs' code shows.
struct LevelMap {
    std::vector<std::pair<gaddr, std::int32_t>> data;  // executable address, delta; sorted
    std::unordered_map<gaddr, gaddr> code;             // executable function -> level copy
    std::unordered_map<gaddr, gaddr> searched;         // found by search_pair (0: none)
};

// A piece of a level's program as the disc has it: where it loads and its bytes.
struct Chunk {
    gaddr base;
    std::vector<std::uint8_t> bytes;
};

// How the addresses of one program move in another: the executable's in each level's, and each
// level's in the others'. The game's thread sets the settings (the members down to
// `program_source`) and adds the level programs; any thread that runs translated code looks
// addresses up and fills the maps, under `lock`, which also guards the level programs, the pair
// maps and the level copies that clear_level_programs and add_level_copies change.
struct Relocation {
    // The value $gp holds in every program, set by openrac_guest_set_relocation.
    gaddr gp = 0;
    bool pair_neighbours = false;  // openrac_guest_set_level_range
    // A global formed by an offset from a whole address (a field, a loop's end) gives way to a
    // pair formed from the global's own lui and low half when the two disagree
    // (openrac_guest_set_level_range, Going Commando only: rac1's pairs stay as they were).
    bool direct_pairs_win = false;
    // The executable's code, kept as loaded, and the address it starts at.
    std::vector<std::uint8_t> exe_code;
    gaddr exe_base = 0;
    // The addresses a level's program can name (openrac_guest_set_level_range).
    gaddr level_low = 0x0015F000u;
    gaddr level_high = 0x00400000u;
    // Loads a level's program into `level_programs` (openrac_guest_set_level_programs).
    void (*program_source)(int level) = nullptr;
    // Guards the maps below and the lookups that fill them.
    std::mutex lock;
    // Each level's map, by overlay.
    std::map<int, LevelMap> level_maps;
    // The level programs loaded so far, by level.
    std::map<int, std::vector<Chunk>> level_programs;
    std::map<std::pair<int, int>, LevelMap> pair_maps;  // each pair of levels' map, (from, loaded)
    std::vector<openrac_level_copy> level_copies;       // openrac_guest_add_level_copies
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): guest.h's C API
Relocation g_relocation;

// Returns the overlay loaded now, updating g_functions.overlay from g_functions.overlay_source
// when there is one.
int current_overlay() {
    // The loader knows the overlay loaded now better than the last openrac_guest_set_overlay.
    if (g_functions.overlay_source != nullptr) {
        g_functions.overlay = g_functions.overlay_source();
    }

    return g_functions.overlay;
}

// Returns the word at `at` of the executable's code as loaded; 0 outside it.
std::uint32_t exe_word(gaddr at) {
    std::uint32_t w = 0;

    // Outside the executable's code there is no word to read.
    if (at >= g_relocation.exe_base
        && at + 4 <= g_relocation.exe_base + g_relocation.exe_code.size()) {
        std::memcpy(&w, g_relocation.exe_code.data() + (at - g_relocation.exe_base), 4);
    }

    return w;
}

// Returns the word at `at` of the copies' program: g_this_thread.copies_reader's, else memory's.
std::uint32_t game_word(gaddr at) {
    return g_this_thread.copies_reader != nullptr ? g_this_thread.copies_reader(at) : code_word(at);
}

// Returns the word at `at` of the program of level g_this_thread.copies_level, read from the disc;
// the word in memory when that program does not hold `at`.
std::uint32_t level_copy_word(gaddr at);

// While it lives, a pair map's copies are read from `level`'s own program (from the disc) when that
// level is not the one in memory, so a map of an imported class's level pairs its own code. Puts
// back the reader it found when it goes. Not copyable.
struct CopiesFrom {
    std::uint32_t (*was)(gaddr);
    int was_level;

    // Swaps in `level`'s reader, keeping the one it replaces.
    explicit CopiesFrom(int level)
        : was(g_this_thread.copies_reader),
          was_level(g_this_thread.copies_level) {
        // The executable and the loaded level are read from memory as they are.
        if (level != OPENRAC_OVERLAY_EXE && level != current_overlay()) {
            g_this_thread.copies_level = level;
            g_this_thread.copies_reader = level_copy_word;
        }
    }

    ~CopiesFrom() {
        g_this_thread.copies_reader = was;
        g_this_thread.copies_level = was_level;
    }

    CopiesFrom(const CopiesFrom&) = delete;
    CopiesFrom& operator=(const CopiesFrom&) = delete;
};

// Reads the word at `at` of program `program`'s code.
using WordReader = std::uint32_t (*)(int program, gaddr at);

// The general register an EE instruction writes, or 0 (none, or $zero).
// Returns the general register the EE instruction `w` writes, or 0 (none, or $zero).
std::uint32_t writes_gpr(std::uint32_t w) {
    const std::uint32_t op = w >> 26;
    const std::uint32_t rs = (w >> 21) & 31;
    const std::uint32_t rt = (w >> 16) & 31;
    const std::uint32_t rd = (w >> 11) & 31;

    // special (op 0) and mmi (op 0x1C) write rd.
    if (op == 0x00 || op == 0x1C) {
        return rd;  // special and mmi (jr and the like have rd 0)
    }

    // jal and the linking regimm branches write ra (31).
    if (op == 0x03 || (op == 0x01 && (rt & 0x10) != 0)) {
        return 31;  // jal, bltzal and the like
    }

    // Immediates, lui and the loads write rt.
    if ((op >= 0x08 && op <= 0x0F) || (op >= 0x18 && op <= 0x1B) || op == 0x1E
        || (op >= 0x20 && op <= 0x27) || op == 0x37) {
        return rt;  // immediates, lui, the loads
    }

    // Moves from coprocessors 0, 1 and 2 write rt.
    if (op >= 0x10 && op <= 0x12 && rs <= 2) {
        return rt;  // mfc0, mfc1, cfc1, qmfc2, cfc2
    }

    return 0;
}

// Reads the executable's code as a WordReader; the program number is not used.
std::uint32_t exe_reader(int, gaddr at) {
    return exe_word(at);
}

// The addresses whose pair came from an offset added to a whole address in a register (the high
// half and the low half already joined) rather than from the address's own lui and low half or $gp
// (pair_code's `derived`, Going Commando only: g_relocation.direct_pairs_win). Such a pair is
// right for a field, but not for an address past the end of a block, which another program can
// follow with other data. Going Commando's executable has the 300 particle records at 0x0022C9A0
// and the debris slots right after them at 0x00232760, where Oozla has its fade list (0x002502C0)
// between the two: the particle loop's end pointer (base + 0x5DC0) pairs 0x00232760 with the fade
// list, and the debris C (func_0032ABC0) would write its slots over it (seen in game code:
// func_00329488). A pair formed from the address's own halves replaces a derived one that
// disagrees.
using Derived = std::unordered_set<gaddr>;

// The program pair_code reads a function's reference code from, and the globals it pairs.
struct PairSource {
    WordReader reference;  // Reads the reference program's code.
    int program;           // The program `reference` reads.
    gaddr low;             // The lowest global address paired.
    gaddr high;            // Past the highest global address paired.
};

// One function's code in the reference program and its copy, as pair_code pairs them.
struct PairPiece {
    gaddr exe;           // The function in the reference program.
    gaddr level;         // Its copy, read with game_word.
    std::uint32_t size;  // The bytes to pair.
    std::uint32_t own =
        UINT32_MAX;  // The piece's own bytes, the rest its next pieces' (pair_code).
};

// What pair_code knows of each general register, in the reference code and in the copy.
struct Registers {
    std::array<std::uint32_t, 32> ve{};      // Its value in the reference code, while known.
    std::array<std::uint32_t, 32> vl{};      // Its value in the copy, while known.
    std::array<std::uint32_t, 32> origin{};  // Where a known value's high half was formed.
    std::array<bool, 32> known{};            // The value is known.
    std::array<bool, 32> whole{};  // A known value is a whole address (an add completed it).
};

// The kinds of instruction that name an address, by opcode.
struct Access {
    bool load;   // The loads, with lq and ld.
    bool store;  // The stores, with sq and sd.
    bool fpu;    // lwc1, swc1: an address, no GPR written.
    bool add;    // addiu, daddiu, ori.
};

// Returns which kinds of address-naming instruction the opcode `op` is.
Access access_of(std::uint32_t op) {
    return Access{
        (op >= 0x20 && op <= 0x27) || op == 0x37 || op == 0x1E,
        (op >= 0x28 && op <= 0x2F) || op == 0x3F || op == 0x1F,
        op == 0x31 || op == 0x39,
        op == 0x09 || op == 0x19 || op == 0x0D,
    };
}

// The address an instruction names, in the reference code and in the copy.
struct Operand {
    std::uint32_t ae = 0;      // The address in the reference code.
    std::uint32_t al = 0;      // The address in the copy.
    std::uint32_t formed = 0;  // Where its high half was formed.
    bool have = false;         // The instruction names an address.
    bool offset = false;       // It is an offset from a whole address (Derived).
};

// pair_code's walk: both codes read in step, one instruction at a time, each register's value
// followed. Used once, by one thread.
class CodePairer {
public:
    // Readies a walk of `piece`, read from `source`, adding its pairs to `out` and, when
    // `derived` is given, the derived ones to it. All four outlive the walker.
    CodePairer(
        const PairSource& source,
        const PairPiece& piece,
        std::map<gaddr, std::int32_t>& out,
        Derived* derived
    )
        : m_source(source),
          m_piece(piece),
          m_out(out),
          m_derived(derived) {}

    // Reads both codes in step, one instruction at a time, until they differ or the piece ends.
    void run() {
        // Each instruction of the piece.
        for (std::uint32_t i = 0; i + 4 <= m_piece.size; i += 4) {
            settle(i);
            const std::uint32_t we = m_source.reference(m_source.program, m_piece.exe + i);
            const std::uint32_t wl = game_word(m_piece.level + i);
            const std::uint32_t op = we >> 26;

            // Different opcodes: not the same code any more (the copy ends, or another function).
            if (op != (wl >> 26)) {
                break;  // not the same code any more (the copy ends, or another function)
            }

            note_branch(we, i);

            // lui sets a register's upper half: a new known value, formed here.
            if (op == 0x0F) {
                note_lui(we, wl, i);
                continue;
            }

            const Access access = access_of(op);
            const Operand operand = operand_of(we, wl, i, access);

            follow(we, access, operand, i);

            // No address here, or one formed past the code this piece owns (`own`).
            if (!operand.have || (i >= m_piece.own && operand.formed >= m_piece.own)) {
                continue;
            }

            record(operand, i);
        }
    }

private:
    // Forgets each register a call may change; called at the instruction after a call's delay
    // slot.
    void forget_call() {
        // Each register a call may change is forgotten.
        for (std::size_t r = 1; r < 32; ++r) {
            // s0 to s7, gp, sp and fp are callee-saved.
            if (!((r >= 16 && r <= 23) || r == 28 || r == 29 || r == 30)) {
                m_regs.known[r] = false;
            }
        }
    }

    // Brings in what the instructions before `i` left for it: a call's forgotten registers, a
    // branch's registers for its target, a branch-likely's annulled slot, a branch target's
    // registers.
    void settle(std::uint32_t i) {
        // The call's delay slot has run: the registers it does not save are gone.
        if (m_call && i == m_call_slot + 4) {
            forget_call();
            m_call = false;
        }

        // The branch's delay slot has run: its target gets the registers as they are now.
        if (m_pending && i == m_pending_from + 8) {
            m_at_target[m_pending_target] = m_regs;
            m_pending = false;
        }

        // A branch-likely's annulled slot: the code after it gets the registers from before it.
        if (m_likely && i == m_likely_from + 8) {
            m_regs = m_annulled;
            m_likely = false;
        }

        // A branch target: the registers known on the branch's way in are known here too.
        if (auto t = m_at_target.find(i); t != m_at_target.end()) {
            // Copy each register known at the branch.
            for (std::size_t r = 0; r < 32; ++r) {
                // Only registers known at the branch are set.
                if (t->second.known[r]) {
                    m_regs.ve[r] = t->second.ve[r];
                    m_regs.vl[r] = t->second.vl[r];
                    m_regs.origin[r] = t->second.origin[r];
                    m_regs.known[r] = true;
                    m_regs.whole[r] = t->second.whole[r];
                }
            }
        }
    }

    // Notes the branch `we` at `i`, if it is one: its target gets the registers, and a likely
    // form's annulled slot the ones from before it.
    void note_branch(std::uint32_t we, std::uint32_t i) {
        const std::uint32_t op = we >> 26;

        // beq to bgtz, their likely forms, regimm (bltz and the like) and the FPU's bc1.
        const bool branch = (op >= 0x04 && op <= 0x07) || (op >= 0x14 && op <= 0x17) || op == 0x01
                            || (op == 0x11 && ((we >> 21) & 31) == 8);

        // Only a branch hands its registers on to its target.
        if (!branch) {
            return;
        }

        // The target, from the 16-bit word offset after the delay slot.
        const std::int32_t offset = static_cast<std::int16_t>(we & 0xFFFF);

        const std::int64_t target =
            static_cast<std::int64_t>(i) + 4 + static_cast<std::int64_t>(offset) * 4;

        // Only a forward target inside the code is reached in this pass.
        if (target > static_cast<std::int64_t>(i) + 4
            && target < static_cast<std::int64_t>(m_piece.size)) {
            m_pending = true;
            m_pending_from = i;
            m_pending_target = static_cast<std::uint32_t>(target);
        }

        const std::uint32_t bt = (we >> 16) & 31;

        // The likely forms: beql to bgtzl, bltzl and its kin, bc1fl and bc1tl.
        if ((op >= 0x14 && op <= 0x17) || (op == 0x01 && (bt & 0x0E) == 0x02)
            || (op == 0x11 && (bt & 2) != 0)) {
            m_annulled = m_regs;
            m_likely_from = i;
            m_likely = true;
        }
    }

    // Notes the lui `we` (`wl` in the copy) at `i`: a new known value, formed here.
    void note_lui(std::uint32_t we, std::uint32_t wl, std::uint32_t i) {
        const std::uint32_t rt = (we >> 16) & 31;

        m_regs.ve[rt] = (we & 0xFFFF) << 16;
        m_regs.vl[rt] = (wl & 0xFFFF) << 16;
        m_regs.origin[rt] = i;
        m_regs.known[rt] = true;
        m_regs.whole[rt] = false;
    }

    // Returns the address the instruction `we` (`wl` in the copy) at `i` names, of the kind
    // `access` says, if it names one.
    [[nodiscard]] Operand operand_of(
        std::uint32_t we, std::uint32_t wl, std::uint32_t i, const Access& access
    ) const {
        const std::uint32_t op = we >> 26;
        const std::uint32_t rs = (we >> 21) & 31;
        // Each code's 16-bit offset sign-extended.
        const std::int32_t se = static_cast<std::int16_t>(we & 0xFFFF);
        const std::int32_t sl = static_cast<std::int16_t>(wl & 0xFFFF);
        const bool names = access.load || access.store || access.fpu || access.add;
        Operand o;

        o.formed = i;

        // An access through $gp, while it is the global pointer, names a global.
        if (names && rs == 28 && m_gp_global && g_relocation.gp != 0) {
            o.ae = g_relocation.gp + se;
            o.al = g_relocation.gp + sl;
            o.have = true;
        } else if (names && m_regs.known[rs]) {
            // Or through a register that holds a known value.
            o.ae = op == 0x0D ? (m_regs.ve[rs] | (we & 0xFFFF)) : m_regs.ve[rs] + se;
            o.al = op == 0x0D ? (m_regs.vl[rs] | (wl & 0xFFFF)) : m_regs.vl[rs] + sl;
            o.formed = m_regs.origin[rs];
            o.have = true;
            o.offset = m_regs.whole[rs];
        }

        return o;
    }

    // Follows each register's value through what the instruction `we` at `i` writes: it is no
    // longer a known value (unless it is the address `operand` formed by addiu/ori); a call
    // leaves only the callee-saved registers.
    void follow(std::uint32_t we, const Access& access, const Operand& operand, std::uint32_t i) {
        const std::uint32_t op = we >> 26;
        const std::uint32_t rs = (we >> 21) & 31;
        const std::uint32_t rt = (we >> 16) & 31;
        const std::uint32_t funct = we & 0x3F;
        const std::uint32_t rd = (we >> 11) & 31;

        // Code that writes $gp uses it as a work register from then on.
        if (writes_gpr(we) == 28) {
            m_gp_global = false;
        }

        // Follow each register's value through what the instruction writes.
        if (op == 0x00 && (funct == 0x21 || funct == 0x25 || funct == 0x2D) && rt == 0 && rd != 0) {
            // A move (addu, or, daddu with $zero): the value goes along.
            m_regs.ve[rd] = m_regs.ve[rs];
            m_regs.vl[rd] = m_regs.vl[rs];
            m_regs.origin[rd] = m_regs.origin[rs];
            m_regs.known[rd] = m_regs.known[rs];
            m_regs.whole[rd] = m_regs.whole[rs];
        } else if (op == 0x00 || op == 0x1C) {
            // Other special and mmi results are no known value; jalr is a call.
            m_regs.known[rd] = false;

            // jalr calls as jal does.
            if (op == 0x00 && funct == 0x09) {
                m_call = true;
                m_call_slot = i + 4;
            }
        } else if (op == 0x03) {
            // jal: the registers are forgotten after its delay slot.
            m_call = true;
            m_call_slot = i + 4;
        } else if (access.add) {
            // addiu, daddiu and ori: the result is known when the address was.
            m_regs.known[rt] = operand.have;
            m_regs.whole[rt] = operand.have;

            // An add of a known value forms a whole address.
            if (operand.have) {
                m_regs.ve[rt] = operand.ae;
                m_regs.vl[rt] = operand.al;
                m_regs.origin[rt] = operand.formed;
            }
        } else if (access.load || (op >= 0x08 && op <= 0x0E) || op == 0x18) {
            // Other immediates and the loads leave no known value.
            m_regs.known[rt] = false;
        }
    }

    // Adds the pair of `operand`, named at `i`, to the pairs, when it is in the range asked for.
    void record(const Operand& operand, std::uint32_t i) {
        // Only an address in the range asked for is a pair.
        if (operand.ae - m_source.low >= m_source.high - m_source.low) {
            return;
        }

        const auto delta = static_cast<std::int32_t>(operand.al - operand.ae);

        // The first pair of an address stays.
        const auto [pair, added] = m_out.emplace(operand.ae, delta);

        // Going Commando keeps the derived pairs apart.
        if (m_derived != nullptr) {
            // A derived pair is noted; a pair of the address's own halves replaces a derived
            // one.
            if (added && operand.offset) {
                m_derived->insert(operand.ae);
            } else if (!added && !operand.offset && pair->second != delta
                       && m_derived->erase(operand.ae) != 0) {
                pair->second = delta;  // its own halves: the derived pair gives way
                return;
            }
        }

        // OPENRAC_TRACE_RELOCATION: two functions the catalogue calls copies disagree on a
        // global.
        if (!added && pair->second != delta
            && openrac::env::flag(openrac::env::Var::TraceRelocation)) {
            warn(
                "{:#x} pairs to {:#x} and to {:#x} (at {:#x})",
                operand.ae,
                operand.ae + pair->second,
                operand.al,
                m_piece.level + i
            );
        }
    }

    const PairSource& m_source;            // The reference program and the range paired.
    const PairPiece& m_piece;              // The code and its copy.
    std::map<gaddr, std::int32_t>& m_out;  // The pairs found.
    Derived* m_derived;                    // The derived pairs, when they are kept apart.
    Registers m_regs;                      // Each register as the walk has it now.
    // A branch's target gets the registers as the branch leaves them (after its delay slot), so a
    // value formed in a delay slot (lui in a branch-likely's slot, the addiu at the target) pairs.
    // The registers each branch target gets, by offset; the branch waiting for its delay slot.
    std::map<std::uint32_t, Registers> m_at_target;
    std::uint32_t m_pending_from = 0;
    std::uint32_t m_pending_target = 0;
    bool m_pending = false;
    // A call leaves only the callee-saved registers, but its delay slot runs before it: the
    // compiler often forms an argument's address there (jal f; addiu $a1, $a1, %lo(x)), so the
    // registers are forgotten after the slot, not at the jal.
    std::uint32_t m_call_slot = 0;
    bool m_call = false;
    // A branch-likely's delay slot runs only when the branch is taken: the code after the slot is
    // reached with the registers as they were before it. Going Commando's func_L00_0032A258 (beql
    // $v0, $zero, ...; lui $v0, %hi(D_001AA380)) goes on to use $v0 as a call's result (sw $s7,
    // 0x64($v0)), not as the lui formed it (seen in game code: func_L00_0032A258).
    Registers m_annulled;
    std::uint32_t m_likely_from = 0;
    bool m_likely = false;
    // $gp is the global pointer until the code writes it: Going Commando's collision code uses it
    // as a work register (sq $zero, -0x10($gp)), which is no global (seen in game code:
    // func_00274D90).
    bool m_gp_global = true;
};

// Pairs the address operands of a function's code (at `piece.exe` in `source.program`, read with
// `source.reference`) and its copy (at `piece.level`, read with game_word), over `piece.size`
// bytes: known register values (lui, then addiu or ori), loads and stores through them or through
// $gp. The two codes are the same instructions apart from addresses, so every pair computed in
// step is a correspondence.
//
// Adds each address in [`source.low`, `source.high`) to `out` with the copy's offset from it; the
// first pair of an address stays, except as `derived` says. Past the first `piece.own` bytes (a
// piece's code run on into the next pieces, piece_bytes) only an address whose high half was
// formed before them is paired: the later pieces pair the rest at their own places. `derived`,
// when given, gets the addresses paired by an offset from a whole address (Derived).
void pair_code(
    const PairSource& source,
    const PairPiece& piece,
    std::map<gaddr, std::int32_t>& out,
    Derived* derived = nullptr
) {
    CodePairer(source, piece, out, derived).run();
}

// The functions of a program in address order: a function's code is up to the next one.
using Functions = std::vector<std::pair<gaddr, openrac_host_fn>>;

std::uint32_t piece_size(const Functions& fns, std::size_t k) {
    return k + 1 < fns.size() ? std::min<std::uint32_t>(fns[k + 1].first - fns[k].first, 0x8000)
                              : 0x400;
}

// Returns true when `w` is jr, j, b (beq or bgez on $zero) or eret: the code after it (and its
// delay slot) is not reached from it.
bool jumps_away(std::uint32_t w) {
    const std::uint32_t op = w >> 26;

    // jr; j; beq $zero, $zero; bgez $zero; eret.
    return (op == 0x00 && (w & 0x3F) == 0x08) || op == 0x02
           || (op == 0x04 && ((w >> 16) & 0x3FF) == 0)
           || (op == 0x01 && ((w >> 16) & 0x3FF) == 0x01) || w == 0x42000018u;
}

// Returns the bytes to pair for fns[k] and how many of them are its own. `reader` reads `program`'s
// code. A function whose code runs on into the next one (it does not end in a jump and its delay
// slot, then nops) is one the catalogue cut where a branch or a table gave the next address a start
// (games/rac1's config/overlays/joined.tsv), so its registers go on into the pieces after it.
// rac1's pulse channels' update forms the high half of its table D_L00_00166100 in its first piece
// and adds the low half in the third (seen in game code: func_L00_001EAD88).
std::pair<std::uint32_t, std::uint32_t> piece_bytes(
    WordReader reader, int program, const Functions& fns, std::size_t k
) {
    const std::uint32_t own = piece_size(fns, k);
    std::uint32_t size = own;

    // Take in the next pieces while this one runs on into them, to 32 KiB at most.
    for (std::size_t j = k; j + 1 < fns.size() && size < 0x8000; ++j) {
        const std::uint32_t piece = piece_size(fns, j);
        std::uint32_t last = piece / 4;

        // Step back over the nops after the piece's end.
        while (last > 0 && reader(program, fns[j].first + 4 * (last - 1)) == 0) {
            --last;  // nops after the end
        }

        // A piece that ends in a jump (or its delay slot before nops) is where the code ends.
        if (last == 0 || jumps_away(reader(program, fns[j].first + 4 * (last - 1)))
            || (last >= 2 && jumps_away(reader(program, fns[j].first + 4 * (last - 2))))) {
            break;
        }

        size = std::min<std::uint32_t>(size + piece_size(fns, j + 1), 0x8000);
    }

    return {size, own};
}

// Returns `w` with its address fields cleared (the immediates of lui, addiu, ori, the loads and
// stores; the targets of j and jal), for comparing the same code in two programs.
std::uint32_t without_addresses(std::uint32_t w) {
    const std::uint32_t op = w >> 26;

    // lui, addiu, ori, daddiu and the loads and stores: the 16-bit immediate.
    if (op == 0x0F || op == 0x09 || op == 0x0D || op == 0x19 || (op >= 0x20 && op <= 0x2F)
        || op == 0x31 || op == 0x39 || op == 0x37 || op == 0x3F || op == 0x1E || op == 0x1F) {
        return w & 0xFFFF0000u;
    }

    // j and jal: the 26-bit target.
    if (op == 0x02 || op == 0x03) {
        return w & 0xFC000000u;
    }

    return w;
}

// Each function's places in a program, by its host function.
using CopyPlaces = std::unordered_map<openrac_host_fn, std::vector<gaddr>>;

// Where pair_programs puts what it pairs.
struct PairTargets {
    std::unordered_map<gaddr, gaddr>& code;  // Each code address's copy.
    std::map<gaddr, std::int32_t>& data;     // Each global's offset to its copy, the first kept.
    bool skip_same_place;  // Leave out a code address whose copy is at the same place.
};

// Returns the address a lui `hi` and the instruction `lo` that completes it form: ori puts in the
// low half as it is; the others add it sign-extended.
gaddr formed_address(std::uint32_t hi, std::uint32_t lo) {
    const std::uint32_t upper = (hi & 0xFFFFu) << 16;
    const std::uint32_t imm = lo & 0xFFFFu;

    // ori, or an add.
    if ((lo >> 26) == 0x0D) {
        return upper | imm;
    }

    return upper + static_cast<std::uint32_t>(static_cast<std::int16_t>(imm));
}

// Returns true for the opcodes that take a %lo and complete an address: addiu, ori, and the loads
// and stores (lb .. sw, lwc1, swc1, ld, sd, lq, sq).
bool completes(std::uint32_t op) {
    return op == 0x09 || op == 0x0D || (op >= 0x20 && op <= 0x2B) || op == 0x31 || op == 0x39
           || op == 0x37 || op == 0x3F || op == 0x1E || op == 0x1F;
}

// Pairs the functions of `own` the catalogue has no copy of, where each sits the same distance
// after a neighbour that has one and its instructions, addresses aside, are that neighbour's copy's
// next ones: programs are linked from the same objects, so that is its copy. Going Commando's two
// callback lists (func_0027CE18 and its twin) are in every level and in no row of the catalogue,
// and search_pair finds each twice (seen in game code: func_0027CE18). The parameters are
// pair_programs'.
void pair_neighbours(
    const PairSource& source,
    const Functions& own,
    const CopyPlaces& copies,
    const PairTargets& targets,
    Derived* derived
) {
    gaddr from = 0;
    gaddr to = 0;

    // Walk the functions in address order, keeping the last one with one copy as the anchor.
    for (std::size_t k = 0; k < own.size(); ++k) {
        const gaddr at = own[k].first;

        // A function with copies is paired by pair_programs; with one copy it is the new anchor.
        if (auto copy = copies.find(own[k].second); copy != copies.end()) {
            // Only a function with one copy is a sure anchor.
            if (copy->second.size() == 1) {
                from = at;
                to = copy->second[0];
            }

            continue;
        }

        // No anchor yet.
        if (from == 0) {
            continue;
        }

        // Where the function would be in the loaded program, as far after its anchor's copy.
        const std::uint32_t size = piece_size(own, k);
        const gaddr place = to + (at - from);

        // Too small to tell, too large to be one function, or not in memory.
        if (size < 16 || size >= 0x8000 || !openrac::runtime::Memory::get().mapped(place, size)) {
            continue;
        }

        bool same = true;

        // Compare the two codes with their addresses cleared.
        for (std::uint32_t i = 0; i < size && same; i += 4) {
            same = without_addresses(source.reference(source.program, at + i))
                   == without_addresses(game_word(place + i));
        }

        // Not the same code: not its copy.
        if (!same) {
            continue;
        }

        // A copy at the same place is no move to note.
        if (!(targets.skip_same_place && place == at)) {
            targets.code.emplace(at, place);
        }

        pair_code(source, PairPiece{at, place, size}, targets.data, derived);
        from = at;
        to = place;
    }
}

// Returns how many of the `size` bytes of own[k] are its own, from piece_bytes' `first`: a piece
// with no copy here pairs nothing, so its bytes are the function's before it (rac2: a level's
// function its C names by address, listed in the middle of an executable one).
std::uint32_t own_bytes(
    const Functions& own,
    const CopyPlaces& copies,
    std::size_t k,
    std::uint32_t size,
    std::uint32_t first
) {
    // Take in each piece after it that has no copy.
    for (std::size_t j = k + 1; j < own.size() && first < size; ++j) {
        const auto next = copies.find(own[j].second);

        // A piece with a copy ends the run.
        if (next != copies.end() && !next->second.empty()) {
            break;
        }

        first = j + 1 < own.size() ? own[j + 1].first - own[k].first : size;
    }

    return first;
}

// Pairs `piece`'s function with each of its copies at `places` (its `level` is not used), and
// adds to `out` only the pairs every copy forms the same way.
void pair_agreed(
    const PairSource& source,
    PairPiece piece,
    const std::vector<gaddr>& places,
    std::map<gaddr, std::int32_t>& out
) {
    // Then keep only the pairs every copy forms the same way.
    std::map<gaddr, std::int32_t> agreed;

    piece.level = places[0];
    pair_code(source, piece, agreed);

    // Pair the other copies and compare.
    for (std::size_t c = 1; c < places.size() && !agreed.empty(); ++c) {
        std::map<gaddr, std::int32_t> other;

        piece.level = places[c];
        pair_code(source, piece, other);

        // Drop each pair this copy does not form the same way.
        for (auto it = agreed.begin(); it != agreed.end();) {
            auto o = other.find(it->first);

            it = o != other.end() && o->second == it->second ? std::next(it) : agreed.erase(it);
        }
    }

    // Keep what every copy agrees on.
    for (const auto& pair : agreed) {
        out.emplace(pair);
    }
}

// Pairs each function of a reference program (`own`: its places and host functions, in address
// order, read with `source.reference` from `source.program`) with its copies in the loaded
// program: code addresses into `targets.code`, globals in [`source.low`, `source.high`) into
// `targets.data` (the first pair of an address kept). `targets.skip_same_place` leaves out a code
// address whose copy is at the same place.
//
// A function the catalogue folded has several copies in one program (rac1: the three text
// measurers, one per font, each on its own glyph table), and only one of them is the reference's:
// paired with the wrong one, every use of its global in the level is that copy's. The copies are
// taken in address order, so the result does not hang on a hash table's order:
// - as many places of the function in the reference as copies: the k-th with the k-th;
// - otherwise, each copy's pairs that every copy agrees on (an address all of them form the same
//   way), and none of the others: those are each copy's own, which another function's pairs or
//   openrac_data_in_copy give; the code address goes to the lowest copy. Each function's code is
//   what piece_bytes gives (its registers run on into the catalogue pieces after it).
void pair_programs(
    const PairSource& source, const Functions& own, CopyPlaces copies, const PairTargets& targets
) {
    // The derived pairs are kept apart only when a pair of the address's own halves wins.
    Derived derived_pairs;
    Derived* derived = g_relocation.direct_pairs_win ? &derived_pairs : nullptr;
    // How many places each function has in the reference, and which of them each is.
    std::unordered_map<openrac_host_fn, std::size_t> own_count;
    std::unordered_map<openrac_host_fn, std::size_t> own_rank;

    // Count each function's places in the reference.
    for (const auto& [address, fn] : own) {
        ++own_count[fn];
    }

    // Take each function's copies in address order.
    // NOLINTNEXTLINE(bugprone-nondeterministic-pointer-iteration-order): each is sorted on its own
    for (auto& [fn, places] : copies) {
        std::sort(places.begin(), places.end());
    }

    // Pair each function in address order.
    for (std::size_t k = 0; k < own.size(); ++k) {
        auto copy = copies.find(own[k].second);
        const std::size_t rank = own_rank[own[k].second]++;

        // No copy of this function in the loaded program.
        if (copy == copies.end() || copy->second.empty()) {
            continue;
        }

        const std::vector<gaddr>& places = copy->second;

        const auto [size, first] = piece_bytes(source.reference, source.program, own, k);
        const gaddr at = own[k].first;
        const PairPiece piece{at, 0, size, own_bytes(own, copies, k, size, first)};
        // One copy, or one per place: the k-th place pairs with the k-th copy. Several copies,
        // fewer places: the code address goes to the lowest copy.
        const bool one_each = places.size() == 1 || places.size() == own_count[own[k].second];
        const gaddr place = places.size() == 1 || !one_each ? places[0] : places[rank];

        // A copy at the same place is no move to note.
        if (!(targets.skip_same_place && place == at)) {
            targets.code.emplace(at, place);
        }

        // One copy to pair with, else only the pairs every copy agrees on.
        if (one_each) {
            pair_code(source, PairPiece{at, place, piece.size, piece.own}, targets.data, derived);
        } else {
            pair_agreed(source, piece, places, targets.data);
        }
    }

    // Going Commando's programs pair the functions left out of the catalogue too.
    if (g_relocation.pair_neighbours) {
        pair_neighbours(source, own, copies, targets, derived);
    }
}

// Returns the functions of `table` in address order.
Functions sorted_functions(const Table& table) {
    Functions fns;

    fns.reserve(table.size());

    // Each function's place.
    for (const auto& [address, entry] : table) {
        fns.emplace_back(address, entry.fn);
    }

    std::sort(fns.begin(), fns.end());

    return fns;
}

// Returns the executable-to-level map of overlay `overlay`, built the first time it is asked for.
LevelMap& level_map(int overlay) {
    auto found = g_relocation.level_maps.find(overlay);

    // Built before.
    if (found != g_relocation.level_maps.end()) {
        return found->second;
    }

    LevelMap& map = g_relocation.level_maps[overlay];
    auto level = g_functions.overlays.find(overlay);

    // An overlay with no functions registered has nothing to pair.
    if (level == g_functions.overlays.end()) {
        return map;
    }

    // The executable's functions in address order, for their sizes.
    const Functions exe = sorted_functions(g_functions.exe);
    CopyPlaces copies;

    // Each level function's places, by host function.
    for (const auto& [address, entry] : level->second) {
        copies[entry.fn].push_back(address);
    }

    std::map<gaddr, std::int32_t> pairs;
    const CopiesFrom reading(overlay);

    pair_programs(
        PairSource{exe_reader, 0, openrac_relocate_low, openrac_relocate_high},
        exe,
        std::move(copies),
        PairTargets{map.code, pairs, true}
    );
    map.data.assign(pairs.begin(), pairs.end());
    info(
        "level program {}: {} functions and {} global addresses relocated",
        overlay,
        map.code.size(),
        map.data.size()
    );

    return map;
}

// ---- Level to level ----
//
// A function several levels' programs carry is written with the addresses of the level its name
// gives (func_L05_...: level 5's). Its globals and the functions whose addresses it takes are
// looked up the same way as an executable function's, by pairing its code in that level's program
// (read from the player's data, through openrac_guest_set_level_programs) with its copy in the
// level loaded.

// Returns level `level`'s program, loading it the first time it is asked for; empty when it cannot
// be loaded.
const std::vector<Chunk>& level_program(int level) {
    auto found = g_relocation.level_programs.find(level);

    // Not loaded yet: ask for it once, and keep an empty one if it cannot be.
    if (found == g_relocation.level_programs.end()) {
        g_relocation.level_programs[level];

        // The game's loader fills g_relocation.level_programs[level].
        if (g_relocation.program_source != nullptr) {
            g_relocation.program_source(level);  // fills g_relocation.level_programs[level]
        }

        found = g_relocation.level_programs.find(level);
    }

    return found->second;
}

// Returns the word at `at` of `chunks`; nothing when no piece holds the whole word.
std::optional<std::uint32_t> chunk_word(const std::vector<Chunk>& chunks, gaddr at) {
    // Find the piece that holds `at`.
    for (const Chunk& c : chunks) {
        // The word must lie wholly inside the piece.
        if (at >= c.base && at + 4 <= c.base + c.bytes.size()) {
            std::uint32_t w = 0;

            std::memcpy(&w, c.bytes.data() + (at - c.base), 4);
            return w;
        }
    }

    return std::nullopt;
}

// Returns the word at `at` of level `level`'s program; 0 outside it.
std::uint32_t level_reader(int level, gaddr at) {
    return chunk_word(level_program(level), at).value_or(0);
}

// Returns the word at `at` of level g_this_thread.copies_level's program, else memory's (declared
// above).
std::uint32_t level_copy_word(gaddr at) {
    const std::optional<std::uint32_t> w =
        chunk_word(level_program(g_this_thread.copies_level), at);

    // The program holds `at`; else memory's word.
    if (w) {
        return *w;
    }

    return code_word(at);
}

// Returns the table of program `loaded`'s functions: the executable's for OPENRAC_OVERLAY_EXE,
// else the level's; null when the level has none registered. With no level loaded, the copies are
// the executable's: a level function the executable also carries (rac1 PAL v1 and NTSC-J: the
// title's card menu), paired at its boot place.
const Table* program_table(int loaded) {
    // The executable's own table.
    if (loaded == OPENRAC_OVERLAY_EXE) {
        return &g_functions.exe;
    }

    auto level = g_functions.overlays.find(loaded);

    return level != g_functions.overlays.end() ? &level->second : nullptr;
}

// Returns the places of each function of level `from` (its table `source`) in level `loaded`'s
// program (its table `copies_table`), with the copies the port translated apart.
CopyPlaces level_copy_places(const Table& source, const Table& copies_table, int from, int loaded) {
    CopyPlaces copies;

    // Each copy's places in the loaded program, by host function.
    for (const auto& [address, entry] : copies_table) {
        copies[entry.fn].push_back(address);
    }

    // The copies the port translated apart, by the source level's function at their source place.
    for (const openrac_level_copy& c : g_relocation.level_copies) {
        // Only copies of this pair of levels.
        if (c.level != loaded || c.from != from) {
            continue;
        }

        auto own_entry = source.find(c.from_address);

        // Pair the copy with the function at its source place, when the source level has one.
        if (own_entry != source.end()) {
            copies[own_entry->second.fn].push_back(c.address);
        }
    }

    return copies;
}

// Logs which function asked first for a level pair map (the place a level's copy of another
// level's code starts running).
void log_first_askers() {
    // Which function asked first: three callers up.
    for (int depth = 1; depth < 4; ++depth) {
        // Formatted as a C string: libc++ formats a whole char array, past its NUL, and
        // openrac_host_caller leaves it as it was when it finds no frame.
        char who[256] = "";

        openrac_host_caller(depth, who, sizeof(who));

        // No frame at this depth.
        if (who[0] != '\0') {
            info("  for {}", static_cast<const char*>(who));
        }
    }
}

// Returns the map from level `from`'s addresses to the copies in level `loaded`'s program (the
// executable's when `loaded` is OPENRAC_OVERLAY_EXE), built the first time it is asked for.
LevelMap& level_pair_map(int from, int loaded) {
    const auto key = std::make_pair(from, loaded);
    auto found = g_relocation.pair_maps.find(key);

    // Built before.
    if (found != g_relocation.pair_maps.end()) {
        return found->second;
    }

    LevelMap& map = g_relocation.pair_maps[key];
    auto source = g_functions.overlays.find(from);
    const Table* loaded_table = program_table(loaded);

    // Without both levels' functions and the source program, there is nothing to pair.
    if (source == g_functions.overlays.end() || loaded_table == nullptr
        || level_program(from).empty()) {
        return map;
    }

    // The source level's functions, in address order.
    const Functions own = sorted_functions(source->second);
    std::map<gaddr, std::int32_t> pairs;
    const CopiesFrom reading(loaded);

    pair_programs(
        PairSource{level_reader, from, g_relocation.level_low, g_relocation.level_high},
        own,
        level_copy_places(source->second, *loaded_table, from, loaded),
        PairTargets{map.code, pairs, false}
    );
    map.data.assign(pairs.begin(), pairs.end());
    info(
        "level program {} for level {}'s functions: {} functions and {} global addresses relocated",
        loaded,
        from,
        map.code.size(),
        map.data.size()
    );
    log_first_askers();

    return map;
}

// Returns `address` moved by the pair at or below it in `map`, when one is within 0x100 bytes (the
// same object); else `address` as it is.
gaddr relocate_by(const LevelMap& map, gaddr address) {
    auto it =
        std::upper_bound(map.data.begin(), map.data.end(), std::make_pair(address, INT32_MAX));

    // No pair near enough below: keep the address.
    if (it == map.data.begin() || address - std::prev(it)->first > 0x100) {
        // OPENRAC_TRACE_RELOCATION: each level address no paired one is near, once.
        if (openrac::env::flag(openrac::env::Var::TraceRelocation)) {
            static std::map<gaddr, bool> told;

            // Say each address once.
            if (!told[address]) {
                told[address] = true;
                warn(
                    "level address {:#x} has no paired address within 0x100 below it; kept", address
                );
            }
        }

        return address;
    }

    --it;

    return address + static_cast<gaddr>(it->second);
}

// Returns the executable's code word `i`, counted from its start.
std::uint32_t exe_code_word(std::size_t i) {
    std::uint32_t w = 0;

    std::memcpy(&w, g_relocation.exe_code.data() + i * 4, 4);
    return w;
}

// Returns true when an instruction in the 11 words after the lui at word `i` of the executable's
// `words` completes `address` from the lui's register.
bool lui_forms(std::size_t i, std::size_t words, gaddr address) {
    const std::uint32_t w = exe_code_word(i);
    const std::uint32_t rt = (w >> 16) & 31;

    // Look in the next 11 words for an instruction that completes `address` from the lui's
    // register.
    for (std::size_t j = i + 1; j < std::min(words, i + 12); ++j) {
        const std::uint32_t u = exe_code_word(j);
        const std::uint32_t op = u >> 26;

        const bool use = op == 0x09 || op == 0x0D || (op >= 0x20 && op <= 0x2F) || op == 0x31
                         || op == 0x39 || op == 0x37 || op == 0x3F || op == 0x1E || op == 0x1F;

        // An addiu, ori, load or store on the lui's register completes an address; ori puts in
        // the low half as it is, the others add it sign-extended.
        if (use && ((u >> 21) & 31) == rt && formed_address(w, u) == address) {
            return true;
        }
    }

    return false;
}

// Where a pattern of code was found in a level's program: the last place, and how many.
struct PatternMatch {
    gaddr found = 0;  // The last place it matched.
    int matches = 0;  // How many places matched; two are as bad as many, so it stops there.
};

// Returns true when the first `length` words of `pattern` (addresses aside) are at word `p` of
// `c`.
bool matches_at(const Chunk& c, std::size_t p, const std::uint32_t* pattern, std::size_t length) {
    // Compare word by word until one differs.
    for (std::size_t k = 0; k < length; ++k) {
        std::uint32_t lw = 0;

        std::memcpy(&lw, c.bytes.data() + (p + k) * 4, 4);

        // A word differs: no match here.
        if (without_addresses(lw) != pattern[k]) {
            return false;
        }
    }

    return true;
}

// Returns where the first `length` words of `pattern` (addresses aside) are in `chunks`.
PatternMatch find_pattern(
    const std::vector<Chunk>& chunks, const std::uint32_t* pattern, std::size_t length
) {
    PatternMatch match;

    // Find the pattern in the level's program; two matches are as bad as many.
    for (const Chunk& c : chunks) {
        const std::size_t n = c.bytes.size() / 4;

        // Try each word of the piece as the pattern's start.
        for (std::size_t p = 0; p + length <= n && match.matches < 2; ++p) {
            // Every word matched.
            if (matches_at(c, p, pattern, length)) {
                match.found = c.base + static_cast<gaddr>(p * 4);
                ++match.matches;
            }
        }
    }

    return match;
}

// Returns where `address` is in the code at `found`, the level's copy of the executable's `length`
// words from word `start`, by pairing the two; nothing when the copy does not form it.
std::optional<gaddr> pair_in_match(
    gaddr address, std::size_t start, std::size_t length, gaddr found
) {
    std::map<gaddr, std::int32_t> pairs;
    const PairSource source{exe_reader, 0, openrac_relocate_low, openrac_relocate_high};

    const PairPiece piece{
        g_relocation.exe_base + static_cast<gaddr>(start * 4),
        found,
        static_cast<std::uint32_t>(length * 4),
    };

    pair_code(source, piece, pairs);

    // The pair of `address` in the matched code is its copy.
    if (auto it = pairs.find(address); it != pairs.end()) {
        return address + static_cast<gaddr>(it->second);
    }

    return std::nullopt;
}

// Returns the level copy of executable address `address` no paired function reaches (code the
// catalogue does not list in the level, such as the hand-written routines): the executable code
// that forms it (a lui and the instruction completing it), found again in overlay `overlay`'s
// program by its instructions, and paired there. 0 when that fails.
gaddr search_pair(gaddr address, int overlay) {
    const auto& chunks = level_program(overlay);
    const std::size_t words = g_relocation.exe_code.size() / 4;

    // Without the level's program or the executable's code, there is nothing to search.
    if (chunks.empty() || words == 0) {
        return 0;
    }

    // The pattern: six words before the lui and 24 in all.
    constexpr std::size_t kBefore = 6;
    constexpr std::size_t kLength = 24;

    // Look at each lui in the executable's code that forms `address`.
    for (std::size_t i = 0; i < words; ++i) {
        // Only lui starts an address, and this one must form `address`.
        if ((exe_code_word(i) >> 26) != 0x0F || !lui_forms(i, words, address)) {
            continue;
        }

        const std::size_t start = i >= kBefore ? i - kBefore : 0;
        const std::size_t length = std::min(kLength, words - start);
        std::array<std::uint32_t, kLength> pattern{};

        // The code around the lui, addresses aside.
        for (std::size_t k = 0; k < length; ++k) {
            pattern[k] = without_addresses(exe_code_word(start + k));
        }

        const PatternMatch match = find_pattern(chunks, pattern.data(), length);

        // OPENRAC_TRACE_RELOCATION: say how many matches each search found.
        if (openrac::env::flag(openrac::env::Var::TraceRelocation)) {
            info(
                "  {:#x}: formed at {:#x} in the executable, {} matches in the level",
                address,
                g_relocation.exe_base + static_cast<gaddr>(i * 4),
                match.matches
            );
        }

        // Only one match is sure to be the same code.
        if (match.matches != 1) {
            continue;
        }

        const std::optional<gaddr> copy = pair_in_match(address, start, length, match.found);

        // The pair of `address` in the matched code is its copy.
        if (copy) {
            return *copy;
        }
    }

    return 0;
}

// Returns where `address` moved in `map`'s level when no pair is near and no code forms it (data
// the game reaches through a pointer, as rac1's pause screens): when the nearest pairs below and
// above it move their addresses by the same amount, the data between them moved as one block, and
// the address with it. 0 otherwise.
gaddr between_pairs(const LevelMap& map, gaddr address) {
    auto above =
        std::upper_bound(map.data.begin(), map.data.end(), std::make_pair(address, INT32_MAX));

    // No pair below or above.
    if (above == map.data.begin() || above == map.data.end()) {
        return 0;
    }

    const auto below = std::prev(above);

    // OPENRAC_TRACE_RELOCATION: show the pairs around the address.
    if (openrac::env::flag(openrac::env::Var::TraceRelocation)) {
        info(
            "  {:#x}: pairs around it {:#x} ({:+#x}) and {:#x} ({:+#x})",
            address,
            below->first,
            below->second,
            above->first,
            above->second
        );
    }

    // The same move on both sides: the block between moved as one.
    return below->second == above->second ? address + static_cast<gaddr>(below->second) : 0;
}

// Returns what openrac_relocate_data() answers for `address` in overlay `overlay`'s program, looked
// up in its tables under the lock.
gaddr relocate_data_slow(gaddr address, int overlay) {
    const std::scoped_lock hold(g_relocation.lock);
    const LevelMap& map = level_map(overlay);

    // A global's own address is what the code names (offsets are added after): exact pairs first;
    // otherwise the nearest pair below it, if close (inside the same object).
    auto it =
        std::upper_bound(map.data.begin(), map.data.end(), std::make_pair(address, INT32_MAX));

    // No pair near enough below: search the code, then the pairs around it, once per address.
    if (it == map.data.begin() || address - std::prev(it)->first > 0x100) {
        LevelMap& found = level_map(overlay);
        auto s = found.searched.find(address);

        // Not searched before.
        if (s == found.searched.end()) {
            gaddr at = search_pair(address, overlay);
            const char* how = "found by its code";

            // No code forms it: try the pairs around it.
            if (at == 0) {
                at = between_pairs(found, address);
                how = "moved as the pairs around it";
            }

            s = found.searched.emplace(address, at).first;

            // OPENRAC_TRACE_RELOCATION: say how the search went, once per address.
            if (openrac::env::flag(openrac::env::Var::TraceRelocation)) {
                warn(
                    "executable address {:#x} has no paired address within 0x100 below it in level "
                    "{}; {}",
                    address,
                    overlay,
                    s->second != 0 ? std::format("{} at {:#x}", how, s->second) : "kept"
                );
            }
        }

        // 0 means neither found it: keep the address.
        return s->second != 0 ? s->second : address;
    }

    --it;

    return address + static_cast<gaddr>(it->second);
}

}  // namespace

extern "C" {

gaddr openrac_relocate_low = 0, openrac_relocate_high = 0;

// NOLINTNEXTLINE(readability-function-size): guest.h's C API fixes its six parameters
void openrac_guest_set_relocation(
    gaddr low, gaddr high, gaddr gp, const uint8_t* exe_code, gaddr exe_base, uint32_t exe_size
) {
    forget_answers();
    openrac_relocate_low = low;
    openrac_relocate_high = high;
    g_relocation.gp = gp;
    g_relocation.exe_code.assign(exe_code, exe_code + exe_size);
    g_relocation.exe_base = exe_base;
}

gaddr openrac_relocate_data(gaddr address) {
    const int overlay = current_overlay();

    // The executable's addresses are where its C expects them.
    if (overlay == OPENRAC_OVERLAY_EXE) {
        return address;
    }

    // $gp's value is the same in every program: C that names it means the register (rac1:
    // D_00166D00 as a thread's gpReg, initAll's movie decoder thread), not the executable's datum
    // that starts there (gp+0, which a level's program keeps elsewhere: func_00218A78's `sw $24,
    // 0($gp)` is `sw $24, -0x5A80($gp)` in level 0's) (seen in game code: func_00218A78). The pairs
    // have both, and the datum's came first.
    // The address of $gp itself means the register: no relocation.
    if (address == g_relocation.gp && address != 0) {
        return address;
    }

    thread_local AnswerCache<kCallSlotBits, int, gaddr> answers;

    return answers.remember({overlay, address}, [&] {
        return relocate_data_slow(address, overlay);
    });
}

}  // extern "C"

namespace {

// Returns the loaded level's copy of the executable's function at `address`; `address` when there
// is none (openrac_relocate_code in guest.h).
gaddr relocate_code(gaddr address) {
    const int overlay = current_overlay();

    // The executable's addresses are where its C expects them.
    if (overlay == OPENRAC_OVERLAY_EXE) {
        return address;
    }

    const std::scoped_lock hold(g_relocation.lock);
    const LevelMap& map = level_map(overlay);
    auto it = map.code.find(address);

    // A paired function: its copy.
    if (it != map.code.end()) {
        return it->second;
    }

    // A function whose copy in the level's program the catalogue has as one of the level's own (its
    // code differs: rac1's music callbacks, func_00217970 that music_StartTrackBody hands the sound
    // library is func_L00_00267130 in level 0's program): what the level's copy of the code forms
    // where the executable's forms this address (an exact pair of their operands), when a function
    // is there.
    auto d = std::lower_bound(map.data.begin(), map.data.end(), std::make_pair(address, INT32_MIN));

    // An exact pair, and the loaded level has a function at its other side.
    if (d != map.data.end() && d->first == address) {
        const gaddr there = address + static_cast<gaddr>(d->second);
        auto level = g_functions.overlays.find(overlay);

        // The loaded level has a function at the other side.
        if (level != g_functions.overlays.end() && level->second.count(there) != 0) {
            return there;
        }
    }

    return address;
}

// Where one global of a level is in the program loaded then, as this thread asked last.
struct KeptPlace {
    std::uint64_t key = ~std::uint64_t{0};  // The address, its level and the program loaded.
    gaddr place = 0;                        // The answer.
    std::uint32_t generation = 0;           // The g_answer_generation it was found under.
};

// Up Your Arsenal's multiplayer reads some 4,300 globals of its level (measured), so with fewer
// slots two that a loop reads would push each other out again and again.
constexpr std::size_t kKeptPlaces = 8192;

// Returns this thread's slot for the global at `address`. Neighbours get slots of their own.
KeptPlace& kept_place(gaddr address) {
    thread_local std::array<KeptPlace, kKeptPlaces> places{};

    return places[(address >> 2) % kKeptPlaces];
}

}  // namespace

extern "C" {

void openrac_guest_set_level_range(gaddr low, gaddr high) {
    forget_answers();
    g_relocation.level_low = low;
    g_relocation.level_high = high;
    g_relocation.pair_neighbours = true;
    g_relocation.direct_pairs_win = true;
}

void openrac_guest_set_level_programs(void (*load)(int level)) {
    forget_answers();
    g_relocation.program_source = load;
}

int openrac_guest_prepare_level_program(int level) {
    return level_program(level).empty() ? 0 : 1;
}

int openrac_guest_restore_level_program(int level) {
    // No level, no program.
    if (level < 0) {
        return -1;
    }

    const auto& chunks = level_program(level);

    // The program could not be loaded.
    if (chunks.empty()) {
        return -1;
    }

    const std::scoped_lock hold(g_relocation.lock);

    // Copy each piece back where it loads, if all of game memory is there.
    for (const Chunk& chunk : chunks) {
        // A piece outside mapped memory cannot be restored.
        if (!openrac::runtime::Memory::get().mapped(chunk.base, chunk.bytes.size())) {
            return -1;
        }

        std::memcpy(G(chunk.base), chunk.bytes.data(), chunk.bytes.size());
    }

    g_functions.overlay = level;

    return 0;
}

void openrac_guest_clear_level_programs(void) {
    const std::scoped_lock hold(g_relocation.lock);

    g_relocation.level_programs.clear();
    g_relocation.pair_maps.clear();
    g_relocation.level_copies.clear();
    forget_answers();
}

void openrac_guest_add_level_copies(const openrac_level_copy* copies, size_t count) {
    const std::scoped_lock hold(g_relocation.lock);

    g_relocation.level_copies.assign(copies, copies + count);
    g_relocation.pair_maps.clear();
    forget_answers();
}

void openrac_guest_add_level_program(int level, gaddr base, const uint8_t* bytes, uint32_t size) {
    forget_answers();
    g_relocation.level_programs[level].push_back(
        Chunk{base, std::vector<std::uint8_t>(bytes, bytes + size)}
    );
}

gaddr openrac_relocate_level_data(int from, gaddr address) {
    const int overlay = current_overlay();

    // Relocatable modules: the table has the place.
    if (!g_modules.rows.empty()) {
        return module_place(from, address, overlay);
    }

    // A level's own data, or an address outside the level programs' range, stays as it is.
    if (overlay == from
        || address - g_relocation.level_low >= g_relocation.level_high - g_relocation.level_low) {
        return address;
    }

    KeptPlace& kept = kept_place(address);
    // Levels are numbered from 0 and the executable is -1, so with one added each fits a byte.
    const std::uint64_t key = static_cast<std::uint64_t>(address)
                              | static_cast<std::uint64_t>((from + 1) & 0xFF) << 32
                              | static_cast<std::uint64_t>((overlay + 1) & 0xFF) << 40;
    const std::uint32_t generation = g_answer_generation.load(std::memory_order_relaxed);

    // The translated code asks this for every global it reads, mostly for the same ones.
    if (kept.key != key || kept.generation != generation) {
        const std::scoped_lock hold(g_relocation.lock);

        kept = KeptPlace{key, relocate_by(level_pair_map(from, overlay), address), generation};
    }

    return kept.place;
}

const gaddr* openrac_module_row = nullptr;
gaddr openrac_guest_last_entry = 0;
uint64_t openrac_guest_hi_args[4] = {0, 0, 0, 0};
int openrac_guest_hi_pending = 0;
openrac_host_fn openrac_guest_last_fn = nullptr;

}  // extern "C"

namespace {

// Which lui each register's upper half came from, as a function's code runs straight through: a
// register move (addu, daddu or or with $zero) carries it along, and any other write forgets it.
struct UpperHalves {
    std::uint32_t at[32] = {};
    bool set[32] = {};

    // Notes what instruction `w`, the `i`th word of the code, does to the registers.
    void step(std::uint32_t w, std::uint32_t i) {
        const std::uint32_t op = w >> 26;
        const std::uint32_t rs = (w >> 21) & 31;
        const std::uint32_t rt = (w >> 16) & 31;
        const std::uint32_t rd = (w >> 11) & 31;

        // lui: the register's upper half is from this word.
        if (op == 0x0F) {
            at[rt] = i;
            set[rt] = true;
        } else if (op == 0x00) {
            // A special: a move carries the upper half along; other writes to rd forget it.
            const std::uint32_t funct = w & 0x3F;

            // A move (addu, or, daddu with $zero) carries the upper half along.
            if ((funct == 0x21 || funct == 0x25 || funct == 0x2D) && rt == 0) {
                at[rd] = at[rs];
                set[rd] = set[rs];
            } else if (funct != 0x08 && funct != 0x0C && funct != 0x0D && funct != 0x11
                       && funct != 0x13 && (funct < 0x18 || funct > 0x1F)) {
                // Any other special but the jumps, syscall, break, sync, mthi, mtlo and
                // mult/div forgets rd.
                set[rd] = false;
            }
        } else if ((op >= 0x08 && op <= 0x0E) || (op >= 0x20 && op <= 0x27) || op == 0x1A
                   || op == 0x1B || op == 0x1E || op == 0x37) {
            // Immediates, the loads and ldl/ldr/lq/ld forget rt.
            set[rt] = false;
        }

        // $zero holds no upper half.
        set[0] = false;
    }
};

// Returns the one place in overlay `overlay`'s program of the function at `canon` in level
// `from`'s (where its table has that function, or a copy translated apart); 0 when either level
// has no functions, `canon` is none of `from`'s, or it has no one place.
gaddr one_place_in(int from, gaddr canon, int overlay) {
    auto source = g_functions.overlays.find(from);
    auto loaded = g_functions.overlays.find(overlay);

    // Both levels must have functions registered.
    if (source == g_functions.overlays.end() || loaded == g_functions.overlays.end()) {
        return 0;
    }

    auto entry = source->second.find(canon);

    // `canon` must be a function of level `from`.
    if (entry == source->second.end()) {
        return 0;
    }

    gaddr place = 0;
    int count = 0;

    // The loaded program's places of the same function.
    for (const auto& [address, e] : loaded->second) {
        // Another place of the same function.
        if (e.fn == entry->second.fn) {
            place = address;
            ++count;
        }
    }

    // And the copies the port translated apart, whose place holds the loaded level's own function
    // (Up Your Arsenal's multiplayer maps run level 39's code at places their own names come first
    // at: called from C, level 39's weapon select in level 40 took level 39's addresses).
    for (const openrac_level_copy& c : g_relocation.level_copies) {
        // A copy of `canon` in the loaded level, at a place not counted yet.
        if (c.level == overlay && c.from == from && c.from_address == canon && c.address != place) {
            place = c.address;
            ++count;
        }
    }

    // None, or several: no one place.
    return count == 1 ? place : 0;
}

// Returns the place of `canon`'s function (a level function at `canon` in level `from`'s program)
// in overlay `overlay`'s program, when it has exactly one there; else 0. A copy called directly
// from C knows no place of its own (openrac_guest_entry gives 0), and this is the one its code
// would run at. Remembers each answer; the caller holds g_relocation.lock.
gaddr own_place(int from, gaddr canon, int overlay) {
    static KeptAnswers<std::tuple<int, gaddr, int>> found;

    return found.remember(std::make_tuple(from, canon, overlay), [&] {
        return one_place_in(from, canon, overlay);
    });
}

// A translated copy asking for what it reaches in its own program (guest.h's openrac_data_in_copy,
// openrac_code_in_copy, openrac_code_formed and openrac_call_in_copy).
struct CopyQuery {
    int from;            // The level whose program has the canonical copy; -1 the executable.
    gaddr canon;         // The canonical copy, whose addresses the C is written with.
    std::uint32_t size;  // The canonical copy's size in bytes.
    gaddr self;          // The copy asking; 0 when it has no place (called from C).
    gaddr target;        // What the canonical copy reaches.
};

// A copy's question's key in the answers kept for good: the canonical copy's level, the overlay
// loaded, the canonical copy, the copy asking and the target.
using CopyKey = std::tuple<int, int, gaddr, gaddr, gaddr>;

// Returns `q`'s key in overlay `overlay`.
CopyKey copy_key(const CopyQuery& q, int overlay) {
    return std::make_tuple(q.from, overlay, q.canon, q.self, q.target);
}

// Returns `q.self`, or, for a copy of a level function called from C (no place), its one place in
// overlay `overlay`'s level when it is not `q.from`'s.
gaddr place_of(const CopyQuery& q, int overlay) {
    // A copy of a level function called from C has no place: find its one place in the loaded
    // level.
    if (q.self == 0 && q.from >= 0 && overlay != q.from) {
        const std::scoped_lock hold(g_relocation.lock);

        return own_place(q.from, q.canon, overlay);
    }

    return q.self;
}

// Returns the word at `at` of level `from`'s program, read from memory when it is the loaded level
// (`overlay`), else from the disc.
std::uint32_t level_code_word(int from, int overlay, gaddr at) {
    // The loaded level's own code is in memory.
    if (overlay == from) {
        return code_word(at);
    }

    return level_reader(from, at);
}

// Returns the word at `at` of a canonical copy's code: from the executable (`from` -1), memory or
// level `from`'s program.
std::uint32_t canon_word(int from, int overlay, gaddr at) {
    // An executable function's code is the executable's.
    if (from < 0) {
        return exe_word(at);
    }

    return level_code_word(from, overlay, at);
}

// One address a copy may reach: its distance from the target asked for, and its place in the copy.
struct Candidate {
    std::uint32_t distance;  // How far the canonical copy's address is from the target.
    gaddr address;           // What the copy at `self` reaches there.
};

// Returns the candidate of the instruction `w`, word `i` of the canonical copy, which completes
// the address of the lui at word `upper_at`; nothing when the copy at `q.self` lacks the same lui
// and instruction there.
std::optional<Candidate> lui_candidate(
    const CopyQuery& q, int overlay, std::uint32_t w, std::uint32_t i, std::uint32_t upper_at
) {
    const gaddr at = formed_address(canon_word(q.from, overlay, q.canon + upper_at * 4), w);
    const std::uint32_t distance = at > q.target ? at - q.target : q.target - at;
    const std::uint32_t hi = code_word(q.self + upper_at * 4);
    const std::uint32_t lo = code_word(q.self + i * 4);

    // The copy must have the same lui and instruction there.
    if ((hi >> 26) != 0x0F || (lo >> 26) != (w >> 26)) {
        return std::nullopt;
    }

    return Candidate{distance, formed_address(hi, lo) + (q.target - at)};
}

// Returns the candidate of the instruction `w`, word `i` of the canonical copy, which reaches a
// small global from $gp (the same in every program): the copy at `q.self` has its own offset in
// the same instruction (rac1: Drek's Fleet's three window-glass callbacks, one function folded,
// each drawing its own panes from its own tables). Nothing when the copy lacks it.
std::optional<Candidate> gp_candidate(const CopyQuery& q, std::uint32_t w, std::uint32_t i) {
    const gaddr at =
        g_relocation.gp + static_cast<std::uint32_t>(static_cast<std::int16_t>(w & 0xFFFFu));
    const std::uint32_t distance = at > q.target ? at - q.target : q.target - at;
    const std::uint32_t lo = code_word(q.self + i * 4);

    // The copy must have the same instruction on $gp there.
    if ((lo >> 26) != (w >> 26) || ((lo >> 21) & 31) != 28) {
        return std::nullopt;
    }

    return Candidate{
        distance,
        g_relocation.gp + static_cast<std::uint32_t>(static_cast<std::int16_t>(lo & 0xFFFFu))
            + (q.target - at),
    };
}

// Returns what the copy at `q.self` reaches where the canonical copy forms the address nearest
// `q.target` (within 0x100 of it); `fallback` when it forms none.
gaddr nearest_in_copy(const CopyQuery& q, int overlay, gaddr fallback) {
    gaddr result = fallback;
    // Only an address within 0x100 of `target` counts, and the nearest wins.
    std::uint32_t best = 0x101;
    UpperHalves upper;

    // Walk the canonical code, finding the address nearest `target` it forms.
    for (std::uint32_t i = 0; i * 4 < q.size; ++i) {
        const std::uint32_t w = canon_word(q.from, overlay, q.canon + i * 4);
        const std::uint32_t op = w >> 26;
        const std::uint32_t rs = (w >> 21) & 31;
        std::optional<Candidate> c;

        // An instruction that completes an address from a lui, or one on $gp.
        if (completes(op) && upper.set[rs]) {
            c = lui_candidate(q, overlay, w, i, upper.at[rs]);
        } else if (completes(op) && op != 0x0D && rs == 28 && g_relocation.gp != 0) {
            c = gp_candidate(q, w, i);
        }

        // Near enough and nearer than before.
        if (c && c->distance <= 0x100 && c->distance < best) {
            best = c->distance;
            result = c->address;

            // Exact: nothing nearer can be found.
            if (best == 0) {
                break;
            }
        }

        upper.step(w, i);
    }

    return result;
}

// The search behind openrac_data_in_copy (guest.h): where the copy at `self` reaches what the copy
// at `canon` (level `from`'s program, `size` bytes) reaches at `target`. Remembers each answer.
gaddr data_in_copy(CopyQuery q) {
    const int overlay = current_overlay();

    // from -1: an executable function's global, the executable's own address relocated.
    const gaddr fallback =
        q.from < 0 ? OPENRAC_DATA(q.target) : openrac_relocate_level_data(q.from, q.target);

    q.self = place_of(q, overlay);

    // No place, or the canonical copy itself: the relocated address.
    if (q.self == 0 || (q.self == q.canon && overlay == q.from)) {
        return fallback;
    }

    static KeptAnswers<CopyKey> found;
    const std::scoped_lock hold(g_relocation.lock);

    return found.remember(copy_key(q, overlay), [&] {
        return nearest_in_copy(q, overlay, fallback);
    });
}

// The function at code_in_copy_at's `target` in the program of `from`: a place the catalogue
// folded into it is the same function at another address, which the code may form instead (rac1:
// level 0's func_L00_002C9820 registers the billboard draw at 0x2C9158, folded into
// func_L00_002ADE90, and forms only that address) (seen in game code: func_L00_002C9820).
struct TargetFunction {
    const Table* table = nullptr;  // Level `from`'s functions; null when it has none.
    openrac_host_fn fn = nullptr;  // The function at the target; null when none is there.
};

// Returns the function at `target` in level `from`.
TargetFunction target_function(int from, gaddr target) {
    TargetFunction t;

    // Note the function at `target` in level `from`, for the second pass.
    if (auto level = g_functions.overlays.find(from); level != g_functions.overlays.end()) {
        t.table = &level->second;

        // The function registered at `target`, if any.
        if (auto e = t.table->find(target); e != t.table->end()) {
            t.fn = e->second.fn;
        }
    }

    return t;
}

// What one of code_in_copy_at's passes found.
struct FormedInCopy {
    gaddr result;          // The address the copy forms; the fallback until one is found.
    bool formed_here;      // The canonical code forms what was looked for.
    std::uint32_t jal_at;  // The word of the first jal to the target; the size in words for none.
};

// One pass of code_in_copy_at over the canonical code: the first pass (`folded` false) looks for
// `q.target` itself and notes the first jal to it, the second for any place of its function.
void form_pass(
    const CopyQuery& q, int overlay, const TargetFunction& t, bool folded, FormedInCopy& out
) {
    UpperHalves upper;

    // Walk the canonical code, noting each lui as it goes.
    for (std::uint32_t i = 0; i * 4 < q.size;
         upper.step(level_code_word(q.from, overlay, q.canon + i * 4), i), ++i) {
        const std::uint32_t w = level_code_word(q.from, overlay, q.canon + i * 4);
        const std::uint32_t op = w >> 26;
        const std::uint32_t rs = (w >> 21) & 31;

        // The first jal to `target`, in the first pass.
        if (!folded && op == 3 && out.jal_at == q.size
            && ((w & 0x03FFFFFFu) << 2) == (q.target & 0x0FFFFFFFu)) {
            out.jal_at = i;
        }

        // Only addiu and ori complete an address from a known upper half.
        if ((op != 0x09 && op != 0x0D) || !upper.set[rs]) {
            continue;
        }

        const gaddr at =
            formed_address(level_code_word(q.from, overlay, q.canon + upper.at[rs] * 4), w);
        bool match = at == q.target;

        // In the second pass, any place of the target's function matches.
        if (!match && folded) {
            auto e = t.table->find(at);

            match = e != t.table->end() && e->second.fn == t.fn;
        }

        // Not what this pass looks for.
        if (!match) {
            continue;
        }

        // The copy at `self` forms its own address at the same instructions.
        const std::uint32_t hi = code_word(q.self + upper.at[rs] * 4);
        const std::uint32_t lo = code_word(q.self + i * 4);

        // Only when the copy has the same lui and instruction there.
        if ((hi >> 26) == 0x0F && (lo >> 26) == op) {
            out.result = formed_address(hi, lo);
        }

        out.formed_here = true;
        return;
    }
}

// search_code_in_copy's answer when the copy forms neither: no code address, since code is
// word-aligned.
constexpr gaddr kNotFormed = 0xFFFF'FFFFu;

// code_in_copy_at's search, under g_relocation.lock: where the copy at `q.self` forms what the
// canonical copy forms at `q.target`, or another place of its function; kNotFormed when it forms
// neither.
gaddr search_code_in_copy(const CopyQuery& q, int overlay) {
    // A function the C takes the address of and calls through it, where the compiler called it
    // directly: the copy at canon has a jal to target and forms no address. The copy at self calls
    // its own function at the same instruction (rac1: func_L00_0029D988 calls the hero update
    // through a pointer; in Novalis that is func_L01_00228E08, not level 0's func_L00_002076E8)
    // (seen in game code: func_L00_0029D988).
    FormedInCopy formed{kNotFormed, false, q.size};
    const TargetFunction t = target_function(q.from, q.target);

    // First look for `target` itself; then, if the code forms none, for any place of its function.
    for (int folded = 0; folded < 2 && !formed.formed_here; ++folded) {
        // No function at `target`: nothing to look for in the second pass.
        if (folded != 0 && t.fn == nullptr) {
            break;
        }

        form_pass(q, overlay, t, folded != 0, formed);
    }

    // No address formed, but a jal to `target`: the copy's own call at that instruction.
    if (!formed.formed_here && formed.jal_at != q.size) {
        const std::uint32_t mine = code_word(q.self + formed.jal_at * 4);

        // Only when the copy has a jal there too.
        if ((mine >> 26) == 3) {
            formed.result = jal_target(q.self, mine);
        }
    }

    return formed.result;
}

// openrac_code_in_copy's and openrac_code_formed's search: where the copy at `canon` (level
// `from`'s program, `size` bytes) forms `target`, or another place of `target`'s function, read at
// the same instructions of the copy at `self` in overlay `overlay`; `fallback` when it forms
// neither.
gaddr code_in_copy_at(const CopyQuery& q, int overlay, gaddr fallback) {
    static KeptAnswers<CopyKey> found;
    const std::scoped_lock hold(g_relocation.lock);

    // The answer is kept without the fallback: each caller gets its own.
    const gaddr formed =
        found.remember(copy_key(q, overlay), [&] { return search_code_in_copy(q, overlay); });

    return formed != kNotFormed ? formed : fallback;
}

// The search behind openrac_code_in_copy (guest.h): where the copy at `self` forms what the copy at
// `canon` forms at `target`; `target` relocated from level `from` when there is no place.
gaddr code_in_copy(CopyQuery q) {
    const int overlay = current_overlay();
    const gaddr fallback = openrac_relocate_level_code(q.from, q.target);

    q.self = place_of(q, overlay);

    // No place, or the canonical copy itself: the relocated address.
    if (q.self == 0 || (q.self == q.canon && overlay == q.from)) {
        return fallback;
    }

    return code_in_copy_at(q, overlay, fallback);
}

// The search behind openrac_code_formed (guest.h): which place of `target`'s function the copy at
// `self` forms; `fallback` when it forms none.
gaddr code_formed(CopyQuery q, gaddr fallback) {
    const int overlay = current_overlay();

    // No place: the code its name is written for, if that level is loaded.
    if (q.self == 0 && overlay == q.from) {
        q.self = q.canon;  // the code its name is written for: which of the places it forms itself
    } else if (q.self == 0 && q.from >= 0) {
        const std::scoped_lock hold(g_relocation.lock);

        q.self = own_place(q.from, q.canon, overlay);
    }

    // No place: the fallback.
    if (q.self == 0) {
        return fallback;
    }

    return code_in_copy_at(q, overlay, fallback);
}

// Returns the function the copy at `q.self` calls at the instruction where the canonical copy
// calls `q.target`; `fallback` when the canonical copy has no such call or the copy no jal there.
gaddr call_at_same_place(const CopyQuery& q, int overlay, gaddr fallback) {
    // Find the canonical copy's jal to `target`.
    for (std::uint32_t i = 0; i * 4 < q.size; ++i) {
        const std::uint32_t w = canon_word(q.from, overlay, q.canon + i * 4);

        // Not a jal whose 26-bit target is `target`'s.
        if ((w >> 26) != 3 || ((w & 0x03FFFFFFu) << 2) != (q.target & 0x0FFFFFFFu)) {
            continue;
        }

        const std::uint32_t mine = code_word(q.self + i * 4);

        // The copy at `self` calls its own function at the same instruction.
        return (mine >> 26) == 3 ? jal_target(q.self, mine) : fallback;
    }

    return fallback;
}

// Returns call_at_same_place's answer, said under OPENRAC_TRACE_RELOCATION.
gaddr call_in_copy_traced(const CopyQuery& q, int overlay, gaddr fallback) {
    const gaddr result = call_at_same_place(q, overlay, fallback);

    // OPENRAC_TRACE_RELOCATION: say each answer.
    if (openrac::env::flag(openrac::env::Var::TraceRelocation)) {
        std::fprintf(
            stderr, "call in copy %08X+%08X: %08X -> %08X\n", q.canon, q.self, q.target, result
        );
    }

    return result;
}

// The search behind openrac_call_in_copy (guest.h): the function the copy at `self` calls where the
// copy at `canon` calls `target`. Remembers each answer.
gaddr call_in_copy(CopyQuery q) {
    const int overlay = current_overlay();

    const gaddr fallback =
        q.from < 0 ? OPENRAC_CODE(q.target) : openrac_relocate_level_code(q.from, q.target);

    q.self = place_of(q, overlay);

    // Two level programs can put the caller at the same address but call different
    // functions there (Going Commando's Siberius and Jamming Array).
    if (q.self == 0 || (q.self == q.canon && (q.from < 0 || overlay < 0 || q.from == overlay))) {
        return fallback;
    }

    static KeptAnswers<CopyKey> found;
    const std::scoped_lock hold(g_relocation.lock);

    // A canonical address can also be a fallback supplied by the caller. Read the
    // loaded program only if it has the unique registered copy at this address.
    if (q.self == q.canon && own_place(q.from, q.canon, overlay) != q.self) {
        return fallback;
    }

    return found.remember(copy_key(q, overlay), [&] {
        return call_in_copy_traced(q, overlay, fallback);
    });
}

// A translated hook asking which function the loaded level's copy of its caller calls (guest.h's
// openrac_hook_in_copy).
struct HookQuery {
    gaddr exe_fn;        // The caller's executable copy.
    std::uint32_t size;  // Its size in bytes.
    int home;            // The level of the caller's place `home_fn`.
    gaddr home_fn;       // The caller's place in level `home`.
    gaddr stub;          // What the executable's copy calls.
    std::uint32_t k;     // Which of its calls to `stub`.
};

// Returns the function the copy at `self` calls at the `q.k`th jal the executable's copy makes to
// `q.stub`; `fallback` when it has none there.
gaddr kth_hook(const HookQuery& q, gaddr self, gaddr fallback) {
    // The K-th call of the stub in the C is the K-th jal to it in the executable's code, unless the
    // compiler merged calls the C makes on two paths into one jal (rac1: GameStateUpdate,
    // func_00230A90, ends both ship states in the same func_0022DD68 .. func_001E97A8 run) (seen in
    // game code: func_00230A90): a K past the jals takes the first, as every jal to one stub goes
    // to the same function in a level's copy.
    gaddr first = 0;
    std::uint32_t seen = 0;

    // Count the executable code's jals to the stub.
    for (std::uint32_t i = 0; i * 4 < q.size; ++i) {
        const std::uint32_t w = exe_word(q.exe_fn + i * 4);

        // Only a jal to the stub counts.
        if ((w >> 26) != 3 || ((w & 0x03FFFFFFu) << 2) != (q.stub & 0x0FFFFFFFu)) {
            continue;
        }

        const std::uint32_t mine = code_word(self + i * 4);
        const gaddr target = (mine >> 26) == 3 ? jal_target(self, mine) : fallback;

        // Keep the first, for a `k` past the jals.
        if (seen == 0) {
            first = target;
        }

        // This is the call asked for.
        if (seen++ == q.k) {
            return target;
        }
    }

    // Fewer jals than the C's calls: the merged jal is the first.
    return first != 0 ? first : fallback;
}

// Returns kth_hook's answer for the copy at `self` in overlay `overlay`, said under
// OPENRAC_TRACE_RELOCATION.
gaddr hook_traced(const HookQuery& q, int overlay, gaddr self, gaddr fallback) {
    const gaddr result = kth_hook(q, self, fallback);

    // OPENRAC_TRACE_RELOCATION: say each answer.
    if (openrac::env::flag(openrac::env::Var::TraceRelocation)) {
        std::fprintf(
            stderr,
            "hook in copy %08X #%u: %08X -> %08X (level %d)\n",
            q.exe_fn,
            q.k,
            q.stub,
            result,
            overlay
        );
    }

    return result;
}

// The search behind openrac_hook_in_copy (guest.h): the function the loaded level's copy of the
// caller calls at the `k`th call the executable's copy (`exe_fn`, `size` bytes) makes to `stub`.
// `home_fn` is the caller's place in level `home`. Remembers each answer.
gaddr hook_in_copy(const HookQuery& q) {
    const int overlay = current_overlay();
    const gaddr fallback = OPENRAC_CODE(q.stub);

    // The executable's own program calls the stub.
    if (overlay == OPENRAC_OVERLAY_EXE || overlay < 0) {
        return fallback;
    }

    const gaddr self =
        overlay == q.home ? q.home_fn : openrac_relocate_level_code(q.home, q.home_fn);

    // No place of this function in the loaded program.
    if (self == 0 || (self == q.home_fn && overlay != q.home)) {
        return fallback;  // no place of this function in the loaded program
    }

    static KeptAnswers<std::tuple<int, gaddr, gaddr, std::uint32_t>> found;
    const std::scoped_lock hold(g_relocation.lock);

    return found.remember(std::make_tuple(overlay, q.exe_fn, q.stub, q.k), [&] {
        return hook_traced(q, overlay, self, fallback);
    });
}

// Returns the loaded level's function whose instructions, without their address fields, are the
// same as level `from`'s function at `address`; 0 when there is none. A function the catalogue
// lists in `from` only, whose copy in the loaded level (`overlay`) it names otherwise (two
// fingerprints of the same code).
gaddr find_twin(int from, int overlay, gaddr address) {
    auto source = g_functions.overlays.find(from);
    auto level = g_functions.overlays.find(overlay);

    // Only a function of level `from` that the loaded level has functions to compare with.
    if (source == g_functions.overlays.end() || level == g_functions.overlays.end()
        || source->second.count(address) == 0) {
        return 0;
    }

    gaddr twin = 0;
    gaddr next = 0;

    // Find the next function's place, which ends this one.
    for (const auto& [other, entry] : source->second) {
        // The nearest place above this one.
        if (other > address && (next == 0 || other < next)) {
            next = other;
        }
    }

    // The function's size, to 8 KiB at most; 256 bytes for the last one.
    const std::uint32_t size = next != 0 ? std::min<std::uint32_t>(next - address, 0x2000) : 0x100;

    // Compare each of the loaded level's functions with it, addresses aside.
    for (const auto& [place, entry] : level->second) {
        // Fewer than two words is too little to tell.
        bool same = size >= 8;

        // Word by word, until one differs.
        for (std::uint32_t off = 0; same && off < size; off += 4) {
            const std::uint32_t w = code_word(place + off);

            same = without_addresses(w) == without_addresses(level_reader(from, address + off));
        }

        // The first that matches is its twin.
        if (same) {
            twin = place;
            break;
        }
    }

    // OPENRAC_TRACE_RELOCATION: say each twin found.
    if (openrac::env::flag(openrac::env::Var::TraceRelocation)) {
        std::fprintf(stderr, "level %d's %08X in level %d: %08X\n", from, address, overlay, twin);
    }

    return twin;
}

// Returns the loaded program's copy of level `from`'s function at `address`; `address` when there
// is none.
gaddr relocate_level_code(int from, gaddr address) {
    const int overlay = current_overlay();

    // A level's own functions are where its C expects them.
    if (overlay == from) {
        return address;
    }

    const std::scoped_lock hold(g_relocation.lock);
    LevelMap& map = level_pair_map(from, overlay);
    auto it = map.code.find(address);

    // A paired function: its copy.
    if (it != map.code.end()) {
        return it->second;
    }

    // A function the catalogue lists in `from` only, whose copy in the loaded level it names
    // otherwise (two fingerprints of the same code): the loaded level's function whose
    // instructions, without their address fields, are the same. Searched once, kept either way.
    auto known = map.searched.find(address);

    // Searched before: its twin, or the address as it is.
    if (known != map.searched.end()) {
        return known->second != 0 ? known->second : address;
    }

    const gaddr twin = find_twin(from, overlay, address);

    map.searched.emplace(address, twin);

    return twin != 0 ? twin : address;
}

}  // namespace

extern "C" {

// The level-to-level lookups as the translated code calls them: the answers kept per thread, by the
// program loaded and every argument (each function remembers its own for good).

gaddr openrac_relocate_code(gaddr address) {
    thread_local AnswerCache<kCallSlotBits, int, gaddr> answers;

    return answers.remember({current_overlay(), address}, [&] { return relocate_code(address); });
}

gaddr openrac_relocate_level_code(int from, gaddr address) {
    // Relocatable modules: the table has the place.
    if (!g_modules.rows.empty()) {
        return module_place(from, address, current_overlay());
    }

    thread_local AnswerCache<kCallSlotBits, int, int, gaddr> answers;

    return answers.remember({current_overlay(), from, address}, [&] {
        return relocate_level_code(from, address);
    });
}

gaddr openrac_data_in_copy(int from, gaddr canon, uint32_t size, gaddr self, gaddr target) {
    thread_local AnswerCache<kCallSlotBits, int, int, gaddr, std::uint32_t, gaddr, gaddr> answers;

    return answers.remember({current_overlay(), from, canon, size, self, target}, [&] {
        return data_in_copy(CopyQuery{from, canon, size, self, target});
    });
}

gaddr openrac_level_call(gaddr caller, uint32_t size, gaddr callee) {
    thread_local AnswerCache<kCallSlotBits, int, gaddr, std::uint32_t, gaddr> answers;

    return answers.remember({current_overlay(), caller, size, callee}, [&] {
        const gaddr copy = relocate_code(caller);

        // The caller has no copy in the loaded level.
        if (copy == caller) {
            return callee;
        }
        // jal's opcode (3) and `callee`'s 26-bit word index.
        const std::uint32_t call = 0x0C000000u | ((callee >> 2) & 0x03FFFFFFu);  // jal callee

        // Find the executable's jal to `callee` in the caller's code.
        for (std::uint32_t at = 0; at + 4 <= size; at += 4) {
            // Not the call to `callee`.
            if (exe_word(caller + at) != call) {
                continue;
            }
            // The copy's instruction there: its own call, or `callee` when it calls nothing there.
            const std::uint32_t w = game_word(copy + at);
            return (w >> 26) == 3 ? ((copy + at) & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2) : callee;
        }
        return callee;
    });
}

gaddr openrac_code_in_copy(int from, gaddr canon, uint32_t size, gaddr self, gaddr target) {
    thread_local AnswerCache<kCallSlotBits, int, int, gaddr, std::uint32_t, gaddr, gaddr> answers;

    return answers.remember({current_overlay(), from, canon, size, self, target}, [&] {
        return code_in_copy(CopyQuery{from, canon, size, self, target});
    });
}

// NOLINTNEXTLINE(readability-function-size): guest.h's C API fixes its six parameters
gaddr openrac_code_formed(
    int from, gaddr canon, uint32_t size, gaddr self, gaddr target, gaddr fallback
) {
    thread_local AnswerCache<kCallSlotBits, int, int, gaddr, std::uint32_t, gaddr, gaddr, gaddr>
        answers;

    return answers.remember({current_overlay(), from, canon, size, self, target, fallback}, [&] {
        return code_formed(CopyQuery{from, canon, size, self, target}, fallback);
    });
}

gaddr openrac_call_in_copy(int from, gaddr canon, uint32_t size, gaddr self, gaddr target) {
    thread_local AnswerCache<kCallSlotBits, int, int, gaddr, std::uint32_t, gaddr, gaddr> answers;

    return answers.remember({current_overlay(), from, canon, size, self, target}, [&] {
        return call_in_copy(CopyQuery{from, canon, size, self, target});
    });
}

// NOLINTNEXTLINE(readability-function-size): guest.h's C API fixes its six parameters
gaddr openrac_hook_in_copy(
    gaddr exe_fn, uint32_t size, int home, gaddr home_fn, gaddr stub, uint32_t k
) {
    thread_local AnswerCache<
        kCallSlotBits,
        int,
        gaddr,
        std::uint32_t,
        int,
        gaddr,
        gaddr,
        std::uint32_t>
        answers;

    return answers.remember({current_overlay(), exe_fn, size, home, home_fn, stub, k}, [&] {
        return hook_in_copy(HookQuery{exe_fn, size, home, home_fn, stub, k});
    });
}

}  // extern "C"

// ---- Foreign classes ----
//
// A moby class of another level's program (level `from`) run in the level loaded: its code reads
// its own level's addresses, so it runs in its own program, swapped in over the loaded one for the
// call. The engine's globals (every address code common to both programs forms) are carried over
// into the foreign program on the way in and back on the way out, their pointers into a program
// moved to the other's places; the rest of the foreign program (its own data and bss) keeps its
// state from call to call. Nothing of this runs for a level that imports no class.

namespace {

// A run of the engine's globals: its place in each program and its size in bytes.
struct ForeignBlock {
    gaddr from;    // in the foreign program
    gaddr loaded;  // the same globals in the loaded one
    std::uint32_t size;
};

// A foreign level's program: its extent, its image between calls, and what is carried for each
// level it is run in.
struct ForeignProgram {
    gaddr low = 0, high = 0;
    // Its data, before its code (every rac1 level's program is laid out so, data ending below
    // 0x21C600 and every program after 0x2F0000): only this goes into memory for a call, so a
    // level with a bigger program than the loaded one's runs too. Its code stays in `image`, read
    // through code_word().
    gaddr data_high = 0;
    std::vector<std::uint8_t> image;                  // its memory between calls
    std::map<int, std::vector<ForeignBlock>> blocks;  // by the loaded level
    // Each block's first word's place among the words carried (ForeignFrame::entered).
    std::map<int, std::vector<std::size_t>> first_words;
    // The engine's tables carried whole, as they are (openrac_guest_foreign_carry_whole).
    std::map<int, std::vector<ForeignBlock>> whole;
    // Reused from call to call (a call each frame for each moby of the class): the buffers of a
    // frame, and each loaded level's globals as last carried in and what they became.
    std::vector<std::uint8_t> spare_saved;
    std::vector<std::uint32_t> spare_entered;
    std::map<int, std::pair<std::vector<std::uint32_t>, std::vector<std::uint32_t>>> carried;
};

// One call into a foreign program, from openrac_guest_foreign_enter to its leave: what to put back
// on the way out.
struct ForeignFrame {
    // The foreign level and the loaded one.
    int from = 0, loaded = 0;
    gaddr code_low = 0, code_high = 0;  // code_word()'s redirect before this frame
    // The image code_word() read from before this frame.
    const std::uint8_t* code = nullptr;
    std::vector<std::uint8_t> saved;     // the loaded program's bytes under the foreign one
    std::vector<std::uint32_t> entered;  // each block's words as carried in, for what changed
};

// An engine table carried whole (openrac_guest_foreign_carry_whole).
struct WholeTable {
    int level;  // the program its address is in
    gaddr address;
    std::uint32_t size;
};

// The foreign classes' programs and calls. Only the game's thread runs a foreign call or changes
// the tables to carry, so no lock guards it; the pair maps it builds are g_relocation's, under
// g_relocation.lock.
struct ForeignClasses {
    // Each foreign level's program, and the calls into them now running (innermost last).
    std::map<int, ForeignProgram> programs;
    std::vector<ForeignFrame> frames;
    // The tables to carry whole.
    std::vector<WholeTable> whole;
    // A table was added while a call ran: the runs are built again once no call runs, so each
    // call leaves with the runs it entered with.
    bool runs_stale = false;
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): guest.h's C API
ForeignClasses g_foreign;

// Returns level `from`'s foreign program, laid out from the disc the first time it is asked for;
// null when its program cannot be loaded.
ForeignProgram* foreign_program(int from) {
    auto found = g_foreign.programs.find(from);

    // Laid out before; an empty image means its program could not be loaded.
    if (found != g_foreign.programs.end()) {
        return found->second.image.empty() ? nullptr : &found->second;
    }

    ForeignProgram& p = g_foreign.programs[from];
    const auto& chunks = level_program(from);

    // Its program could not be loaded.
    if (chunks.empty()) {
        return nullptr;
    }

    // The program's extent, word-aligned.
    p.low = UINT32_MAX;

    // The lowest and highest byte of its chunks.
    for (const Chunk& c : chunks) {
        p.low = std::min(p.low, c.base);
        p.high = std::max(p.high, static_cast<gaddr>(c.base + c.bytes.size()));
    }

    p.low &= ~3u;
    p.high = (p.high + 3u) & ~3u;
    p.image.assign(p.high - p.low, 0);
    gaddr code = p.low;

    // Copy each chunk into the image; the highest chunk is its code.
    for (const Chunk& c : chunks) {
        std::memcpy(p.image.data() + (c.base - p.low), c.bytes.data(), c.bytes.size());
        code = std::max(code, c.base);
    }

    // The last chunk is its code; the rest must end before it (else the whole program swaps).
    p.data_high = code & ~3u;

    // Each data chunk must end below the code.
    for (const Chunk& c : chunks) {
        // A data chunk reaching into the code means the whole program swaps.
        if (c.base != code && c.base + c.bytes.size() > p.data_high) {
            p.data_high = p.high;
        }
    }

    return &p;
}

// Returns `value` moved by `map` when it is an address in a level program: the other program's copy
// of a function, else its pair's place.
std::uint32_t foreign_moved(const LevelMap& map, std::uint32_t value) {
    // Not an address in a level program: carried as it is.
    if (value < g_relocation.level_low || value >= g_relocation.level_high) {
        return value;
    }

    auto code = map.code.find(value);

    // A function's address: its copy's.
    if (code != map.code.end()) {
        return code->second;
    }

    return relocate_by(map, value);
}

// Returns where the table `t` carried whole is in level `level`'s program: an executable's address
// goes where each level's program puts it, as its code is moved.
gaddr whole_table_place(const WholeTable& t, int level) {
    // The table is in this level's own program.
    if (t.level == level) {
        return t.address;
    }

    // An executable's table: where the level's program put the executable's address.
    if (t.level == OPENRAC_OVERLAY_EXE) {
        return relocate_by(level_map(level), t.address);
    }

    return relocate_by(level_pair_map(t.level, level), t.address);
}

// Returns true when `at` is in a table of `whole`, the tables carried whole.
bool in_whole(const std::vector<ForeignBlock>& whole, gaddr at) {
    // Look through the tables carried whole.
    for (const ForeignBlock& b : whole) {
        // `at` is inside this table.
        if (at >= b.from && at < b.from + b.size) {
            return true;
        }
    }

    return false;
}

// What tells the engine's globals in a foreign program from its own data, for foreign_blocks.
struct RunContext {
    const ForeignProgram& p;                 // The foreign program.
    int from;                                // Its level.
    int loaded;                              // The level it runs in.
    const LevelMap& back;                    // The map from the loaded level to `from`.
    const std::vector<ForeignBlock>& whole;  // The tables carried whole.
};

// Returns true when `word`, of the run that starts at the paired word `at` and moves to `there`,
// is carried. A word after the paired one whose value on the disc is not the loaded program's there
// (moved to this one's places) is a datum of this level's own that only lies there, not the
// engine's (Gemlik's turret's fire interval after a global): it stays. A table carried whole is
// carried apart.
bool carried_word(const RunContext& c, gaddr word, gaddr at, gaddr there) {
    // A table carried whole is carried apart.
    if (in_whole(c.whole, word)) {
        return false;
    }

    // The paired word is carried.
    if (word == at) {
        return true;
    }

    const std::uint32_t mine = level_reader(c.from, word);
    const std::uint32_t theirs = level_reader(c.loaded, word - at + there);

    // The words after it only when they agree: else it is not the engine's datum, and it stays.
    return mine == theirs || mine == foreign_moved(c.back, theirs);
}

// Adds to `out` the run of the `i`th of `pairs`: the paired address and up to 0x100 bytes after
// it (as relocate_by moves them), until the next pair, inside the foreign program's data.
void add_run(
    const RunContext& c,
    const std::vector<std::pair<gaddr, std::int32_t>>& pairs,
    std::size_t i,
    std::vector<ForeignBlock>& out
) {
    const gaddr at = pairs[i].first & ~3u;

    // Outside the foreign program's data: not carried.
    if (at < c.p.low || at >= c.p.data_high) {
        return;
    }

    // A run covers up to 0x100 bytes after its pair, as relocate_by moves them.
    gaddr end = std::min<gaddr>(at + 0x100u, c.p.data_high);

    // And ends at the next pair.
    if (i + 1 < pairs.size()) {
        end = std::min<gaddr>(end, pairs[i + 1].first & ~3u);
    }

    const gaddr there = at + static_cast<gaddr>(pairs[i].second);

    // Each word of the run (none when pairs at the same word leave no room).
    for (gaddr word = at; word < end; word += 4) {
        // Only the engine's words are carried.
        if (!carried_word(c, word, at, there)) {
            continue;
        }

        const gaddr place = word - at + there;

        // A word next to the last run's in both programs grows that run.
        if (!out.empty() && out.back().from + out.back().size == word
            && out.back().loaded + out.back().size == place) {
            out.back().size += 4;
        } else {
            // Else it starts a new run.
            out.push_back({word, place, 4});
        }
    }
}

// Returns the engine's globals of level `from`'s program as run in level `loaded`: runs of
// addresses with one offset between the programs, each paired address and up to 0x100 bytes after
// it (as relocate_by moves them), until the next pair. Built the first time it is asked for.
const std::vector<ForeignBlock>& foreign_blocks(ForeignProgram& p, int from, int loaded) {
    auto found = p.blocks.find(loaded);

    // Built before.
    if (found != p.blocks.end()) {
        return found->second;
    }

    std::vector<ForeignBlock>& out = p.blocks[loaded];
    const auto& pairs = level_pair_map(from, loaded).data;
    const LevelMap& back = level_pair_map(loaded, from);
    std::vector<ForeignBlock>& whole = p.whole[loaded];

    // The tables carried whole, at their place in each program.
    for (const WholeTable& t : g_foreign.whole) {
        const gaddr mine = whole_table_place(t, from);
        const gaddr theirs = whole_table_place(t, loaded);

        // Only a table inside the foreign program's data is carried.
        if (mine >= p.low && mine + t.size <= p.data_high) {
            whole.push_back({mine, theirs, t.size});
        }
    }

    const RunContext context{p, from, loaded, back, whole};

    // Each pair inside the foreign program's data starts a run.
    for (std::size_t i = 0; i < pairs.size(); ++i) {
        add_run(context, pairs, i, out);
    }

    std::uint64_t bytes = 0;
    std::vector<std::size_t>& first = p.first_words[loaded];

    // Note where each run starts among the words carried.
    for (const ForeignBlock& b : out) {
        first.push_back(static_cast<std::size_t>(bytes / 4));
        bytes += b.size;
    }

    info(
        "foreign level {} in level {}: {} runs of the engine's globals, {} bytes",
        from,
        loaded,
        out.size(),
        bytes
    );

    return out;
}

// Returns true when `p`'s data fits where level `loaded`'s program is: data that reached past it
// would write over what the loaded level keeps after its program (its heap).
bool foreign_data_fits(const ForeignProgram& p, int loaded) {
    gaddr loaded_high = 0;

    // The loaded program's end, from its pieces.
    for (const Chunk& c : level_program(loaded)) {
        loaded_high = std::max(loaded_high, static_cast<gaddr>(c.base + c.bytes.size()));
    }

    return p.data_high <= ((loaded_high + 3u) & ~3u);
}

// Swaps level `from`'s foreign data (`p`) in over level `loaded`'s, keeping the loaded program's
// bytes under it, and points code_word() at the foreign code. Returns the call's frame.
ForeignFrame& swap_foreign_in(ForeignProgram& p, int from, int loaded) {
    ForeignFrame& f = g_foreign.frames.emplace_back();

    f.from = from;
    f.loaded = loaded;
    f.saved.swap(p.spare_saved);
    f.saved.resize(p.data_high - p.low);
    std::memcpy(f.saved.data(), G(p.low), f.saved.size());
    f.entered.swap(p.spare_entered);
    f.entered.clear();
    std::memcpy(G(p.low), p.image.data(), f.saved.size());
    f.code_low = g_foreign_code.low;
    f.code_high = g_foreign_code.high;
    f.code = g_foreign_code.image;
    g_foreign_code.low = p.data_high;
    g_foreign_code.high = p.high;
    g_foreign_code.image = p.image.data() + (p.data_high - p.low);

    return f;
}

// Returns the loaded program's word at `at` during the call `f` into `p`: from the saved bytes
// where the foreign data lies now.
std::uint32_t loaded_word(const ForeignProgram& p, const ForeignFrame& f, gaddr at) {
    std::uint32_t w = 0;

    // The loaded program's bytes under the foreign data are in the saved copy.
    if (at >= p.low && at + 4 <= p.data_high) {
        std::memcpy(&w, f.saved.data() + (at - p.low), 4);
    } else {
        // Elsewhere the loaded program's word is in memory.
        std::memcpy(&w, G(at), 4);
    }

    return w;
}

// Carries each word of `blocks` into the foreign program `p`, moved to its places by `back`, and
// notes it in the call's frame `f`. Most globals are what they were at the last call: their
// translation is kept.
void carry_words_in(
    ForeignProgram& p,
    ForeignFrame& f,
    const std::vector<ForeignBlock>& blocks,
    const LevelMap& back
) {
    auto& [seen, became] = p.carried[f.loaded];
    std::size_t n = 0;

    // Carry each block's words into the foreign program, moved to its places.
    for (const ForeignBlock& b : blocks) {
        // Each word of the block, counting `n` over all the words carried.
        for (std::uint32_t k = 0; k < b.size; k += 4, ++n) {
            const std::uint32_t was = loaded_word(p, f, b.loaded + k);

            // A word not seen before is moved and kept.
            if (n >= seen.size()) {
                seen.push_back(was);
                became.push_back(foreign_moved(back, was));
            } else if (seen[n] != was) {
                // A word that changed since the last call is moved again.
                seen[n] = was;
                became[n] = foreign_moved(back, was);
            }

            const std::uint32_t w = became[n];

            std::memcpy(G(b.from + k), &w, 4);
            f.entered.push_back(w);
        }
    }
}

// Copies the tables carried whole into the foreign program `p` as they are, for the call `f`.
void copy_whole_in(ForeignProgram& p, const ForeignFrame& f) {
    // Copy each table carried whole.
    for (const ForeignBlock& b : p.whole[f.loaded]) {
        // A table under the foreign data is read from the saved bytes.
        if (b.loaded >= p.low && b.loaded + b.size <= p.data_high) {
            std::memcpy(G(b.from), f.saved.data() + (b.loaded - p.low), b.size);
        } else {
            // Elsewhere it is copied within memory.
            std::memmove(G(b.from), G(b.loaded), b.size);
        }
    }
}

// Carries back into the loaded program what the foreign code of the call `f` into `p` changed,
// moved to the loaded program's places by `there`: the rest of the loaded program's globals stay
// exactly as they were.
void carry_words_back(ForeignProgram& p, ForeignFrame& f, const LevelMap& there) {
    std::size_t n = 0;

    // Only what the foreign code changed goes back.
    for (const ForeignBlock& b : p.blocks[f.loaded]) {
        // Each word of each block, counting `n` as on the way in.
        for (std::uint32_t k = 0; k < b.size; k += 4, ++n) {
            std::uint32_t w = 0;

            std::memcpy(&w, G(b.from + k), 4);

            // The word is as it was carried in: the foreign code did not change it.
            if (n < f.entered.size() && w == f.entered[n]) {
                continue;
            }

            const std::uint32_t moved = foreign_moved(there, w);
            const gaddr at = b.loaded + k;

            // A word under the foreign data goes into the saved bytes, which go back below.
            if (at >= p.low && at + 4 <= p.data_high) {
                std::memcpy(f.saved.data() + (at - p.low), &moved, 4);
            } else {
                // Elsewhere it goes straight into memory.
                std::memcpy(G(at), &moved, 4);
            }
        }
    }
}

// Puts the loaded program back after the call `f` into `p`, keeping the foreign data for the next
// call, with the tables carried whole.
void swap_foreign_out(ForeignProgram& p, ForeignFrame& f) {
    // Copy back the tables carried whole that lie under the foreign data.
    for (const ForeignBlock& b : p.whole[f.loaded]) {
        // Only those under the foreign data; the rest go back below.
        if (b.loaded >= p.low && b.loaded + b.size <= p.data_high) {
            std::memcpy(f.saved.data() + (b.loaded - p.low), G(b.from), b.size);
        }
    }

    // Keep the foreign data for the next call, and put the loaded program back.
    std::memcpy(p.image.data(), G(p.low), f.saved.size());
    std::memcpy(G(p.low), f.saved.data(), f.saved.size());

    // Then the tables carried whole that lie outside it.
    for (const ForeignBlock& b : p.whole[f.loaded]) {
        // A table outside the foreign data goes back from the foreign image.
        if (!(b.loaded >= p.low && b.loaded + b.size <= p.data_high)) {
            std::memmove(G(b.loaded), p.image.data() + (b.from - p.low), b.size);
        }
    }

    // Put code_word()'s image back as the frame found it.
    g_foreign_code.low = f.code_low;
    g_foreign_code.high = f.code_high;
    g_foreign_code.image = f.code;
    p.spare_saved.swap(f.saved);
    p.spare_entered.swap(f.entered);
}

// Drops every program's runs, built again at the next call with the tables carried whole now.
void forget_runs() {
    // Each foreign program's runs.
    for (auto& [from, p] : g_foreign.programs) {
        p.blocks.clear();
        p.first_words.clear();
        p.whole.clear();
        p.carried.clear();
    }

    g_foreign.runs_stale = false;
}

// Returns where the loaded program's copy of `address` is, while another level's update runs; 0
// when no other level's update runs or the pair map does not have it.
gaddr foreign_code_of(gaddr address) {
    // No foreign call runs.
    if (g_foreign.frames.empty()) {
        return 0;
    }

    const ForeignFrame& f = g_foreign.frames.back();
    const std::scoped_lock hold(g_relocation.lock);
    const LevelMap& map = level_pair_map(f.loaded, f.from);
    const auto found = map.code.find(address);

    return found != map.code.end() ? found->second : 0;
}

}  // namespace

extern "C" {

int openrac_guest_foreign_enter(int from, int loaded) {
    // A level does not run in itself, and the executable is no foreign level.
    if (from == loaded || from < 0 || loaded < 0) {
        return -1;
    }

    std::unique_lock first(g_relocation.lock);
    ForeignProgram* p = foreign_program(from);

    // Its program cannot be loaded, or its place is not in memory.
    if (p == nullptr || !openrac::runtime::Memory::get().mapped(p->low, p->data_high - p->low)) {
        return -1;
    }

    // The foreign data must fit where the loaded program is.
    if (!foreign_data_fits(*p, loaded)) {
        return -1;
    }

    // Built while the loaded program is in memory: they read its code there.
    const std::vector<ForeignBlock>& blocks = foreign_blocks(*p, from, loaded);

    first.unlock();
    ForeignFrame& f = swap_foreign_in(*p, from, loaded);
    // Built with the foreign data in memory and its code read from its image (code_word()).
    const std::scoped_lock hold(g_relocation.lock);
    const LevelMap& back = level_pair_map(loaded, from);

    carry_words_in(*p, f, blocks, back);
    copy_whole_in(*p, f);
    g_functions.overlay = from;

    return 0;
}

void openrac_guest_foreign_leave(void) {
    // No call to leave.
    if (g_foreign.frames.empty()) {
        return;
    }

    ForeignFrame f = std::move(g_foreign.frames.back());

    g_foreign.frames.pop_back();
    ForeignProgram& p = g_foreign.programs[f.from];
    const std::scoped_lock hold(g_relocation.lock);
    const LevelMap& there = level_pair_map(f.from, f.loaded);

    carry_words_back(p, f, there);
    swap_foreign_out(p, f);
    g_functions.overlay = f.loaded;

    // The last call left: the runs of tables added during it are built now.
    if (g_foreign.frames.empty() && g_foreign.runs_stale) {
        forget_runs();
    }
}

void openrac_guest_foreign_carry_whole(int level, gaddr address, uint32_t size) {
    // Each table is carried once.
    for (const WholeTable& t : g_foreign.whole) {
        // Already carried.
        if (t.level == level && t.address == address) {
            return;
        }
    }

    g_foreign.whole.push_back({level, address, size});

    // A call runs: its leave needs the runs it entered with.
    if (!g_foreign.frames.empty()) {
        g_foreign.runs_stale = true;
        return;
    }

    forget_runs();
}

void openrac_guest_foreign_set(gaddr address, uint32_t value) {
    // Only an aligned word, while a foreign call runs.
    if (g_foreign.frames.empty() || (address & 3u) != 0) {
        return;
    }

    ForeignFrame& f = g_foreign.frames.back();
    ForeignProgram& p = g_foreign.programs[f.from];

    // Only a word of the foreign program's data.
    if (address < p.low || address + 4 > p.data_high) {
        return;
    }

    std::memcpy(G(address), &value, 4);
    // A carried word: what it was carried in as becomes this, so leave carries none of it back.
    const std::vector<ForeignBlock>& blocks = p.blocks[f.loaded];
    const std::vector<std::size_t>& first = p.first_words[f.loaded];

    auto after =
        std::upper_bound(blocks.begin(), blocks.end(), address, [](gaddr a, const ForeignBlock& b) {
            return a < b.from;
        });

    // Below the first run: not a carried word.
    if (after == blocks.begin()) {
        return;
    }

    const std::size_t i = static_cast<std::size_t>(after - blocks.begin()) - 1;

    // Past the end of its run: not a carried word.
    if (address >= blocks[i].from + blocks[i].size) {
        return;
    }

    const std::size_t n = first[i] + (address - blocks[i].from) / 4;

    // The word was carried in: leave carries none of it back.
    if (n < f.entered.size()) {
        f.entered[n] = value;
    }
}

uint32_t openrac_guest_level_word(int level, gaddr address) {
    const std::scoped_lock hold(g_relocation.lock);

    return level_reader(level, address);
}

void openrac_guest_forget_foreign(void) {
    g_foreign.programs.clear();
    g_foreign.frames.clear();
    g_foreign.runs_stale = false;
}

}  // extern "C"
