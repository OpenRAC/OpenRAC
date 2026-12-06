// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The runtime side of guest.h: the game stack, string literals, the table of
// functions by code address, and the list of functions the game called that
// have no C yet.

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
std::atomic<unsigned> g_answer_generation{0};

void forget_answers() {
    g_answer_generation.fetch_add(1, std::memory_order_relaxed);
}

template <typename... Parts>
class AnswerCache {
public:
    using Key = std::tuple<Parts...>;

    // The answer kept for `key`, else find()'s, kept.
    template <typename Find>
    gaddr remember(const Key& key, Find&& find) {
        const unsigned generation = g_answer_generation.load(std::memory_order_relaxed);

        if (generation != m_generation) {
            m_entries.fill(Entry{});
            m_generation = generation;
        }

        Entry& e = m_entries[slot(key)];

        if (e.used && e.key == key) {
            return e.result;
        }

        const gaddr result = find();

        e = Entry{key, result, true};

        return result;
    }

private:
    struct Entry {
        Key key{};
        gaddr result = 0;
        bool used = false;
    };

    static constexpr int kSlotBits = 10;

    static std::size_t slot(const Key& key) {
        std::uint64_t h = 0;

        std::apply(
            [&h](const auto&... part) {
                ((h = (h ^ static_cast<std::uint64_t>(part)) * 0x9E3779B97F4A7C15ull), ...);
            },
            key
        );

        return static_cast<std::size_t>(h >> (64 - kSlotBits));
    }

    std::array<Entry, std::size_t{1} << kSlotBits> m_entries{};
    unsigned m_generation = 0;
};

// ---- String literals ----

std::mutex g_allocations_lock;
std::unordered_map<std::string, gaddr> g_strings;
gaddr g_strings_next = GUEST_STRINGS;
gaddr g_statics_next = GUEST_STATICS;
constexpr gaddr kStaticSitesBegin = GUEST_STATICS;
constexpr gaddr kStaticSitesEnd = GUEST_STATICS + GUEST_STATICS_SIZE;
gaddr g_static_sites_begin = GUEST_STATICS + GUEST_STATICS_SIZE;

struct StaticSite {
    gaddr address;
    std::uint32_t size;
};

std::map<std::uint64_t, StaticSite> g_static_sites;
std::atomic<std::uint64_t> g_allocation_generation{0};
std::atomic<std::uint64_t> g_cache_generation{0};

struct AllocationMetadataHeader {
    char magic[8];
    std::uint32_t version;
    std::uint32_t strings_count;
    std::uint32_t sites_count;
    std::uint32_t used;
    openrac_guest_allocation_state allocations;
};

struct StringMetadata {
    gaddr address;
    std::uint32_t size;
};

struct SiteMetadata {
    std::uint64_t id;
    gaddr address;
    std::uint32_t size;
};

constexpr char kAllocationMetadataMagic[8] = {'O', 'R', 'A', 'C', 'A', 'L', '1', '\0'};
constexpr std::uint32_t kAllocationMetadataVersion = 1;
constexpr std::size_t kAllocationMetadataCapacity = 4 * 1024 * 1024;

// ---- Functions by address ----

struct Entry {
    openrac_host_fn fn;
    const char* name;
};

using Table = std::unordered_map<gaddr, Entry>;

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
int g_overlay = OPENRAC_OVERLAY_EXE;
thread_local gaddr g_unknown_target = 0;

bool strict() {
    return openrac::env::flag(openrac::env::Var::Strict);
}

int (*g_overlay_source)(void) = nullptr;

const Entry* find(gaddr address) {
    if (g_overlay_source != nullptr) {
        g_overlay = g_overlay_source();
    }

    if (g_overlay != OPENRAC_OVERLAY_EXE) {
        auto level = g_overlays.find(g_overlay);

        if (level != g_overlays.end()) {
            auto it = level->second.find(address);

            if (it != level->second.end()) {
                return &it->second;
            }
        }
    }

    auto it = g_exe.find(address);

    return it == g_exe.end() ? nullptr : &it->second;
}

// What a call through an unknown code address runs: it logs and returns, so
// that bring-up can go on (OPENRAC_STRICT=1 stops instead).
// What a callback that is only `jr ra` does: nothing, with 0 in v0.
std::uint64_t returns_nothing() {
    return 0;
}

// What a callback that is only `jr ra` with a constant put in v0 returns: the constant of the
// leaf the call was last looked up for (openrac_guest_function sets it just before the call).
thread_local std::uint64_t g_leaf_value = 0;

std::uint64_t returns_leaf_value() {
    return g_leaf_value;
}

// The calls to code addresses no function has, by address (the reach file reports them).
std::mutex g_unknown_lock;
std::map<gaddr, int> g_unknown_calls;

void unknown_function() {
    std::scoped_lock hold(g_unknown_lock);
    const int calls = ++g_unknown_calls[g_unknown_target];

    // [verbose log] It goes on being called: said again at 10, 100, 1000... calls.
    if (calls >= 10 && openrac::log::verbose_on()) {
        int n = calls;

        while (n % 10 == 0) {
            n /= 10;
        }

        if (n == 1) {
            openrac::log::verbose(
                "call to code address {:#010x} again: {} calls (overlay {})",
                g_unknown_target,
                calls,
                g_overlay
            );
        }
    }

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

std::mutex g_missing_lock;
std::map<std::string, unsigned long> g_missing;
bool g_stop_on_missing = false;
// The sites hostgen's C counts in (guest.h, openrac_reach_site), each once called; a stub's by
// name too, since its calls are on the site from the second on (g_missing has the first).
openrac_reach_site* g_reached = nullptr;
std::map<std::string, const openrac_reach_site*> g_stub_sites;

// A function's calls without C: openrac_guest_missing's count, and its stub's site's after the
// first (which openrac_guest_missing counted).
unsigned long missing_count(const std::string& name, unsigned long direct) {
    const auto it = g_stub_sites.find(name);

    return it == g_stub_sites.end() ? direct : direct - 1 + it->second->calls;
}

void json_string(std::FILE* f, const char* s) {
    std::fputc('"', f);

    for (; s != nullptr && *s != 0; ++s) {
        if (*s == '"' || *s == '\\') {
            std::fputc('\\', f);
        }

        std::fputc(static_cast<unsigned char>(*s) < 0x20 ? ' ' : *s, f);
    }

    std::fputc('"', f);
}

}  // namespace

extern "C" {

gaddr openrac_guest_frame(uint32_t size) {
    const gaddr sp = (openrac_guest_sp - size) & ~0xFu;

    if (sp < GUEST_STACK_BOTTOM || sp > openrac_guest_sp) {
        fatalf("the game stack is full ({} bytes asked)", size);
    }

    openrac_guest_sp = sp;

    return sp;
}

gaddr openrac_guest_static(uint32_t size) {
    std::scoped_lock hold(g_allocations_lock);
    const gaddr at = g_statics_next;

    if (at + size > g_static_sites_begin) {
        fatalf("the statics region is full");
    }

    g_statics_next = (at + size + 15) & ~15u;
    g_allocation_generation.fetch_add(1, std::memory_order_relaxed);

    return at;
}

void openrac_guest_get_allocation_state(openrac_guest_allocation_state* state) {
    if (state == nullptr) {
        return;
    }

    std::scoped_lock hold(g_allocations_lock);

    state->strings_end = g_strings_next;
    state->statics_end = g_statics_next;
    state->static_sites_begin = g_static_sites_begin;
}

gaddr openrac_guest_static_site(uint32_t size, uint64_t site, int* fresh) {
    if (site == 0 || size == 0 || fresh == nullptr) {
        fatalf("a translated static has an invalid call-site id or size");
    }

    std::scoped_lock hold(g_allocations_lock);
    const auto found = g_static_sites.find(site);

    if (found != g_static_sites.end()) {
        if (found->second.size != size) {
            fatalf("a translated static call-site changed size");
        }

        *fresh = 0;
        return found->second.address;
    }

    const gaddr aligned = (size + 15u) & ~15u;

    if (g_static_sites_begin > kStaticSitesEnd
        || aligned > g_static_sites_begin - kStaticSitesBegin) {
        fatalf("the translated statics region is full");
    }

    const gaddr at = (g_static_sites_begin - aligned) & ~15u;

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

    if (it != g_strings.end()) {
        return it->second;
    }

    const gaddr at = g_strings_next;

    if (at + size > GUEST_STRINGS + GUEST_STRINGS_SIZE) {
        fatalf("the string region is full");
    }

    std::memcpy(G(at), s, size);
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

    for (const auto& [text, address] : g_strings) {
        (void)address;
        size += sizeof(StringMetadata) + text.size();
    }

    return size;
}

int openrac_guest_snapshot_metadata_save(void* output, size_t capacity, size_t* used) {
    if (output == nullptr || used == nullptr || capacity < sizeof(AllocationMetadataHeader)) {
        return -1;
    }

    std::scoped_lock hold(g_allocations_lock);

    std::size_t required =
        sizeof(AllocationMetadataHeader) + g_static_sites.size() * sizeof(SiteMetadata);

    for (const auto& [text, address] : g_strings) {
        (void)address;

        if (text.size() > UINT32_MAX) {
            return -1;
        }

        required += sizeof(StringMetadata) + text.size();
    }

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

    for (const auto& [text, address] : g_strings) {
        const StringMetadata item{address, static_cast<std::uint32_t>(text.size())};

        if (at + sizeof(item) + text.size() > capacity) {
            return -1;
        }

        std::memcpy(bytes + at, &item, sizeof(item));
        at += sizeof(item);
        std::memcpy(bytes + at, text.data(), text.size());
        at += text.size();
    }

    for (const auto& [id, site] : g_static_sites) {
        const SiteMetadata item{id, site.address, site.size};

        if (at + sizeof(item) > capacity) {
            return -1;
        }

        std::memcpy(bytes + at, &item, sizeof(item));
        at += sizeof(item);
    }

    header.used = static_cast<std::uint32_t>(at);
    std::memcpy(bytes, &header, sizeof(header));
    *used = at;

    return 0;
}

int openrac_guest_snapshot_metadata_load(
    const void* input, size_t size, const openrac_guest_allocation_state* expected
) {
    if (input == nullptr || expected == nullptr || size < sizeof(AllocationMetadataHeader)
        || size > kAllocationMetadataCapacity) {
        return -1;
    }

    AllocationMetadataHeader header{};

    std::memcpy(&header, input, sizeof(header));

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

    for (std::uint32_t i = 0; i < header.strings_count; ++i) {
        if (at + sizeof(StringMetadata) > size) {
            return -1;
        }

        StringMetadata item{};

        std::memcpy(&item, bytes + at, sizeof(item));
        at += sizeof(item);

        if (item.size == 0 || item.address < GUEST_STRINGS
            || item.size > GUEST_STRINGS + GUEST_STRINGS_SIZE - item.address
            || item.address + item.size > header.allocations.strings_end || at + item.size > size) {
            return -1;
        }

        std::string text(reinterpret_cast<const char*>(bytes + at), item.size);

        at += item.size;

        if (!strings.emplace(std::move(text), item.address).second) {
            return -1;
        }
    }

    for (std::uint32_t i = 0; i < header.sites_count; ++i) {
        if (at + sizeof(SiteMetadata) > size) {
            return -1;
        }

        SiteMetadata item{};

        std::memcpy(&item, bytes + at, sizeof(item));
        at += sizeof(item);

        if (item.id == 0 || item.size == 0 || item.address < header.allocations.static_sites_begin
            || item.address > kStaticSitesEnd || item.size > kStaticSitesEnd - item.address
            || item.address + item.size > kStaticSitesEnd
            || !sites.emplace(item.id, StaticSite{item.address, item.size}).second) {
            return -1;
        }
    }

    if (at != size) {
        return -1;
    }

    if (sites.size() != header.sites_count || strings.size() != header.strings_count) {
        return -1;
    }

    std::vector<std::pair<gaddr, gaddr>> site_ranges;

    site_ranges.reserve(sites.size());

    for (const auto& [id, site] : sites) {
        (void)id;
        site_ranges.emplace_back(site.address, site.address + site.size);
    }

    std::sort(site_ranges.begin(), site_ranges.end());

    for (std::size_t i = 1; i < site_ranges.size(); ++i) {
        if (site_ranges[i - 1].second > site_ranges[i].first) {
            return -1;
        }
    }

    std::vector<std::pair<gaddr, gaddr>> string_ranges;

    string_ranges.reserve(strings.size());

    for (const auto& [text, address] : strings) {
        string_ranges.emplace_back(address, address + static_cast<gaddr>(text.size()));
    }

    std::sort(string_ranges.begin(), string_ranges.end());

    if (!string_ranges.empty() && string_ranges.back().second > header.allocations.strings_end) {
        return -1;
    }

    for (std::size_t i = 1; i < string_ranges.size(); ++i) {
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

    for (size_t i = 0; i < count; i++) {
        if (++places[entries[i].fn] == 2) {
            g_ambiguous[entries[i].fn] = 1;
        }

        if (auto [it, added] = g_folded.emplace(entries[i].fn, overlay);
            !added && it->second != overlay) {
            it->second = kSeveral;
        }
    }

    for (size_t i = 0; i < count; i++) {
        auto [it, added] = table.emplace(entries[i].address, Entry{entries[i].fn, entries[i].name});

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
    for (size_t i = 0; i < count; i++) {
        g_thunks.emplace(entries[i].fn, entries[i].thunk);
    }
}

uint64_t openrac_guest_call_regs(
    gaddr address, const uint64_t* ints, const float* floats, float* result, int float_result
) {
    const openrac_host_fn fn = openrac_guest_function(address);

    *result = 0.0f;

    if (auto it = g_thunks.find(fn); it != g_thunks.end()) {
        return it->second(ints, floats, result);
    }

    // The port's own function (a library replacement, a stub): by the cast, as on System V.
    using F8 = float;
    using U8 = uint64_t;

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

std::uint32_t code_word(gaddr at);
gaddr foreign_code_of(gaddr address);

openrac_host_fn openrac_guest_function(gaddr address) {
    if (const Entry* e = find(address)) {
        // A folded wrapper (addiu sp, -16; sq ra; jal T; nop; lq ra; jr ra; addiu sp, 16): this
        // place's own target, read from the program in memory. Up Your Arsenal's compiler saves ra
        // with sd/ld, and its catalogue folds such wrappers across the levels: Starship Phoenix's
        // place of func_L01_00451FB8 (0x00434898) calls func_0038DBD8's copy, not the HUD message
        // Veldin's calls, whose label it then read uninitialised (0xCDCDCDCD).
        for (int depth = 0; depth < 4; ++depth) {
            const bool ambiguous = g_ambiguous.count(e->fn) != 0;
            const auto folded = g_folded.find(e->fn);

            if (!ambiguous && (folded == g_folded.end() || folded->second != kSeveral)) {
                break;
            }

            std::uint32_t w[7];

            for (int i = 0; i < 7; ++i) {
                w[i] = code_word(address + static_cast<gaddr>(i) * 4u);
            }

            const bool quad = ambiguous && w[1] == 0x7FBF0000u && w[4] == 0x7BBF0000u;  // sq/lq ra
            const bool dword = w[1] == 0xFFBF0000u && w[4] == 0xDFBF0000u;              // sd/ld ra

            if (w[0] != 0x27BDFFF0u || !(quad || dword) || (w[2] >> 26) != 3 || w[3] != 0
                || w[5] != 0x03E00008u || w[6] != 0x27BD0010u) {
                break;
            }

            const gaddr target = (address & 0xF0000000u) | ((w[2] & 0x03FFFFFFu) << 2);
            const Entry* t = find(target);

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
    // another function, which the game points at as a callback that does nothing.
    if (address + 8 <= 0x02000000u && (address & 3) == 0) {
        std::uint32_t w[2];

        std::memcpy(w, G(address), sizeof(w));
        const bool returns_zero =
            w[1] == 0 || w[1] == 0x0000102Du || w[1] == 0x00001025u || w[1] == 0x00001021u;

        if (w[0] == 0x03E00008u && returns_zero) {
            return reinterpret_cast<openrac_host_fn>(&returns_nothing);
        }

        // Or one that returns a constant (jr ra; addiu or ori v0, zero, k): Up Your Arsenal's
        // Veldin points at func_L01_0051F7F0's tail, `return 2`, as a callback.
        if (w[0] == 0x03E00008u && ((w[1] >> 16) == 0x2402u || (w[1] >> 16) == 0x3402u)) {
            const std::uint32_t k = w[1] & 0xFFFFu;

            g_leaf_value = (w[1] >> 16) == 0x2402u
                               ? static_cast<std::uint64_t>(static_cast<std::int16_t>(k))
                               : k;
            return reinterpret_cast<openrac_host_fn>(&returns_leaf_value);
        }
    }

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

    for (int i = 0; i < count; ++i) {
        const int o = static_cast<int>(places[i] >> 24) - 1;
        const gaddr a = places[i] & 0x00FFFFFFu;

        if (fallback == 0 || o == OPENRAC_OVERLAY_EXE) {
            fallback = a;
        }

        if (o == overlay) {
            const auto distance = [caller](gaddr x) {
                return x > caller ? x - caller : caller - x;
            };

            if (best == 0 || distance(a) < distance(best)) {
                best = a;
            }
        }
    }

    return best != 0 ? best : fallback;
}

// While another level's update runs (openrac_guest_foreign_enter), only that level's data is in
// memory, not its code: what reads code (the folded calls, the pair maps) reads it from its image.
gaddr g_foreign_code_low = 0, g_foreign_code_high = 0;
const std::uint8_t* g_foreign_code = nullptr;

std::uint32_t code_word(gaddr at) {
    std::uint32_t w;

    if (at >= g_foreign_code_low && at + 4 <= g_foreign_code_high) {
        std::memcpy(&w, g_foreign_code + (at - g_foreign_code_low), 4);
    } else {
        std::memcpy(&w, G(at), 4);
    }

    return w;
}

static gaddr folded_call(const uint32_t* places, int count, gaddr caller, uint32_t size, int k) {
    const int overlay = g_overlay_source != nullptr ? g_overlay_source() : g_overlay;

    if (size == 0 || caller == 0 || caller + size > 0x02000000u) {
        return openrac_guest_nearest(places, count, caller);
    }

    static std::mutex lock;
    // The places come in a compound literal (automatic storage): keyed by content, not address.
    static std::map<std::tuple<int, gaddr, std::uint32_t, int, int>, gaddr> found;
    std::scoped_lock hold(lock);
    const auto key = std::make_tuple(overlay, caller, places[0], count, k);

    if (auto it = found.find(key); it != found.end()) {
        return it->second;
    }

    gaddr result = 0;
    int seen = 0;
    gaddr only = 0;  // the one place every call in the caller's code goes to, if they agree
    bool several = false;

    for (std::uint32_t i = 0; i * 4 < size && result == 0; ++i) {
        const std::uint32_t w = code_word(caller + i * 4);

        if ((w >> 26) != 3) {
            continue;
        }

        const gaddr target = (caller & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2);

        for (int p = 0; p < count; ++p) {
            const int o = static_cast<int>(places[p] >> 24) - 1;

            if ((places[p] & 0x00FFFFFFu) == target && (o == overlay || o == OPENRAC_OVERLAY_EXE)) {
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

    if (result == 0) {
        result = openrac_guest_nearest(places, count, caller);
    }

    found.emplace(key, result);

    return result;
}

static gaddr folded_address(
    const uint32_t* places, int count, gaddr caller, uint32_t size, int k, gaddr fallback
) {
    const int overlay = g_overlay_source != nullptr ? g_overlay_source() : g_overlay;

    if (size == 0 || caller == 0 || caller + size > 0x02000000u) {
        return fallback;
    }

    static std::mutex lock;
    static std::map<std::tuple<int, gaddr, std::uint32_t, int, int>, gaddr> found;
    std::scoped_lock hold(lock);
    const auto key = std::make_tuple(overlay, caller, places[0], count, k);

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

    for (std::uint32_t i = 0; i * 4 < size && result == 0; ++i) {
        const std::uint32_t w = code_word(caller + i * 4);
        const std::uint32_t op = w >> 26;
        const std::uint32_t rs = (w >> 21) & 31;
        const std::uint32_t rt = (w >> 16) & 31;

        if (op == 0x03 && !called) {  // jal: a C calling through the address calls one of them
            const gaddr target = (caller & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2);

            for (int p = 0; p < count && !called; ++p) {
                called = (places[p] & 0x00FFFFFFu) == target;
            }

            continue;
        }

        if (op == 0x0F) {  // lui
            high[rt] = (w & 0xFFFFu) << 16;
            known[rt] = true;
            continue;
        }

        if ((op != 0x09 && op != 0x0D) || !known[rs]) {  // addiu, ori
            continue;
        }

        const gaddr formed =
            op == 0x09
                ? high[rs] + static_cast<std::uint32_t>(static_cast<std::int16_t>(w & 0xFFFFu))
                : high[rs] | (w & 0xFFFFu);
        bool family = false;

        for (int p = 0; p < count; ++p) {
            const int o = static_cast<int>(places[p] >> 24) - 1;

            if ((places[p] & 0x00FFFFFFu) == formed && (o == overlay || o == OPENRAC_OVERLAY_EXE)) {
                if (seen++ == k) {
                    result = formed;
                }

                family = true;
                break;
            }
        }

        if (!family && other == 0 && find(formed) != nullptr) {
            other = formed;
        }
    }

    if (result == 0) {
        // The copy forms no address of the family but another function's: it takes a function
        // of its own (Gaspar's lava draw was one), which the fallback is not. A place for
        // split_places.tsv. (A C that calls through the address, where the code has a jal to one
        // of them, gets a copy of the same function: nothing to say.)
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

// Each translated folded call asks again every time it runs: the answers kept (folded_call and
// folded_address remember them for good, by the caller's place).
gaddr openrac_folded_call(const uint32_t* places, int count, gaddr caller, uint32_t size, int k) {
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
    if (name == nullptr) {
        return nullptr;
    }

    std::string_view want(name);

    if (want.starts_with("game_")) {
        want.remove_prefix(5);
    }

    auto search = [&](const Table& table) -> openrac_host_fn {
        for (const auto& [address, e] : table) {
            if (e.name != nullptr && want == e.name) {
                return e.fn;
            }
        }

        return nullptr;
    };

    if (openrac_host_fn fn = search(g_exe)) {
        return fn;
    }

    for (const auto& [overlay, table] : g_overlays) {
        if (openrac_host_fn fn = search(table)) {
            return fn;
        }
    }

    return nullptr;
}

void openrac_guest_missing(const char* name) {
    {
        std::scoped_lock hold(g_missing_lock);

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

        for (unsigned i = 0; i < count; ++i) {
            std::fprintf(stderr, "%p\n", frames[i]);
        }
#else
        const int count = backtrace(frames, 16);

        backtrace_symbols_fd(frames, count, 2);
#endif
    }

    if (g_stop_on_missing) {
        error("the game called {}, which has no C in the port yet; stopping here", name);
        std::exit(2);
    }

    warn("{} has no C in the port yet; it does nothing", name);

    // [verbose log] Who called it first.
    if (openrac::log::verbose_on()) {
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

    for (const auto& [name, count] : g_missing) {
        calls += missing_count(name, count);
    }

    if (functions != nullptr) {
        *functions = static_cast<unsigned>(g_missing.size());
    }

    return calls;
}

const char* openrac_guest_missing_at(unsigned index, unsigned long* calls) {
    std::scoped_lock hold(g_missing_lock);

    if (index >= g_missing.size()) {
        return nullptr;
    }

    auto it = g_missing.begin();

    std::advance(it, index);

    if (calls != nullptr) {
        *calls = missing_count(it->first, it->second);
    }

    return it->first.c_str();  // a map's keys do not move
}

void openrac_guest_reach_first(openrac_reach_site* site) {
    const bool stub = site->kind != nullptr && std::strcmp(site->kind, "zero-args") != 0;

    {
        std::scoped_lock hold(g_missing_lock);
        site->next = g_reached;
        g_reached = site;

        if (stub) {
            g_stub_sites.emplace(site->name, site);
        }
    }

    if (stub) {
        openrac_guest_missing(site->name);  // logged, counted once, the stop on missing
    }
}

int openrac_guest_write_reach(const char* path, const char* game, long frames) {
    // Written beside and moved in place: a run stopped half way through leaves the last whole one.
    const std::string part = std::string(path) + ".part";
    std::FILE* f = std::fopen(part.c_str(), "w");

    if (f == nullptr) {
        return 0;
    }

    std::scoped_lock hold(g_missing_lock);

    std::fputs("{\"game\": ", f);
    json_string(f, game);
    std::fprintf(f, ", \"frames\": %ld, \"sites\": [", frames);
    bool first = true;

    for (const openrac_reach_site* s = g_reached; s != nullptr; s = s->next) {
        std::fputs(first ? "\n  {\"name\": " : ",\n  {\"name\": ", f);
        first = false;
        json_string(f, s->name);
        std::fputs(", \"kind\": ", f);
        json_string(f, s->kind);

        if (s->detail != nullptr) {
            std::fputs(", \"detail\": ", f);
            json_string(f, s->detail);
        }

        std::fprintf(f, ", \"calls\": %lu}", s->calls);
    }

    // Hand C's own calls to openrac_guest_missing, with no site of hostgen's.
    for (const auto& [name, count] : g_missing) {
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

    for (unsigned i = 0;; ++i) {
        const openrac::runtime::SoftFault* fault = openrac::runtime::soft_fault_at(i);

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

    if (!ok) {
        return 0;
    }
#if defined(_WIN32)
    // The Windows CRT's rename refuses an existing destination. Replace it in
    // one operation so periodic reports refresh without discarding the last
    // complete report if the move fails.
    return MoveFileExA(part.c_str(), path, MOVEFILE_REPLACE_EXISTING) != 0 ? 1 : 0;
#else
    return std::rename(part.c_str(), path) == 0 ? 1 : 0;
#endif
}

void openrac_guest_stop_on_missing(int stop) {
    g_stop_on_missing = stop != 0;
}

void openrac_host_caller(int depth, char* text, size_t size) {
    if (size == 0) {
        return;
    }

    std::snprintf(text, size, "?");
    void* frames[16];

    if (depth < 0 || depth > 13) {
        return;
    }

    // Frame 0 is this function, 1 its caller, 2 who called that (depth 0).
    const int want = depth + 2;
#if defined(_WIN32)
    if (CaptureStackBackTrace(static_cast<DWORD>(want), 1, frames, nullptr) != 1) {
        return;
    }

    // Symbols need the debugger's library; the module and the offset in it are the same from
    // run to run, and a symbolizer names them with the program's PDB.
    HMODULE module = nullptr;
    char path[MAX_PATH];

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
    if (backtrace(frames, want + 1) <= want) {
        return;
    }

    char** names = backtrace_symbols(frames + want, 1);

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

    if (g_missing.empty()) {
        return;
    }

    std::vector<std::pair<std::string, unsigned long>> calls;

    for (const auto& [name, count] : g_missing) {
        calls.emplace_back(name, missing_count(name, count));
    }

    std::sort(calls.begin(), calls.end(), [](const auto& a, const auto& b) {
        return a.second > b.second;
    });
    warn("{} functions without C were called:", calls.size());

    for (const auto& [name, count] : calls) {
        warn("  {:>8}  {}", count, name);
    }
}

}  // extern "C"

// ---- Per-level relocation (guest.h) ----

namespace {

struct LevelMap {
    std::vector<std::pair<gaddr, std::int32_t>> data;  // executable address, delta; sorted
    std::unordered_map<gaddr, gaddr> code;             // executable function -> level copy
    std::unordered_map<gaddr, gaddr> searched;         // found by search_pair (0: none)
};

gaddr g_relocate_gp = 0;
bool g_pair_neighbours = false;  // openrac_guest_set_level_range
// A global formed by an offset from a whole address (a field, a loop's end) gives way to a pair
// formed from the global's own lui and low half when the two disagree (openrac_guest_set_level_range,
// Going Commando only: rac1's pairs stay as they were).
bool g_direct_pairs_win = false;
std::vector<std::uint8_t> g_exe_code;
gaddr g_exe_base = 0;
std::map<int, LevelMap> g_level_maps;
std::mutex g_relocate_lock;

int current_overlay() {
    if (g_overlay_source != nullptr) {
        g_overlay = g_overlay_source();
    }

    return g_overlay;
}

std::uint32_t exe_word(gaddr at) {
    std::uint32_t w = 0;

    if (at >= g_exe_base && at + 4 <= g_exe_base + g_exe_code.size()) {
        std::memcpy(&w, g_exe_code.data() + (at - g_exe_base), 4);
    }

    return w;
}

// The program a pair map's copies are read from when it is not the one in memory (level_pair_map:
// an imported class's level paired with the level of another, both from the disc).
thread_local std::uint32_t (*g_pair_copies_reader)(gaddr at) = nullptr;

std::uint32_t game_word(gaddr at) {
    return g_pair_copies_reader != nullptr ? g_pair_copies_reader(at) : code_word(at);
}

// While it lives, a pair map's copies are read from LEVEL's own program (from the disc) when that
// level is not the one in memory, so a map of an imported class's level pairs its own code.
std::uint32_t level_copy_word(gaddr at);
thread_local int g_pair_copies_level = -1;

struct CopiesFrom {
    std::uint32_t (*was)(gaddr);
    int was_level;

    explicit CopiesFrom(int level) : was(g_pair_copies_reader), was_level(g_pair_copies_level) {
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

// Pairs the address operands of a function's executable code and its copy: known register values
// (lui, then addiu or ori), loads and stores through them or through $gp. The two codes are the
// same instructions apart from addresses, so every pair computed in step is a correspondence.
// Past the first `own` bytes (a piece's code run on into the next pieces, piece_bytes) only an
// address whose high half was formed before them is paired: the later pieces pair the rest at their
// own places.
using WordReader = std::uint32_t (*)(int program, gaddr at);

// The general register an EE instruction writes, or 0 (none, or $zero).
std::uint32_t writes_gpr(std::uint32_t w) {
    const std::uint32_t op = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31, rd = (w >> 11) & 31;

    if (op == 0x00 || op == 0x1C) {
        return rd;  // special and mmi (jr and the like have rd 0)
    }

    if (op == 0x03 || (op == 0x01 && (rt & 0x10) != 0)) {
        return 31;  // jal, bltzal and the like
    }

    if ((op >= 0x08 && op <= 0x0F) || (op >= 0x18 && op <= 0x1B) || op == 0x1E
        || (op >= 0x20 && op <= 0x27) || op == 0x37) {
        return rt;  // immediates, lui, the loads
    }

    if (op >= 0x10 && op <= 0x12 && rs <= 2) {
        return rt;  // mfc0, mfc1, cfc1, qmfc2, cfc2
    }

    return 0;
}

std::uint32_t exe_reader(int, gaddr at) {
    return exe_word(at);
}

// `derived` (Going Commando, g_direct_pairs_win): the addresses whose pair in `out` came from an
// offset added to a whole address in a register (the high half and the low half already joined)
// rather than from the address's own lui and low half or $gp. Such a pair is right for a field, but
// not for an address past the end of a block, which another program can follow with other data:
// Going Commando's executable has the 300 particle records at 0x0022C9A0 and the debris slots right
// after them at 0x00232760, where Oozla has its fade list (0x002502C0) between the two; the
// particle loop's end pointer (func_00329488, base + 0x5DC0) paired 0x00232760 with the fade list,
// so the executable's debris C (func_0032ABC0, the nanotech level-up's sparks) wrote its slots
// over the fade list, whose update then took a spark's floats for a moby and a callback.
// A pair formed from the address's own halves replaces a derived one that disagrees.
using Derived = std::unordered_set<gaddr>;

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

    std::map<std::uint32_t, Registers> at_target;
    std::uint32_t pending_from = 0, pending_target = 0;
    bool pending = false;

    // A call leaves only the callee-saved registers, but its delay slot runs before it: the
    // compiler often forms an argument's address there (jal f; addiu $a1, $a1, %lo(x)), so the
    // registers are forgotten after the slot, not at the jal.
    const auto forget_call = [&known] {
        for (int r = 1; r < 32; ++r) {
            if (!((r >= 16 && r <= 23) || r == 28 || r == 29 || r == 30)) {
                known[r] = false;
            }
        }
    };
    std::uint32_t call_slot = 0;
    bool call = false;
    // A branch-likely's delay slot runs only when the branch is taken: the code after the slot is
    // reached with the registers as they were before it. Going Commando's func_L00_0032A258
    // (beql $v0, $zero, ...; lui $v0, %hi(D_001AA380)) goes on to use $v0 as a call's result
    // (sw $s7, 0x64($v0)); taken for the lui's, that formed 0x001B0064 the same in Tabora's and
    // Dobbo's programs (func_L00_00324D18 0x001B0000 the same way), so level 8's glider constants
    // there (func_L08_003CD708's yaw scale, Dobbo's 0x001AFF54) were read unmoved in Dobbo, and
    // the first turn of the stick sent the hero to -3e37.
    Registers annulled{};
    std::uint32_t likely_from = 0;
    bool likely = false;
    // $gp is the global pointer until the code writes it: Going Commando's collision code
    // (func_00274D90) uses it as a work register (sq $zero, -0x10($gp)), which is no global.
    bool gp_global = true;

    for (std::uint32_t i = 0; i + 4 <= size; i += 4) {
        if (call && i == call_slot + 4) {
            forget_call();
            call = false;
        }

        if (pending && i == pending_from + 8) {
            Registers& r = at_target[pending_target];

            std::memcpy(r.ve, ve, sizeof(ve));
            std::memcpy(r.vl, vl, sizeof(vl));
            std::memcpy(r.origin, origin, sizeof(origin));
            std::memcpy(r.known, known, sizeof(known));
            std::memcpy(r.whole, whole, sizeof(whole));
            pending = false;
        }

        if (likely && i == likely_from + 8) {
            std::memcpy(ve, annulled.ve, sizeof(ve));
            std::memcpy(vl, annulled.vl, sizeof(vl));
            std::memcpy(origin, annulled.origin, sizeof(origin));
            std::memcpy(known, annulled.known, sizeof(known));
            std::memcpy(whole, annulled.whole, sizeof(whole));
            likely = false;
        }

        if (auto t = at_target.find(i); t != at_target.end()) {
            for (int r = 0; r < 32; ++r) {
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

        if (op != (wl >> 26)) {
            break;  // not the same code any more (the copy ends, or another function)
        }

        const bool branch = (op >= 0x04 && op <= 0x07) || (op >= 0x14 && op <= 0x17) || op == 0x01
                            || (op == 0x11 && ((we >> 21) & 31) == 8);

        if (branch) {
            const std::int32_t offset = static_cast<std::int16_t>(we & 0xFFFF);

            const std::int64_t target =
                static_cast<std::int64_t>(i) + 4 + static_cast<std::int64_t>(offset) * 4;

            if (target > static_cast<std::int64_t>(i) + 4
                && target < static_cast<std::int64_t>(size)) {
                pending = true;
                pending_from = i;
                pending_target = static_cast<std::uint32_t>(target);
            }

            const std::uint32_t bt = (we >> 16) & 31;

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

        const std::uint32_t rs = (we >> 21) & 31, rt = (we >> 16) & 31;
        const std::int32_t se = static_cast<std::int16_t>(we & 0xFFFF);
        const std::int32_t sl = static_cast<std::int16_t>(wl & 0xFFFF);

        if (op == 0x0F) {  // lui
            ve[rt] = (we & 0xFFFF) << 16;
            vl[rt] = (wl & 0xFFFF) << 16;
            origin[rt] = i;
            known[rt] = true;
            whole[rt] = false;
            continue;
        }

        const bool load = (op >= 0x20 && op <= 0x27) || op == 0x37 || op == 0x1E;
        const bool store = (op >= 0x28 && op <= 0x2F) || op == 0x3F || op == 0x1F;
        const bool fpu = op == 0x31 || op == 0x39;  // lwc1, swc1: an address, no GPR written
        const bool add = op == 0x09 || op == 0x19 || op == 0x0D;  // addiu, daddiu, ori
        std::uint32_t ae = 0, al = 0, formed = i;
        bool have = false, offset = false;

        if ((load || store || fpu || add) && rs == 28 && gp_global && g_relocate_gp != 0) {
            ae = g_relocate_gp + se;
            al = g_relocate_gp + sl;
            have = true;
        } else if ((load || store || fpu || add) && known[rs]) {
            ae = op == 0x0D ? (ve[rs] | (we & 0xFFFF)) : ve[rs] + se;
            al = op == 0x0D ? (vl[rs] | (wl & 0xFFFF)) : vl[rs] + sl;
            formed = origin[rs];
            have = true;
            offset = whole[rs];
        }

        // What the instruction writes is no longer a known value (unless it is the address just
        // formed by addiu/ori); a call leaves only the callee-saved registers.
        const std::uint32_t funct = we & 0x3F, rd = (we >> 11) & 31;

        if (writes_gpr(we) == 28) {
            gp_global = false;
        }

        if (op == 0x00 && (funct == 0x21 || funct == 0x25 || funct == 0x2D) && rt == 0 && rd != 0) {
            // A move (addu, or, daddu with $zero): the value goes along.
            ve[rd] = ve[rs];
            vl[rd] = vl[rs];
            origin[rd] = origin[rs];
            known[rd] = known[rs];
            whole[rd] = whole[rs];
        } else if (op == 0x00 || op == 0x1C) {
            known[rd] = false;

            if (op == 0x00 && funct == 0x09) {  // jalr: as jal
                call = true;
                call_slot = i + 4;
            }
        } else if (op == 0x03) {  // jal: the registers are forgotten after its delay slot
            call = true;
            call_slot = i + 4;
        } else if (add) {
            known[rt] = have;
            whole[rt] = have;

            if (have) {
                ve[rt] = ae;
                vl[rt] = al;
                origin[rt] = formed;
            }
        } else if (load || (op >= 0x08 && op <= 0x0E) || op == 0x18) {
            known[rt] = false;
        }

        if (!have || (i >= own && formed >= own)) {
            continue;
        }

        if (ae - low < high - low) {
            const auto delta = static_cast<std::int32_t>(al - ae);

            const auto [pair, added] = out.emplace(ae, delta);

            if (derived != nullptr) {
                if (added && offset) {
                    derived->insert(ae);
                } else if (!added && !offset && pair->second != delta && derived->erase(ae) != 0) {
                    pair->second = delta;  // its own halves: the derived pair gives way
                    continue;
                }
            }

            // OPENRAC_TRACE_RELOCATION: two functions the catalogue calls copies disagree on a global.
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

// jr, j, b (beq or bgez on $zero), eret: the code after it (and its delay slot) is not reached
// from it.
bool jumps_away(std::uint32_t w) {
    const std::uint32_t op = w >> 26;

    return (op == 0x00 && (w & 0x3F) == 0x08) || op == 0x02
           || (op == 0x04 && ((w >> 16) & 0x3FF) == 0)
           || (op == 0x01 && ((w >> 16) & 0x3FF) == 0x01) || w == 0x42000018u;
}

// The bytes to pair for fns[k], and how many of them are its own: a function whose code runs on
// into the next one (it does not end in a jump and its delay slot, then nops) is one the catalogue
// cut where a branch or a table gave the next address a start (games/rac1's
// config/overlays/joined.tsv), so its registers go on into the pieces after it. rac1: the pulse
// channels' update (func_L00_001EAD88) forms the high half of its table D_L00_00166100 in its first
// piece and adds the low half in the third; paired piece by piece, the table had no pair and moved
// with the one below it, 0x20-0x40 bytes off in levels 4, 11 and 16.
std::pair<std::uint32_t, std::uint32_t> piece_bytes(
    WordReader reader, int program, const Functions& fns, std::size_t k
) {
    const std::uint32_t own = piece_size(fns, k);
    std::uint32_t size = own;

    for (std::size_t j = k; j + 1 < fns.size() && size < 0x8000; ++j) {
        const std::uint32_t piece = piece_size(fns, j);
        std::uint32_t last = piece / 4;

        while (last > 0 && reader(program, fns[j].first + 4 * (last - 1)) == 0) {
            --last;  // nops after the end
        }

        if (last == 0 || jumps_away(reader(program, fns[j].first + 4 * (last - 1)))
            || (last >= 2 && jumps_away(reader(program, fns[j].first + 4 * (last - 2))))) {
            break;
        }

        size = std::min<std::uint32_t>(size + piece_size(fns, j + 1), 0x8000);
    }

    return {size, own};
}

// An instruction with its address fields cleared (the immediates of lui, addiu, ori, the loads and
// stores; the targets of j and jal), for comparing the same code in two programs.
std::uint32_t without_addresses(std::uint32_t w) {
    const std::uint32_t op = w >> 26;

    if (op == 0x0F || op == 0x09 || op == 0x0D || op == 0x19 || (op >= 0x20 && op <= 0x2F)
        || op == 0x31 || op == 0x39 || op == 0x37 || op == 0x3F || op == 0x1E || op == 0x1F) {
        return w & 0xFFFF0000u;
    }

    if (op == 0x02 || op == 0x03) {
        return w & 0xFC000000u;
    }

    return w;
}

// A function of the reference the catalogue has no copy of, where it sits the same distance after a
// neighbour that has one and its instructions, addresses aside, are that neighbour's copy's next ones:
// programs are linked from the same objects, so that is its copy. Going Commando's two callback lists
// (func_0027CE18 and its twin) are in every level and in no row of the catalogue, and search_pair
// finds each twice. Without this their tables stayed at the executable's address, over level data.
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

    for (std::size_t k = 0; k < own.size(); ++k) {
        const gaddr at = own[k].first;

        if (auto copy = copies.find(own[k].second); copy != copies.end()) {
            if (copy->second.size() == 1) {
                from = at;
                to = copy->second[0];
            }

            continue;
        }

        if (from == 0) {
            continue;
        }

        const std::uint32_t size = piece_size(own, k);
        const gaddr place = to + (at - from);

        if (size < 16 || size >= 0x8000 || !openrac::runtime::Memory::get().mapped(place, size)) {
            continue;
        }

        bool same = true;

        for (std::uint32_t i = 0; i < size && same; i += 4) {
            same = without_addresses(reference(program, at + i))
                   == without_addresses(game_word(place + i));
        }

        if (!same) {
            continue;
        }

        if (!(skip_same_place && place == at)) {
            code.emplace(at, place);
        }

        pair_code(reference, program, at, place, size, low, high, out, UINT32_MAX, derived);
        from = at;
        to = place;
    }
}

// Pairs each function of a reference program (`own`: its places and host functions, in address
// order) with its copies in the loaded program: code addresses into `code`, globals into `out`
// (the first pair of an address kept). A function the catalogue folded has several copies in one
// program (rac1: the three text measurers, one per font, each on its own glyph table), and only one
// of them is the reference's: paired with the wrong one, every use of its global in the level is
// that copy's (the regular font's table read as the large font's). The copies are taken in address
// order, so the result does not hang on a hash table's order:
// - as many places of the function in the reference as copies: the k-th with the k-th;
// - otherwise, each copy's pairs that every copy agrees on (an address all of them form the same
//   way), and none of the others: those are each copy's own, which another function's pairs or
//   openrac_data_in_copy give; the code address goes to the lowest copy.
// Each function's code is what piece_bytes gives (its registers run on into the catalogue pieces
// after it).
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
    Derived derived_pairs;
    Derived* derived = g_direct_pairs_win ? &derived_pairs : nullptr;

    std::unordered_map<openrac_host_fn, std::size_t> own_count, own_rank;

    for (const auto& [address, fn] : own) {
        ++own_count[fn];
    }

    for (auto& [fn, places] : copies) {
        std::sort(places.begin(), places.end());
    }

    for (std::size_t k = 0; k < own.size(); ++k) {
        auto copy = copies.find(own[k].second);
        const std::size_t rank = own_rank[own[k].second]++;

        if (copy == copies.end() || copy->second.empty()) {
            continue;
        }

        const std::vector<gaddr>& places = copy->second;

        auto [size, first] = piece_bytes(reference, program, own, k);

        // A piece with no copy here pairs nothing, so its bytes are the function's before it (rac2:
        // a level's function its C names by address, listed in the middle of an executable one).
        for (std::size_t j = k + 1; j < own.size() && first < size; ++j) {
            const auto next = copies.find(own[j].second);

            if (next != copies.end() && !next->second.empty()) {
                break;
            }

            first = j + 1 < own.size() ? own[j + 1].first - own[k].first : size;
        }

        const gaddr at = own[k].first;

        if (places.size() == 1 || places.size() == own_count[own[k].second]) {
            const gaddr place = places.size() == 1 ? places[0] : places[rank];

            if (!(skip_same_place && place == at)) {
                code.emplace(at, place);
            }

            pair_code(reference, program, at, place, size, low, high, out, first, derived);
            continue;
        }

        if (!(skip_same_place && places[0] == at)) {
            code.emplace(at, places[0]);
        }

        std::map<gaddr, std::int32_t> agreed;

        pair_code(reference, program, at, places[0], size, low, high, agreed, first);

        for (std::size_t c = 1; c < places.size() && !agreed.empty(); ++c) {
            std::map<gaddr, std::int32_t> other;

            pair_code(reference, program, at, places[c], size, low, high, other, first);

            for (auto it = agreed.begin(); it != agreed.end();) {
                auto o = other.find(it->first);

                it = o != other.end() && o->second == it->second ? std::next(it) : agreed.erase(it);
            }
        }

        for (const auto& pair : agreed) {
            out.emplace(pair);
        }
    }

    if (g_pair_neighbours) {
        pair_neighbours(
            reference, program, own, copies, low, high, skip_same_place, code, out, derived
        );
    }
}

LevelMap& level_map(int overlay) {
    auto found = g_level_maps.find(overlay);

    if (found != g_level_maps.end()) {
        return found->second;
    }

    LevelMap& map = g_level_maps[overlay];
    auto level = g_overlays.find(overlay);

    if (level == g_overlays.end()) {
        return map;
    }

    // The executable's functions in address order, for their sizes.
    Functions exe;

    exe.reserve(g_exe.size());

    for (const auto& [address, entry] : g_exe) {
        exe.emplace_back(address, entry.fn);
    }

    std::sort(exe.begin(), exe.end());
    std::unordered_map<openrac_host_fn, std::vector<gaddr>> copies;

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

struct Chunk {
    gaddr base;
    std::vector<std::uint8_t> bytes;
};

void (*g_level_program_source)(int level) = nullptr;
std::map<int, std::vector<Chunk>> g_level_programs;
std::map<std::pair<int, int>, LevelMap> g_level_pair_maps;  // (from, loaded)
std::vector<openrac_level_copy> g_level_copies;             // openrac_guest_add_level_copies
// The addresses a level's program can name (openrac_guest_set_level_range).
gaddr g_level_low = 0x0015F000u, g_level_high = 0x00400000u;

const std::vector<Chunk>& level_program(int level) {
    auto found = g_level_programs.find(level);

    if (found == g_level_programs.end()) {
        g_level_programs[level];

        if (g_level_program_source != nullptr) {
            g_level_program_source(level);  // fills g_level_programs[level]
        }

        found = g_level_programs.find(level);
    }

    return found->second;
}

std::uint32_t level_reader(int level, gaddr at) {
    for (const Chunk& c : level_program(level)) {
        if (at >= c.base && at + 4 <= c.base + c.bytes.size()) {
            std::uint32_t w;

            std::memcpy(&w, c.bytes.data() + (at - c.base), 4);
            return w;
        }
    }

    return 0;
}

std::uint32_t level_copy_word(gaddr at) {
    for (const Chunk& c : level_program(g_pair_copies_level)) {
        if (at >= c.base && at + 4 <= c.base + c.bytes.size()) {
            std::uint32_t w;

            std::memcpy(&w, c.bytes.data() + (at - c.base), 4);
            return w;
        }
    }

    return code_word(at);
}

LevelMap& level_pair_map(int from, int loaded) {
    const auto key = std::make_pair(from, loaded);
    auto found = g_level_pair_maps.find(key);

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

    if (source == g_overlays.end() || loaded_table == nullptr || level_program(from).empty()) {
        return map;
    }

    Functions own;

    own.reserve(source->second.size());

    for (const auto& [address, entry] : source->second) {
        own.emplace_back(address, entry.fn);
    }

    std::sort(own.begin(), own.end());
    std::unordered_map<openrac_host_fn, std::vector<gaddr>> copies;

    for (const auto& [address, entry] : *loaded_table) {
        copies[entry.fn].push_back(address);
    }

    // The copies the port translated apart, by the source level's function at their source place.
    for (const openrac_level_copy& c : g_level_copies) {
        if (c.level != loaded || c.from != from) {
            continue;
        }

        auto own_entry = source->second.find(c.from_address);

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

        if (who[0] != '\0') {
            info("  for {}", static_cast<const char*>(who));
        }
    }

    return map;
}

gaddr relocate_by(const LevelMap& map, gaddr address) {
    auto it =
        std::upper_bound(map.data.begin(), map.data.end(), std::make_pair(address, INT32_MAX));

    if (it == map.data.begin() || address - std::prev(it)->first > 0x100) {
        // OPENRAC_TRACE_RELOCATION: each level address no paired one is near, once.
        if (openrac::env::flag(openrac::env::Var::TraceRelocation)) {
            static std::map<gaddr, bool> told;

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

// An executable address no paired function reaches (code the catalogue does not list in the level,
// such as the hand-written routines): the executable code that forms it (a lui and the instruction
// completing it), found again in the loaded level's program by its instructions, and paired there.
// 0 when that fails.
gaddr search_pair(gaddr address, int overlay) {
    const auto& chunks = level_program(overlay);
    const std::size_t words = g_exe_code.size() / 4;

    if (chunks.empty() || words == 0) {
        return 0;
    }

    const auto exe_at = [](std::size_t i) {
        std::uint32_t w;
        std::memcpy(&w, g_exe_code.data() + i * 4, 4);
        return w;
    };
    constexpr std::size_t kBefore = 6, kLength = 24;

    for (std::size_t i = 0; i < words; ++i) {
        const std::uint32_t w = exe_at(i);

        if ((w >> 26) != 0x0F) {
            continue;
        }

        const std::uint32_t rt = (w >> 16) & 31;
        const std::uint32_t hi = (w & 0xFFFF) << 16;
        bool forms = false;

        for (std::size_t j = i + 1; j < std::min(words, i + 12) && !forms; ++j) {
            const std::uint32_t u = exe_at(j);
            const std::uint32_t op = u >> 26;

            const bool use = op == 0x09 || op == 0x0D || (op >= 0x20 && op <= 0x2F) || op == 0x31
                             || op == 0x39 || op == 0x37 || op == 0x3F || op == 0x1E || op == 0x1F;

            if (use && ((u >> 21) & 31) == rt) {
                const gaddr a =
                    op == 0x0D
                        ? (hi | (u & 0xFFFF))
                        : hi + static_cast<std::uint32_t>(static_cast<std::int16_t>(u & 0xFFFF));
                forms = a == address;
            }
        }

        if (!forms) {
            continue;
        }

        const std::size_t start = i >= kBefore ? i - kBefore : 0;
        const std::size_t length = std::min(kLength, words - start);
        std::uint32_t pattern[kLength];

        for (std::size_t k = 0; k < length; ++k) {
            pattern[k] = without_addresses(exe_at(start + k));
        }

        gaddr found = 0;
        int matches = 0;

        for (const Chunk& c : chunks) {
            const std::size_t n = c.bytes.size() / 4;

            for (std::size_t p = 0; p + length <= n && matches < 2; ++p) {
                std::size_t k = 0;

                for (; k < length; ++k) {
                    std::uint32_t lw;

                    std::memcpy(&lw, c.bytes.data() + (p + k) * 4, 4);

                    if (without_addresses(lw) != pattern[k]) {
                        break;
                    }
                }

                if (k == length) {
                    found = c.base + static_cast<gaddr>(p * 4);
                    ++matches;
                }
            }
        }

        if (openrac::env::flag(openrac::env::Var::TraceRelocation)) {
            info(
                "  {:#x}: formed at {:#x} in the executable, {} matches in the level",
                address,
                g_exe_base + static_cast<gaddr>(i * 4),
                matches
            );
        }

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

        if (auto it = pairs.find(address); it != pairs.end()) {
            return address + static_cast<gaddr>(it->second);
        }
    }

    return 0;
}

// An address no pair is near and no code forms (data the game reaches through a pointer, as rac1's
// pause screens): when the nearest pairs below and above it move their addresses by the same amount,
// the data between them moved as one block, and the address with it. 0 otherwise.
gaddr between_pairs(const LevelMap& map, gaddr address) {
    auto above =
        std::upper_bound(map.data.begin(), map.data.end(), std::make_pair(address, INT32_MAX));

    if (above == map.data.begin() || above == map.data.end()) {
        return 0;
    }

    const auto below = std::prev(above);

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

    return below->second == above->second ? address + static_cast<gaddr>(below->second) : 0;
}

// What openrac_relocate_data() answers for an address in a level's program, looked up in its tables
// under the lock.
gaddr relocate_data_slow(gaddr address, int overlay) {
    std::scoped_lock hold(g_relocate_lock);
    const LevelMap& map = level_map(overlay);

    // A global's own address is what the code names (offsets are added after): exact pairs first;
    // otherwise the nearest pair below it, if close (inside the same object).
    auto it =
        std::upper_bound(map.data.begin(), map.data.end(), std::make_pair(address, INT32_MAX));

    if (it == map.data.begin() || address - std::prev(it)->first > 0x100) {
        LevelMap& found = level_map(overlay);
        auto s = found.searched.find(address);

        if (s == found.searched.end()) {
            gaddr at = search_pair(address, overlay);
            const char* how = "found by its code";

            if (at == 0) {
                at = between_pairs(found, address);
                how = "moved as the pairs around it";
            }

            s = found.searched.emplace(address, at).first;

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

    if (overlay == OPENRAC_OVERLAY_EXE) {
        return address;
    }

    // $gp's value is the same in every program: C that names it means the register (rac1: D_00166D00
    // as a thread's gpReg, initAll's movie decoder thread), not the executable's datum that starts
    // there (gp+0, which a level's program keeps elsewhere: func_00218A78's `sw $24, 0($gp)` is
    // `sw $24, -0x5A80($gp)` in level 0's). The pairs have both, and the datum's came first.
    if (address == g_relocate_gp && address != 0) {
        return address;
    }

    thread_local AnswerCache<int, gaddr> answers;

    return answers.remember({overlay, address}, [&] {
        return relocate_data_slow(address, overlay);
    });
}

static gaddr relocate_code(gaddr address) {
    const int overlay = current_overlay();

    if (overlay == OPENRAC_OVERLAY_EXE) {
        return address;
    }

    std::scoped_lock hold(g_relocate_lock);
    const LevelMap& map = level_map(overlay);
    auto it = map.code.find(address);

    if (it != map.code.end()) {
        return it->second;
    }

    // A function whose copy in the level's program the catalogue has as one of the level's own (its
    // code differs: rac1's music callbacks, func_00217970 that music_StartTrackBody hands the sound
    // library is func_L00_00267130 in level 0's program): what the level's copy of the code forms where
    // the executable's forms this address (an exact pair of their operands), when a function is there.
    auto d = std::lower_bound(map.data.begin(), map.data.end(), std::make_pair(address, INT32_MIN));

    if (d != map.data.end() && d->first == address) {
        const gaddr there = address + static_cast<gaddr>(d->second);
        auto level = g_overlays.find(overlay);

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
    if (level < 0) {
        return -1;
    }

    const auto& chunks = level_program(level);

    if (chunks.empty()) {
        return -1;
    }

    std::scoped_lock hold(g_relocate_lock);

    for (const Chunk& chunk : chunks) {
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

    void step(std::uint32_t w, std::uint32_t i) {
        const std::uint32_t op = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31,
                            rd = (w >> 11) & 31;

        if (op == 0x0F) {
            at[rt] = i;
            set[rt] = true;
        } else if (op == 0x00) {
            const std::uint32_t funct = w & 0x3F;

            if ((funct == 0x21 || funct == 0x25 || funct == 0x2D) && rt == 0) {
                at[rd] = at[rs];
                set[rd] = set[rs];
            } else if (funct != 0x08 && funct != 0x0C && funct != 0x0D && funct != 0x11
                       && funct != 0x13 && (funct < 0x18 || funct > 0x1F)) {
                set[rd] = false;
            }
        } else if ((op >= 0x08 && op <= 0x0E) || (op >= 0x20 && op <= 0x27) || op == 0x1A
                   || op == 0x1B || op == 0x1E || op == 0x37) {
            set[rt] = false;
        }

        set[0] = false;
    }
};

// The place of `canon`'s function (a level function at `canon` in level `from`'s program) in the
// program loaded now, when it has exactly one there: a copy called directly from C knows no place
// of its own (openrac_guest_entry gives 0), and this is the one its code would run at.
gaddr own_place(int from, gaddr canon, int overlay) {
    static std::map<std::tuple<int, gaddr, int>, gaddr> found;
    const auto key = std::make_tuple(from, canon, overlay);

    if (auto it = found.find(key); it != found.end()) {
        return it->second;
    }

    gaddr place = 0;
    auto source = g_overlays.find(from);
    auto loaded = g_overlays.find(overlay);

    if (source != g_overlays.end() && loaded != g_overlays.end()) {
        auto entry = source->second.find(canon);

        if (entry != source->second.end()) {
            int count = 0;

            for (const auto& [address, e] : loaded->second) {
                if (e.fn == entry->second.fn) {
                    place = address;
                    ++count;
                }
            }

            if (count != 1) {
                place = 0;
            }
        }
    }

    found.emplace(key, place);

    return place;
}

static gaddr data_in_copy(int from, gaddr canon, uint32_t size, gaddr self, gaddr target) {
    const int overlay = current_overlay();

    // from -1: an executable function's global, the executable's own address relocated.
    const gaddr fallback =
        from < 0 ? OPENRAC_DATA(target) : openrac_relocate_level_data(from, target);

    if (self == 0 && from >= 0 && overlay != from) {
        std::scoped_lock hold(g_relocate_lock);

        self = own_place(from, canon, overlay);
    }

    if (self == 0 || (self == canon && overlay == from)) {
        return fallback;
    }

    static std::map<std::tuple<int, int, gaddr, gaddr, gaddr>, gaddr> found;
    std::scoped_lock hold(g_relocate_lock);
    const auto key = std::make_tuple(from, overlay, canon, self, target);

    if (auto it = found.find(key); it != found.end()) {
        return it->second;
    }

    const auto canon_word = [&](gaddr at) -> std::uint32_t {
        if (from < 0) {
            return exe_word(at);
        }

        if (overlay == from) {
            return code_word(at);
        }

        return level_reader(from, at);
    };
    const auto self_word = [&](gaddr at) {
        return code_word(at);
    };
    // addiu, ori, and the loads and stores (lb .. sw, lwc1, swc1, ld, sd, lq, sq) that take %lo.
    const auto completes = [](std::uint32_t op) {
        return op == 0x09 || op == 0x0D || (op >= 0x20 && op <= 0x2B) || op == 0x31 || op == 0x39
               || op == 0x37 || op == 0x3F || op == 0x1E || op == 0x1F;
    };
    const auto formed = [](std::uint32_t hi, std::uint32_t lo) -> gaddr {
        const std::uint32_t upper = (hi & 0xFFFFu) << 16;
        const std::uint32_t imm = lo & 0xFFFFu;
        return (lo >> 26) == 0x0D
                   ? (upper | imm)
                   : upper + static_cast<std::uint32_t>(static_cast<std::int16_t>(imm));
    };
    gaddr result = fallback;
    std::uint32_t best = 0x101;
    UpperHalves upper;

    for (std::uint32_t i = 0; i * 4 < size; ++i) {
        const std::uint32_t w = canon_word(canon + i * 4);
        const std::uint32_t op = w >> 26, rs = (w >> 21) & 31;

        if (completes(op) && upper.set[rs]) {
            const gaddr at = formed(canon_word(canon + upper.at[rs] * 4), w);
            const std::uint32_t distance = at > target ? at - target : target - at;

            const std::uint32_t hi = self_word(self + upper.at[rs] * 4),
                                lo = self_word(self + i * 4);

            if (distance <= 0x100 && distance < best && (hi >> 26) == 0x0F && (lo >> 26) == op) {
                best = distance;
                result = formed(hi, lo) + (target - at);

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

            if (distance <= 0x100 && distance < best && (lo >> 26) == op
                && ((lo >> 21) & 31) == 28) {
                best = distance;
                result = g_relocate_gp
                         + static_cast<std::uint32_t>(static_cast<std::int16_t>(lo & 0xFFFFu))
                         + (target - at);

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

// openrac_code_in_copy's and openrac_code_formed's search: where the copy at canon (level from's
// program, `size` bytes) forms target, or another place of target's function, read at the same
// instructions of the copy at self; fallback when it forms neither.
static gaddr code_in_copy_at(
    int from, int overlay, gaddr canon, uint32_t size, gaddr self, gaddr target, gaddr fallback
) {
    static std::map<std::tuple<int, int, gaddr, gaddr, gaddr>, gaddr> found;
    std::scoped_lock hold(g_relocate_lock);
    const auto key = std::make_tuple(from, overlay, canon, self, target);

    if (auto it = found.find(key); it != found.end()) {
        return it->second;
    }

    // Where the copy at canon forms target: a lui and the addiu or ori that completes it.
    const auto canon_word = [&](gaddr at) -> std::uint32_t {
        if (overlay == from) {
            return code_word(at);
        }

        return level_reader(from, at);
    };
    const auto self_word = [&](gaddr at) {
        return code_word(at);
    };
    const auto formed = [](std::uint32_t hi, std::uint32_t lo) -> gaddr {
        const std::uint32_t upper = (hi & 0xFFFFu) << 16;
        const std::uint32_t imm = lo & 0xFFFFu;
        return (lo >> 26) == 0x0D
                   ? (upper | imm)
                   : upper + static_cast<std::uint32_t>(static_cast<std::int16_t>(imm));
    };
    gaddr result = fallback;
    bool formed_here = false;
    // A function the C takes the address of and calls through it, where the compiler called it
    // directly: the copy at canon has a jal to target and forms no address. The copy at self calls
    // its own function at the same instruction (rac1: func_L00_0029D988 calls the hero update
    // through a pointer; in Novalis that is func_L01_00228E08, not level 0's func_L00_002076E8).
    std::uint32_t jal_at = size;
    // The function at target in the program of from: a place the catalogue folded into it is the
    // same function at another address, which the code may form instead (rac1: level 0's
    // func_L00_002C9820 registers the billboard draw at 0x2C9158, folded into func_L00_002ADE90,
    // and forms only that address). Searched for when the code forms target itself nowhere.
    openrac_host_fn target_fn = nullptr;
    const Table* from_table = nullptr;

    if (auto t = g_overlays.find(from); t != g_overlays.end()) {
        from_table = &t->second;

        if (auto e = from_table->find(target); e != from_table->end()) {
            target_fn = e->second.fn;
        }
    }

    for (int folded = 0; folded < 2 && !formed_here; ++folded) {
        if (folded && target_fn == nullptr) {
            break;
        }

        UpperHalves upper;

        for (std::uint32_t i = 0; i * 4 < size; upper.step(canon_word(canon + i * 4), i), ++i) {
            const std::uint32_t w = canon_word(canon + i * 4);
            const std::uint32_t op = w >> 26, rs = (w >> 21) & 31;

            if (!folded && op == 3 && jal_at == size
                && ((w & 0x03FFFFFFu) << 2) == (target & 0x0FFFFFFFu)) {
                jal_at = i;
            }

            if ((op != 0x09 && op != 0x0D) || !upper.set[rs]) {
                continue;
            }

            const gaddr at = formed(canon_word(canon + upper.at[rs] * 4), w);
            bool match = at == target;

            if (!match && folded) {
                auto e = from_table->find(at);

                match = e != from_table->end() && e->second.fn == target_fn;
            }

            if (match) {
                const std::uint32_t hi = self_word(self + upper.at[rs] * 4),
                                    lo = self_word(self + i * 4);

                if ((hi >> 26) == 0x0F && (lo >> 26) == op) {
                    result = formed(hi, lo);
                }

                formed_here = true;
                break;
            }
        }
    }

    if (!formed_here && jal_at != size) {
        const std::uint32_t mine = self_word(self + jal_at * 4);

        if ((mine >> 26) == 3) {
            result = (self & 0xF0000000u) | ((mine & 0x03FFFFFFu) << 2);
        }
    }

    found.emplace(key, result);

    return result;
}

static gaddr code_in_copy(int from, gaddr canon, uint32_t size, gaddr self, gaddr target) {
    const int overlay = current_overlay();
    const gaddr fallback = openrac_relocate_level_code(from, target);

    if (self == 0 && from >= 0 && overlay != from) {
        std::scoped_lock hold(g_relocate_lock);

        self = own_place(from, canon, overlay);
    }

    if (self == 0 || (self == canon && overlay == from)) {
        return fallback;
    }

    return code_in_copy_at(from, overlay, canon, size, self, target, fallback);
}

static gaddr code_formed(
    int from, gaddr canon, uint32_t size, gaddr self, gaddr target, gaddr fallback
) {
    const int overlay = current_overlay();

    if (self == 0 && overlay == from) {
        self = canon;  // the code its name is written for: which of the places it forms itself
    } else if (self == 0 && from >= 0) {
        std::scoped_lock hold(g_relocate_lock);

        self = own_place(from, canon, overlay);
    }

    if (self == 0) {
        return fallback;
    }

    return code_in_copy_at(from, overlay, canon, size, self, target, fallback);
}

static gaddr call_in_copy(int from, gaddr canon, uint32_t size, gaddr self, gaddr target) {
    const int overlay = current_overlay();

    const gaddr fallback =
        from < 0 ? OPENRAC_CODE(target) : openrac_relocate_level_code(from, target);

    if (self == 0 && from >= 0 && overlay != from) {
        std::scoped_lock hold(g_relocate_lock);

        self = own_place(from, canon, overlay);
    }

    if (self == 0 || self == canon) {
        return fallback;
    }

    static std::map<std::tuple<int, int, gaddr, gaddr, gaddr>, gaddr> found;
    std::scoped_lock hold(g_relocate_lock);
    const auto key = std::make_tuple(from, overlay, canon, self, target);

    if (auto it = found.find(key); it != found.end()) {
        return it->second;
    }

    const auto canon_word = [&](gaddr at) -> std::uint32_t {
        if (from < 0) {
            return exe_word(at);
        }

        if (overlay == from) {
            return code_word(at);
        }

        return level_reader(from, at);
    };
    gaddr result = fallback;

    for (std::uint32_t i = 0; i * 4 < size; ++i) {
        const std::uint32_t w = canon_word(canon + i * 4);

        if ((w >> 26) == 3 && ((w & 0x03FFFFFFu) << 2) == (target & 0x0FFFFFFFu)) {
            const std::uint32_t mine = code_word(self + i * 4);

            if ((mine >> 26) == 3) {
                result = (self & 0xF0000000u) | ((mine & 0x03FFFFFFu) << 2);
            }

            break;
        }
    }

    found.emplace(key, result);

    if (openrac::env::flag(openrac::env::Var::TraceRelocation)) {
        std::fprintf(stderr, "call in copy %08X+%08X: %08X -> %08X\n", canon, self, target, result);
    }

    return result;
}

static gaddr hook_in_copy(
    gaddr exe_fn, uint32_t size, int home, gaddr home_fn, gaddr stub, uint32_t k
) {
    const int overlay = current_overlay();
    const gaddr fallback = OPENRAC_CODE(stub);

    if (overlay == OPENRAC_OVERLAY_EXE || overlay < 0) {
        return fallback;
    }

    const gaddr self = overlay == home ? home_fn : openrac_relocate_level_code(home, home_fn);

    if (self == 0 || (self == home_fn && overlay != home)) {
        return fallback;  // no place of this function in the loaded program
    }

    static std::map<std::tuple<int, gaddr, gaddr, std::uint32_t>, gaddr> found;
    std::scoped_lock hold(g_relocate_lock);
    const auto key = std::make_tuple(overlay, exe_fn, stub, k);

    if (auto it = found.find(key); it != found.end()) {
        return it->second;
    }

    // The K-th call of the stub in the C is the K-th jal to it in the executable's code, unless the
    // compiler merged calls the C makes on two paths into one jal (rac1: GameStateUpdate,
    // func_00230A90, ends both ship states in the same func_0022DD68 .. func_001E97A8 run): a K past
    // the jals takes the first, as every jal to one stub goes to the same function in a level's copy.
    gaddr result = fallback;
    gaddr first = 0;
    std::uint32_t seen = 0;

    for (std::uint32_t i = 0; i * 4 < size; ++i) {
        const std::uint32_t w = exe_word(exe_fn + i * 4);

        if ((w >> 26) != 3 || ((w & 0x03FFFFFFu) << 2) != (stub & 0x0FFFFFFFu)) {
            continue;
        }

        const std::uint32_t mine = code_word(self + i * 4);

        const gaddr target =
            (mine >> 26) == 3 ? (self & 0xF0000000u) | ((mine & 0x03FFFFFFu) << 2) : fallback;

        if (seen == 0) {
            first = target;
        }

        if (seen++ == k) {
            result = target;
            break;
        }
    }

    if (seen <= k && first != 0) {
        result = first;
    }

    found.emplace(key, result);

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

static gaddr relocate_level_code(int from, gaddr address) {
    const int overlay = current_overlay();

    if (overlay == from) {
        return address;
    }

    std::scoped_lock hold(g_relocate_lock);
    LevelMap& map = level_pair_map(from, overlay);
    auto it = map.code.find(address);

    if (it != map.code.end()) {
        return it->second;
    }

    // A function the catalogue lists in `from` only, whose copy in the loaded level it names
    // otherwise (two fingerprints of the same code): the loaded level's function whose instructions,
    // without their address fields, are the same. Searched once, kept either way.
    auto known = map.searched.find(address);

    if (known != map.searched.end()) {
        return known->second != 0 ? known->second : address;
    }

    gaddr twin = 0;
    auto source = g_overlays.find(from);
    auto level = g_overlays.find(overlay);

    if (source != g_overlays.end() && level != g_overlays.end()
        && source->second.count(address) != 0) {
        gaddr next = 0;

        for (const auto& [other, entry] : source->second) {
            if (other > address && (next == 0 || other < next)) {
                next = other;
            }
        }

        const std::uint32_t size =
            next != 0 ? std::min<std::uint32_t>(next - address, 0x2000) : 0x100;

        for (const auto& [place, entry] : level->second) {
            bool same = size >= 8;

            for (std::uint32_t off = 0; same && off < size; off += 4) {
                const std::uint32_t w = code_word(place + off);

                same = without_addresses(w) == without_addresses(level_reader(from, address + off));
            }

            if (same) {
                twin = place;
                break;
            }
        }

        if (openrac::env::flag(openrac::env::Var::TraceRelocation)) {
            std::fprintf(
                stderr, "level %d's %08X in level %d: %08X\n", from, address, overlay, twin
            );
        }
    }

    map.searched.emplace(address, twin);

    return twin != 0 ? twin : address;
}

// The level-to-level lookups as the translated code calls them: the answers kept, by the program
// loaded and every argument (each function remembers its own for good).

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

        if (copy == caller) {
            return callee;
        }
        const std::uint32_t call = 0x0C000000u | ((callee >> 2) & 0x03FFFFFFu);  // jal callee

        for (std::uint32_t at = 0; at + 4 <= size; at += 4) {
            if (exe_word(caller + at) != call) {
                continue;
            }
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

struct ForeignBlock {
    gaddr from;    // in the foreign program
    gaddr loaded;  // the same globals in the loaded one
    std::uint32_t size;
};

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

struct ForeignFrame {
    int from = 0, loaded = 0;
    gaddr code_low = 0, code_high = 0;  // code_word()'s redirect before this frame
    const std::uint8_t* code = nullptr;
    std::vector<std::uint8_t> saved;     // the loaded program's bytes under the foreign one
    std::vector<std::uint32_t> entered;  // each block's words as carried in, for what changed
};

std::map<int, ForeignProgram> g_foreign;
std::vector<ForeignFrame> g_foreign_frames;

struct WholeTable {
    int level;  // the program its address is in
    gaddr address;
    std::uint32_t size;
};

std::vector<WholeTable> g_foreign_whole;

ForeignProgram* foreign_program(int from) {
    auto found = g_foreign.find(from);

    if (found != g_foreign.end()) {
        return found->second.image.empty() ? nullptr : &found->second;
    }

    ForeignProgram& p = g_foreign[from];
    const auto& chunks = level_program(from);

    if (chunks.empty()) {
        return nullptr;
    }

    p.low = UINT32_MAX;

    for (const Chunk& c : chunks) {
        p.low = std::min(p.low, c.base);
        p.high = std::max(p.high, static_cast<gaddr>(c.base + c.bytes.size()));
    }

    p.low &= ~3u;
    p.high = (p.high + 3u) & ~3u;
    p.image.assign(p.high - p.low, 0);
    gaddr code = p.low;

    for (const Chunk& c : chunks) {
        std::memcpy(p.image.data() + (c.base - p.low), c.bytes.data(), c.bytes.size());
        code = std::max(code, c.base);
    }

    // The last chunk is its code; the rest must end before it (else the whole program swaps).
    p.data_high = code & ~3u;

    for (const Chunk& c : chunks) {
        if (c.base != code && c.base + c.bytes.size() > p.data_high) {
            p.data_high = p.high;
        }
    }

    return &p;
}

// A word carried from one program to the other: an address in a program, the other's place for it.
std::uint32_t foreign_moved(const LevelMap& map, std::uint32_t value) {
    if (value < g_level_low || value >= g_level_high) {
        return value;
    }

    auto code = map.code.find(value);

    if (code != map.code.end()) {
        return code->second;
    }

    return relocate_by(map, value);
}

// The engine's globals as runs of addresses with one offset between the programs: each paired
// address and up to 0x100 bytes after it (as relocate_by moves them), until the next pair.
const std::vector<ForeignBlock>& foreign_blocks(ForeignProgram& p, int from, int loaded) {
    auto found = p.blocks.find(loaded);

    if (found != p.blocks.end()) {
        return found->second;
    }

    std::vector<ForeignBlock>& out = p.blocks[loaded];
    const auto& pairs = level_pair_map(from, loaded).data;
    const LevelMap& back = level_pair_map(loaded, from);
    std::vector<ForeignBlock>& whole = p.whole[loaded];

    for (const WholeTable& t : g_foreign_whole) {
        // An executable's address goes where each level's program puts it, as its code is moved.
        const auto in = [&t](int level) {
            return t.level == level ? t.address
                   : t.level == OPENRAC_OVERLAY_EXE
                       ? relocate_by(level_map(level), t.address)
                       : relocate_by(level_pair_map(t.level, level), t.address);
        };
        const gaddr mine = in(from), theirs = in(loaded);

        if (mine >= p.low && mine + t.size <= p.data_high) {
            whole.push_back({mine, theirs, t.size});
        }
    }

    const auto in_whole = [&whole](gaddr at) {
        for (const ForeignBlock& b : whole) {
            if (at >= b.from && at < b.from + b.size) {
                return true;
            }
        }

        return false;
    };

    for (std::size_t i = 0; i < pairs.size(); ++i) {
        const gaddr at = pairs[i].first & ~3u;

        if (at < p.low || at >= p.data_high) {
            continue;
        }

        gaddr end = std::min<gaddr>(at + 0x100u, p.data_high);

        if (i + 1 < pairs.size()) {
            end = std::min<gaddr>(end, pairs[i + 1].first & ~3u);
        }

        if (end <= at) {
            continue;
        }

        const gaddr there = at + static_cast<gaddr>(pairs[i].second);

        for (gaddr word = at; word < end; word += 4) {
            // A word after the paired one whose value on the disc is not the loaded program's
            // there (moved to this one's places) is a datum of this level's own that only lies
            // there, not the engine's (Gemlik's turret's fire interval after a global): it stays.
            if (in_whole(word)) {
                continue;
            }

            if (word != at) {
                const std::uint32_t mine = level_reader(from, word);
                const std::uint32_t theirs = level_reader(loaded, word - at + there);

                if (mine != theirs && mine != foreign_moved(back, theirs)) {
                    continue;
                }
            }

            const gaddr place = word - at + there;

            if (!out.empty() && out.back().from + out.back().size == word
                && out.back().loaded + out.back().size == place) {
                out.back().size += 4;
            } else {
                out.push_back({word, place, 4});
            }
        }
    }

    std::uint64_t bytes = 0;
    std::vector<std::size_t>& first = p.first_words[loaded];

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
    if (from == loaded || from < 0 || loaded < 0) {
        return -1;
    }

    std::unique_lock first(g_relocate_lock);
    ForeignProgram* p = foreign_program(from);

    if (p == nullptr || !openrac::runtime::Memory::get().mapped(p->low, p->data_high - p->low)) {
        return -1;
    }

    // Its data goes where the loaded program is: data that reached past it would write over what
    // the loaded level keeps after its program (its heap).
    gaddr loaded_high = 0;

    for (const Chunk& c : level_program(loaded)) {
        loaded_high = std::max(loaded_high, static_cast<gaddr>(c.base + c.bytes.size()));
    }

    if (p->data_high > ((loaded_high + 3u) & ~3u)) {
        return -1;
    }

    // Built while the loaded program is in memory: they read its code there.
    const std::vector<ForeignBlock>& blocks = foreign_blocks(*p, from, loaded);

    first.unlock();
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

    const auto loaded_word = [&](gaddr at) {
        std::uint32_t w;

        if (at >= p->low && at + 4 <= p->data_high) {
            std::memcpy(&w, f.saved.data() + (at - p->low), 4);
        } else {
            std::memcpy(&w, G(at), 4);
        }

        return w;
    };
    // Most globals are what they were at the last call: their translation is kept.
    auto& [seen, became] = p->carried[loaded];
    std::size_t n = 0;

    for (const ForeignBlock& b : blocks) {
        for (std::uint32_t k = 0; k < b.size; k += 4, ++n) {
            const std::uint32_t was = loaded_word(b.loaded + k);

            if (n >= seen.size()) {
                seen.push_back(was);
                became.push_back(foreign_moved(back, was));
            } else if (seen[n] != was) {
                seen[n] = was;
                became[n] = foreign_moved(back, was);
            }

            const std::uint32_t w = became[n];

            std::memcpy(G(b.from + k), &w, 4);
            f.entered.push_back(w);
        }
    }

    for (const ForeignBlock& b : p->whole[loaded]) {
        if (b.loaded >= p->low && b.loaded + b.size <= p->data_high) {
            std::memcpy(G(b.from), f.saved.data() + (b.loaded - p->low), b.size);
        } else {
            std::memmove(G(b.from), G(b.loaded), b.size);
        }
    }

    g_overlay = from;

    return 0;
}

void openrac_guest_foreign_leave(void) {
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
        for (std::uint32_t k = 0; k < b.size; k += 4, ++n) {
            std::uint32_t w;

            std::memcpy(&w, G(b.from + k), 4);

            if (n < f.entered.size() && w == f.entered[n]) {
                continue;
            }

            const std::uint32_t moved = foreign_moved(there, w);
            const gaddr at = b.loaded + k;

            if (at >= p.low && at + 4 <= p.data_high) {
                std::memcpy(f.saved.data() + (at - p.low), &moved, 4);
            } else {
                std::memcpy(G(at), &moved, 4);
            }
        }
    }

    for (const ForeignBlock& b : p.whole[f.loaded]) {
        if (b.loaded >= p.low && b.loaded + b.size <= p.data_high) {
            std::memcpy(f.saved.data() + (b.loaded - p.low), G(b.from), b.size);
        }
    }

    std::memcpy(p.image.data(), G(p.low), f.saved.size());
    std::memcpy(G(p.low), f.saved.data(), f.saved.size());

    for (const ForeignBlock& b : p.whole[f.loaded]) {
        if (!(b.loaded >= p.low && b.loaded + b.size <= p.data_high)) {
            std::memmove(G(b.loaded), p.image.data() + (b.from - p.low), b.size);
        }
    }

    g_foreign_code_low = f.code_low;
    g_foreign_code_high = f.code_high;
    g_foreign_code = f.code;
    p.spare_saved.swap(f.saved);
    p.spare_entered.swap(f.entered);
    g_overlay = f.loaded;
}

void openrac_guest_foreign_carry_whole(int level, gaddr address, uint32_t size) {
    for (const WholeTable& t : g_foreign_whole) {
        if (t.level == level && t.address == address) {
            return;
        }
    }

    g_foreign_whole.push_back({level, address, size});

    for (auto& [from, p] : g_foreign) {
        p.blocks.clear();  // built again with it
        p.first_words.clear();
        p.whole.clear();
        p.carried.clear();
    }
}

void openrac_guest_foreign_set(gaddr address, uint32_t value) {
    if (g_foreign_frames.empty() || (address & 3u) != 0) {
        return;
    }

    ForeignFrame& f = g_foreign_frames.back();
    ForeignProgram& p = g_foreign[f.from];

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

    if (after == blocks.begin()) {
        return;
    }

    const std::size_t i = static_cast<std::size_t>(after - blocks.begin()) - 1;

    if (address >= blocks[i].from + blocks[i].size) {
        return;
    }

    const std::size_t n = first[i] + (address - blocks[i].from) / 4;

    if (n < f.entered.size()) {
        f.entered[n] = value;
    }
}

gaddr foreign_code_of(gaddr address) {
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
