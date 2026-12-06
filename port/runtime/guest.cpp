// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The runtime side of guest.h: the game stack, string literals and statics in game memory (and
// their map in a snapshot), the table of functions by code address, the list of functions the game
// called that have no C yet, the reach file, and the relocation of addresses between a level's
// program and the copies of its code the other levels and the executable hold.
//
// Sources: the MIPS instruction encodings it decodes are the R5900's (documented: the MIPS IV
// instruction set).

#include "openrac/guest.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <map>
#include <mutex>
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

#include "common/env.h"
#include "common/log.h"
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
// g_answer_generation counts those resets: a thread's table empties itself when it moves.
std::atomic<unsigned> g_answer_generation{0};

// Makes every thread drop its kept answers at its next lookup. Any thread may call it.
void forget_answers() {
    g_answer_generation.fetch_add(1, std::memory_order_relaxed);
}

// A thread's table of kept answers, for keys made of `Parts`: one slot per hash of the key, the
// last key to land there kept.
//
// Meant to be thread_local, so it takes no lock. It empties itself when g_answer_generation moves.
template <typename... Parts>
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

    // The table has 2 to the power kSlotBits slots (1024).
    static constexpr int kSlotBits = 10;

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
        return static_cast<std::size_t>(h >> (64 - kSlotBits));
    }

    std::array<Entry, std::size_t{1} << kSlotBits> m_entries{};  // The slots.
    unsigned m_generation = 0;  // The g_answer_generation the slots were filled under.
};

// ---- String literals ----

// Guards the strings and statics below. Any thread may put a literal or a static in game memory.
// The two regions' allocations, from the string region's start and the statics region's ends.
std::mutex g_allocations_lock;
std::unordered_map<std::string, gaddr> g_strings;
gaddr g_strings_next = GUEST_STRINGS;
gaddr g_statics_next = GUEST_STATICS;
constexpr gaddr kStaticSitesBegin = GUEST_STATICS;
constexpr gaddr kStaticSitesEnd = GUEST_STATICS + GUEST_STATICS_SIZE;
gaddr g_static_sites_begin = GUEST_STATICS + GUEST_STATICS_SIZE;

// Where one call site's translated static sits, and its size in bytes.
struct StaticSite {
    gaddr address;       // Its first byte.
    std::uint32_t size;  // Its size in bytes.
};

// Each translated static, by its call-site id. Guarded by g_allocations_lock.
std::map<std::uint64_t, StaticSite> g_static_sites;
// Counts the allocations in the two regions (a diagnostic), and the times the maps were replaced by
// a snapshot's, which makes every GSTR and static call site look its address up again.
std::atomic<std::uint64_t> g_allocation_generation{0};
std::atomic<std::uint64_t> g_cache_generation{0};

// The head of a snapshot's allocation map, followed by `strings_count` StringMetadata records, each
// followed by its bytes, then `sites_count` SiteMetadata records. Read and written whole with
// memcpy, so the snapshot only loads in a build of the same layout.
struct AllocationMetadataHeader {
    char magic[8];
    std::uint32_t version;
    std::uint32_t strings_count;
    std::uint32_t sites_count;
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

// The map's magic and version, and the most bytes it may take in a snapshot (4 MiB, room for far
// more literals and statics than a game has).
constexpr char kAllocationMetadataMagic[8] = {'O', 'R', 'A', 'C', 'A', 'L', '1', '\0'};
constexpr std::uint32_t kAllocationMetadataVersion = 1;
constexpr std::size_t kAllocationMetadataCapacity = 4 * 1024 * 1024;

// ---- Functions by address ----

// A function of the port by the game's code address: its host function and its name.
struct Entry {
    openrac_host_fn fn;
    const char* name;
};

// The functions of one program, by code address.
using Table = std::unordered_map<gaddr, Entry>;

// The executable's functions, and each level overlay's, by overlay number.
Table g_exe;
std::map<int, Table> g_overlays;
// Functions registered at two or more addresses of one program: tiny functions the catalogue
// folded into one name (their bytes are the same but for the address they call), each place a
// different function. A call through one of their addresses goes where its code calls.
std::unordered_map<openrac_host_fn, int> g_ambiguous;
// Functions registered in two or more programs, by the overlay that registered them first: Up Your
// Arsenal's catalogue folds its one-call wrappers across the levels by a fingerprint without the
// call's address, so one name stands for each level's own wrapper (kSeveral: seen in several).
std::unordered_map<openrac_host_fn, int> g_folded;
// Not -1: that is the executable's overlay number (OPENRAC_OVERLAY_EXE).
constexpr int kSeveral = INT_MIN;
// Each game function's thunk (openrac_guest_call_regs), by its host function.
std::unordered_map<openrac_host_fn, openrac_regs_thunk> g_thunks;
// The overlay loaded now, which picks the table a lookup searches.
int g_overlay = OPENRAC_OVERLAY_EXE;
// The code address the last unknown call on this thread went to, for unknown_function's log.
thread_local gaddr g_unknown_target = 0;

// Returns true when OPENRAC_STRICT asks for an unknown code address to stop the port.
bool strict() {
    return openrac::env::flag(openrac::env::Var::Strict);
}

// Returns the overlay loaded now, when the game's loader has said how to know it; else null and
// g_overlay is used.
int (*g_overlay_source)(void) = nullptr;

// Returns the function at the game's code address `address` in the loaded overlay, else in the
// executable; null when neither has one. Updates g_overlay from g_overlay_source.
const Entry* find(gaddr address) {
    // The loader knows the overlay loaded now better than the last openrac_guest_set_overlay.
    if (g_overlay_source != nullptr) {
        g_overlay = g_overlay_source();
    }

    // A level's own functions come before the executable's.
    if (g_overlay != OPENRAC_OVERLAY_EXE) {
        auto level = g_overlays.find(g_overlay);

        // This overlay has functions registered.
        if (level != g_overlays.end()) {
            auto it = level->second.find(address);

            // This overlay has a function at the address.
            if (it != level->second.end()) {
                return &it->second;
            }
        }
    }

    auto it = g_exe.find(address);

    return it == g_exe.end() ? nullptr : &it->second;
}

// Stands in for a callback that is only `jr ra`: does nothing and returns 0 in v0.
std::uint64_t returns_nothing() {
    return 0;
}

// What a callback that is only `jr ra` with a constant put in v0 returns: the constant of the leaf
// the call was last looked up for (openrac_guest_function sets it before the call).
thread_local std::uint64_t g_leaf_value = 0;

// Returns the constant g_leaf_value holds for the leaf this thread looked up last.
std::uint64_t returns_leaf_value() {
    return g_leaf_value;
}

// The calls to code addresses no function has, by address (the reach file reports them).
std::mutex g_unknown_lock;
std::map<gaddr, int> g_unknown_calls;

// What a call through an unknown code address runs instead: logs the call and returns, so bring-up
// can go on (OPENRAC_STRICT=1 stops in openrac_guest_function instead). The first call is an error
// with its callers; later ones are verbose lines at 10, 100, 1000... calls.
void unknown_function() {
    std::scoped_lock hold(g_unknown_lock);
    const int calls = ++g_unknown_calls[g_unknown_target];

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
                g_unknown_target,
                calls,
                g_overlay
            );
        }
    }

    // The first call to this address says what it is and who made it.
    if (calls == 1) {
        error(
            "call to code address {:#010x}, which no function of the port has (overlay {})",
            g_unknown_target,
            g_overlay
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

// The functions the game called that have no C yet, with their call counts, and whether the first
// such call stops the port. Guarded by g_missing_lock.
std::mutex g_missing_lock;
std::map<std::string, unsigned long> g_missing;
bool g_stop_on_missing = false;
// The sites hostgen's C counts in (guest.h, openrac_reach_site), each once called; a stub's by
// name too, since its calls are on the site from the second on (g_missing has the first).
openrac_reach_site* g_reached = nullptr;
std::map<std::string, const openrac_reach_site*> g_stub_sites;

// A function's calls without C: openrac_guest_missing's count, and its stub's site's after the
// first (which openrac_guest_missing counted).
// Returns the calls of `name` without C: `direct` from openrac_guest_missing plus its stub site's.
unsigned long missing_count(const std::string& name, unsigned long direct) {
    const auto it = g_stub_sites.find(name);

    // The stub's site counts the first call too, which `direct` already has.
    return it == g_stub_sites.end() ? direct : direct - 1 + it->second->calls;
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
    std::scoped_lock hold(g_allocations_lock);
    const gaddr at = g_statics_next;

    // The statics fill upward and must not reach the translated statics, which fill downward.
    if (at + size > g_static_sites_begin) {
        fatalf("the statics region is full");
    }

    // Each static starts 16-byte aligned, so it can hold a quadword.
    g_statics_next = (at + size + 15) & ~15u;
    g_allocation_generation.fetch_add(1, std::memory_order_relaxed);

    return at;
}

void openrac_guest_get_allocation_state(openrac_guest_allocation_state* state) {
    // No state to fill.
    if (state == nullptr) {
        return;
    }

    std::scoped_lock hold(g_allocations_lock);

    state->strings_end = g_strings_next;
    state->statics_end = g_statics_next;
    state->static_sites_begin = g_static_sites_begin;
}

gaddr openrac_guest_static_site(uint32_t size, uint64_t site, int* fresh) {
    // Hostgen gives every static a non-zero site id and size; anything else is a bug in its C.
    if (site == 0 || size == 0 || fresh == nullptr) {
        fatalf("a translated static has an invalid call-site id or size");
    }

    std::scoped_lock hold(g_allocations_lock);
    const auto found = g_static_sites.find(site);

    // The site has its static already, from this run or from a snapshot.
    if (found != g_static_sites.end()) {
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
    if (g_static_sites_begin > kStaticSitesEnd
        || aligned > g_static_sites_begin - kStaticSitesBegin) {
        fatalf("the translated statics region is full");
    }

    const gaddr at = (g_static_sites_begin - aligned) & ~15u;

    // The new static would reach the statics openrac_guest_static placed upward.
    if (at < kStaticSitesBegin || at < g_statics_next) {
        fatalf("the translated statics region overlaps host statics");
    }

    g_static_sites_begin = at;
    g_static_sites.emplace(site, StaticSite{at, size});
    g_allocation_generation.fetch_add(1, std::memory_order_relaxed);
    *fresh = 1;

    return at;
}

uint64_t openrac_guest_cache_generation(void) {
    return g_cache_generation.load(std::memory_order_relaxed);
}

uint64_t openrac_guest_allocation_generation(void) {
    return g_allocation_generation.load(std::memory_order_relaxed);
}

gaddr openrac_guest_string(const char* s, size_t size) {
    std::scoped_lock hold(g_allocations_lock);
    std::string key(s, size);
    auto it = g_strings.find(key);

    // One literal is put in game memory once, and every use shares its address.
    if (it != g_strings.end()) {
        return it->second;
    }

    const gaddr at = g_strings_next;

    // No room left in the string region.
    if (at + size > GUEST_STRINGS + GUEST_STRINGS_SIZE) {
        fatalf("the string region is full");
    }

    std::memcpy(G(at), s, size);
    // The next literal starts 4-byte aligned, so it can be read a word at a time.
    g_strings_next = (at + static_cast<gaddr>(size) + 3) & ~3u;
    g_strings.emplace(std::move(key), at);
    g_allocation_generation.fetch_add(1, std::memory_order_relaxed);

    return at;
}

size_t openrac_guest_snapshot_metadata_capacity(void) {
    return kAllocationMetadataCapacity;
}

size_t openrac_guest_snapshot_metadata_size(void) {
    std::scoped_lock hold(g_allocations_lock);

    std::size_t size =
        sizeof(AllocationMetadataHeader) + g_static_sites.size() * sizeof(SiteMetadata);

    // Each literal adds its record and its bytes.
    for (const auto& [text, address] : g_strings) {
        (void)address;
        size += sizeof(StringMetadata) + text.size();
    }

    return size;
}

int openrac_guest_snapshot_metadata_save(void* output, size_t capacity, size_t* used) {
    // The caller needs a buffer and a place to put the size, and room for the header at least.
    if (output == nullptr || used == nullptr || capacity < sizeof(AllocationMetadataHeader)) {
        return -1;
    }

    std::scoped_lock hold(g_allocations_lock);

    std::size_t required =
        sizeof(AllocationMetadataHeader) + g_static_sites.size() * sizeof(SiteMetadata);

    // Each literal adds its record and its bytes; a record holds its size in 32 bits.
    for (const auto& [text, address] : g_strings) {
        (void)address;

        // Each literal's size must fit its record's 32-bit field.
        if (text.size() > UINT32_MAX) {
            return -1;
        }

        required += sizeof(StringMetadata) + text.size();
    }

    // The map must fit the buffer and the snapshot's limit, and each count fits its 32-bit field.
    if (required > capacity || required > kAllocationMetadataCapacity
        || g_strings.size() > UINT32_MAX || g_static_sites.size() > UINT32_MAX) {
        return -1;
    }

    auto* bytes = static_cast<std::uint8_t*>(output);
    AllocationMetadataHeader header{};

    std::memcpy(header.magic, kAllocationMetadataMagic, sizeof(kAllocationMetadataMagic));
    header.version = kAllocationMetadataVersion;
    header.strings_count = static_cast<std::uint32_t>(g_strings.size());
    header.sites_count = static_cast<std::uint32_t>(g_static_sites.size());
    header.used = static_cast<std::uint32_t>(required);
    header.allocations = {g_strings_next, g_statics_next, g_static_sites_begin};
    std::size_t at = sizeof(header);

    // The literals, each record followed by its bytes.
    for (const auto& [text, address] : g_strings) {
        const StringMetadata item{address, static_cast<std::uint32_t>(text.size())};

        // Stop before writing past the buffer.
        if (at + sizeof(item) + text.size() > capacity) {
            return -1;
        }

        std::memcpy(bytes + at, &item, sizeof(item));
        at += sizeof(item);
        std::memcpy(bytes + at, text.data(), text.size());
        at += text.size();
    }

    // Then the translated statics.
    for (const auto& [id, site] : g_static_sites) {
        const SiteMetadata item{id, site.address, site.size};

        // Stop before writing past the buffer.
        if (at + sizeof(item) > capacity) {
            return -1;
        }

        std::memcpy(bytes + at, &item, sizeof(item));
        at += sizeof(item);
    }

    // The header goes in last, with the size written.
    header.used = static_cast<std::uint32_t>(at);
    std::memcpy(bytes, &header, sizeof(header));
    *used = at;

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

    // The map must be this build's, of exactly `size` bytes, its region ends inside their regions,
    // and its allocation state the one the snapshot's game memory was saved with (`expected`).
    if (std::memcmp(header.magic, kAllocationMetadataMagic, sizeof(kAllocationMetadataMagic)) != 0
        || header.version != kAllocationMetadataVersion || header.used != size
        || header.allocations.strings_end < GUEST_STRINGS
        || header.allocations.strings_end > GUEST_STRINGS + GUEST_STRINGS_SIZE
        || header.allocations.statics_end > GUEST_STATICS + GUEST_STATICS_SIZE
        || header.allocations.statics_end < GUEST_STATICS
        || header.allocations.statics_end > header.allocations.static_sites_begin
        || header.allocations.static_sites_begin < kStaticSitesBegin
        || header.allocations.static_sites_begin > kStaticSitesEnd
        || std::memcmp(&header.allocations, expected, sizeof(*expected)) != 0) {
        return -1;
    }

    std::unordered_map<std::string, gaddr> strings;
    std::map<std::uint64_t, StaticSite> sites;
    const auto* bytes = static_cast<const std::uint8_t*>(input);
    std::size_t at = sizeof(header);

    // Read the literals into a new map, so a bad snapshot leaves the current one as it was.
    for (std::uint32_t i = 0; i < header.strings_count; ++i) {
        // The record must lie inside the buffer.
        if (at + sizeof(StringMetadata) > size) {
            return -1;
        }

        StringMetadata item{};

        std::memcpy(&item, bytes + at, sizeof(item));
        at += sizeof(item);

        // A literal must be non-empty, lie inside the string region below its saved end, and have
        // its bytes in the buffer.
        if (item.size == 0 || item.address < GUEST_STRINGS
            || item.size > GUEST_STRINGS + GUEST_STRINGS_SIZE - item.address
            || item.address + item.size > header.allocations.strings_end || at + item.size > size) {
            return -1;
        }

        std::string text(reinterpret_cast<const char*>(bytes + at), item.size);

        at += item.size;

        // Two records for one literal mean the map is damaged.
        if (!strings.emplace(std::move(text), item.address).second) {
            return -1;
        }
    }

    // Then the translated statics.
    for (std::uint32_t i = 0; i < header.sites_count; ++i) {
        // The record must lie inside the buffer.
        if (at + sizeof(SiteMetadata) > size) {
            return -1;
        }

        SiteMetadata item{};

        std::memcpy(&item, bytes + at, sizeof(item));
        at += sizeof(item);

        // A static must have a site id and a size, lie between the saved lowest static and the
        // region's end, and be the only one of its site.
        if (item.id == 0 || item.size == 0 || item.address < header.allocations.static_sites_begin
            || item.address > kStaticSitesEnd || item.size > kStaticSitesEnd - item.address
            || item.address + item.size > kStaticSitesEnd
            || !sites.emplace(item.id, StaticSite{item.address, item.size}).second) {
            return -1;
        }
    }

    // The records must fill the buffer exactly.
    if (at != size) {
        return -1;
    }

    // The maps must hold one entry per record.
    if (sites.size() != header.sites_count || strings.size() != header.strings_count) {
        return -1;
    }

    // No two translated statics may overlap.
    std::vector<std::pair<gaddr, gaddr>> site_ranges;

    site_ranges.reserve(sites.size());

    // Each translated static's range, start to end.
    for (const auto& [id, site] : sites) {
        (void)id;
        site_ranges.emplace_back(site.address, site.address + site.size);
    }

    std::sort(site_ranges.begin(), site_ranges.end());

    // Compare each range with the one before it.
    for (std::size_t i = 1; i < site_ranges.size(); ++i) {
        // Sorted by start, each range must end before the next one begins.
        if (site_ranges[i - 1].second > site_ranges[i].first) {
            return -1;
        }
    }

    // No two literals may overlap, and none may pass the string region's saved end.
    std::vector<std::pair<gaddr, gaddr>> string_ranges;

    string_ranges.reserve(strings.size());

    // Each literal's range, start to end.
    for (const auto& [text, address] : strings) {
        string_ranges.emplace_back(address, address + static_cast<gaddr>(text.size()));
    }

    std::sort(string_ranges.begin(), string_ranges.end());

    // The ranges are sorted, so the last one must end by the saved end.
    if (!string_ranges.empty() && string_ranges.back().second > header.allocations.strings_end) {
        return -1;
    }

    // Compare each range with the one before it.
    for (std::size_t i = 1; i < string_ranges.size(); ++i) {
        // Sorted by start, each range must end before the next one begins.
        if (string_ranges[i - 1].second > string_ranges[i].first) {
            return -1;
        }
    }

    // A cold restore may replace a process that has already allocated more
    // guest statics than the saved process had. The saved address map and
    // allocator boundary are authoritative; cache generations below make
    // translated call sites refresh their host-side cached addresses.
    std::scoped_lock hold(g_allocations_lock);

    g_strings = std::move(strings);
    g_static_sites = std::move(sites);
    g_strings_next = header.allocations.strings_end;
    g_statics_next = header.allocations.statics_end;
    g_static_sites_begin = header.allocations.static_sites_begin;
    g_allocation_generation.fetch_add(1, std::memory_order_relaxed);
    g_cache_generation.fetch_add(1, std::memory_order_relaxed);

    return 0;
}

void openrac_guest_register(int overlay, const openrac_fn_entry* entries, size_t count) {
    forget_answers();
    Table& table = overlay == OPENRAC_OVERLAY_EXE ? g_exe : g_overlays[overlay];
    std::unordered_map<openrac_host_fn, int> places;

    // Find the functions registered at two places of this program, or by two programs.
    for (size_t i = 0; i < count; i++) {
        // A second place in this program: a folded tiny function (g_ambiguous).
        if (++places[entries[i].fn] == 2) {
            g_ambiguous[entries[i].fn] = 1;
        }

        // A second program registering it: a wrapper folded across the levels (g_folded).
        if (auto [it, added] = g_folded.emplace(entries[i].fn, overlay);
            !added && it->second != overlay) {
            it->second = kSeveral;
        }
    }

    // Then add each function at its address.
    for (size_t i = 0; i < count; i++) {
        auto [it, added] = table.emplace(entries[i].address, Entry{entries[i].fn, entries[i].name});

        // A second, different function at one address keeps the first; the catalogue should not do
        // this.
        if (!added && it->second.fn != entries[i].fn) {
            warn(
                "two functions at {:#010x} in overlay {}: {} and {}; keeping the first",
                entries[i].address,
                overlay,
                it->second.name,
                entries[i].name
            );
        }
    }
}

void openrac_guest_unregister_all(void) {
    forget_answers();
    g_exe.clear();
    g_overlays.clear();
    g_ambiguous.clear();
    g_folded.clear();
    g_thunks.clear();
    g_overlay = OPENRAC_OVERLAY_EXE;
    g_cache_generation.fetch_add(1, std::memory_order_relaxed);
}

void openrac_guest_register_thunks(const openrac_thunk_entry* entries, size_t count) {
    // Add each game function's thunk; a function keeps the first one registered for it.
    for (size_t i = 0; i < count; i++) {
        g_thunks.emplace(entries[i].fn, entries[i].thunk);
    }
}

uint64_t openrac_guest_call_regs(
    gaddr address, const uint64_t* ints, const float* floats, float* result, int float_result
) {
    const openrac_host_fn fn = openrac_guest_function(address);

    *result = 0.0f;

    // A game function has a thunk that loads its arguments from the registers.
    if (auto it = g_thunks.find(fn); it != g_thunks.end()) {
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
    g_overlay = overlay;
}

int openrac_guest_overlay(void) {
    return g_overlay;
}

// Returns the code word at `at`: from another level's image while openrac_guest_foreign_enter has
// it swapped in, else from game memory.
std::uint32_t code_word(gaddr at);
// Returns where the loaded program's copy of `address` is, while another level's update runs; 0
// when no other level's update runs or the pair map does not have it.
gaddr foreign_code_of(gaddr address);

openrac_host_fn openrac_guest_function(gaddr address) {
    // The port has a function at this address.
    if (const Entry* e = find(address)) {
        // A folded wrapper (addiu sp, -16; sq ra; jal T; nop; lq ra; jr ra; addiu sp, 16) goes to
        // this place's own target, read from the program in memory. Up Your Arsenal's compiler
        // saves ra with sd/ld, and its catalogue folds such wrappers across the levels: Starship
        // Phoenix's place of func_L01_00451FB8 (0x00434898) calls func_0038DBD8's copy, not the HUD
        // message Veldin's calls (seen in game code: func_L01_00451FB8). A wrapper may call
        // another; four are followed at most.
        for (int depth = 0; depth < 4; ++depth) {
            const bool ambiguous = g_ambiguous.count(e->fn) != 0;
            const auto folded = g_folded.find(e->fn);

            // Only a function registered at two places, or by several programs, can be a folded
            // wrapper.
            if (!ambiguous && (folded == g_folded.end() || folded->second != kSeveral)) {
                break;
            }

            std::uint32_t w[7];

            // The wrapper's shape is seven words.
            for (int i = 0; i < 7; ++i) {
                w[i] = code_word(address + static_cast<gaddr>(i) * 4u);
            }

            const bool quad = ambiguous && w[1] == 0x7FBF0000u && w[4] == 0x7BBF0000u;  // sq/lq ra
            const bool dword = w[1] == 0xFFBF0000u && w[4] == 0xDFBF0000u;              // sd/ld ra

            // Not the wrapper's shape (jal is opcode 3): this place is the function itself.
            if (w[0] != 0x27BDFFF0u || !(quad || dword) || (w[2] >> 26) != 3 || w[3] != 0
                || w[5] != 0x03E00008u || w[6] != 0x27BD0010u) {
                break;
            }

            // A jal's target: its 26-bit word index, in the caller's 256 MB segment.
            const gaddr target = (address & 0xF0000000u) | ((w[2] & 0x03FFFFFFu) << 2);
            const Entry* t = find(target);

            // The port has no function at the target: keep the wrapper itself.
            if (t == nullptr) {
                break;
            }

            address = target;
            e = t;
        }

        openrac_guest_last_entry = address;
        openrac_guest_last_fn = e->fn;
        return e->fn;
    }

    // In another level's update (openrac_guest_foreign_enter), a callback the loaded program set
    // (its sound stream's, its interrupt's) still names the loaded program's place: that
    // function's copy in the program swapped in runs instead.
    if (const gaddr there = foreign_code_of(address);
        there != 0 && there != address && find(there) != nullptr) {
        return openrac_guest_function(there);
    }

    // A leaf that only returns (jr ra; and in its delay slot nothing, or v0 = 0): the tail of
    // another function, which the game points at as a callback that does nothing. Its two words
    // must be word-aligned and inside the 32 MB of main memory (0x02000000).
    if (address + 8 <= 0x02000000u && (address & 3) == 0) {
        std::uint32_t w[2];

        std::memcpy(w, G(address), sizeof(w));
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
            g_leaf_value = (w[1] >> 16) == 0x2402u
                               ? static_cast<std::uint64_t>(static_cast<std::int16_t>(k))
                               : k;
            return reinterpret_cast<openrac_host_fn>(&returns_leaf_value);
        }
    }

    // OPENRAC_STRICT stops at the first unknown address instead of going on.
    if (strict()) {
        fatalf(
            "call to code address {:#010x}, which no function of the port has (overlay {})",
            address,
            g_overlay
        );
    }

    g_unknown_target = address;

    return unknown_function;
}

gaddr openrac_guest_nearest(const uint32_t* places, int count, gaddr caller) {
    // places: (overlay + 1) << 24 | address; the loaded program's place nearest the caller (the
    // caller and the copy it calls come from one object file, so they sit together).
    const int overlay = g_overlay_source != nullptr ? g_overlay_source() : g_overlay;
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

// While another level's update runs (openrac_guest_foreign_enter), only that level's data is in
// memory, not its code: what reads code (the folded calls, the pair maps) reads it from its image.
gaddr g_foreign_code_low = 0, g_foreign_code_high = 0;
const std::uint8_t* g_foreign_code = nullptr;

std::uint32_t code_word(gaddr at) {
    std::uint32_t w;

    // The address is in the swapped-out level's code: read its image.
    if (at >= g_foreign_code_low && at + 4 <= g_foreign_code_high) {
        std::memcpy(&w, g_foreign_code + (at - g_foreign_code_low), 4);
    } else {
        std::memcpy(&w, G(at), 4);
    }

    return w;
}

// Returns the place of `places` the `k`th call to them in the caller's code goes to (see
// openrac_folded_call in guest.h); the caller's code is `size` bytes at `caller`. Remembers each
// answer for good, under its own lock.
static gaddr folded_call(const uint32_t* places, int count, gaddr caller, uint32_t size, int k) {
    const int overlay = g_overlay_source != nullptr ? g_overlay_source() : g_overlay;

    // Without the caller's code in main memory, the nearest place is the best answer.
    if (size == 0 || caller == 0 || caller + size > 0x02000000u) {
        return openrac_guest_nearest(places, count, caller);
    }

    static std::mutex lock;
    // The places come in a compound literal (automatic storage): keyed by content, not address.
    static std::map<std::tuple<int, gaddr, std::uint32_t, int, int>, gaddr> found;
    std::scoped_lock hold(lock);
    const auto key = std::make_tuple(overlay, caller, places[0], count, k);

    // Asked before for this caller: the answer kept.
    if (auto it = found.find(key); it != found.end()) {
        return it->second;
    }

    gaddr result = 0;
    int seen = 0;
    gaddr only = 0;  // the one place every call in the caller's code goes to, if they agree
    bool several = false;

    // Count the calls to the places in the caller's code, in order, until the `k`th.
    for (std::uint32_t i = 0; i * 4 < size && result == 0; ++i) {
        const std::uint32_t w = code_word(caller + i * 4);

        // Only jal (opcode 3) calls a place.
        if ((w >> 26) != 3) {
            continue;
        }

        // A jal's target: its 26-bit word index, in the caller's 256 MB segment.
        const gaddr target = (caller & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2);

        // Look for the target among the places.
        for (int p = 0; p < count; ++p) {
            const int o = static_cast<int>(places[p] >> 24) - 1;

            // A place of this program or the executable is a call to the family.
            if ((places[p] & 0x00FFFFFFu) == target && (o == overlay || o == OPENRAC_OVERLAY_EXE)) {
                // This is the call asked for.
                if (seen++ == k) {
                    result = target;
                }

                several = several || (only != 0 && only != target);
                only = target;
                break;
            }
        }
    }

    // The compiler merges the same code at the ends of several branches (cross-jumping), so the
    // caller's code can have fewer calls than its C: a call past the last one goes where they all
    // go when they agree (rac1: level 10's swoop flyer bobs with the place its other calls use).
    if (result == 0 && only != 0 && !several) {
        result = only;
    }

    // The code's calls do not say: the nearest place.
    if (result == 0) {
        result = openrac_guest_nearest(places, count, caller);
    }

    found.emplace(key, result);

    return result;
}

// Returns the address of `places` the caller's code forms the `k`th time (see
// openrac_folded_address in guest.h); `fallback` when it forms none or its code is not known.
// Remembers each answer for good, under its own lock.
static gaddr folded_address(
    const uint32_t* places, int count, gaddr caller, uint32_t size, int k, gaddr fallback
) {
    const int overlay = g_overlay_source != nullptr ? g_overlay_source() : g_overlay;

    // Without the caller's code in main memory, there is nothing to read.
    if (size == 0 || caller == 0 || caller + size > 0x02000000u) {
        return fallback;
    }

    static std::mutex lock;
    static std::map<std::tuple<int, gaddr, std::uint32_t, int, int>, gaddr> found;
    std::scoped_lock hold(lock);
    const auto key = std::make_tuple(overlay, caller, places[0], count, k);

    // Asked before for this caller: the answer kept.
    if (auto it = found.find(key); it != found.end()) {
        return it->second;
    }

    // The upper halves the code's lui instructions put in each register, as it reads in order.
    std::uint32_t high[32] = {};
    bool known[32] = {};
    gaddr result = 0;
    gaddr other = 0;      // a function's address the code forms that is none of the places
    bool called = false;  // the code calls one of the places
    int seen = 0;

    // Follow each register's lui and the addiu or ori that completes it, in order.
    for (std::uint32_t i = 0; i * 4 < size && result == 0; ++i) {
        const std::uint32_t w = code_word(caller + i * 4);
        const std::uint32_t op = w >> 26;
        const std::uint32_t rs = (w >> 21) & 31;
        const std::uint32_t rt = (w >> 16) & 31;

        // jal: a C calling through the address calls one of them.
        if (op == 0x03 && !called) {
            const gaddr target = (caller & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2);

            // Look for the target among the places.
            for (int p = 0; p < count && !called; ++p) {
                called = (places[p] & 0x00FFFFFFu) == target;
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
        bool family = false;

        // Look for the formed address among the places.
        for (int p = 0; p < count; ++p) {
            const int o = static_cast<int>(places[p] >> 24) - 1;

            // A place of this program or the executable is in the family.
            if ((places[p] & 0x00FFFFFFu) == formed && (o == overlay || o == OPENRAC_OVERLAY_EXE)) {
                // This is the address asked for.
                if (seen++ == k) {
                    result = formed;
                }

                family = true;
                break;
            }
        }

        // The first address of another function the code forms, for the warning below.
        if (!family && other == 0 && find(formed) != nullptr) {
            other = formed;
        }
    }

    // The code forms none of the places: the fallback.
    if (result == 0) {
        // The copy forms no address of the family but another function's: it takes a function of
        // its own (Gaspar's lava draw was one), which the fallback is not. A place for
        // split_places.tsv. (A C that calls through the address, where the code has a jal to one of
        // them, gets a copy of the same function: nothing to say.)
        if (other != 0 && !called) {
            warn(
                "the copy at {:#010x} (overlay {}) takes {:#010x}, not one its C names; it gets "
                "{:#010x}",
                caller,
                overlay,
                other,
                fallback
            );
        }

        result = fallback;
    }

    found.emplace(key, result);

    return result;
}

// Each translated folded call asks again every time it runs, so the answers are kept per thread
// (folded_call and folded_address remember them for good, by the caller's place).
gaddr openrac_folded_call(const uint32_t* places, int count, gaddr caller, uint32_t size, int k) {
    // Without the caller's code in main memory, there is nothing to keep.
    if (size == 0 || caller == 0 || caller + size > 0x02000000u) {
        return folded_call(places, count, caller, size, k);
    }

    const int overlay = g_overlay_source != nullptr ? g_overlay_source() : g_overlay;
    thread_local AnswerCache<int, gaddr, std::uint32_t, int, int> answers;

    return answers.remember({overlay, caller, places[0], count, k}, [&] {
        return folded_call(places, count, caller, size, k);
    });
}

gaddr openrac_folded_address(
    const uint32_t* places, int count, gaddr caller, uint32_t size, int k, gaddr fallback
) {
    // Without the caller's code in main memory, there is nothing to read.
    if (size == 0 || caller == 0 || caller + size > 0x02000000u) {
        return fallback;
    }

    const int overlay = g_overlay_source != nullptr ? g_overlay_source() : g_overlay;
    thread_local AnswerCache<int, gaddr, std::uint32_t, int, int, gaddr> answers;

    return answers.remember({overlay, caller, places[0], count, k, fallback}, [&] {
        return folded_address(places, count, caller, size, k, fallback);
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
    if (openrac_host_fn fn = search(g_exe)) {
        return fn;
    }

    // Then each level's, in overlay order.
    for (const auto& [overlay, table] : g_overlays) {
        // The first level that has the name wins.
        if (openrac_host_fn fn = search(table)) {
            return fn;
        }
    }

    return nullptr;
}

void openrac_guest_missing(const char* name) {
    {
        std::scoped_lock hold(g_missing_lock);

        // Only the first call to a function is reported; later ones are counted.
        if (g_missing[name]++ != 0) {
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
    if (g_stop_on_missing) {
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
    std::scoped_lock hold(g_missing_lock);
    unsigned long calls = 0;

    // Add up each function's calls.
    for (const auto& [name, count] : g_missing) {
        calls += missing_count(name, count);
    }

    // The caller may not want the count of functions.
    if (functions != nullptr) {
        *functions = static_cast<unsigned>(g_missing.size());
    }

    return calls;
}

const char* openrac_guest_missing_at(unsigned index, unsigned long* calls) {
    std::scoped_lock hold(g_missing_lock);

    // An index past the list has no function.
    if (index >= g_missing.size()) {
        return nullptr;
    }

    auto it = g_missing.begin();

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
        std::scoped_lock hold(g_missing_lock);
        site->next = g_reached;
        g_reached = site;

        // A stub's later calls are counted on its site; note it so missing_count adds them.
        if (stub) {
            g_stub_sites.emplace(site->name, site);
        }
    }

    // The first call to a stub is reported as missing C, once.
    if (stub) {
        openrac_guest_missing(site->name);  // logged, counted once, the stop on missing
    }
}

int openrac_guest_write_reach(const char* path, const char* game, long frames) {
    // Written beside and moved in place: a run stopped half way through leaves the last whole one.
    const std::string part = std::string(path) + ".part";
    std::FILE* f = std::fopen(part.c_str(), "w");

    // No file, no report; the last one stays.
    if (f == nullptr) {
        return 0;
    }

    std::scoped_lock hold(g_missing_lock);

    std::fputs("{\"game\": ", f);
    json_string(f, game);
    std::fprintf(f, ", \"frames\": %ld, \"sites\": [", frames);
    bool first = true;

    // Each reached site of hostgen's C, newest first.
    for (const openrac_reach_site* s = g_reached; s != nullptr; s = s->next) {
        std::fputs(first ? "\n  {\"name\": " : ",\n  {\"name\": ", f);
        first = false;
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
    for (const auto& [name, count] : g_missing) {
        // A stub's calls were written with its site above.
        if (g_stub_sites.count(name) != 0) {
            continue;
        }

        std::fputs(first ? "\n  {\"name\": " : ",\n  {\"name\": ", f);
        first = false;
        json_string(f, name.c_str());
        std::fprintf(f, ", \"kind\": \"missing\", \"calls\": %lu}", count);
    }

    {
        std::scoped_lock unknown(g_unknown_lock);

        // Then each unknown code address the game called.
        for (const auto& [address, calls] : g_unknown_calls) {
            std::fputs(first ? "\n  {\"name\": " : ",\n  {\"name\": ", f);
            first = false;
            std::fprintf(
                f, "\"0x%08X\", \"kind\": \"unknown-call\", \"calls\": %d}", address, calls
            );
        }
    }
    // Accesses to memory that is not there (OPENRAC_SOFT_FAULTS).
    std::fputs("\n], \"faults\": [", f);
    first = true;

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

    std::fputs("\n]}\n", f);
    const bool ok = std::fclose(f) == 0;

    // A report not written whole is not moved over the last one.
    if (!ok) {
        return 0;
    }
#if defined(_WIN32)
    // The Windows CRT's rename refuses an existing destination. Replace it in one operation, so a
    // failed move keeps the last whole report.
    return MoveFileExA(part.c_str(), path, MOVEFILE_REPLACE_EXISTING) != 0 ? 1 : 0;
#else
    return std::rename(part.c_str(), path) == 0 ? 1 : 0;
#endif
}

void openrac_guest_stop_on_missing(int stop) {
    g_stop_on_missing = stop != 0;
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
        std::free(names);
    }
#endif
}

void openrac_guest_set_overlay_source(int (*current)(void)) {
    g_overlay_source = current;
}

void openrac_guest_report_missing(void) {
    std::scoped_lock hold(g_missing_lock);

    // Nothing to report.
    if (g_missing.empty()) {
        return;
    }

    std::vector<std::pair<std::string, unsigned long>> calls;

    // Most called first.
    for (const auto& [name, count] : g_missing) {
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

// The value $gp holds in every program, set by openrac_guest_set_relocation.
gaddr g_relocate_gp = 0;
bool g_pair_neighbours = false;  // openrac_guest_set_level_range
// A global formed by an offset from a whole address (a field, a loop's end) gives way to a pair
// formed from the global's own lui and low half when the two disagree
// (openrac_guest_set_level_range, Going Commando only: rac1's pairs stay as they were).
bool g_direct_pairs_win = false;
// The executable's code, kept as loaded, and the address it starts at.
std::vector<std::uint8_t> g_exe_code;
gaddr g_exe_base = 0;
// Each level's map, by overlay. Guarded by g_relocate_lock.
std::map<int, LevelMap> g_level_maps;
// Guards the level maps and the lookups that fill them.
std::mutex g_relocate_lock;

// Returns the overlay loaded now, updating g_overlay from g_overlay_source when there is one.
int current_overlay() {
    // The loader knows the overlay loaded now better than the last openrac_guest_set_overlay.
    if (g_overlay_source != nullptr) {
        g_overlay = g_overlay_source();
    }

    return g_overlay;
}

// Returns the word at `at` of the executable's code as loaded; 0 outside it.
std::uint32_t exe_word(gaddr at) {
    std::uint32_t w = 0;

    // Outside the executable's code there is no word to read.
    if (at >= g_exe_base && at + 4 <= g_exe_base + g_exe_code.size()) {
        std::memcpy(&w, g_exe_code.data() + (at - g_exe_base), 4);
    }

    return w;
}

// The program a pair map's copies are read from when it is not the one in memory (level_pair_map:
// an imported class's level paired with the level of another, both from the disc).
thread_local std::uint32_t (*g_pair_copies_reader)(gaddr at) = nullptr;

// Returns the word at `at` of the copies' program: g_pair_copies_reader's, else memory's.
std::uint32_t game_word(gaddr at) {
    return g_pair_copies_reader != nullptr ? g_pair_copies_reader(at) : code_word(at);
}

// Returns the word at `at` of the program of level g_pair_copies_level, read from the disc; the
// word in memory when that program does not hold `at`.
std::uint32_t level_copy_word(gaddr at);
// The level CopiesFrom made the copies' program; -1 for none. Per thread.
thread_local int g_pair_copies_level = -1;

// While it lives, a pair map's copies are read from `level`'s own program (from the disc) when that
// level is not the one in memory, so a map of an imported class's level pairs its own code. Puts
// back the reader it found when it goes. Not copyable.
struct CopiesFrom {
    std::uint32_t (*was)(gaddr);
    int was_level;

    // Swaps in `level`'s reader, keeping the one it replaces.
    explicit CopiesFrom(int level) : was(g_pair_copies_reader), was_level(g_pair_copies_level) {
        // The executable and the loaded level are read from memory as they are.
        if (level != OPENRAC_OVERLAY_EXE && level != current_overlay()) {
            g_pair_copies_level = level;
            g_pair_copies_reader = level_copy_word;
        }
    }

    ~CopiesFrom() {
        g_pair_copies_reader = was;
        g_pair_copies_level = was_level;
    }

    CopiesFrom(const CopiesFrom&) = delete;
    CopiesFrom& operator=(const CopiesFrom&) = delete;
};

// Reads the word at `at` of program `program`'s code.
using WordReader = std::uint32_t (*)(int program, gaddr at);

// The general register an EE instruction writes, or 0 (none, or $zero).
// Returns the general register the EE instruction `w` writes, or 0 (none, or $zero).
std::uint32_t writes_gpr(std::uint32_t w) {
    const std::uint32_t op = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31, rd = (w >> 11) & 31;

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
// (pair_code's `derived`, Going Commando only: g_direct_pairs_win). Such a pair is right for a
// field, but not for an address past the end of a block, which another program can follow with
// other data. Going Commando's executable has the 300 particle records at 0x0022C9A0 and the debris
// slots right after them at 0x00232760, where Oozla has its fade list (0x002502C0) between the two:
// the particle loop's end pointer (base + 0x5DC0) pairs 0x00232760 with the fade list, and the
// debris C (func_0032ABC0) would write its slots over it (seen in game code: func_00329488). A pair
// formed from the address's own halves replaces a derived one that disagrees.
using Derived = std::unordered_set<gaddr>;

// Pairs the address operands of a function's code (at `exe` in `program`, read with `reference`)
// and its copy (at `level`, read with game_word), over `size` bytes: known register values (lui,
// then addiu or ori), loads and stores through them or through $gp. The two codes are the same
// instructions apart from addresses, so every pair computed in step is a correspondence.
//
// Adds each address in [`low`, `high`) to `out` with the copy's offset from it; the first pair of
// an address stays, except as `derived` says. Past the first `own` bytes (a piece's code run on
// into the next pieces, piece_bytes) only an address whose high half was formed before them is
// paired: the later pieces pair the rest at their own places. `derived`, when given, gets the
// addresses paired by an offset from a whole address (Derived).
void pair_code(
    WordReader reference,
    int program,
    gaddr exe,
    gaddr level,
    std::uint32_t size,
    gaddr low,
    gaddr high,
    std::map<gaddr, std::int32_t>& out,
    std::uint32_t own = UINT32_MAX,
    Derived* derived = nullptr
) {
    // Each register's value in the reference code and in the copy, while it is known.
    std::uint32_t ve[32] = {}, vl[32] = {};
    bool known[32] = {};
    bool whole[32] = {};            // a known value is a whole address (an add completed it)
    std::uint32_t origin[32] = {};  // where a known value's high half was formed

    // A branch's target gets the registers as the branch leaves them (after its delay slot), so a
    // value formed in a delay slot (lui in a branch-likely's slot, the addiu at the target) pairs.
    struct Registers {
        std::uint32_t ve[32], vl[32], origin[32];
        bool known[32], whole[32];
    };

    // The registers each branch target gets, by offset; the branch waiting for its delay slot.
    std::map<std::uint32_t, Registers> at_target;
    std::uint32_t pending_from = 0, pending_target = 0;
    bool pending = false;

    // A call leaves only the callee-saved registers, but its delay slot runs before it: the
    // compiler often forms an argument's address there (jal f; addiu $a1, $a1, %lo(x)), so the
    // registers are forgotten after the slot, not at the jal.
    // Called at the instruction after a call's delay slot.
    const auto forget_call = [&known] {
        // Each register a call may change is forgotten.
        for (int r = 1; r < 32; ++r) {
            // s0 to s7, gp, sp and fp are callee-saved.
            if (!((r >= 16 && r <= 23) || r == 28 || r == 29 || r == 30)) {
                known[r] = false;
            }
        }
    };
    std::uint32_t call_slot = 0;
    bool call = false;
    // A branch-likely's delay slot runs only when the branch is taken: the code after the slot is
    // reached with the registers as they were before it. Going Commando's func_L00_0032A258 (beql
    // $v0, $zero, ...; lui $v0, %hi(D_001AA380)) goes on to use $v0 as a call's result (sw $s7,
    // 0x64($v0)), not as the lui formed it (seen in game code: func_L00_0032A258).
    Registers annulled{};
    std::uint32_t likely_from = 0;
    bool likely = false;
    // $gp is the global pointer until the code writes it: Going Commando's collision code uses it
    // as a work register (sq $zero, -0x10($gp)), which is no global (seen in game code:
    // func_00274D90).
    bool gp_global = true;

    // Read both codes in step, one instruction at a time, until they differ or `size` ends.
    for (std::uint32_t i = 0; i + 4 <= size; i += 4) {
        // The call's delay slot has run: the registers it does not save are gone.
        if (call && i == call_slot + 4) {
            forget_call();
            call = false;
        }

        // The branch's delay slot has run: its target gets the registers as they are now.
        if (pending && i == pending_from + 8) {
            Registers& r = at_target[pending_target];

            std::memcpy(r.ve, ve, sizeof(ve));
            std::memcpy(r.vl, vl, sizeof(vl));
            std::memcpy(r.origin, origin, sizeof(origin));
            std::memcpy(r.known, known, sizeof(known));
            std::memcpy(r.whole, whole, sizeof(whole));
            pending = false;
        }

        // A branch-likely's annulled slot: the code after it gets the registers from before it.
        if (likely && i == likely_from + 8) {
            std::memcpy(ve, annulled.ve, sizeof(ve));
            std::memcpy(vl, annulled.vl, sizeof(vl));
            std::memcpy(origin, annulled.origin, sizeof(origin));
            std::memcpy(known, annulled.known, sizeof(known));
            std::memcpy(whole, annulled.whole, sizeof(whole));
            likely = false;
        }

        // A branch target: the registers known on the branch's way in are known here too.
        if (auto t = at_target.find(i); t != at_target.end()) {
            // Copy each register known at the branch.
            for (int r = 0; r < 32; ++r) {
                // Only registers known at the branch are set.
                if (t->second.known[r]) {
                    ve[r] = t->second.ve[r];
                    vl[r] = t->second.vl[r];
                    origin[r] = t->second.origin[r];
                    known[r] = true;
                    whole[r] = t->second.whole[r];
                }
            }
        }

        const std::uint32_t we = reference(program, exe + i), wl = game_word(level + i);
        const std::uint32_t op = we >> 26;

        // Different opcodes: not the same code any more (the copy ends, or another function).
        if (op != (wl >> 26)) {
            break;  // not the same code any more (the copy ends, or another function)
        }

        // beq to bgtz, their likely forms, regimm (bltz and the like) and the FPU's bc1.
        const bool branch = (op >= 0x04 && op <= 0x07) || (op >= 0x14 && op <= 0x17) || op == 0x01
                            || (op == 0x11 && ((we >> 21) & 31) == 8);

        // A branch hands its registers on to its target.
        if (branch) {
            // The target, from the 16-bit word offset after the delay slot.
            const std::int32_t offset = static_cast<std::int16_t>(we & 0xFFFF);

            const std::int64_t target =
                static_cast<std::int64_t>(i) + 4 + static_cast<std::int64_t>(offset) * 4;

            // Only a forward target inside the code is reached in this pass.
            if (target > static_cast<std::int64_t>(i) + 4
                && target < static_cast<std::int64_t>(size)) {
                pending = true;
                pending_from = i;
                pending_target = static_cast<std::uint32_t>(target);
            }

            const std::uint32_t bt = (we >> 16) & 31;

            // The likely forms: beql to bgtzl, bltzl and its kin, bc1fl and bc1tl.
            if ((op >= 0x14 && op <= 0x17) || (op == 0x01 && (bt & 0x0E) == 0x02)
                || (op == 0x11 && (bt & 2) != 0)) {
                std::memcpy(annulled.ve, ve, sizeof(ve));
                std::memcpy(annulled.vl, vl, sizeof(vl));
                std::memcpy(annulled.origin, origin, sizeof(origin));
                std::memcpy(annulled.known, known, sizeof(known));
                std::memcpy(annulled.whole, whole, sizeof(whole));
                likely_from = i;
                likely = true;
            }
        }

        // The register fields, and each code's 16-bit offset sign-extended.
        const std::uint32_t rs = (we >> 21) & 31, rt = (we >> 16) & 31;
        const std::int32_t se = static_cast<std::int16_t>(we & 0xFFFF);
        const std::int32_t sl = static_cast<std::int16_t>(wl & 0xFFFF);

        // lui sets a register's upper half: a new known value, formed here.
        if (op == 0x0F) {
            ve[rt] = (we & 0xFFFF) << 16;
            vl[rt] = (wl & 0xFFFF) << 16;
            origin[rt] = i;
            known[rt] = true;
            whole[rt] = false;
            continue;
        }

        // The loads (with lq and ld), the stores (with sq and sd), the FPU's, and the adds.
        const bool load = (op >= 0x20 && op <= 0x27) || op == 0x37 || op == 0x1E;
        const bool store = (op >= 0x28 && op <= 0x2F) || op == 0x3F || op == 0x1F;
        const bool fpu = op == 0x31 || op == 0x39;  // lwc1, swc1: an address, no GPR written
        const bool add = op == 0x09 || op == 0x19 || op == 0x0D;  // addiu, daddiu, ori
        std::uint32_t ae = 0, al = 0, formed = i;
        bool have = false, offset = false;

        // An access through $gp, while it is the global pointer, names a global.
        if ((load || store || fpu || add) && rs == 28 && gp_global && g_relocate_gp != 0) {
            ae = g_relocate_gp + se;
            al = g_relocate_gp + sl;
            have = true;
        } else if ((load || store || fpu || add) && known[rs]) {
            // Or through a register that holds a known value.
            ae = op == 0x0D ? (ve[rs] | (we & 0xFFFF)) : ve[rs] + se;
            al = op == 0x0D ? (vl[rs] | (wl & 0xFFFF)) : vl[rs] + sl;
            formed = origin[rs];
            have = true;
            offset = whole[rs];
        }

        // What the instruction writes is no longer a known value (unless it is the address formed
        // here by addiu/ori); a call leaves only the callee-saved registers.
        const std::uint32_t funct = we & 0x3F, rd = (we >> 11) & 31;

        // Code that writes $gp uses it as a work register from then on.
        if (writes_gpr(we) == 28) {
            gp_global = false;
        }

        // Follow each register's value through what the instruction writes.
        if (op == 0x00 && (funct == 0x21 || funct == 0x25 || funct == 0x2D) && rt == 0 && rd != 0) {
            // A move (addu, or, daddu with $zero): the value goes along.
            ve[rd] = ve[rs];
            vl[rd] = vl[rs];
            origin[rd] = origin[rs];
            known[rd] = known[rs];
            whole[rd] = whole[rs];
        } else if (op == 0x00 || op == 0x1C) {
            // Other special and mmi results are no known value; jalr is a call.
            known[rd] = false;

            // jalr calls as jal does.
            if (op == 0x00 && funct == 0x09) {
                call = true;
                call_slot = i + 4;
            }
        } else if (op == 0x03) {
            // jal: the registers are forgotten after its delay slot.
            call = true;
            call_slot = i + 4;
        } else if (add) {
            // addiu, daddiu and ori: the result is known when the address was.
            known[rt] = have;
            whole[rt] = have;

            // An add of a known value forms a whole address.
            if (have) {
                ve[rt] = ae;
                vl[rt] = al;
                origin[rt] = formed;
            }
        } else if (load || (op >= 0x08 && op <= 0x0E) || op == 0x18) {
            // Other immediates and the loads leave no known value.
            known[rt] = false;
        }

        // No address here, or one formed past the code this piece owns (`own`).
        if (!have || (i >= own && formed >= own)) {
            continue;
        }

        // Only an address in the range asked for is a pair.
        if (ae - low < high - low) {
            const auto delta = static_cast<std::int32_t>(al - ae);

            // The first pair of an address stays.
            const auto [pair, added] = out.emplace(ae, delta);

            // Going Commando keeps the derived pairs apart.
            if (derived != nullptr) {
                // A derived pair is noted; a pair of the address's own halves replaces a derived
                // one.
                if (added && offset) {
                    derived->insert(ae);
                } else if (!added && !offset && pair->second != delta && derived->erase(ae) != 0) {
                    pair->second = delta;  // its own halves: the derived pair gives way
                    continue;
                }
            }

            // OPENRAC_TRACE_RELOCATION: two functions the catalogue calls copies disagree on a
            // global.
            if (!added && pair->second != delta
                && openrac::env::flag(openrac::env::Var::TraceRelocation)) {
                warn(
                    "{:#x} pairs to {:#x} and to {:#x} (at {:#x})",
                    ae,
                    ae + pair->second,
                    al,
                    level + i
                );
            }
        }
    }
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

// Pairs the functions of `own` the catalogue has no copy of, where each sits the same distance
// after a neighbour that has one and its instructions, addresses aside, are that neighbour's copy's
// next ones: programs are linked from the same objects, so that is its copy. Going Commando's two
// callback lists (func_0027CE18 and its twin) are in every level and in no row of the catalogue,
// and search_pair finds each twice (seen in game code: func_0027CE18). The parameters are
// pair_programs'.
void pair_neighbours(
    WordReader reference,
    int program,
    const Functions& own,
    const std::unordered_map<openrac_host_fn, std::vector<gaddr>>& copies,
    gaddr low,
    gaddr high,
    bool skip_same_place,
    std::unordered_map<gaddr, gaddr>& code,
    std::map<gaddr, std::int32_t>& out,
    Derived* derived
) {
    gaddr from = 0, to = 0;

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
            same = without_addresses(reference(program, at + i))
                   == without_addresses(game_word(place + i));
        }

        // Not the same code: not its copy.
        if (!same) {
            continue;
        }

        // A copy at the same place is no move to note.
        if (!(skip_same_place && place == at)) {
            code.emplace(at, place);
        }

        pair_code(reference, program, at, place, size, low, high, out, UINT32_MAX, derived);
        from = at;
        to = place;
    }
}

// Pairs each function of a reference program (`own`: its places and host functions, in address
// order, read with `reference` from `program`) with its copies in the loaded program: code
// addresses into `code`, globals in [`low`, `high`) into `out` (the first pair of an address kept).
// `skip_same_place` leaves out a code address whose copy is at the same place.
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
    WordReader reference,
    int program,
    const Functions& own,
    std::unordered_map<openrac_host_fn, std::vector<gaddr>> copies,
    gaddr low,
    gaddr high,
    bool skip_same_place,
    std::unordered_map<gaddr, gaddr>& code,
    std::map<gaddr, std::int32_t>& out
) {
    // The derived pairs are kept apart only when a pair of the address's own halves wins.
    Derived derived_pairs;
    Derived* derived = g_direct_pairs_win ? &derived_pairs : nullptr;

    // How many places each function has in the reference, and which of them each is.
    std::unordered_map<openrac_host_fn, std::size_t> own_count, own_rank;

    // Count each function's places in the reference.
    for (const auto& [address, fn] : own) {
        ++own_count[fn];
    }

    // Take each function's copies in address order.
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

        auto [size, first] = piece_bytes(reference, program, own, k);

        // A piece with no copy here pairs nothing, so its bytes are the function's before it (rac2:
        // a level's function its C names by address, listed in the middle of an executable one).
        for (std::size_t j = k + 1; j < own.size() && first < size; ++j) {
            const auto next = copies.find(own[j].second);

            // A piece with a copy ends the run.
            if (next != copies.end() && !next->second.empty()) {
                break;
            }

            first = j + 1 < own.size() ? own[j + 1].first - own[k].first : size;
        }

        const gaddr at = own[k].first;

        // One copy, or one per place: the k-th place pairs with the k-th copy.
        if (places.size() == 1 || places.size() == own_count[own[k].second]) {
            const gaddr place = places.size() == 1 ? places[0] : places[rank];

            // A copy at the same place is no move to note.
            if (!(skip_same_place && place == at)) {
                code.emplace(at, place);
            }

            pair_code(reference, program, at, place, size, low, high, out, first, derived);
            continue;
        }

        // Several copies, fewer places: the code address goes to the lowest copy.
        if (!(skip_same_place && places[0] == at)) {
            code.emplace(at, places[0]);
        }

        // Then keep only the pairs every copy forms the same way.
        std::map<gaddr, std::int32_t> agreed;

        pair_code(reference, program, at, places[0], size, low, high, agreed, first);

        // Pair the other copies and compare.
        for (std::size_t c = 1; c < places.size() && !agreed.empty(); ++c) {
            std::map<gaddr, std::int32_t> other;

            pair_code(reference, program, at, places[c], size, low, high, other, first);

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

    // Going Commando's programs pair the functions left out of the catalogue too.
    if (g_pair_neighbours) {
        pair_neighbours(
            reference, program, own, copies, low, high, skip_same_place, code, out, derived
        );
    }
}

// Returns the executable-to-level map of overlay `overlay`, built the first time it is asked for.
LevelMap& level_map(int overlay) {
    auto found = g_level_maps.find(overlay);

    // Built before.
    if (found != g_level_maps.end()) {
        return found->second;
    }

    LevelMap& map = g_level_maps[overlay];
    auto level = g_overlays.find(overlay);

    // An overlay with no functions registered has nothing to pair.
    if (level == g_overlays.end()) {
        return map;
    }

    // The executable's functions in address order, for their sizes.
    Functions exe;

    exe.reserve(g_exe.size());

    // Each executable function's place.
    for (const auto& [address, entry] : g_exe) {
        exe.emplace_back(address, entry.fn);
    }

    std::sort(exe.begin(), exe.end());
    std::unordered_map<openrac_host_fn, std::vector<gaddr>> copies;

    // Each level function's places, by host function.
    for (const auto& [address, entry] : level->second) {
        copies[entry.fn].push_back(address);
    }

    std::map<gaddr, std::int32_t> pairs;
    const CopiesFrom reading(overlay);

    pair_programs(
        exe_reader,
        0,
        exe,
        std::move(copies),
        openrac_relocate_low,
        openrac_relocate_high,
        true,
        map.code,
        pairs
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

// A piece of a level's program as the disc has it: where it loads and its bytes.
struct Chunk {
    gaddr base;
    std::vector<std::uint8_t> bytes;
};

// Loads a level's program into g_level_programs (openrac_guest_set_level_programs), the programs
// loaded so far by level, and each pair of levels' map, by (from, loaded).
void (*g_level_program_source)(int level) = nullptr;
std::map<int, std::vector<Chunk>> g_level_programs;
std::map<std::pair<int, int>, LevelMap> g_level_pair_maps;  // (from, loaded)
std::vector<openrac_level_copy> g_level_copies;             // openrac_guest_add_level_copies
// The addresses a level's program can name (openrac_guest_set_level_range).
gaddr g_level_low = 0x0015F000u, g_level_high = 0x00400000u;

// Returns level `level`'s program, loading it the first time it is asked for; empty when it cannot
// be loaded.
const std::vector<Chunk>& level_program(int level) {
    auto found = g_level_programs.find(level);

    // Not loaded yet: ask for it once, and keep an empty one if it cannot be.
    if (found == g_level_programs.end()) {
        g_level_programs[level];

        // The game's loader fills g_level_programs[level].
        if (g_level_program_source != nullptr) {
            g_level_program_source(level);  // fills g_level_programs[level]
        }

        found = g_level_programs.find(level);
    }

    return found->second;
}

// Returns the word at `at` of level `level`'s program; 0 outside it.
std::uint32_t level_reader(int level, gaddr at) {
    // Find the piece that holds `at`.
    for (const Chunk& c : level_program(level)) {
        // The word must lie wholly inside the piece.
        if (at >= c.base && at + 4 <= c.base + c.bytes.size()) {
            std::uint32_t w;

            std::memcpy(&w, c.bytes.data() + (at - c.base), 4);
            return w;
        }
    }

    return 0;
}

std::uint32_t level_copy_word(gaddr at) {
    // Find the piece that holds `at`.
    for (const Chunk& c : level_program(g_pair_copies_level)) {
        // The word must lie wholly inside the piece; else memory's.
        if (at >= c.base && at + 4 <= c.base + c.bytes.size()) {
            std::uint32_t w;

            std::memcpy(&w, c.bytes.data() + (at - c.base), 4);
            return w;
        }
    }

    return code_word(at);
}

// Returns the map from level `from`'s addresses to the copies in level `loaded`'s program (the
// executable's when `loaded` is OPENRAC_OVERLAY_EXE), built the first time it is asked for.
LevelMap& level_pair_map(int from, int loaded) {
    const auto key = std::make_pair(from, loaded);
    auto found = g_level_pair_maps.find(key);

    // Built before.
    if (found != g_level_pair_maps.end()) {
        return found->second;
    }

    LevelMap& map = g_level_pair_maps[key];
    auto source = g_overlays.find(from);
    // With no level loaded, the copies are the executable's: a level function the executable also
    // carries (rac1 PAL v1 and NTSC-J: the title's card menu), paired at its boot place.
    auto level = g_overlays.find(loaded);

    const Table* loaded_table = loaded == OPENRAC_OVERLAY_EXE ? &g_exe
                                : level != g_overlays.end()   ? &level->second
                                                              : nullptr;

    // Without both levels' functions and the source program, there is nothing to pair.
    if (source == g_overlays.end() || loaded_table == nullptr || level_program(from).empty()) {
        return map;
    }

    Functions own;

    own.reserve(source->second.size());

    // The source level's functions, in address order below.
    for (const auto& [address, entry] : source->second) {
        own.emplace_back(address, entry.fn);
    }

    std::sort(own.begin(), own.end());
    std::unordered_map<openrac_host_fn, std::vector<gaddr>> copies;

    // Each copy's places in the loaded program, by host function.
    for (const auto& [address, entry] : *loaded_table) {
        copies[entry.fn].push_back(address);
    }

    // The copies the port translated apart, by the source level's function at their source place.
    for (const openrac_level_copy& c : g_level_copies) {
        // Only copies of this pair of levels.
        if (c.level != loaded || c.from != from) {
            continue;
        }

        auto own_entry = source->second.find(c.from_address);

        // Pair the copy with the function at its source place, when the source level has one.
        if (own_entry != source->second.end()) {
            copies[own_entry->second.fn].push_back(c.address);
        }
    }

    std::map<gaddr, std::int32_t> pairs;
    const CopiesFrom reading(loaded);

    pair_programs(
        level_reader,
        from,
        own,
        std::move(copies),
        g_level_low,
        g_level_high,
        false,
        map.code,
        pairs
    );
    map.data.assign(pairs.begin(), pairs.end());
    info(
        "level program {} for level {}'s functions: {} functions and {} global addresses relocated",
        loaded,
        from,
        map.code.size(),
        map.data.size()
    );

    // Which function asked first (the place a level's copy of another level's code starts running).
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

// Returns the level copy of executable address `address` no paired function reaches (code the
// catalogue does not list in the level, such as the hand-written routines): the executable code
// that forms it (a lui and the instruction completing it), found again in overlay `overlay`'s
// program by its instructions, and paired there. 0 when that fails.
gaddr search_pair(gaddr address, int overlay) {
    const auto& chunks = level_program(overlay);
    const std::size_t words = g_exe_code.size() / 4;

    // Without the level's program or the executable's code, there is nothing to search.
    if (chunks.empty() || words == 0) {
        return 0;
    }

    // Reads the executable's word `i`.
    const auto exe_at = [](std::size_t i) {
        std::uint32_t w;
        std::memcpy(&w, g_exe_code.data() + i * 4, 4);
        return w;
    };
    // The pattern: six words before the lui and 24 in all.
    constexpr std::size_t kBefore = 6, kLength = 24;

    // Look at each lui in the executable's code.
    for (std::size_t i = 0; i < words; ++i) {
        const std::uint32_t w = exe_at(i);

        // Only lui starts an address.
        if ((w >> 26) != 0x0F) {
            continue;
        }

        const std::uint32_t rt = (w >> 16) & 31;
        const std::uint32_t hi = (w & 0xFFFF) << 16;
        bool forms = false;

        // Look in the next 11 words for an instruction that completes `address` from the lui's
        // register.
        for (std::size_t j = i + 1; j < std::min(words, i + 12) && !forms; ++j) {
            const std::uint32_t u = exe_at(j);
            const std::uint32_t op = u >> 26;

            const bool use = op == 0x09 || op == 0x0D || (op >= 0x20 && op <= 0x2F) || op == 0x31
                             || op == 0x39 || op == 0x37 || op == 0x3F || op == 0x1E || op == 0x1F;

            // An addiu, ori, load or store on the lui's register completes an address.
            if (use && ((u >> 21) & 31) == rt) {
                // ori puts in the low half as it is; the others add it sign-extended.
                const gaddr a =
                    op == 0x0D
                        ? (hi | (u & 0xFFFF))
                        : hi + static_cast<std::uint32_t>(static_cast<std::int16_t>(u & 0xFFFF));
                forms = a == address;
            }
        }

        // This lui does not form `address`.
        if (!forms) {
            continue;
        }

        const std::size_t start = i >= kBefore ? i - kBefore : 0;
        const std::size_t length = std::min(kLength, words - start);
        std::uint32_t pattern[kLength];

        // The code around the lui, addresses aside.
        for (std::size_t k = 0; k < length; ++k) {
            pattern[k] = without_addresses(exe_at(start + k));
        }

        gaddr found = 0;
        int matches = 0;

        // Find the pattern in the level's program; two matches are as bad as many.
        for (const Chunk& c : chunks) {
            const std::size_t n = c.bytes.size() / 4;

            // Try each word of the piece as the pattern's start.
            for (std::size_t p = 0; p + length <= n && matches < 2; ++p) {
                std::size_t k = 0;

                // Compare word by word until one differs.
                for (; k < length; ++k) {
                    std::uint32_t lw;

                    std::memcpy(&lw, c.bytes.data() + (p + k) * 4, 4);

                    // A word differs: no match here.
                    if (without_addresses(lw) != pattern[k]) {
                        break;
                    }
                }

                // Every word matched.
                if (k == length) {
                    found = c.base + static_cast<gaddr>(p * 4);
                    ++matches;
                }
            }
        }

        // OPENRAC_TRACE_RELOCATION: say how many matches each search found.
        if (openrac::env::flag(openrac::env::Var::TraceRelocation)) {
            info(
                "  {:#x}: formed at {:#x} in the executable, {} matches in the level",
                address,
                g_exe_base + static_cast<gaddr>(i * 4),
                matches
            );
        }

        // Only one match is sure to be the same code.
        if (matches != 1) {
            continue;
        }

        std::map<gaddr, std::int32_t> pairs;

        pair_code(
            exe_reader,
            0,
            g_exe_base + static_cast<gaddr>(start * 4),
            found,
            static_cast<std::uint32_t>(length * 4),
            openrac_relocate_low,
            openrac_relocate_high,
            pairs
        );

        // The pair of `address` in the matched code is its copy.
        if (auto it = pairs.find(address); it != pairs.end()) {
            return address + static_cast<gaddr>(it->second);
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
    std::scoped_lock hold(g_relocate_lock);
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

void openrac_guest_set_relocation(
    gaddr low, gaddr high, gaddr gp, const uint8_t* exe_code, gaddr exe_base, uint32_t exe_size
) {
    forget_answers();
    openrac_relocate_low = low;
    openrac_relocate_high = high;
    g_relocate_gp = gp;
    g_exe_code.assign(exe_code, exe_code + exe_size);
    g_exe_base = exe_base;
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
    if (address == g_relocate_gp && address != 0) {
        return address;
    }

    thread_local AnswerCache<int, gaddr> answers;

    return answers.remember({overlay, address}, [&] {
        return relocate_data_slow(address, overlay);
    });
}

// Returns the loaded level's copy of the executable's function at `address`; `address` when there
// is none (openrac_relocate_code in guest.h).
static gaddr relocate_code(gaddr address) {
    const int overlay = current_overlay();

    // The executable's addresses are where its C expects them.
    if (overlay == OPENRAC_OVERLAY_EXE) {
        return address;
    }

    std::scoped_lock hold(g_relocate_lock);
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
        auto level = g_overlays.find(overlay);

        // The loaded level has a function at the other side.
        if (level != g_overlays.end() && level->second.count(there) != 0) {
            return there;
        }
    }

    return address;
}

void openrac_guest_set_level_range(gaddr low, gaddr high) {
    forget_answers();
    g_level_low = low;
    g_level_high = high;
    g_pair_neighbours = true;
    g_direct_pairs_win = true;
}

void openrac_guest_set_level_programs(void (*load)(int level)) {
    forget_answers();
    g_level_program_source = load;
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

    std::scoped_lock hold(g_relocate_lock);

    // Copy each piece back where it loads, if all of game memory is there.
    for (const Chunk& chunk : chunks) {
        // A piece outside mapped memory cannot be restored.
        if (!openrac::runtime::Memory::get().mapped(chunk.base, chunk.bytes.size())) {
            return -1;
        }

        std::memcpy(G(chunk.base), chunk.bytes.data(), chunk.bytes.size());
    }

    g_overlay = level;

    return 0;
}

void openrac_guest_clear_level_programs(void) {
    std::scoped_lock hold(g_relocate_lock);

    g_level_programs.clear();
    g_level_pair_maps.clear();
    g_level_copies.clear();
    forget_answers();
}

void openrac_guest_add_level_copies(const openrac_level_copy* copies, size_t count) {
    std::scoped_lock hold(g_relocate_lock);

    g_level_copies.assign(copies, copies + count);
    g_level_pair_maps.clear();
    forget_answers();
}

void openrac_guest_add_level_program(int level, gaddr base, const uint8_t* bytes, uint32_t size) {
    forget_answers();
    g_level_programs[level].push_back(Chunk{base, std::vector<std::uint8_t>(bytes, bytes + size)});
}

gaddr openrac_relocate_level_data(int from, gaddr address) {
    const int overlay = current_overlay();

    // A level's own data, or an address outside the level programs' range, stays as it is.
    if (overlay == from || address - g_level_low >= g_level_high - g_level_low) {
        return address;
    }

    thread_local AnswerCache<int, int, gaddr> answers;

    return answers.remember({from, overlay, address}, [&] {
        std::scoped_lock hold(g_relocate_lock);
        return relocate_by(level_pair_map(from, overlay), address);
    });
}

gaddr openrac_guest_last_entry = 0;
uint64_t openrac_guest_hi_args[4] = {0, 0, 0, 0};
int openrac_guest_hi_pending = 0;
openrac_host_fn openrac_guest_last_fn = nullptr;

// Which lui each register's upper half came from, as a function's code runs straight through: a
// register move (addu, daddu or or with $zero) carries it along, and any other write forgets it.
struct UpperHalves {
    std::uint32_t at[32] = {};
    bool set[32] = {};

    // Notes what instruction `w`, the `i`th word of the code, does to the registers.
    void step(std::uint32_t w, std::uint32_t i) {
        const std::uint32_t op = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31,
                            rd = (w >> 11) & 31;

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

// Returns the place of `canon`'s function (a level function at `canon` in level `from`'s program)
// in overlay `overlay`'s program, when it has exactly one there; else 0. A copy called directly
// from C knows no place of its own (openrac_guest_entry gives 0), and this is the one its code
// would run at. Remembers each answer; the caller holds g_relocate_lock.
gaddr own_place(int from, gaddr canon, int overlay) {
    static std::map<std::tuple<int, gaddr, int>, gaddr> found;
    const auto key = std::make_tuple(from, canon, overlay);

    // Asked before.
    if (auto it = found.find(key); it != found.end()) {
        return it->second;
    }

    gaddr place = 0;
    auto source = g_overlays.find(from);
    auto loaded = g_overlays.find(overlay);

    // Both levels must have functions registered.
    if (source != g_overlays.end() && loaded != g_overlays.end()) {
        auto entry = source->second.find(canon);

        // `canon` must be a function of level `from`.
        if (entry != source->second.end()) {
            int count = 0;

            // Count the loaded program's places of the same function.
            for (const auto& [address, e] : loaded->second) {
                // Another place of the same function.
                if (e.fn == entry->second.fn) {
                    place = address;
                    ++count;
                }
            }

            // None, or several: no one place.
            if (count != 1) {
                place = 0;
            }
        }
    }

    found.emplace(key, place);

    return place;
}

// The search behind openrac_data_in_copy (guest.h): where the copy at `self` reaches what the copy
// at `canon` (level `from`'s program, `size` bytes) reaches at `target`. Remembers each answer.
static gaddr data_in_copy(int from, gaddr canon, uint32_t size, gaddr self, gaddr target) {
    const int overlay = current_overlay();

    // from -1: an executable function's global, the executable's own address relocated.
    const gaddr fallback =
        from < 0 ? OPENRAC_DATA(target) : openrac_relocate_level_data(from, target);

    // A copy of a level function called from C has no place: find its one place in the loaded
    // level.
    if (self == 0 && from >= 0 && overlay != from) {
        std::scoped_lock hold(g_relocate_lock);

        self = own_place(from, canon, overlay);
    }

    // No place, or the canonical copy itself: the relocated address.
    if (self == 0 || (self == canon && overlay == from)) {
        return fallback;
    }

    static std::map<std::tuple<int, int, gaddr, gaddr, gaddr>, gaddr> found;
    std::scoped_lock hold(g_relocate_lock);
    const auto key = std::make_tuple(from, overlay, canon, self, target);

    // Asked before.
    if (auto it = found.find(key); it != found.end()) {
        return it->second;
    }

    // Reads the canonical copy's code: from the executable, memory or level `from`'s program.
    const auto canon_word = [&](gaddr at) -> std::uint32_t {
        // An executable function's code is the executable's.
        if (from < 0) {
            return exe_word(at);
        }

        // The loaded level's own code is in memory.
        if (overlay == from) {
            return code_word(at);
        }

        return level_reader(from, at);
    };
    // Reads the copy at `self`, which is in memory.
    const auto self_word = [&](gaddr at) {
        return code_word(at);
    };
    // addiu, ori, and the loads and stores (lb .. sw, lwc1, swc1, ld, sd, lq, sq) that take %lo.
    const auto completes = [](std::uint32_t op) {
        return op == 0x09 || op == 0x0D || (op >= 0x20 && op <= 0x2B) || op == 0x31 || op == 0x39
               || op == 0x37 || op == 0x3F || op == 0x1E || op == 0x1F;
    };
    // Returns the address a lui `hi` and the instruction `lo` that completes it form.
    const auto formed = [](std::uint32_t hi, std::uint32_t lo) -> gaddr {
        const std::uint32_t upper = (hi & 0xFFFFu) << 16;
        const std::uint32_t imm = lo & 0xFFFFu;
        // ori puts in the low half as it is; the others add it sign-extended.
        return (lo >> 26) == 0x0D
                   ? (upper | imm)
                   : upper + static_cast<std::uint32_t>(static_cast<std::int16_t>(imm));
    };
    gaddr result = fallback;
    // Only an address within 0x100 of `target` counts, and the nearest wins.
    std::uint32_t best = 0x101;
    UpperHalves upper;

    // Walk the canonical code, finding the address nearest `target` it forms.
    for (std::uint32_t i = 0; i * 4 < size; ++i) {
        const std::uint32_t w = canon_word(canon + i * 4);
        const std::uint32_t op = w >> 26, rs = (w >> 21) & 31;

        // An instruction that completes an address from a lui.
        if (completes(op) && upper.set[rs]) {
            const gaddr at = formed(canon_word(canon + upper.at[rs] * 4), w);
            const std::uint32_t distance = at > target ? at - target : target - at;

            const std::uint32_t hi = self_word(self + upper.at[rs] * 4),
                                lo = self_word(self + i * 4);

            // Near enough, nearer than before, and the copy has the same lui and instruction there.
            if (distance <= 0x100 && distance < best && (hi >> 26) == 0x0F && (lo >> 26) == op) {
                best = distance;
                result = formed(hi, lo) + (target - at);

                // Exact: nothing nearer can be found.
                if (distance == 0) {
                    break;
                }
            }
        } else if (completes(op) && op != 0x0D && rs == 28 && g_relocate_gp != 0) {
            // A small global, reached from $gp (the same in every program): the copy at `self` has
            // its own offset in the same instruction (rac1: Drek's Fleet's three window-glass
            // callbacks, one function folded, each drawing its own panes from its own tables).
            const gaddr at =
                g_relocate_gp + static_cast<std::uint32_t>(static_cast<std::int16_t>(w & 0xFFFFu));
            const std::uint32_t distance = at > target ? at - target : target - at;
            const std::uint32_t lo = self_word(self + i * 4);

            // Near enough, nearer than before, and the copy has the same instruction on $gp there.
            if (distance <= 0x100 && distance < best && (lo >> 26) == op
                && ((lo >> 21) & 31) == 28) {
                best = distance;
                result = g_relocate_gp
                         + static_cast<std::uint32_t>(static_cast<std::int16_t>(lo & 0xFFFFu))
                         + (target - at);

                // Exact: nothing nearer can be found.
                if (distance == 0) {
                    break;
                }
            }
        }

        upper.step(w, i);
    }

    found.emplace(key, result);

    return result;
}

// openrac_code_in_copy's and openrac_code_formed's search: where the copy at `canon` (level
// `from`'s program, `size` bytes) forms `target`, or another place of `target`'s function, read at
// the same instructions of the copy at `self` in overlay `overlay`; `fallback` when it forms
// neither.
static gaddr code_in_copy_at(
    int from, int overlay, gaddr canon, uint32_t size, gaddr self, gaddr target, gaddr fallback
) {
    static std::map<std::tuple<int, int, gaddr, gaddr, gaddr>, gaddr> found;
    std::scoped_lock hold(g_relocate_lock);
    const auto key = std::make_tuple(from, overlay, canon, self, target);

    // Asked before.
    if (auto it = found.find(key); it != found.end()) {
        return it->second;
    }

    // Where the copy at canon forms target: a lui and the addiu or ori that completes it.
    const auto canon_word = [&](gaddr at) -> std::uint32_t {
        // The loaded level's own code is in memory.
        if (overlay == from) {
            return code_word(at);
        }

        return level_reader(from, at);
    };
    // Reads the copy at `self`, which is in memory.
    const auto self_word = [&](gaddr at) {
        return code_word(at);
    };
    // Returns the address a lui `hi` and the addiu or ori `lo` form.
    const auto formed = [](std::uint32_t hi, std::uint32_t lo) -> gaddr {
        const std::uint32_t upper = (hi & 0xFFFFu) << 16;
        const std::uint32_t imm = lo & 0xFFFFu;
        // ori puts in the low half as it is; addiu adds it sign-extended.
        return (lo >> 26) == 0x0D
                   ? (upper | imm)
                   : upper + static_cast<std::uint32_t>(static_cast<std::int16_t>(imm));
    };
    gaddr result = fallback;
    bool formed_here = false;
    // A function the C takes the address of and calls through it, where the compiler called it
    // directly: the copy at canon has a jal to target and forms no address. The copy at self calls
    // its own function at the same instruction (rac1: func_L00_0029D988 calls the hero update
    // through a pointer; in Novalis that is func_L01_00228E08, not level 0's func_L00_002076E8)
    // (seen in game code: func_L00_0029D988).
    std::uint32_t jal_at = size;
    // The function at target in the program of from: a place the catalogue folded into it is the
    // same function at another address, which the code may form instead (rac1: level 0's
    // func_L00_002C9820 registers the billboard draw at 0x2C9158, folded into func_L00_002ADE90,
    // and forms only that address) (seen in game code: func_L00_002C9820). Searched for when the
    // code forms target itself nowhere.
    openrac_host_fn target_fn = nullptr;
    const Table* from_table = nullptr;

    // Note the function at `target` in level `from`, for the second pass.
    if (auto t = g_overlays.find(from); t != g_overlays.end()) {
        from_table = &t->second;

        // The function registered at `target`, if any.
        if (auto e = from_table->find(target); e != from_table->end()) {
            target_fn = e->second.fn;
        }
    }

    // First look for `target` itself; then, if the code forms none, for any place of its function.
    for (int folded = 0; folded < 2 && !formed_here; ++folded) {
        // No function at `target`: nothing to look for in the second pass.
        if (folded && target_fn == nullptr) {
            break;
        }

        UpperHalves upper;

        // Walk the canonical code, noting each lui as it goes.
        for (std::uint32_t i = 0; i * 4 < size; upper.step(canon_word(canon + i * 4), i), ++i) {
            const std::uint32_t w = canon_word(canon + i * 4);
            const std::uint32_t op = w >> 26, rs = (w >> 21) & 31;

            // The first jal to `target`, in the first pass.
            if (!folded && op == 3 && jal_at == size
                && ((w & 0x03FFFFFFu) << 2) == (target & 0x0FFFFFFFu)) {
                jal_at = i;
            }

            // Only addiu and ori complete an address from a known upper half.
            if ((op != 0x09 && op != 0x0D) || !upper.set[rs]) {
                continue;
            }

            const gaddr at = formed(canon_word(canon + upper.at[rs] * 4), w);
            bool match = at == target;

            // In the second pass, any place of the target's function matches.
            if (!match && folded) {
                auto e = from_table->find(at);

                match = e != from_table->end() && e->second.fn == target_fn;
            }

            // The copy at `self` forms its own address at the same instructions.
            if (match) {
                const std::uint32_t hi = self_word(self + upper.at[rs] * 4),
                                    lo = self_word(self + i * 4);

                // Only when the copy has the same lui and instruction there.
                if ((hi >> 26) == 0x0F && (lo >> 26) == op) {
                    result = formed(hi, lo);
                }

                formed_here = true;
                break;
            }
        }
    }

    // No address formed, but a jal to `target`: the copy's own call at that instruction.
    if (!formed_here && jal_at != size) {
        const std::uint32_t mine = self_word(self + jal_at * 4);

        // Only when the copy has a jal there too.
        if ((mine >> 26) == 3) {
            result = (self & 0xF0000000u) | ((mine & 0x03FFFFFFu) << 2);
        }
    }

    found.emplace(key, result);

    return result;
}

// The search behind openrac_code_in_copy (guest.h): where the copy at `self` forms what the copy at
// `canon` forms at `target`; `target` relocated from level `from` when there is no place.
static gaddr code_in_copy(int from, gaddr canon, uint32_t size, gaddr self, gaddr target) {
    const int overlay = current_overlay();
    const gaddr fallback = openrac_relocate_level_code(from, target);

    // A copy of a level function called from C has no place: find its one place in the loaded
    // level.
    if (self == 0 && from >= 0 && overlay != from) {
        std::scoped_lock hold(g_relocate_lock);

        self = own_place(from, canon, overlay);
    }

    // No place, or the canonical copy itself: the relocated address.
    if (self == 0 || (self == canon && overlay == from)) {
        return fallback;
    }

    return code_in_copy_at(from, overlay, canon, size, self, target, fallback);
}

// The search behind openrac_code_formed (guest.h): which place of `target`'s function the copy at
// `self` forms; `fallback` when it forms none.
static gaddr code_formed(
    int from, gaddr canon, uint32_t size, gaddr self, gaddr target, gaddr fallback
) {
    const int overlay = current_overlay();

    // No place: the code its name is written for, if that level is loaded.
    if (self == 0 && overlay == from) {
        self = canon;  // the code its name is written for: which of the places it forms itself
    } else if (self == 0 && from >= 0) {
        std::scoped_lock hold(g_relocate_lock);

        self = own_place(from, canon, overlay);
    }

    // No place: the fallback.
    if (self == 0) {
        return fallback;
    }

    return code_in_copy_at(from, overlay, canon, size, self, target, fallback);
}

// The search behind openrac_call_in_copy (guest.h): the function the copy at `self` calls where the
// copy at `canon` calls `target`. Remembers each answer.
static gaddr call_in_copy(int from, gaddr canon, uint32_t size, gaddr self, gaddr target) {
    const int overlay = current_overlay();

    const gaddr fallback =
        from < 0 ? OPENRAC_CODE(target) : openrac_relocate_level_code(from, target);

    // A copy of a level function called from C has no place: find its one place in the loaded
    // level.
    if (self == 0 && from >= 0 && overlay != from) {
        std::scoped_lock hold(g_relocate_lock);

        self = own_place(from, canon, overlay);
    }

    // No place, or the canonical copy itself: the relocated target.
    if (self == 0 || self == canon) {
        return fallback;
    }

    static std::map<std::tuple<int, int, gaddr, gaddr, gaddr>, gaddr> found;
    std::scoped_lock hold(g_relocate_lock);
    const auto key = std::make_tuple(from, overlay, canon, self, target);

    // Asked before.
    if (auto it = found.find(key); it != found.end()) {
        return it->second;
    }

    // Reads the canonical copy's code: from the executable, memory or level `from`'s program.
    const auto canon_word = [&](gaddr at) -> std::uint32_t {
        // An executable function's code is the executable's.
        if (from < 0) {
            return exe_word(at);
        }

        // The loaded level's own code is in memory.
        if (overlay == from) {
            return code_word(at);
        }

        return level_reader(from, at);
    };
    gaddr result = fallback;

    // Find the canonical copy's jal to `target`.
    for (std::uint32_t i = 0; i * 4 < size; ++i) {
        const std::uint32_t w = canon_word(canon + i * 4);

        // A jal whose 26-bit target is `target`'s.
        if ((w >> 26) == 3 && ((w & 0x03FFFFFFu) << 2) == (target & 0x0FFFFFFFu)) {
            const std::uint32_t mine = code_word(self + i * 4);

            // The copy at `self` calls its own function at the same instruction.
            if ((mine >> 26) == 3) {
                result = (self & 0xF0000000u) | ((mine & 0x03FFFFFFu) << 2);
            }

            break;
        }
    }

    found.emplace(key, result);

    // OPENRAC_TRACE_RELOCATION: say each answer.
    if (openrac::env::flag(openrac::env::Var::TraceRelocation)) {
        std::fprintf(stderr, "call in copy %08X+%08X: %08X -> %08X\n", canon, self, target, result);
    }

    return result;
}

// The search behind openrac_hook_in_copy (guest.h): the function the loaded level's copy of the
// caller calls at the `k`th call the executable's copy (`exe_fn`, `size` bytes) makes to `stub`.
// `home_fn` is the caller's place in level `home`. Remembers each answer.
static gaddr hook_in_copy(
    gaddr exe_fn, uint32_t size, int home, gaddr home_fn, gaddr stub, uint32_t k
) {
    const int overlay = current_overlay();
    const gaddr fallback = OPENRAC_CODE(stub);

    // The executable's own program calls the stub.
    if (overlay == OPENRAC_OVERLAY_EXE || overlay < 0) {
        return fallback;
    }

    const gaddr self = overlay == home ? home_fn : openrac_relocate_level_code(home, home_fn);

    // No place of this function in the loaded program.
    if (self == 0 || (self == home_fn && overlay != home)) {
        return fallback;  // no place of this function in the loaded program
    }

    static std::map<std::tuple<int, gaddr, gaddr, std::uint32_t>, gaddr> found;
    std::scoped_lock hold(g_relocate_lock);
    const auto key = std::make_tuple(overlay, exe_fn, stub, k);

    // Asked before.
    if (auto it = found.find(key); it != found.end()) {
        return it->second;
    }

    // The K-th call of the stub in the C is the K-th jal to it in the executable's code, unless the
    // compiler merged calls the C makes on two paths into one jal (rac1: GameStateUpdate,
    // func_00230A90, ends both ship states in the same func_0022DD68 .. func_001E97A8 run) (seen in
    // game code: func_00230A90): a K past the jals takes the first, as every jal to one stub goes
    // to the same function in a level's copy.
    gaddr result = fallback;
    gaddr first = 0;
    std::uint32_t seen = 0;

    // Count the executable code's jals to the stub.
    for (std::uint32_t i = 0; i * 4 < size; ++i) {
        const std::uint32_t w = exe_word(exe_fn + i * 4);

        // Only a jal to the stub counts.
        if ((w >> 26) != 3 || ((w & 0x03FFFFFFu) << 2) != (stub & 0x0FFFFFFFu)) {
            continue;
        }

        const std::uint32_t mine = code_word(self + i * 4);

        const gaddr target =
            (mine >> 26) == 3 ? (self & 0xF0000000u) | ((mine & 0x03FFFFFFu) << 2) : fallback;

        // Keep the first, for a `k` past the jals.
        if (seen == 0) {
            first = target;
        }

        // This is the call asked for.
        if (seen++ == k) {
            result = target;
            break;
        }
    }

    // Fewer jals than the C's calls: the merged jal is the first.
    if (seen <= k && first != 0) {
        result = first;
    }

    found.emplace(key, result);

    // OPENRAC_TRACE_RELOCATION: say each answer.
    if (openrac::env::flag(openrac::env::Var::TraceRelocation)) {
        std::fprintf(
            stderr,
            "hook in copy %08X #%u: %08X -> %08X (level %d)\n",
            exe_fn,
            k,
            stub,
            result,
            overlay
        );
    }

    return result;
}

// Returns the loaded program's copy of level `from`'s function at `address`; `address` when there
// is none.
static gaddr relocate_level_code(int from, gaddr address) {
    const int overlay = current_overlay();

    // A level's own functions are where its C expects them.
    if (overlay == from) {
        return address;
    }

    std::scoped_lock hold(g_relocate_lock);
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

    gaddr twin = 0;
    auto source = g_overlays.find(from);
    auto level = g_overlays.find(overlay);

    // Only a function of level `from` that the loaded level has functions to compare with.
    if (source != g_overlays.end() && level != g_overlays.end()
        && source->second.count(address) != 0) {
        gaddr next = 0;

        // Find the next function's place, which ends this one.
        for (const auto& [other, entry] : source->second) {
            // The nearest place above this one.
            if (other > address && (next == 0 || other < next)) {
                next = other;
            }
        }

        // The function's size, to 8 KiB at most; 256 bytes for the last one.
        const std::uint32_t size =
            next != 0 ? std::min<std::uint32_t>(next - address, 0x2000) : 0x100;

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
            std::fprintf(
                stderr, "level %d's %08X in level %d: %08X\n", from, address, overlay, twin
            );
        }
    }

    map.searched.emplace(address, twin);

    return twin != 0 ? twin : address;
}

// The level-to-level lookups as the translated code calls them: the answers kept per thread, by the
// program loaded and every argument (each function remembers its own for good).

gaddr openrac_relocate_code(gaddr address) {
    thread_local AnswerCache<int, gaddr> answers;

    return answers.remember({current_overlay(), address}, [&] { return relocate_code(address); });
}

gaddr openrac_relocate_level_code(int from, gaddr address) {
    thread_local AnswerCache<int, int, gaddr> answers;

    return answers.remember({current_overlay(), from, address}, [&] {
        return relocate_level_code(from, address);
    });
}

gaddr openrac_data_in_copy(int from, gaddr canon, uint32_t size, gaddr self, gaddr target) {
    thread_local AnswerCache<int, int, gaddr, std::uint32_t, gaddr, gaddr> answers;

    return answers.remember({current_overlay(), from, canon, size, self, target}, [&] {
        return data_in_copy(from, canon, size, self, target);
    });
}

gaddr openrac_level_call(gaddr caller, uint32_t size, gaddr callee) {
    thread_local AnswerCache<int, gaddr, std::uint32_t, gaddr> answers;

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
    thread_local AnswerCache<int, int, gaddr, std::uint32_t, gaddr, gaddr> answers;

    return answers.remember({current_overlay(), from, canon, size, self, target}, [&] {
        return code_in_copy(from, canon, size, self, target);
    });
}

gaddr openrac_code_formed(
    int from, gaddr canon, uint32_t size, gaddr self, gaddr target, gaddr fallback
) {
    thread_local AnswerCache<int, int, gaddr, std::uint32_t, gaddr, gaddr, gaddr> answers;

    return answers.remember({current_overlay(), from, canon, size, self, target, fallback}, [&] {
        return code_formed(from, canon, size, self, target, fallback);
    });
}

gaddr openrac_call_in_copy(int from, gaddr canon, uint32_t size, gaddr self, gaddr target) {
    thread_local AnswerCache<int, int, gaddr, std::uint32_t, gaddr, gaddr> answers;

    return answers.remember({current_overlay(), from, canon, size, self, target}, [&] {
        return call_in_copy(from, canon, size, self, target);
    });
}

gaddr openrac_hook_in_copy(
    gaddr exe_fn, uint32_t size, int home, gaddr home_fn, gaddr stub, uint32_t k
) {
    thread_local AnswerCache<int, gaddr, std::uint32_t, int, gaddr, gaddr, std::uint32_t> answers;

    return answers.remember({current_overlay(), exe_fn, size, home, home_fn, stub, k}, [&] {
        return hook_in_copy(exe_fn, size, home, home_fn, stub, k);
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

// Each foreign level's program, and the calls into them now running (innermost last).
std::map<int, ForeignProgram> g_foreign;
std::vector<ForeignFrame> g_foreign_frames;

// An engine table carried whole (openrac_guest_foreign_carry_whole).
struct WholeTable {
    int level;  // the program its address is in
    gaddr address;
    std::uint32_t size;
};

// The tables to carry whole.
std::vector<WholeTable> g_foreign_whole;

// Returns level `from`'s foreign program, laid out from the disc the first time it is asked for;
// null when its program cannot be loaded.
ForeignProgram* foreign_program(int from) {
    auto found = g_foreign.find(from);

    // Laid out before; an empty image means its program could not be loaded.
    if (found != g_foreign.end()) {
        return found->second.image.empty() ? nullptr : &found->second;
    }

    ForeignProgram& p = g_foreign[from];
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
    if (value < g_level_low || value >= g_level_high) {
        return value;
    }

    auto code = map.code.find(value);

    // A function's address: its copy's.
    if (code != map.code.end()) {
        return code->second;
    }

    return relocate_by(map, value);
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
    for (const WholeTable& t : g_foreign_whole) {
        // An executable's address goes where each level's program puts it, as its code is moved.
        const auto in = [&t](int level) {
            return t.level == level ? t.address
                   : t.level == OPENRAC_OVERLAY_EXE
                       ? relocate_by(level_map(level), t.address)
                       : relocate_by(level_pair_map(t.level, level), t.address);
        };
        const gaddr mine = in(from), theirs = in(loaded);

        // Only a table inside the foreign program's data is carried.
        if (mine >= p.low && mine + t.size <= p.data_high) {
            whole.push_back({mine, theirs, t.size});
        }
    }

    // Returns true when `at` is in a table carried whole.
    const auto in_whole = [&whole](gaddr at) {
        // Look through the tables carried whole.
        for (const ForeignBlock& b : whole) {
            // `at` is inside this table.
            if (at >= b.from && at < b.from + b.size) {
                return true;
            }
        }

        return false;
    };

    // Each pair inside the foreign program's data starts a run.
    for (std::size_t i = 0; i < pairs.size(); ++i) {
        const gaddr at = pairs[i].first & ~3u;

        // Outside the foreign program's data: not carried.
        if (at < p.low || at >= p.data_high) {
            continue;
        }

        // A run covers up to 0x100 bytes after its pair, as relocate_by moves them.
        gaddr end = std::min<gaddr>(at + 0x100u, p.data_high);

        // And ends at the next pair.
        if (i + 1 < pairs.size()) {
            end = std::min<gaddr>(end, pairs[i + 1].first & ~3u);
        }

        // Pairs at the same word leave no room.
        if (end <= at) {
            continue;
        }

        const gaddr there = at + static_cast<gaddr>(pairs[i].second);

        // Each word of the run.
        for (gaddr word = at; word < end; word += 4) {
            // A word after the paired one whose value on the disc is not the loaded program's there
            // (moved to this one's places) is a datum of this level's own that only lies there, not
            // the engine's (Gemlik's turret's fire interval after a global): it stays.
            // A table carried whole is carried apart.
            if (in_whole(word)) {
                continue;
            }

            // The paired word is carried; the words after it only when they agree.
            if (word != at) {
                const std::uint32_t mine = level_reader(from, word);
                const std::uint32_t theirs = level_reader(loaded, word - at + there);

                // Not the engine's datum: it stays.
                if (mine != theirs && mine != foreign_moved(back, theirs)) {
                    continue;
                }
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

}  // namespace

extern "C" {

int openrac_guest_foreign_enter(int from, int loaded) {
    // A level does not run in itself, and the executable is no foreign level.
    if (from == loaded || from < 0 || loaded < 0) {
        return -1;
    }

    std::unique_lock first(g_relocate_lock);
    ForeignProgram* p = foreign_program(from);

    // Its program cannot be loaded, or its place is not in memory.
    if (p == nullptr || !openrac::runtime::Memory::get().mapped(p->low, p->data_high - p->low)) {
        return -1;
    }

    // Its data goes where the loaded program is: data that reached past it would write over what
    // the loaded level keeps after its program (its heap).
    gaddr loaded_high = 0;

    // The loaded program's end, from its pieces.
    for (const Chunk& c : level_program(loaded)) {
        loaded_high = std::max(loaded_high, static_cast<gaddr>(c.base + c.bytes.size()));
    }

    // The foreign data must fit where the loaded program is.
    if (p->data_high > ((loaded_high + 3u) & ~3u)) {
        return -1;
    }

    // Built while the loaded program is in memory: they read its code there.
    const std::vector<ForeignBlock>& blocks = foreign_blocks(*p, from, loaded);

    first.unlock();
    // Swap the foreign data in, keeping the loaded program's bytes under it, and point code_word()
    // at the foreign code.
    ForeignFrame& f = g_foreign_frames.emplace_back();

    f.from = from;
    f.loaded = loaded;
    f.saved.swap(p->spare_saved);
    f.saved.resize(p->data_high - p->low);
    std::memcpy(f.saved.data(), G(p->low), f.saved.size());
    f.entered.swap(p->spare_entered);
    f.entered.clear();
    std::memcpy(G(p->low), p->image.data(), f.saved.size());
    f.code_low = g_foreign_code_low;
    f.code_high = g_foreign_code_high;
    f.code = g_foreign_code;
    g_foreign_code_low = p->data_high;
    g_foreign_code_high = p->high;
    g_foreign_code = p->image.data() + (p->data_high - p->low);
    // Built with the foreign data in memory and its code read from its image (code_word()).
    std::scoped_lock hold(g_relocate_lock);
    const LevelMap& back = level_pair_map(loaded, from);

    // Reads the loaded program's word at `at`, from the saved bytes where the foreign data lies
    // now.
    const auto loaded_word = [&](gaddr at) {
        std::uint32_t w;

        // The loaded program's bytes under the foreign data are in the saved copy.
        if (at >= p->low && at + 4 <= p->data_high) {
            std::memcpy(&w, f.saved.data() + (at - p->low), 4);
        } else {
            // Elsewhere the loaded program's word is in memory.
            std::memcpy(&w, G(at), 4);
        }

        return w;
    };
    // Most globals are what they were at the last call: their translation is kept.
    auto& [seen, became] = p->carried[loaded];
    std::size_t n = 0;

    // Carry each block's words into the foreign program, moved to its places.
    for (const ForeignBlock& b : blocks) {
        // Each word of the block, counting `n` over all the words carried.
        for (std::uint32_t k = 0; k < b.size; k += 4, ++n) {
            const std::uint32_t was = loaded_word(b.loaded + k);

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

    // Copy the tables carried whole into the foreign program as they are.
    for (const ForeignBlock& b : p->whole[loaded]) {
        // A table under the foreign data is read from the saved bytes.
        if (b.loaded >= p->low && b.loaded + b.size <= p->data_high) {
            std::memcpy(G(b.from), f.saved.data() + (b.loaded - p->low), b.size);
        } else {
            // Elsewhere it is copied within memory.
            std::memmove(G(b.from), G(b.loaded), b.size);
        }
    }

    g_overlay = from;

    return 0;
}

void openrac_guest_foreign_leave(void) {
    // No call to leave.
    if (g_foreign_frames.empty()) {
        return;
    }

    ForeignFrame f = std::move(g_foreign_frames.back());

    g_foreign_frames.pop_back();
    ForeignProgram& p = g_foreign[f.from];
    std::scoped_lock hold(g_relocate_lock);
    const LevelMap& there = level_pair_map(f.from, f.loaded);
    std::size_t n = 0;

    // Only what the foreign code changed goes back: the rest of the loaded program's globals stay
    // exactly as they were.
    for (const ForeignBlock& b : p.blocks[f.loaded]) {
        // Each word of each block, counting `n` as on the way in.
        for (std::uint32_t k = 0; k < b.size; k += 4, ++n) {
            std::uint32_t w;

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
    g_foreign_code_low = f.code_low;
    g_foreign_code_high = f.code_high;
    g_foreign_code = f.code;
    p.spare_saved.swap(f.saved);
    p.spare_entered.swap(f.entered);
    g_overlay = f.loaded;
}

void openrac_guest_foreign_carry_whole(int level, gaddr address, uint32_t size) {
    // Each table is carried once.
    for (const WholeTable& t : g_foreign_whole) {
        // Already carried.
        if (t.level == level && t.address == address) {
            return;
        }
    }

    g_foreign_whole.push_back({level, address, size});

    // The runs are built again with the new table.
    for (auto& [from, p] : g_foreign) {
        p.blocks.clear();  // built again with it
        p.first_words.clear();
        p.whole.clear();
        p.carried.clear();
    }
}

void openrac_guest_foreign_set(gaddr address, uint32_t value) {
    // Only an aligned word, while a foreign call runs.
    if (g_foreign_frames.empty() || (address & 3u) != 0) {
        return;
    }

    ForeignFrame& f = g_foreign_frames.back();
    ForeignProgram& p = g_foreign[f.from];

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

gaddr foreign_code_of(gaddr address) {
    // No foreign call runs.
    if (g_foreign_frames.empty()) {
        return 0;
    }

    const ForeignFrame& f = g_foreign_frames.back();
    std::scoped_lock hold(g_relocate_lock);
    const LevelMap& map = level_pair_map(f.loaded, f.from);
    const auto found = map.code.find(address);

    return found != map.code.end() ? found->second : 0;
}

uint32_t openrac_guest_level_word(int level, gaddr address) {
    std::scoped_lock hold(g_relocate_lock);

    return level_reader(level, address);
}

void openrac_guest_forget_foreign(void) {
    g_foreign.clear();
    g_foreign_frames.clear();
}

}  // extern "C"
