// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Characterisation tests of runtime/guest.cpp's long functions, written before a refactor splits
// them: the snapshot's allocation map, the table of functions by code address, the folded calls,
// the reach file, the pairing of a level's program with the executable's and another level's, the
// lookups in a copy's code and the foreign programs. They pin today's behaviour: each expected
// value is what the code gives now, worked out by hand from the tiny programs built here (the
// comments say how), so a refactor that changes one fails. No game data: every program is a few
// MIPS words written into game memory or handed over as a level's program.
//
// The tracing switches (OPENRAC_TRACE_RELOCATION, OPENRAC_SOFT_FAULTS, OPENRAC_STRICT) are read
// once per process, so on POSIX the suite runs a second time in a child with them on, and a third
// child stops on an unknown code address.

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "check.h"
#include "common/env.h"
#include "openrac/foreign.h"
#include "openrac/guest.h"
#include "openrac/memory.h"

#if !defined(_WIN32)
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): POSIX's own environment
extern char** environ;
#endif

namespace {

using openrac::runtime::Memory;

// Returns the host pointer for the game address `address`: guest.h's G, without its C casts.
void* guest_pointer(gaddr address) {
    return openrac_guest_base + address;
}

// Returns the game memory at `address` as a `T`: guest.h's GREF, without its C casts.
template <typename T>
T& guest_ref(gaddr address) {
    return *static_cast<T*>(guest_pointer(address));
}

// ---- Encoding the R5900's instructions ----

// Register numbers (the MIPS ABI's names).
constexpr std::uint32_t kZero = 0;
constexpr std::uint32_t kV0 = 2;
constexpr std::uint32_t kV1 = 3;
constexpr std::uint32_t kA0 = 4;
constexpr std::uint32_t kA1 = 5;
constexpr std::uint32_t kA2 = 6;
constexpr std::uint32_t kA3 = 7;
constexpr std::uint32_t kT0 = 8;
constexpr std::uint32_t kT1 = 9;
constexpr std::uint32_t kT2 = 10;
constexpr std::uint32_t kT3 = 11;
constexpr std::uint32_t kT4 = 12;
constexpr std::uint32_t kT5 = 13;
constexpr std::uint32_t kT6 = 14;
constexpr std::uint32_t kT7 = 15;
constexpr std::uint32_t kS0 = 16;
constexpr std::uint32_t kT8 = 24;
constexpr std::uint32_t kT9 = 25;
constexpr std::uint32_t kGp = 28;
constexpr std::uint32_t kSp = 29;
constexpr std::uint32_t kRa = 31;

// jr ra, and the nop (sll zero, zero, 0).
constexpr std::uint32_t kJrRa = 0x03E0'0008u;
constexpr std::uint32_t kNop = 0;

// Returns an I-type instruction: opcode `op`, registers `rs` and `rt`, immediate `imm`.
constexpr std::uint32_t i_type(std::uint32_t op, std::uint32_t rs, std::uint32_t rt, int imm) {
    return (op << 26) | (rs << 21) | (rt << 16) | (static_cast<std::uint32_t>(imm) & 0xFFFFu);
}

// Returns jal `target`: its 26-bit word index.
constexpr std::uint32_t jal(gaddr target) {
    return 0x0C00'0000u | ((target & 0x0FFF'FFFFu) >> 2);
}

// Returns lui rt, imm.
constexpr std::uint32_t lui(std::uint32_t rt, int imm) {
    return i_type(0x0F, 0, rt, imm);
}

// Returns addiu rt, rs, imm.
constexpr std::uint32_t addiu(std::uint32_t rt, std::uint32_t rs, int imm) {
    return i_type(0x09, rs, rt, imm);
}

// Returns ori rt, rs, imm.
constexpr std::uint32_t ori(std::uint32_t rt, std::uint32_t rs, int imm) {
    return i_type(0x0D, rs, rt, imm);
}

// Returns lw rt, imm(rs).
constexpr std::uint32_t lw(std::uint32_t rt, int imm, std::uint32_t rs) {
    return i_type(0x23, rs, rt, imm);
}

// Returns sw rt, imm(rs).
constexpr std::uint32_t sw(std::uint32_t rt, int imm, std::uint32_t rs) {
    return i_type(0x2B, rs, rt, imm);
}

// Returns a place of a folded function as guest.h has them: its overlay plus one in the top byte.
constexpr std::uint32_t place(int overlay, gaddr address) {
    return (static_cast<std::uint32_t>(overlay + 1) << 24) | address;
}

// Writes `words` into game memory from `at` on.
void put(gaddr at, const std::vector<std::uint32_t>& words) {
    std::memcpy(guest_pointer(at), words.data(), words.size() * 4);
}

// A host function of its own for each `N`, so each test registers functions no other test has.
template <int N>
int host(int a) {
    return a + N;
}

// Returns host<N> as a table entry's function.
template <int N>
openrac_host_fn fn() {
    return reinterpret_cast<openrac_host_fn>(&host<N>);
}

// Makes every thread drop its kept answers (registering nothing does that), so the next lookup
// reaches the function's own table of answers.
void forget_answers() {
    openrac_guest_register(OPENRAC_OVERLAY_EXE, nullptr, 0);
}

// ---- The snapshot's allocation map ----

// The map's layout as guest.cpp writes it (AllocationMetadataHeader, StringMetadata,
// SiteMetadata, BlockMetadata), to build damaged maps by hand.
struct Header {
    char magic[8];                               // The file kind, "ORACAL1" and a terminator.
    std::uint32_t version;                       // The layout version.
    std::uint32_t strings_count;                 // String records after the header.
    std::uint32_t sites_count;                   // Static records after the strings.
    std::uint32_t blocks_count;                  // Mods' block records after the statics.
    std::uint32_t used;                          // Bytes of the whole map.
    openrac_guest_allocation_state allocations;  // Where each region is filled to.
};

// A string literal's record.
struct StringRecord {
    gaddr address;       // Where the literal sits in game memory.
    std::uint32_t size;  // Its length in bytes.
};

// A translated static's record.
struct SiteRecord {
    std::uint64_t id;    // The static's call-site id.
    gaddr address;       // Where the static sits in game memory.
    std::uint32_t size;  // Its length in bytes.
};

// A mod's block's record.
struct BlockRecord {
    gaddr address;           // Where the block sits in game memory.
    std::uint32_t size;      // Its length in bytes.
    std::uint32_t key_size;  // The bytes of its key: the owner, a NUL and the name.
};

// A map built record by record: a valid header (guest.cpp's magic and version 2) over regions
// with 0x100 bytes used at each end.
struct Map {
    // The header, valid as it starts.
    Header header{
        {'O', 'R', 'A', 'C', 'A', 'L', '1', '\0'},
        2,
        0,
        0,
        0,
        0,
        {GUEST_STRINGS + 0x100u,
         GUEST_STATICS + 0x100u,
         GUEST_STATICS + GUEST_STATICS_SIZE - 0x100u,
         GUEST_MOD_BLOCKS + 0x100u}
    };
    // The records and bytes after the header, in order.
    std::vector<std::uint8_t> body;

    // Adds a literal's record and its bytes, `text` without its terminator.
    void string(gaddr address, const char* text) {
        const StringRecord r{address, static_cast<std::uint32_t>(std::strlen(text))};

        append(&r, sizeof(r));
        append(text, r.size);
        ++header.strings_count;
    }

    // Adds a translated static's record.
    void site(std::uint64_t id, gaddr address, std::uint32_t size) {
        const SiteRecord r{id, address, size};

        append(&r, sizeof(r));
        ++header.sites_count;
    }

    // Adds a mod's block's record and its key.
    void block(const std::string& key, gaddr address, std::uint32_t size) {
        const BlockRecord r{address, size, static_cast<std::uint32_t>(key.size())};

        append(&r, sizeof(r));
        append(key.data(), key.size());
        ++header.blocks_count;
    }

    // Adds `size` raw bytes.
    void append(const void* data, std::size_t size) {
        const auto* p = static_cast<const std::uint8_t*>(data);

        body.insert(body.end(), p, p + size);
    }

    // Returns the whole map, its header's size written.
    [[nodiscard]] std::vector<std::uint8_t> bytes() const {
        Header h = header;

        h.used = static_cast<std::uint32_t>(sizeof(h) + body.size());
        std::vector<std::uint8_t> out(sizeof(h));

        std::memcpy(out.data(), &h, sizeof(h));
        out.insert(out.end(), body.begin(), body.end());

        return out;
    }

    // Returns what openrac_guest_snapshot_metadata_load gives the map, against its own state.
    [[nodiscard]] int load() const {
        const std::vector<std::uint8_t> b = bytes();

        return openrac_guest_snapshot_metadata_load(b.data(), b.size(), &header.allocations);
    }
};

// The process's map, saved so a test that loads others can put it back.
struct SavedMap {
    // The map as saved, cut to its size; 64 KiB is room for any map the tests make.
    std::vector<std::uint8_t> bytes = std::vector<std::uint8_t>(std::size_t{64} * 1024);
    // Where each region was filled to.
    openrac_guest_allocation_state state{};

    // Saves the process's map now.
    SavedMap() {
        std::size_t used = 0;

        openrac_guest_get_allocation_state(&state);
        CHECK(openrac_guest_snapshot_metadata_save(bytes.data(), bytes.size(), &used) == 0);
        bytes.resize(used);
    }

    // Puts the saved map back.
    void restore() const {
        CHECK(openrac_guest_snapshot_metadata_load(bytes.data(), bytes.size(), &state) == 0);
    }
};

// Saving needs a buffer, a place for the size and room for the map.
void test_metadata_save_refuses_what_does_not_fit() {
    std::vector<std::uint8_t> buffer(4096);
    std::size_t used = 0;

    openrac_guest_string("split", 5);
    CHECK(openrac_guest_snapshot_metadata_save(nullptr, buffer.size(), &used) == -1);
    CHECK(openrac_guest_snapshot_metadata_save(buffer.data(), buffer.size(), nullptr) == -1);
    CHECK(openrac_guest_snapshot_metadata_save(buffer.data(), sizeof(Header) - 1, &used) == -1);
    // The header fits, the literal's record does not.
    CHECK(openrac_guest_snapshot_metadata_save(buffer.data(), sizeof(Header), &used) == -1);
    CHECK(openrac_guest_snapshot_metadata_save(buffer.data(), buffer.size(), &used) == 0);
    CHECK(used == openrac_guest_snapshot_metadata_size());
}

// A map with no literal and no static loads, and its ends become the process's.
void test_metadata_load_takes_an_empty_map() {
    const SavedMap saved;
    const Map map;
    const std::uint64_t generation = openrac_guest_cache_generation();
    openrac_guest_allocation_state state{};

    CHECK(map.load() == 0);
    openrac_guest_get_allocation_state(&state);
    CHECK(state.strings_end == GUEST_STRINGS + 0x100u);
    CHECK(state.static_sites_begin == GUEST_STATICS + GUEST_STATICS_SIZE - 0x100u);
    CHECK(openrac_guest_cache_generation() == generation + 1);
    saved.restore();
}

// The header's arguments, size, magic, version and region ends are checked before any record.
void test_metadata_load_refuses_a_bad_header() {
    const Map good;
    const std::vector<std::uint8_t> b = good.bytes();
    const openrac_guest_allocation_state* expected = &good.header.allocations;

    CHECK(openrac_guest_snapshot_metadata_load(nullptr, b.size(), expected) == -1);
    CHECK(openrac_guest_snapshot_metadata_load(b.data(), b.size(), nullptr) == -1);
    CHECK(openrac_guest_snapshot_metadata_load(b.data(), sizeof(Header) - 1, expected) == -1);
    CHECK(openrac_guest_snapshot_metadata_load(b.data(), 4 * 1024 * 1024 + 1, expected) == -1);

    // Each damaged field on its own.
    const auto damaged = [](auto change) {
        Map m;

        change(m.header);

        return m.load();
    };

    CHECK(damaged([](Header& h) { h.magic[0] = 'X'; }) == -1);
    CHECK(damaged([](Header& h) { h.version = 1; }) == -1);
    CHECK(damaged([](Header& h) { h.allocations.strings_end = GUEST_STRINGS - 4; }) == -1);
    CHECK(
        damaged([](Header& h) {
            h.allocations.strings_end = GUEST_STRINGS + GUEST_STRINGS_SIZE + 4;
        })
        == -1
    );
    CHECK(
        damaged([](Header& h) {
            h.allocations.statics_end = GUEST_STATICS + GUEST_STATICS_SIZE + 4;
        })
        == -1
    );
    CHECK(damaged([](Header& h) { h.allocations.statics_end = GUEST_STATICS - 4; }) == -1);
    CHECK(
        damaged([](Header& h) {
            h.allocations.statics_end = h.allocations.static_sites_begin + 16;
        })
        == -1
    );
    CHECK(
        damaged([](Header& h) {
            h.allocations.static_sites_begin = GUEST_STATICS + GUEST_STATICS_SIZE + 16;
        })
        == -1
    );
    CHECK(damaged([](Header& h) { h.allocations.blocks_end = GUEST_MOD_BLOCKS - 16; }) == -1);
    CHECK(
        damaged([](Header& h) {
            h.allocations.blocks_end = GUEST_MOD_BLOCKS + GUEST_MOD_BLOCKS_SIZE + 16;
        })
        == -1
    );

    // A size other than the header's, and a state other than the one expected.
    std::vector<std::uint8_t> longer = b;
    openrac_guest_allocation_state other = good.header.allocations;

    longer.resize(longer.size() + 4);
    CHECK(openrac_guest_snapshot_metadata_load(longer.data(), longer.size(), expected) == -1);
    // The header says the 4 bytes after the records are its own, but no record holds them.
    longer[offsetof(Header, used)] += 4;
    CHECK(openrac_guest_snapshot_metadata_load(longer.data(), longer.size(), expected) == -1);
    other.strings_end += 4;
    CHECK(openrac_guest_snapshot_metadata_load(b.data(), b.size(), &other) == -1);
}

// A literal's record must be whole, inside the string region and its saved end, and once.
void test_metadata_load_refuses_a_bad_literal() {
    const gaddr s = GUEST_STRINGS;

    // Returns the load of a map whose one literal is `text` at `address`, sized `size`.
    const auto one = [](gaddr address, std::uint32_t size, const char* text) {
        Map m;
        const StringRecord r{address, size};

        m.append(&r, sizeof(r));
        m.append(text, std::strlen(text));
        m.header.strings_count = 1;

        return m.load();
    };
    Map missing;

    missing.header.strings_count = 1;
    CHECK(missing.load() == -1);
    CHECK(one(s, 0, "") == -1);
    CHECK(one(s - 4, 4, "abcd") == -1);
    CHECK(one(s, GUEST_STRINGS_SIZE + 1, "abcd") == -1);
    CHECK(one(s + 0xFE, 4, "abcd") == -1);  // ends 2 bytes past the saved end, s + 0x100
    CHECK(one(s, 8, "abcd") == -1);         // 8 bytes said, 4 there

    Map twice;

    twice.string(s, "abcd");
    twice.string(s + 8, "abcd");
    CHECK(twice.load() == -1);

    Map overlapping;

    overlapping.string(s, "abcd");
    overlapping.string(s + 2, "efgh");
    CHECK(overlapping.load() == -1);
}

// A static's record must be whole, have an id and a size, lie inside its region, and be the only
// one of its site and of its bytes.
void test_metadata_load_refuses_a_bad_static() {
    const gaddr begin = GUEST_STATICS + GUEST_STATICS_SIZE - 0x100u;
    const gaddr end = GUEST_STATICS + GUEST_STATICS_SIZE;

    // Returns the load of a map whose one static is `size` bytes at `address`, site `id`.
    const auto one = [](std::uint64_t id, gaddr address, std::uint32_t size) {
        Map m;

        m.site(id, address, size);

        return m.load();
    };
    Map missing;

    missing.header.sites_count = 1;
    CHECK(missing.load() == -1);
    CHECK(one(0, begin, 16) == -1);
    CHECK(one(7, begin, 0) == -1);
    CHECK(one(7, begin - 16, 16) == -1);
    CHECK(one(7, end + 16, 16) == -1);
    CHECK(one(7, end - 16, 32) == -1);

    Map twice;

    twice.site(7, begin, 16);
    twice.site(7, begin + 16, 16);
    CHECK(twice.load() == -1);

    Map overlapping;

    overlapping.site(7, begin, 32);
    overlapping.site(8, begin + 16, 16);
    CHECK(overlapping.load() == -1);
}

// A mod's block's record must be whole, have a key and a size, start aligned inside its region, end
// by the saved end, and be the only one of its key and of its bytes.
void test_metadata_load_refuses_a_bad_block() {
    const gaddr begin = GUEST_MOD_BLOCKS;

    // Returns the load of a map whose one block is `size` bytes at `address`, named by `key`.
    const auto one = [](const std::string& key, gaddr address, std::uint32_t size) {
        Map m;

        m.block(key, address, size);

        return m.load();
    };
    Map missing;

    missing.header.blocks_count = 1;
    CHECK(missing.load() == -1);
    CHECK(one("", begin, 16) == -1);
    CHECK(one("key", begin, 0) == -1);
    CHECK(one("key", begin - 16, 16) == -1);
    CHECK(one("key", begin + 8, 16) == -1);
    CHECK(one("key", begin + 0xF0u, 32) == -1);  // ends 16 bytes past the saved end, begin + 0x100
    CHECK(one("key", begin + 0x110u, 16) == -1);

    Map cut;

    cut.block("key", begin, 16);
    cut.body.pop_back();
    CHECK(cut.load() == -1);

    Map twice;

    twice.block("key", begin, 16);
    twice.block("key", begin + 16, 16);
    CHECK(twice.load() == -1);

    Map overlapping;

    overlapping.block("key", begin, 32);
    overlapping.block("other", begin + 16, 16);
    CHECK(overlapping.load() == -1);
}

// The mods' blocks a map lists become the process's: found again by name, the next one after them.
void test_metadata_load_takes_the_blocks() {
    const SavedMap saved;
    Map map;

    map.block(std::string("mod\0icons", 9), GUEST_MOD_BLOCKS + 0x40u, 0x20);
    CHECK(map.load() == 0);
    CHECK(openrac_guest_block("mod", "icons", 0x20, 16) == GUEST_MOD_BLOCKS + 0x40u);
    CHECK(openrac_guest_block("mod", "new", 16, 16) == GUEST_MOD_BLOCKS + 0x100u);
    saved.restore();
}

// A whole map loads: the literals and statics it lists become the process's.
void test_metadata_load_takes_a_whole_map() {
    const SavedMap saved;
    Map map;
    int fresh = -1;

    map.string(GUEST_STRINGS, "abcd");
    map.string(GUEST_STRINGS + 8, "efgh");
    map.site(7, GUEST_STATICS + GUEST_STATICS_SIZE - 0x100u, 16);
    map.site(8, GUEST_STATICS + GUEST_STATICS_SIZE - 0xF0u, 16);
    CHECK(map.load() == 0);
    CHECK(openrac_guest_string("efgh", 4) == GUEST_STRINGS + 8);
    CHECK(openrac_guest_static_site(16, 8, &fresh) == GUEST_STATICS + GUEST_STATICS_SIZE - 0xF0u);
    CHECK(fresh == 0);
    saved.restore();
}

// A map past 4 MiB is not saved, even into a buffer that would hold it: 262'000 statics of 16
// bytes take 4'192'000 bytes of records, and a literal of 3'000 bytes takes the map past
// 4 * 1'024 * 1'024.
void test_metadata_save_refuses_a_map_past_four_mib() {
    const SavedMap saved;
    int fresh = 0;

    // Fill the region of translated statics from its top down.
    for (std::uint64_t id = 1; id <= 262'000; ++id) {
        openrac_guest_static_site(16, (std::uint64_t{1} << 40) + id, &fresh);
    }

    const std::string text(3'000, 'x');
    std::vector<std::uint8_t> buffer(std::size_t{5} * 1'024 * 1'024);
    std::size_t used = 0;

    openrac_guest_string(text.data(), text.size());
    CHECK(openrac_guest_snapshot_metadata_size() > std::size_t{4} * 1'024 * 1'024);
    CHECK(openrac_guest_snapshot_metadata_save(buffer.data(), buffer.size(), &used) == -1);
    saved.restore();
}

// ---- Functions by code address ----

// The wrapper a folded function's place can be (guest.cpp): addiu sp, -16; sq ra (or sd);
// jal target; nop; lq ra (or ld); jr ra; addiu sp, 16.
constexpr std::uint32_t kWrapperIn = addiu(kSp, kSp, -16);
constexpr std::uint32_t kSqRa = 0x7FBF'0000u;
constexpr std::uint32_t kLqRa = 0x7BBF'0000u;
constexpr std::uint32_t kSdRa = 0xFFBF'0000u;
constexpr std::uint32_t kLdRa = 0xDFBF'0000u;
constexpr std::uint32_t kWrapperOut = addiu(kSp, kSp, 16);

// Writes a wrapper at `at` calling `target`, saving ra with `save` and `load`.
void wrapper(gaddr at, gaddr target, std::uint32_t save, std::uint32_t load) {
    put(at, {kWrapperIn, save, jal(target), kNop, load, kJrRa, kWrapperOut});
}

// A function registered at two places whose place is a wrapper goes to the wrapper's target; a
// place of another shape, or calling no function, is the function itself.
void test_a_folded_wrapper_goes_to_its_target() {
    const gaddr base = 0x0020'0000u;
    const gaddr target = base + 0x1000;

    // Places 0 (a wrapper) and 1 to 9 (one word of the shape wrong each, or no function called).
    const openrac_fn_entry entries[] = {
        {base, fn<1>(), "wrapped"},
        {base + 0x40, fn<1>(), "wrapped"},
        {base + 0x80, fn<1>(), "wrapped"},
        {base + 0xC0, fn<1>(), "wrapped"},
        {base + 0x100, fn<1>(), "wrapped"},
        {base + 0x140, fn<1>(), "wrapped"},
        {base + 0x180, fn<1>(), "wrapped"},
        {base + 0x1C0, fn<1>(), "wrapped"},
        {base + 0x200, fn<1>(), "wrapped"},
        {base + 0x240, fn<1>(), "wrapped"},
        {target, fn<2>(), "target"},
    };

    openrac_guest_register(OPENRAC_OVERLAY_EXE, entries, std::size(entries));
    wrapper(base, target, kSqRa, kLqRa);
    put(base + 0x40, {kNop, kSqRa, jal(target), kNop, kLqRa, kJrRa, kWrapperOut});
    put(base + 0x80, {kWrapperIn, kNop, jal(target), kNop, kLqRa, kJrRa, kWrapperOut});
    put(base + 0xC0, {kWrapperIn, kSqRa, kNop, kNop, kLqRa, kJrRa, kWrapperOut});
    put(base + 0x100, {kWrapperIn, kSqRa, jal(target), kJrRa, kLqRa, kJrRa, kWrapperOut});
    put(base + 0x140, {kWrapperIn, kSqRa, jal(target), kNop, kLqRa, kNop, kWrapperOut});
    put(base + 0x180, {kWrapperIn, kSqRa, jal(target), kNop, kLqRa, kJrRa, kNop});
    put(base + 0x1C0, {kWrapperIn, kSqRa, jal(target), kNop, kNop, kJrRa, kWrapperOut});
    put(base + 0x200, {kWrapperIn, kSdRa, jal(target), kNop, kNop, kJrRa, kWrapperOut});
    wrapper(base + 0x240, base + 0x2000, kSqRa, kLqRa);  // no function at 0x202000
    CHECK(openrac_guest_function(base) == fn<2>());
    CHECK(openrac_guest_last_entry == target);
    CHECK(openrac_guest_last_fn == fn<2>());

    // Each of the others is the function itself, at its own place.
    for (gaddr at = base + 0x40; at <= base + 0x240; at += 0x40) {
        CHECK(openrac_guest_function(at) == fn<1>());
        CHECK(openrac_guest_last_entry == at);
    }
}

// A wrapper folded across programs saves ra with sd: followed only when its function is registered
// by two programs; four wrappers are followed at most.
void test_wrappers_across_programs_and_in_a_row() {
    const gaddr base = 0x0020'4000u;

    const openrac_fn_entry exe[] = {
        {base, fn<3>(), "across"},
        {base + 0x40, fn<3>(), "across"},
        {base + 0x1000, fn<4>(), "target"},
        {base + 0x100, fn<5>(), "chain"},
        {base + 0x140, fn<5>(), "chain"},
        {base + 0x180, fn<5>(), "chain"},
        {base + 0x1C0, fn<5>(), "chain"},
        {base + 0x200, fn<5>(), "chain"},
        {base + 0x240, fn<6>(), "end"},
    };
    const openrac_fn_entry level[] = {{base + 0x800, fn<3>(), "across"}};

    openrac_guest_register(OPENRAC_OVERLAY_EXE, exe, std::size(exe));
    openrac_guest_register(40, level, std::size(level));
    // fn<3> is at two places of the executable too: its quad wrapper is followed as well.
    wrapper(base, base + 0x1000, kSdRa, kLdRa);
    wrapper(base + 0x40, base + 0x1000, kSqRa, kLqRa);
    CHECK(openrac_guest_function(base) == fn<4>());
    CHECK(openrac_guest_function(base + 0x40) == fn<4>());

    // A chain of five wrappers: four are followed, the fifth place is where it stops.
    for (gaddr at = base + 0x100; at < base + 0x240; at += 0x40) {
        wrapper(at, at + 0x40, kSqRa, kLqRa);
    }

    CHECK(openrac_guest_function(base + 0x100) == fn<5>());
    CHECK(openrac_guest_last_entry == base + 0x200);
    CHECK(openrac_guest_function(base + 0x200) == fn<6>());
}

// A function registered once in each of two programs is followed only with the sd shape.
void test_a_wrapper_in_two_programs_needs_sd() {
    const gaddr base = 0x0020'8000u;
    const openrac_fn_entry exe[] = {{base, fn<7>(), "across"}, {base + 0x1000, fn<8>(), "t"}};
    const openrac_fn_entry level[] = {{base + 0x800, fn<7>(), "across"}};

    openrac_guest_register(OPENRAC_OVERLAY_EXE, exe, std::size(exe));
    openrac_guest_register(41, level, std::size(level));
    wrapper(base, base + 0x1000, kSqRa, kLqRa);
    CHECK(openrac_guest_function(base) == fn<7>());
    wrapper(base, base + 0x1000, kSdRa, kLqRa);
    CHECK(openrac_guest_function(base) == fn<7>());
    wrapper(base, base + 0x1000, kSdRa, kLdRa);
    CHECK(openrac_guest_function(base) == fn<8>());
}

// The loaded level's own function wins; the overlay comes from the source when one is set, and a
// level with no functions, or none at the address, falls back on the executable's.
void test_the_loaded_level_is_searched_first() {
    const gaddr at = 0x0020'C000u;
    const openrac_fn_entry exe[] = {{at, fn<9>(), "exe"}, {at + 0x40, fn<10>(), "exe2"}};
    const openrac_fn_entry level[] = {{at, fn<11>(), "level"}};

    openrac_guest_register(OPENRAC_OVERLAY_EXE, exe, std::size(exe));
    openrac_guest_register(42, level, std::size(level));
    openrac_guest_set_overlay_source([] { return 42; });
    CHECK(openrac_guest_function(at) == fn<11>());
    CHECK(openrac_guest_function(at + 0x40) == fn<10>());
    openrac_guest_set_overlay_source(nullptr);
    openrac_guest_set_overlay(43);  // no functions registered
    CHECK(openrac_guest_function(at) == fn<9>());
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
    CHECK(openrac_guest_function(at) == fn<9>());
}

// Returns what the function openrac_guest_function gives for `at` returns, called.
std::uint64_t call(gaddr at) {
    return reinterpret_cast<std::uint64_t (*)()>(openrac_guest_function(at))();
}

// An address no function has that holds jr ra with nothing or v0 = 0 in its slot returns 0; with
// addiu or ori v0 it returns their constant; anything else is the unknown function.
void test_a_leaf_that_only_returns() {
    const gaddr base = 0x0021'0000u;
    const std::uint32_t daddu = 0x0000'102Du;
    const std::uint32_t or_word = 0x0000'1025u;
    const std::uint32_t addu = 0x0000'1021u;

    put(base, {kJrRa, kNop});
    put(base + 0x10, {kJrRa, daddu});
    put(base + 0x20, {kJrRa, or_word});
    put(base + 0x30, {kJrRa, addu});
    put(base + 0x40, {kJrRa, addiu(kV0, kZero, -2)});
    put(base + 0x50, {kJrRa, ori(kV0, kZero, 0x8001)});
    put(base + 0x60, {kJrRa, addiu(kV1, kZero, 1)});
    put(base + 0x70, {kNop, kNop});
    const openrac_host_fn nothing = openrac_guest_function(base);

    CHECK(openrac_guest_function(base + 0x10) == nothing);
    CHECK(openrac_guest_function(base + 0x20) == nothing);
    CHECK(openrac_guest_function(base + 0x30) == nothing);
    CHECK(call(base) == 0);
    CHECK(call(base + 0x40) == static_cast<std::uint64_t>(-2));  // addiu sign-extends
    CHECK(call(base + 0x50) == 0x8001u);                         // ori does not
    const openrac_host_fn unknown = openrac_guest_function(base + 0x60);

    CHECK(unknown != nothing);
    CHECK(openrac_guest_function(base + 0x70) == unknown);
    CHECK(openrac_guest_function(base + 0x72) == unknown);         // not word-aligned
    CHECK(openrac_guest_function(GUEST_RAM_SIZE - 4) == unknown);  // its second word past RAM
    unknown();
    unknown();
}

// ---- Folded calls ----

// A link is the loaded program's column, wherever it stands in the table.
void test_a_link_is_the_loaded_programs() {
    const std::uint32_t every[] =
        {place(-1, 0x0021'0000u), place(0, 0x0022'0000u), place(1, 0x0023'0000u)};
    const std::uint32_t some[] =
        {place(3, 0x0024'0000u), place(7, 0x0025'0000u), place(9, 0x0026'0000u)};

    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
    CHECK(openrac_link_has(every, 3));
    CHECK(openrac_link(every, 3) == 0x0021'0000u);
    openrac_guest_set_overlay(1);
    CHECK(openrac_link(every, 3) == 0x0023'0000u);
    CHECK(!openrac_link_has(some, 3));
    openrac_guest_set_overlay(9);
    CHECK(openrac_link_has(some, 3));
    CHECK(openrac_link(some, 3) == 0x0026'0000u);
    openrac_guest_set_overlay(3);
    CHECK(openrac_link(some, 3) == 0x0024'0000u);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// Two copies of a function in one program call different functions: the one that runs decides.
void test_a_link_of_a_copy_is_its_own() {
    const std::uint32_t copies[] =
        {place(5, 0x0021'0000u), place(5, 0x0021'0100u), place(6, 0x0021'0000u)};
    const std::uint32_t targets[] = {0x0022'0000u, 0x0022'0100u, 0x0022'0200u};

    openrac_guest_set_overlay(5);
    CHECK(openrac_link_copy(copies, targets, 3, 0x0021'0000u) == 0x0022'0000u);
    CHECK(openrac_link_copy(copies, targets, 3, 0x0021'0100u) == 0x0022'0100u);
    CHECK(openrac_link_copy(copies, targets, 3, 0) == 0x0022'0000u);  // not known: the first
    openrac_guest_set_overlay(6);
    CHECK(openrac_link_copy(copies, targets, 3, 0x0021'0000u) == 0x0022'0200u);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// The k-th call in the caller's code to a place of the loaded program or the executable goes
// there; past the calls, the one place they all go to, else the nearest; no code, the nearest.
void test_a_folded_call_follows_the_callers_code() {
    const gaddr caller = 0x0022'0000u;
    const gaddr a = 0x0022'1000u;
    const gaddr b = 0x0022'2000u;
    const gaddr e = 0x0022'3000u;
    const gaddr other = 0x0022'4000u;
    // Overlay 44's places a and b, the executable's e, and overlay 50's other.
    const std::uint32_t places[] = {place(44, a), place(44, b), place(-1, e), place(50, other)};

    const auto ask = [&places](gaddr at, std::uint32_t size, int k) {
        return openrac_folded_call(places, 4, at, size, k);
    };

    put(caller, {jal(other), jal(0x0022'5000u), jal(a), kNop, jal(e), jal(b), kJrRa, kNop});
    openrac_guest_set_overlay(44);
    CHECK(ask(caller, 32, 0) == a);
    CHECK(ask(caller, 32, 1) == e);
    CHECK(ask(caller, 32, 2) == b);
    CHECK(ask(caller, 32, 3) == a);  // past them, and they disagree: the nearest, a
    // Every call to a: past them, a.
    put(caller + 0x100, {jal(a), kNop, jal(a), kNop, kJrRa, kNop});
    CHECK(ask(caller + 0x100, 24, 5) == a);
    // No call at all: the nearest of overlay 44's, b being nearer 0x223000.
    put(0x0022'3000u, {kJrRa, kNop});
    CHECK(ask(0x0022'3000u, 8, 0) == b);
    // No code: the nearest, from the early way out.
    CHECK(ask(caller, 0, 0) == a);
    CHECK(ask(0, 32, 0) == a);  // caller 0: a is still nearer than b
    CHECK(ask(GUEST_RAM_SIZE - 8, 32, 0) == b);
    // Asked again with the threads' answers forgotten: the answer the function kept.
    forget_answers();
    CHECK(ask(caller, 32, 0) == a);
    // With the overlay from a source.
    openrac_guest_set_overlay_source([] { return 44; });
    CHECK(ask(caller, 32, 2) == b);
    openrac_guest_set_overlay_source(nullptr);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// The k-th address of the places the caller's code forms; the fallback when it forms none, whether
// it calls one of them or takes another function's address.
void test_a_folded_address_follows_the_callers_code() {
    const gaddr caller = 0x0023'0000u;
    const gaddr a = 0x0023'1000u;
    const gaddr other_fn = 0x0023'2000u;
    const gaddr foreign = 0x0023'3000u;
    const std::uint32_t places[] = {place(45, a), place(46, foreign), place(-1, 0x0023'4000u)};
    const openrac_fn_entry entries[] = {{other_fn, fn<12>(), "other"}};

    const auto ask = [&places](gaddr at, std::uint32_t size, int k) {
        return openrac_folded_address(places, 3, at, size, k, 0x0099'0000u);
    };

    openrac_guest_register(OPENRAC_OVERLAY_EXE, entries, std::size(entries));
    // Two calls to a, an addiu on an unknown register, the other function's address, the other
    // overlay's place, the executable's place (ori on the lui's half), then a.
    put(caller,
        {jal(a),
         jal(a),
         addiu(kA0, kT9, 4),
         lui(kA1, 0x23),
         addiu(kA1, kA1, 0x2000),
         lui(kA2, 0x23),
         ori(kA2, kA2, 0x3000),
         ori(kA2, kA2, 0x4000),
         lui(kA0, 0x23),
         addiu(kA0, kA0, 0x1000),
         kJrRa,
         kNop});
    openrac_guest_set_overlay(45);
    CHECK(ask(caller, 48, 0) == 0x0023'4000u);
    CHECK(ask(caller, 48, 1) == a);
    CHECK(ask(caller, 48, 2) == 0x0099'0000u);  // called one: no warning, the fallback
    // The other function's address alone, twice, no call: the fallback, with a warning.
    // An address no function has comes first.
    put(caller + 0x100,
        {lui(kA2, 0x23),
         addiu(kA2, kA2, 0x2100),
         lui(kA1, 0x23),
         addiu(kA1, kA1, 0x2000),
         addiu(kA2, kA1, 0),
         kJrRa,
         kNop});
    CHECK(ask(caller + 0x100, 28, 0) == 0x0099'0000u);
    // A caller at 0 or past RAM: the fallback before anything is read.
    CHECK(ask(0, 20, 0) == 0x0099'0000u);
    CHECK(ask(GUEST_RAM_SIZE - 8, 20, 0) == 0x0099'0000u);
    forget_answers();
    CHECK(ask(caller, 48, 0) == 0x0023'4000u);
    openrac_guest_set_overlay_source([] { return 45; });
    CHECK(ask(caller, 48, 1) == a);
    openrac_guest_set_overlay_source(nullptr);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// ---- The reach file ----

// Returns the file at `path` as text.
std::string read_file(const std::filesystem::path& path) {
    std::ifstream f(path);

    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

// Returns a name no other run of the suite uses at the same time: the clock's count.
std::string unique() {
    return std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
}

// Returns the reach file written to a new temporary path, with the game "split" at frame 1.
std::string reach_file() {
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / ("openrac-split-" + unique() + ".json");

    CHECK(openrac_guest_write_reach(path.string().c_str(), "split", 1) == 1);
    const std::string text = read_file(path);

    std::filesystem::remove(path);

    return text;
}

// Before any site or missing function, the unknown code addresses called come first in the list.
void test_the_reach_file_starts_with_an_unknown_call() {
    CHECK(
        reach_file().find("\"sites\": [\n  {\"name\": \"0x01FFFFFC\", \"kind\": \"unknown-call\"")
        != std::string::npos
    );
}

// Before any site, a function the hand C reports missing comes first, then the unknown calls.
void test_the_reach_file_starts_with_a_missing_function() {
    openrac_guest_missing("split_hand");
    const std::string text = reach_file();

    CHECK(
        text.find("\"sites\": [\n  {\"name\": \"split_hand\", \"kind\": \"missing\"")
        != std::string::npos
    );
    CHECK(text.find(",\n  {\"name\": \"0x01FFFFFC\"") != std::string::npos);
}

// The reach file lists the sites called (with their detail when they have one), the hand C's
// missing functions (a stub's only once), the unknown code addresses, then the soft faults.
void test_the_reach_file_lists_what_was_reached() {
    static openrac_reach_site stub{"split_stub", "asm", nullptr, 0, nullptr};
    static openrac_reach_site zero{"split_caller", "zero-args", "callee argument 2", 0, nullptr};

    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / ("openrac-split-" + unique() + ".json");

    openrac_guest_reach(&stub);
    openrac_guest_reach(&stub);
    openrac_guest_reach(&zero);
    openrac_guest_function(0x0024'0000u)();  // zero there: an unknown call
    CHECK(openrac_guest_write_reach(path.string().c_str(), "split\"test", 9) == 1);
    const std::string text = read_file(path);

    CHECK(text.find("\"game\": \"split\\\"test\", \"frames\": 9") != std::string::npos);
    CHECK(
        text.find("{\"name\": \"split_stub\", \"kind\": \"asm\", \"calls\": 2}")
        != std::string::npos
    );
    CHECK(
        text.find("\"kind\": \"zero-args\", \"detail\": \"callee argument 2\", \"calls\": 1}")
        != std::string::npos
    );
    CHECK(
        text.find("{\"name\": \"split_hand\", \"kind\": \"missing\", \"calls\": 1}")
        != std::string::npos
    );
    CHECK(text.find("\"split_stub\", \"kind\": \"missing\"") == std::string::npos);
    CHECK(text.find("\"0x00240000\", \"kind\": \"unknown-call\"") != std::string::npos);
    std::filesystem::remove(path);
}

#if !defined(_WIN32)

// A report that cannot be written whole (its part file is /dev/full, through a link) is not moved
// over the last one: 0.
void test_a_reach_file_not_written_whole_is_dropped() {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / ("openrac-split-full-" + unique());
    const std::filesystem::path path = dir / "reach.json";

    std::filesystem::create_directory(dir);
    std::filesystem::create_symlink("/dev/full", dir / "reach.json.part");
    CHECK(openrac_guest_write_reach(path.string().c_str(), "split", 1) == 0);
    CHECK(!std::filesystem::exists(path));
    std::filesystem::remove_all(dir);
}

#endif

// ---- Pairing the executable's code with a level's copy ----

// Returns an R-type instruction (special): registers `rs`, `rt`, `rd` and function `funct`.
constexpr std::uint32_t r_type(
    std::uint32_t rs, std::uint32_t rt, std::uint32_t rd, std::uint32_t funct
) {
    return (rs << 21) | (rt << 16) | (rd << 11) | funct;
}

// One instruction of a function and of its copy, which differ only in their addresses.
struct Twin {
    std::uint32_t exe;    // The word in the executable's function.
    std::uint32_t level;  // The word in the level's copy.
};

// Returns an instruction the same in both programs.
constexpr Twin same(std::uint32_t w) {
    return {w, w};
}

// The executable's code as the tests hand it over: an image loaded at kExeBase.
constexpr gaddr kExeBase = 0x0030'0000u;
constexpr std::uint32_t kExeSize = 0x1'0000u;

// Returns the executable's image, zero until a test writes its code there.
std::vector<std::uint8_t>& exe_image() {
    static std::vector<std::uint8_t> image(kExeSize);

    return image;
}

// Writes `code`'s executable side into the image at `exe` and its copy into memory at `level`.
void install(const std::vector<Twin>& code, gaddr exe, gaddr level) {
    // Each instruction, at its place in both.
    for (std::size_t i = 0; i < code.size(); ++i) {
        std::memcpy(exe_image().data() + (exe - kExeBase) + i * 4, &code[i].exe, 4);
        std::memcpy(guest_pointer(level + static_cast<gaddr>(i) * 4), &code[i].level, 4);
    }
}

// Hands the image over, with [low, high) relocated and $gp at `gp`.
void relocate(gaddr low, gaddr high, gaddr gp) {
    openrac_guest_set_relocation(low, high, gp, exe_image().data(), kExeBase, kExeSize);
}

// The kitchen sink's globals: lui_global(k) formed from a lui and k * 0x400, gp_global(k) from $gp
// (0x480000) and k * 0x400 - 0x8000; the copy's low halves are 0x10 * k higher, so each pairs to its own move.
constexpr int lo(int k) {
    return k * 0x400;
}

// Returns the move of global k in the copy.
constexpr gaddr d(int k) {
    return static_cast<gaddr>(k) * 0x10u;
}

// Returns the kitchen sink's global k formed from a lui.
constexpr gaddr lui_global(int k) {
    return 0x0040'0000u + static_cast<gaddr>(lo(k));
}

// Returns $gp's offset of the kitchen sink's global k.
constexpr int go(int k) {
    return k * 0x400 - 0x8000;
}

// The value of $gp the kitchen sink's code is relocated with.
constexpr gaddr kGpValue = 0x0048'0000u;

// Returns the kitchen sink's global k formed from $gp.
constexpr gaddr gp_global(int k) {
    return kGpValue + static_cast<gaddr>(go(k));
}

// Returns `make(lo)` for the executable and `make(lo + move)` for the copy, global k's twin.
template <typename Make>
Twin moved(int k, int low, Make make) {
    return {make(low), make(low + static_cast<int>(d(k)))};
}

// The kitchen sink's registers: values carried through a move and a load, forgotten after a call's
// delay slot but in a saved register, and one global formed twice.
std::vector<Twin> sink_registers() {
    return {
        same(lui(kA0, 0x40)),
        moved(1, lo(1), [](int v) { return addiu(kA0, kA0, v); }),  // A1
        same(lw(kT0, 0x10, kA0)),                                   // A1 + 0x10
        same(r_type(kA0, kZero, kT1, 0x21)),                        // addu t1, a0, zero
        same(sw(kT0, 0x20, kT1)),                                   // A1 + 0x20
        {jal(0x0030'0800u), jal(0x0032'0800u)},
        same(lui(kA1, 0x40)),                                       // in the delay slot
        moved(2, lo(2), [](int v) { return addiu(kA1, kA1, v); }),  // forgotten: no pair
        same(lui(kS0, 0x40)),
        same(r_type(kT9, kZero, kRa, 0x09)),  // jalr t9
        same(kNop),
        moved(3, lo(3), [](int v) { return addiu(kS0, kS0, v); }),  // saved: A3
        same(lui(kA3, 0x40)),
        moved(1, lo(1), [](int v) { return addiu(kA3, kA3, v); }),  // A1 again, as before
        same(lui(kA3, 0x40)),
        {addiu(kA3, kA3, lo(1)), addiu(kA3, kA3, lo(1) + 0x14)},  // A1 moved 0x14: the first stays
        same(r_type(kA0, kZero, kT2, 0x25)),                      // or t2, a0, zero
        same(lw(kT5, 0x30, kT2)),                                 // A1 + 0x30
        same(r_type(kA0, kZero, kT3, 0x2D)),                      // daddu t3, a0, zero
        same(i_type(0x0A, kA0, kT5, 1)),                          // slti t5, a0, 1
        same(lw(kT1, 0, kT5)),
        same(i_type(0x18, kT1, kT1, 1)),        // daddi t1, t1, 1
        same(r_type(kA0, kA1, kT4, 0x21)),      // addu t4, a0, a1
        same(r_type(kA0, kZero, kZero, 0x21)),  // addu zero, a0, zero
        same(0x7000'0000u | (kT2 << 11)),       // an mmi writing t2
        same(lui(kT3, 0x60)),
        same(addiu(kT3, kT3, 0x10)),  // 0x600010: outside the range
    };
}

// The kitchen sink's branches: a forward branch hands its registers to its target, a likely one's
// slot is undone after it, and backward, too far and FPU branches hand nothing.
std::vector<Twin> sink_branches() {
    return {
        same(i_type(0x04, kA2, kA3, 3)),  // beq a2, a3, +3
        same(lui(kA2, 0x40)),
        moved(4, lo(4), [](int v) { return addiu(kV0, kA2, v); }),  // A4
        same(lui(kA2, 0x41)),
        moved(5, lo(5), [](int v) { return addiu(kV1, kA2, v); }),  // the target: A5 from 0x40
        same(i_type(0x14, kA2, kA3, 2)),                            // beql a2, a3, +2
        same(lui(kA1, 0x40)),
        moved(7, lo(7), [](int v) { return addiu(kT2, kA1, v); }),  // the slot undone: no pair
        moved(6, lo(6), [](int v) { return addiu(kT3, kA1, v); }),  // the target: A6
        same(i_type(0x01, kA0, 2, 1)),                              // bltzl a0, +1
        same(kNop),
        same(i_type(0x01, kA0, 0, -5)),  // bltz a0, -5
        same(kNop),
        same(i_type(0x11, 8, 0, 0x7FFF)),  // bc1f, past the code
        same(kNop),
        same(i_type(0x11, 8, 3, 0)),  // bc1tl +0
        same(kNop),
        same(i_type(0x11, 0, kT0, 0x0800)),  // mfc1 t0, f1: no branch
        same(i_type(0x05, kA0, kA1, 0)),     // bne
        same(i_type(0x06, kA0, 0, 0)),       // blez
        same(i_type(0x07, kA0, 0, 0)),       // bgtz
        same(i_type(0x15, kA0, kA1, 0)),     // bnel
        same(i_type(0x16, kA0, 0, 0)),       // blezl
        same(i_type(0x17, kA0, 0, 0)),       // bgtzl
        same(kNop),
    };
}

// The kitchen sink's globals on $gp, through each kind of load, store and add, until the code
// writes $gp.
std::vector<Twin> sink_gp() {
    // Returns global k's access by opcode `op` on $gp into rt.
    const auto on_gp = [](int k, std::uint32_t op, std::uint32_t rt) {
        return moved(k, go(k), [op, rt](int v) { return i_type(op, kGp, rt, v); });
    };

    return {
        on_gp(8, 0x23, kT4),                 // lw
        on_gp(9, 0x2B, kT4),                 // sw
        on_gp(10, 0x31, 0),                  // lwc1
        on_gp(11, 0x09, kT5),                // addiu t5: a whole address
        same(i_type(0x39, kT5, 0, 0x10)),    // swc1 0x10(t5)
        on_gp(12, 0x1E, kT6),                // lq
        on_gp(13, 0x1F, kT6),                // sq
        on_gp(14, 0x37, kT7),                // ld
        on_gp(15, 0x3F, kT7),                // sd
        same(i_type(0x19, kT5, kT8, 0x20)),  // daddiu t8, t5, 0x20
        same(ori(kT9, kT5, 4)),
        on_gp(16, 0x23, kT4),
        same(addiu(kGp, kSp, 0)),  // $gp is a work register from here
        on_gp(17, 0x23, kT4),
        same(kJrRa),
        same(kNop),
    };
}

// Every kind of instruction pair_code follows, in one function and its copy: the globals each
// pairs move as the copy's low halves say, and the ones it cannot pair stay.
void test_the_kitchen_sink_pairs_what_its_code_forms() {
    std::vector<Twin> code = sink_registers();

    // The three parts, in order.
    for (const auto& part : {sink_branches(), sink_gp()}) {
        code.insert(code.end(), part.begin(), part.end());
    }

    const gaddr exe = kExeBase;
    const gaddr level = 0x0032'0000u;
    const auto end = exe + static_cast<gaddr>(code.size()) * 4;
    const openrac_fn_entry exe_fns[] = {{exe, fn<20>(), "sink"}, {end, fn<21>(), "after"}};
    const openrac_fn_entry level_fns[] = {{level, fn<20>(), "sink"}};

    install(code, exe, level);
    openrac_guest_register(OPENRAC_OVERLAY_EXE, exe_fns, std::size(exe_fns));
    openrac_guest_register(60, level_fns, std::size(level_fns));
    relocate(0x0040'0000u, 0x0050'0000u, kGpValue);
    openrac_guest_set_overlay(60);
    CHECK(OPENRAC_CODE(exe) == level);

    // Paired, each by its own move.
    for (const gaddr a :
         {lui_global(1), lui_global(1) + 0x10, lui_global(1) + 0x20, lui_global(1) + 0x30}) {
        CHECK(OPENRAC_DATA(a) == a + d(1));
    }

    // Formed with no known register: kept.
    for (const gaddr a : {lui_global(2), lui_global(7), gp_global(17)}) {
        CHECK(OPENRAC_DATA(a) == a);
    }

    // The others, from a lui or from $gp.
    for (const int k : {3, 4, 5, 6}) {
        CHECK(OPENRAC_DATA(lui_global(k)) == lui_global(k) + d(k));
    }

    // Each of $gp's.
    for (const int k : {8, 9, 10, 11, 12, 13, 14, 15, 16}) {
        CHECK(OPENRAC_DATA(gp_global(k)) == gp_global(k) + d(k));
    }

    CHECK(OPENRAC_DATA(gp_global(11) + 0x10) == gp_global(11) + 0x10 + d(11));
    CHECK(OPENRAC_DATA(gp_global(11) + 0x20) == gp_global(11) + 0x20 + d(11));
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// Returns `exe`'s words in the executable's image and `level`'s in memory, at their places.
void write_both(
    gaddr exe_at,
    const std::vector<std::uint32_t>& exe,
    gaddr level_at,
    const std::vector<std::uint32_t>& level
) {
    std::memcpy(exe_image().data() + (exe_at - kExeBase), exe.data(), exe.size() * 4);
    put(level_at, level);
}

// Returns a function forming 0x410000 + `low` in a0.
std::vector<std::uint32_t> forming(int low) {
    return {lui(kA0, 0x41), addiu(kA0, kA0, low), kJrRa, kNop};
}

// Returns the run-on pieces' code: head, a lui and $gp's word (no pair: $gp is 0 there); middle,
// an addiu on it and a lui; tail, an addiu on each and a lui of its own. The copy's low halves are
// `up` higher.
std::vector<std::uint32_t> pieces_code(int up) {
    return {
        lui(kA0, 0x41),
        lw(kT2, 0x10, kGp),
        addiu(kA2, kA0, 0x100 + up),
        lui(kA1, 0x41),
        addiu(kA3, kA0, 0x200 + up),
        addiu(kA1, kA1, 0x300 + up),
        lui(kT0, 0x41),
        addiu(kT0, kT0, 0x400 + up),
        kJrRa,
        kNop,
    };
}

// A function that runs on into the next pieces pairs their code as its own up to the next piece
// with a copy; a copy at the function's own place is no move; a function at two places pairs the
// k-th with the k-th copy.
void test_pieces_run_on_and_copies_pair_in_order() {
    const gaddr x = 0x0030'1000u;
    const gaddr y = 0x0033'1000u;

    const openrac_fn_entry exe_fns[] = {
        {x, fn<22>(), "head"},
        {x + 8, fn<23>(), "middle"},
        {x + 0x10, fn<24>(), "tail"},
        {x + 0x30, fn<30>(), "end"},
        {x + 0x100, fn<25>(), "home"},
        {x + 0x200, fn<26>(), "twice"},
        {x + 0x300, fn<26>(), "twice"},
        {x + 0x400, fn<31>(), "end"},
    };
    const openrac_fn_entry level_fns[] = {
        {y, fn<22>(), "head"},
        {y + 0x10, fn<24>(), "tail"},
        {x + 0x100, fn<25>(), "home"},
        {y + 0x200, fn<26>(), "twice"},
        {y + 0x300, fn<26>(), "twice"},
    };

    write_both(x, pieces_code(0), y, pieces_code(0x40));
    write_both(x + 0x100, forming(0x500), x + 0x100, forming(0x540));
    // twice: the first place forms 0x411000, the second 0x412000; their copies move them apart.
    write_both(x + 0x200, forming(0x1000), y + 0x200, forming(0x1040));
    write_both(x + 0x300, forming(0x2000), y + 0x300, forming(0x2080));
    openrac_guest_register(OPENRAC_OVERLAY_EXE, exe_fns, std::size(exe_fns));
    openrac_guest_register(61, level_fns, std::size(level_fns));
    relocate(0x0040'0000u, 0x0050'0000u, 0);
    openrac_guest_set_overlay(61);
    CHECK(OPENRAC_CODE(x) == y);
    CHECK(OPENRAC_CODE(x + 0x10) == y + 0x10);
    CHECK(OPENRAC_CODE(x + 0x100) == x + 0x100);
    CHECK(OPENRAC_CODE(x + 0x200) == y + 0x200);
    CHECK(OPENRAC_CODE(x + 0x300) == y + 0x300);

    // Every global of the three pieces, and the one at home, moves by 0x40.
    for (const gaddr a : {0x0041'0100u, 0x0041'0200u, 0x0041'0300u, 0x0041'0400u, 0x0041'0500u}) {
        CHECK(OPENRAC_DATA(a) == a + 0x40);
    }

    CHECK(OPENRAC_DATA(0x0041'1000u) == 0x0041'1040u);
    CHECK(OPENRAC_DATA(0x0041'2000u) == 0x0041'2080u);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// A function with more copies than places keeps the pairs every copy forms alike: a copy that
// forms none of them ends the comparison; the code address goes to the lowest copy, or nowhere
// when that is the function's own place.
void test_folded_copies_keep_what_they_agree_on() {
    const gaddr x = 0x0030'2000u;
    const gaddr y = 0x0033'2000u;
    const openrac_fn_entry exe_fns[] =
        {{x, fn<32>(), "agree"}, {x + 0x100, fn<33>(), "own"}, {x + 0x200, fn<34>(), "end"}};
    const openrac_fn_entry level_fns[] = {
        {y, fn<32>(), "agree"},
        {y + 0x40, fn<32>(), "agree"},
        {x + 0x100, fn<33>(), "own"},
        {y + 0x140, fn<33>(), "own"},
        {y + 0x180, fn<33>(), "own"},
    };
    const std::initializer_list<std::uint32_t> agree =
        {lui(kA0, 0x42),
         addiu(kA1, kA0, 0x100),
         addiu(kA2, kA0, 0x400),
         addiu(kA3, kA0, 0x700),
         kJrRa,
         kNop};

    // agree's copies: both move 0x420100 by 0x40; they move 0x420400 apart; the second stops
    // (an ori) before 0x420700.
    write_both(
        x,
        agree,
        y,
        {lui(kA0, 0x42),
         addiu(kA1, kA0, 0x140),
         addiu(kA2, kA0, 0x440),
         addiu(kA3, kA0, 0x740),
         kJrRa,
         kNop}
    );
    put(y + 0x40,
        {lui(kA0, 0x42),
         addiu(kA1, kA0, 0x140),
         addiu(kA2, kA0, 0x4C0),
         ori(kA3, kA0, 0x740),
         kJrRa,
         kNop});
    // own's copies: the one at its own place agrees with neither of the others.
    write_both(
        x + 0x100,
        {lui(kA0, 0x43), addiu(kA1, kA0, 0x100), kJrRa, kNop},
        x + 0x100,
        {lui(kA0, 0x43), addiu(kA1, kA0, 0x140), kJrRa, kNop}
    );
    put(y + 0x140, {lui(kA0, 0x43), addiu(kA1, kA0, 0x180), kJrRa, kNop});
    put(y + 0x180, {lui(kA0, 0x43), addiu(kA1, kA0, 0x1C0), kJrRa, kNop});
    openrac_guest_register(OPENRAC_OVERLAY_EXE, exe_fns, std::size(exe_fns));
    openrac_guest_register(62, level_fns, std::size(level_fns));
    relocate(0x0040'0000u, 0x0050'0000u, 0);
    openrac_guest_set_overlay(62);
    CHECK(OPENRAC_CODE(x) == y);
    CHECK(OPENRAC_CODE(x + 0x100) == x + 0x100);
    CHECK(OPENRAC_DATA(0x0042'0100u) == 0x0042'0140u);
    CHECK(OPENRAC_DATA(0x0042'0400u) == 0x0042'0400u);
    CHECK(OPENRAC_DATA(0x0042'0700u) == 0x0042'0700u);
    CHECK(OPENRAC_DATA(0x0043'0100u) == 0x0043'0100u);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// The executable's last function, with no copy, is the run of the one before it to its end.
void test_the_last_piece_runs_to_the_end() {
    const gaddr x = 0x0030'FF00u;
    const gaddr y = 0x0033'FF00u;
    const openrac_fn_entry exe_fns[] = {{x, fn<35>(), "runs"}, {x + 8, fn<36>(), "last"}};
    const openrac_fn_entry level_fns[] = {{y, fn<35>(), "runs"}};

    write_both(
        x,
        {lui(kA0, 0x44), addiu(kT0, kT0, 1), addiu(kA0, kA0, 0x100), kJrRa, kNop},
        y,
        {lui(kA0, 0x44), addiu(kT0, kT0, 1), addiu(kA0, kA0, 0x140), kJrRa, kNop}
    );
    openrac_guest_register(OPENRAC_OVERLAY_EXE, exe_fns, std::size(exe_fns));
    openrac_guest_register(63, level_fns, std::size(level_fns));
    relocate(0x0040'0000u, 0x0050'0000u, 0);
    openrac_guest_set_overlay(63);
    CHECK(OPENRAC_DATA(0x0044'0100u) == 0x0044'0140u);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// ---- Level to level ----

// Hands `words` over as a piece of level `level`'s program loaded at `base`.
void program(int level, gaddr base, const std::vector<std::uint32_t>& words) {
    openrac_guest_add_level_program(
        level,
        base,
        reinterpret_cast<const std::uint8_t*>(words.data()),
        static_cast<std::uint32_t>(words.size() * 4)
    );
}

// Level 70's program (from the disc) and level 71's (in memory): f, g and h form 0x37xxxx in 70
// and 0x38xxxx in 71; g's copy is one the port translated apart, h's has another function.
constexpr gaddr kL70 = 0x0034'0000u, kL71 = 0x0035'0000u;
// The canonical copy of the function data_in_copy reads, in level 70, and its copy in level 71.
constexpr gaddr kCanon = kL70 + 0x200, kSelf = kL71 + 0x600;
// The addresses data_in_copy is asked for: one near the canon's lui pairs, one near $gp's.
constexpr gaddr kNearLui = 0x0037'0500u, kNearGp = kGpValue + 0x100;

// Returns the canonical function's code (`self` false) or its copy's in level 71: first an access
// of each kind on t0 (no known upper half), then addresses near kNearLui and kNearGp.
std::vector<std::uint32_t> canon_code(bool self) {
    std::vector<std::uint32_t> code;

    // lb .. sw, lwc1, swc1, ld, sd, lq, sq on t0.
    for (const std::uint32_t op :
         {0x20u,
          0x21u,
          0x22u,
          0x23u,
          0x24u,
          0x25u,
          0x26u,
          0x27u,
          0x28u,
          0x29u,
          0x2Au,
          0x2Bu,
          0x31u,
          0x39u,
          0x37u,
          0x3Fu,
          0x1Eu,
          0x1Fu}) {
        code.push_back(i_type(op, kT0, kT1, 0));
    }

    const std::initializer_list<std::uint32_t> rest = {
        lui(kA0, self ? 0x38 : 0x37),
        addiu(kA1, kA0, 0x700),                                    // too far from kNearLui
        i_type(0x20, kA0, kT0, 0x480),                             // lb: 0x80 below
        i_type(self ? 0x23 : 0x21, kA0, kT0, 0x4C0),               // lh, lw in the copy
        self ? addiu(kA2, kZero, 0) : lui(kA2, 0x37),              // no lui in the copy
        i_type(0x22, kA2, kT0, 0x4F0),                             // lwl
        ori(kT1, kGp, 0x100),                                      // ori on $gp: no use
        lw(kT1, self ? 0xC8 : 0xC0, kGp),                          // 0x40 below kNearGp
        lw(kT1, 0xF0, self ? kT0 : kGp),                           // not $gp in the copy
        self ? i_type(0x21, kGp, kT1, 0xF8) : sw(kT1, 0xF8, kGp),  // lh in the copy
        lw(kT1, self ? 0x110 : 0x100, kGp),                        // kNearGp itself
        lw(kT1, 0x40, kGp),                                        // 0xB0 below
        ori(kA3, kA0, 0x6FF),                                      // too far
        lw(kT0, self ? 0x580 : 0x500, kA0),                        // kNearLui itself
        kJrRa,
        kNop,
    };

    code.insert(code.end(), rest.begin(), rest.end());

    return code;
}

// The function that takes other functions' addresses, in level 70 and its copy in level 71, and
// the caller whose hook calls are asked for, in level 70 (its copy in 71 at kL71 + 0xC00).
constexpr gaddr kTaker = kL70 + 0x600, kHome = kL70 + 0x800;

// Returns the taker's code (`self` false) or its copy's in level 71: g's address (lui and addiu),
// f's (lui and ori), a call to twice, the second place of fold, an address no function has, a
// call to f and a second call to twice.
std::vector<std::uint32_t> taker_code(bool self) {
    const std::vector<std::uint32_t> canon = {
        lui(kA0, 0x34),
        addiu(kA0, kA0, 0x10),
        lui(kA1, 0x34),
        ori(kA1, kA1, 0),
        jal(kL70 + 0x40),
        kNop,
        lui(kA2, 0x34),
        addiu(kA2, kA2, 0x710),
        addiu(kA3, kT0, 5),
        lui(kT1, 0x34),
        addiu(kT1, kT1, 0x990),
        jal(kL70),
        kNop,
        jal(kL70 + 0x40),
        kNop,
        kJrRa,
        kNop,
    };
    const std::vector<std::uint32_t> copy = {
        lui(kA0, 0x35),
        addiu(kA0, kA0, 0x100),
        lui(kA1, 0x35),
        ori(kA1, kA1, 0),
        jal(kL71 + 0x400),
        kNop,
        lui(kA2, 0x35),
        addiu(kA2, kA2, 0x910),
        addiu(kA3, kT0, 5),
        lui(kT1, 0x35),
        addiu(kT1, kT1, 0x990),
        jal(kL71),
        kNop,
        jal(kL71 + 0x500),
        kNop,
        kJrRa,
        kNop,
    };

    return self ? copy : canon;
}

// Returns the hook caller's copy in level 71.
std::vector<std::uint32_t> hook_copy() {
    const std::vector<std::uint32_t> code = {
        jal(0x0035'0F00u),
        kNop,
        addiu(kT0, kT0, 1),
        jal(0x0035'0F40u),
        kNop,
        kNop,
        kNop,
        jal(0x0035'0F80u),
        kNop,
        kJrRa,
        kNop,
    };

    return code;
}

// Returns a function forming (hi << 16) + `low` in `reg`.
std::vector<std::uint32_t> former(std::uint32_t reg, int hi, int low) {
    return {lui(reg, hi), addiu(reg, reg, low), kJrRa, kNop};
}

// Writes level 70's program (from the disc) and level 71's code (in memory, loaded), and level
// 70's code into memory too, for the tests that load it.
void write_levels() {
    std::vector<std::uint32_t> first = former(kA0, 0x37, 0x100);  // f
    const std::vector<std::uint32_t> rest[] = {
        former(kA1, 0x37, 0x200),                // g
        former(kA2, 0x37, 0x300),                // h
        {kJrRa, kNop, kNop, kNop, kJrRa, kNop},  // tiny, tiny2 and twice
    };

    // g, h and the small ones after f.
    for (const auto& words : rest) {
        first.insert(first.end(), words.begin(), words.end());
    }

    program(70, kL70, first);
    program(70, kCanon, canon_code(false));
    program(70, kL70 + 0x900, {addiu(kT0, kT0, 1), kJrRa, kNop});  // last
    program(70, kTaker, taker_code(false));
    put(kL71, former(kA0, 0x38, 0x100));
    put(kL71 + 0x100, former(kA1, 0x38, 0x200));
    put(kL71 + 0x200, former(kA2, 0x38, 0x300));
    put(kL71 + 0x400, {kJrRa, kNop});
    put(kL71 + 0x500, {kJrRa, kNop});
    put(kSelf, canon_code(true));
    put(kL71 + 0x800, taker_code(true));
    put(kL71 + 0xC00, hook_copy());
    put(kCanon, canon_code(false));
    put(kTaker, taker_code(false));
    put(kHome, {jal(0x0034'0F00u), kNop});
}

// Sets levels 70 and 71 up once: their programs and code (write_levels), their functions, and the
// copies the port translated apart.
void set_up_levels() {
    static bool done = false;

    // Once for the whole run.
    if (done) {
        return;
    }

    done = true;
    write_levels();

    const openrac_fn_entry level70[] = {
        {kL70, fn<40>(), "f"},
        {kL70 + 0x10, fn<41>(), "g"},
        {kL70 + 0x20, fn<42>(), "h"},
        {kL70 + 0x30, fn<44>(), "tiny"},
        {kL70 + 0x34, fn<45>(), "tiny2"},
        {kL70 + 0x40, fn<48>(), "twice"},
        {kCanon, fn<49>(), "canon"},
        {kL70 + 0x900, fn<46>(), "last"},
        {kTaker, fn<51>(), "taker"},
        {kL70 + 0x700, fn<52>(), "fold"},
        {kL70 + 0x710, fn<52>(), "fold"},
        {kHome, fn<53>(), "home"},
    };
    const openrac_fn_entry level71[] = {
        {kL71, fn<40>(), "f"},
        {kL71 + 0x100, fn<47>(), "g71"},
        {kL71 + 0x200, fn<43>(), "h71"},
        {kL71 + 0x400, fn<48>(), "twice"},
        {kL71 + 0x500, fn<48>(), "twice"},
        {kSelf, fn<49>(), "canon"},
        {kL71 + 0x800, fn<51>(), "taker"},
        {kL71 + 0xC00, fn<53>(), "home"},
    };
    const openrac_level_copy copies[] = {
        {71, kL71 + 0x100, 70, kL70 + 0x10},
        {71, kL71 + 0x700, 70, kL70 + 0xFF0},
        {72, kL71 + 0x100, 70, kL70 + 0x10},
        {71, kL71 + 0x100, 73, kL70 + 0x10},
    };
    const openrac_fn_entry level77[] = {{kL70, fn<50>(), "no program"}};

    openrac_guest_register(70, level70, std::size(level70));
    openrac_guest_register(71, level71, std::size(level71));
    openrac_guest_register(77, level77, std::size(level77));
    openrac_guest_add_level_copies(copies, std::size(copies));
}

// A level function's copy in the loaded level: the one its pairs give, the copy the port
// translated apart, else a function of the same code (searched once), else the address itself.
void test_level_code_finds_its_copy_or_twin() {
    set_up_levels();
    relocate(0x0040'0000u, 0x0050'0000u, kGpValue);
    openrac_guest_set_overlay(71);
    CHECK(OPENRAC_LDATA(70, 0x0037'0100u) == 0x0038'0100u);
    CHECK(OPENRAC_LDATA(70, 0x0037'0200u) == 0x0038'0200u);
    CHECK(OPENRAC_LDATA(70, 0x0010'0000u) == 0x0010'0000u);  // below the level programs' range
    CHECK(OPENRAC_LCODE(70, kL70) == kL71);
    CHECK(OPENRAC_LCODE(70, kL70 + 0x10) == kL71 + 0x100);
    CHECK(OPENRAC_LCODE(70, kL70 + 0x20) == kL71 + 0x200);   // its twin
    CHECK(OPENRAC_LCODE(70, kL70 + 0x30) == kL70 + 0x30);    // 4 bytes: too few to tell
    CHECK(OPENRAC_LCODE(70, kL70 + 0x34) == kL70 + 0x34);    // no twin
    CHECK(OPENRAC_LCODE(70, kL70 + 0x900) == kL70 + 0x900);  // the last: 0x100 bytes, no twin
    CHECK(OPENRAC_LCODE(70, kL70 + 0x990) == kL70 + 0x990);  // no function of level 70
    forget_answers();
    CHECK(OPENRAC_LCODE(70, kL70 + 0x20) == kL71 + 0x200);  // searched before
    CHECK(OPENRAC_LCODE(70, kL70 + 0x34) == kL70 + 0x34);
    openrac_guest_set_overlay(70);
    CHECK(OPENRAC_LCODE(70, kL70 + 0x20) == kL70 + 0x20);  // its own level
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// Without the source level's functions, the loaded level's, or the source's program, nothing is
// paired and the address stays.
void test_level_pairs_need_both_levels_and_a_program() {
    set_up_levels();
    openrac_guest_set_overlay(71);
    CHECK(OPENRAC_LCODE(75, kL70) == kL70);
    CHECK(OPENRAC_LDATA(75, 0x0037'0100u) == 0x0037'0100u);
    CHECK(OPENRAC_LDATA(77, 0x0037'0100u) == 0x0037'0100u);
    openrac_guest_set_overlay(76);
    CHECK(OPENRAC_LCODE(70, kL70 + 0x20) == kL70 + 0x20);
    CHECK(OPENRAC_LDATA(70, 0x0037'0100u) == 0x0037'0100u);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// A copy called without its place runs at the canonical function's one copy in the loaded level;
// with none or several, the address is OPENRAC_LDATA's (0x380500: 0x370480's pair, 0x80 below).
void test_a_copy_without_a_place_finds_its_one_copy() {
    const std::uint32_t size = static_cast<std::uint32_t>(canon_code(false).size()) * 4;

    set_up_levels();
    openrac_guest_set_overlay(71);
    CHECK(openrac_data_in_copy(70, kCanon, size, 0, kNearLui) == 0x0038'0580u);
    CHECK(openrac_data_in_copy(70, kL70 + 0x40, 8, 0, kNearLui) == 0x0038'0500u);    // two copies
    CHECK(openrac_data_in_copy(70, kL70 + 0x20, 16, 0, kNearLui) == 0x0038'0500u);   // none
    CHECK(openrac_data_in_copy(70, kL70 + 0x990, 16, 0, kNearLui) == 0x0038'0500u);  // no function
    CHECK(
        openrac_data_in_copy(75, kCanon, size, 0, kNearLui) == kNearLui
    );  // no functions in level 75
    forget_answers();
    CHECK(openrac_data_in_copy(70, kL70 + 0x40, 8, 0, kNearLui) == 0x0038'0500u);  // asked before
    openrac_guest_set_overlay(76);
    CHECK(
        openrac_data_in_copy(70, kCanon, size, 0, kNearLui) == kNearLui
    );  // no functions in level 76
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// The copy's address is read at the instructions of the canonical one that form the address
// nearest the target, within 0x100, where the copy has the same instructions: a lui and its
// completion, or one instruction on $gp.
void test_data_in_copy_reads_the_nearest_address_formed() {
    const std::vector<std::uint32_t> canon = canon_code(false);
    const auto size = static_cast<std::uint32_t>(canon.size()) * 4;
    const gaddr exe = kExeBase + 0x3000;

    set_up_levels();
    relocate(0x0040'0000u, 0x0050'0000u, kGpValue);
    std::memcpy(exe_image().data() + (exe - kExeBase), canon.data(), size);
    relocate(0x0040'0000u, 0x0050'0000u, kGpValue);
    openrac_guest_set_overlay(71);
    CHECK(openrac_data_in_copy(70, kCanon, size, kSelf, kNearLui) == 0x0038'0580u);
    CHECK(openrac_data_in_copy(70, kCanon, size, kSelf, kNearGp) == kGpValue + 0x110);
    CHECK(openrac_data_in_copy(70, kCanon, size, kSelf, 0x0037'0480u) == 0x0038'0480u);
    // The executable's copy, read from its image.
    CHECK(openrac_data_in_copy(-1, exe, size, kSelf, kNearLui) == 0x0038'0580u);
    // Level 70 loaded: its code is in memory; its own copy is the address as written.
    openrac_guest_set_overlay(70);
    CHECK(openrac_data_in_copy(70, kCanon, size, kSelf, kNearLui) == 0x0038'0580u);
    CHECK(openrac_data_in_copy(70, kCanon, size, kCanon, kNearLui) == kNearLui);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// The search's other ways out: no place and no level to find one in, the canonical copy itself
// read where another level is loaded, no exact address (the nearest wins), and no $gp.
void test_data_in_copy_without_an_exact_address() {
    const std::vector<std::uint32_t> canon = canon_code(false);
    const auto size = static_cast<std::uint32_t>(canon.size()) * 4;

    set_up_levels();
    relocate(0x0040'0000u, 0x0050'0000u, kGpValue);
    openrac_guest_set_overlay(71);
    CHECK(openrac_data_in_copy(-1, kCanon, size, 0, kNearLui) == kNearLui);
    // The canonical copy as its own copy, its code in memory: it forms kNearLui itself.
    CHECK(openrac_data_in_copy(70, kCanon, size, kCanon, kNearLui) == kNearLui);
    // 0x10 above lb's 0x370480 is nearest; the others are farther.
    CHECK(openrac_data_in_copy(70, kCanon, size, kSelf, 0x0037'0490u) == 0x0038'0490u);
    // 0x10 below the last lw on $gp is nearest (0x100 in the copy, less 0x10).
    CHECK(openrac_data_in_copy(70, kCanon, size, kSelf, kGpValue + 0xF0) == kGpValue + 0x100);
    openrac_guest_set_overlay(70);
    CHECK(openrac_data_in_copy(70, kCanon, size, 0, kNearLui) == kNearLui);
    // With $gp unknown, nothing on it counts: lb's 0x370480 is 0x10 above.
    relocate(0x0040'0000u, 0x0050'0000u, 0);
    openrac_guest_set_overlay(71);
    CHECK(openrac_data_in_copy(70, kCanon, size, kSelf, 0x0037'0470u) == 0x0038'0470u);
    relocate(0x0040'0000u, 0x0050'0000u, kGpValue);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// Returns the taker's size in bytes.
std::uint32_t taker_size() {
    return static_cast<std::uint32_t>(taker_code(false).size()) * 4;
}

// Writes the taker's copy with no lui where g's address is formed, an addiu for f's ori and no
// call to twice, at kL71 + 0xA00.
void put_odd_copy() {
    std::vector<std::uint32_t> odd(taker_code(true));

    odd[0] = addiu(kA0, kZero, 0);
    odd[3] = addiu(kA1, kA1, 0);
    odd[4] = kNop;
    put(kL71 + 0xA00, odd);
}

// Where the taker forms a function's address (or calls it, forming none), its copy forms or
// calls its own; a place folded into the target's function counts; else OPENRAC_LCODE's.
void test_code_in_copy_reads_the_copys_address() {
    const std::uint32_t size = taker_size();
    const gaddr copy = kL71 + 0x800;
    const gaddr odd = kL71 + 0xA00;

    set_up_levels();
    put_odd_copy();
    openrac_guest_set_overlay(71);
    CHECK(openrac_code_in_copy(70, kTaker, size, copy, kL70 + 0x10) == kL71 + 0x100);   // g
    CHECK(openrac_code_in_copy(70, kTaker, size, copy, kL70) == kL71);                  // f, ori
    CHECK(openrac_code_in_copy(70, kTaker, size, copy, kL70 + 0x40) == kL71 + 0x400);   // a call
    CHECK(openrac_code_in_copy(70, kTaker, size, copy, kL70 + 0x700) == kL71 + 0x910);  // folded
    CHECK(openrac_code_in_copy(70, kTaker, size, copy, kL70 + 0x998) == kL70 + 0x998);
    // The odd copy differs at each: OPENRAC_LCODE's, which are the same here.
    CHECK(openrac_code_in_copy(70, kTaker, size, odd, kL70 + 0x10) == kL71 + 0x100);
    CHECK(openrac_code_in_copy(70, kTaker, size, odd, kL70 + 0x40) == kL71 + 0x400);
    CHECK(openrac_code_in_copy(70, kTaker, size, odd, kL70) == kL71);
    forget_answers();
    CHECK(openrac_code_in_copy(70, kTaker, size, copy, kL70 + 0x10) == kL71 + 0x100);
    // Level 75 has no functions and no program: the address as it is.
    CHECK(openrac_code_in_copy(75, kTaker, size, copy, kL70 + 0x10) == kL70 + 0x10);
    openrac_guest_set_overlay(70);
    CHECK(openrac_code_in_copy(70, kTaker, size, copy, kL70 + 0x10) == kL71 + 0x100);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// Without a place, the code its name is written for (level 70 loaded) or the one copy in the
// loaded level forms the address; with none, the fallback.
void test_code_formed_finds_the_place_it_forms() {
    const std::uint32_t size = taker_size();
    const gaddr fallback = 0x0012'3450u;

    set_up_levels();
    put_odd_copy();
    openrac_guest_set_overlay(70);
    CHECK(openrac_code_formed(70, kTaker, size, 0, kL70 + 0x10, fallback) == kL70 + 0x10);
    openrac_guest_set_overlay(71);
    CHECK(openrac_code_formed(70, kTaker, size, 0, kL70 + 0x10, fallback) == kL71 + 0x100);
    CHECK(openrac_code_formed(-1, kTaker, size, 0, kL70 + 0x10, fallback) == fallback);
    CHECK(openrac_code_formed(70, kL70 + 0x20, size, 0, kL70 + 0x10, fallback) == fallback);
    // The odd copy has an addiu for f's ori: the same copy and target as openrac_code_in_copy's
    // question, which formed none; the answer kept is "none", and this question's fallback comes.
    CHECK(openrac_code_formed(70, kTaker, size, kL71 + 0xA00, kL70, fallback) == fallback);
    // A copy asked first here (the odd one a word on: no lui at f's) gives this fallback.
    CHECK(openrac_code_formed(70, kTaker, size, kL71 + 0xA04, kL70, fallback) == fallback);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// The caller is unique in both programs, at the same numeric address. The called
// routines have different identities, so the usual code relocation cannot help.
// Reproduces the RAC2 Siberius/Jamming Array pattern with invented addresses.
void test_same_address_in_different_level_programs() {
    constexpr gaddr caller = 0x0036'2400u;
    constexpr gaddr a = 0x0036'2800u;
    constexpr gaddr b = 0x0036'2C00u;
    constexpr int first = 83;
    constexpr int second = 84;
    constexpr std::uint32_t size = 16;
    const openrac_fn_entry one[] = {
        {caller, fn<183>(), "shared_caller"},
        {a, fn<184>(), "first_target"},
    };
    const openrac_fn_entry two[] = {
        {caller, fn<183>(), "shared_caller"},
        {b, fn<185>(), "second_target"},
    };
    program(first, caller, {jal(a), kNop, kJrRa, kNop});
    program(first, a, {addiu(kA0, kZero, 7), kJrRa, kNop});
    program(second, caller, {jal(b), kNop, kJrRa, kNop});
    program(second, b, {lui(kA1, 0x20), kJrRa, kNop});
    openrac_guest_register(first, one, std::size(one));
    openrac_guest_register(second, two, std::size(two));
    put(caller, {jal(b), kNop, kJrRa, kNop});
    put(b, {lui(kA1, 0x20), kJrRa, kNop});
    openrac_guest_set_overlay(second);
    CHECK(openrac_call_in_copy(first, caller, size, caller, a) == b);
    CHECK(openrac_call_in_copy(first, caller, size, 0, a) == b);
    CHECK(openrac_call_in_copy(second, caller, size, caller, b) == b);
    put(caller, {jal(a), kNop, kJrRa, kNop});
    put(a, {addiu(kA0, kZero, 7), kJrRa, kNop});
    openrac_guest_set_overlay(first);
    CHECK(openrac_call_in_copy(second, caller, size, caller, b) == a);
    CHECK(openrac_call_in_copy(second, caller, size, 0, b) == a);
    CHECK(openrac_call_in_copy(first, caller, size, caller, a) == a);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// Where the taker calls the target, its copy's call at the same instruction; else the target
// relocated (OPENRAC_CODE from the executable, OPENRAC_LCODE from a level).
void test_call_in_copy_reads_the_copys_call() {
    const std::uint32_t size = taker_size();
    const gaddr copy = kL71 + 0x800;
    const gaddr twice = kL70 + 0x40;
    const gaddr exe = kExeBase + 0x4000;
    const std::vector<std::uint32_t> taker = taker_code(false);

    set_up_levels();
    put_odd_copy();
    std::memcpy(exe_image().data() + (exe - kExeBase), taker.data(), taker.size() * 4);
    relocate(0x0040'0000u, 0x0050'0000u, kGpValue);
    openrac_guest_set_overlay(71);
    CHECK(openrac_call_in_copy(70, kTaker, size, copy, twice) == kL71 + 0x400);
    CHECK(openrac_call_in_copy(70, kTaker, size, 0, twice) == kL71 + 0x400);  // its one copy
    CHECK(openrac_call_in_copy(70, kTaker, size, kL71 + 0xA00, twice) == kL71 + 0x400);
    CHECK(openrac_call_in_copy(70, kTaker, size, copy, kL70 + 0x998) == kL70 + 0x998);
    CHECK(openrac_call_in_copy(70, kTaker, size, kTaker, twice) == kL71 + 0x400);
    CHECK(openrac_call_in_copy(-1, exe, size, copy, twice) == kL71 + 0x400);
    CHECK(openrac_call_in_copy(-1, exe, size, 0, twice) == twice);
    CHECK(openrac_call_in_copy(70, kL70 + 0x20, 16, 0, twice) == kL71 + 0x400);
    openrac_guest_set_overlay(70);
    CHECK(openrac_call_in_copy(70, kTaker, size, copy, twice) == kL71 + 0x400);
    CHECK(openrac_call_in_copy(70, kTaker, size, 0, twice) == twice);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// The k-th call the executable's caller makes to a hook stub is the loaded level's copy's call at
// the same instruction; past the calls, the first; where the copy calls nothing, or there is no
// copy or level, the stub.
void test_hook_in_copy_reads_the_copys_call() {
    const gaddr exe = kExeBase + 0x5000;
    const gaddr stub = 0x0030'6000u;
    const gaddr copy = kL71 + 0xC00;
    const std::uint32_t size = 44;

    set_up_levels();
    // The copy (set_up_levels) calls 0x350F00 and 0x350F80 where this calls the stub, and
    // nothing at the second.
    write_both(
        exe,
        {jal(stub),
         kNop,
         addiu(kT0, kT0, 1),
         jal(0x0030'6100u),
         kNop,
         jal(stub),
         kNop,
         jal(stub),
         kNop,
         kJrRa,
         kNop},
        copy,
        hook_copy()
    );
    relocate(0x0040'0000u, 0x0050'0000u, kGpValue);
    openrac_guest_set_overlay(71);
    CHECK(openrac_hook_in_copy(exe, size, 70, kHome, stub, 0) == 0x0035'0F00u);
    CHECK(openrac_hook_in_copy(exe, size, 70, kHome, stub, 1) == stub);  // the copy calls nothing
    CHECK(openrac_hook_in_copy(exe, size, 70, kHome, stub, 2) == 0x0035'0F80u);
    CHECK(openrac_hook_in_copy(exe, size, 70, kHome, stub, 5) == 0x0035'0F00u);  // past them
    CHECK(openrac_hook_in_copy(exe + 0x100, 16, 70, kHome, stub, 0) == stub);    // no call
    CHECK(openrac_hook_in_copy(exe, size, 70, kL70 + 0x34, stub, 3) == stub);    // no copy
    forget_answers();
    CHECK(openrac_hook_in_copy(exe, size, 70, kHome, stub, 0) == 0x0035'0F00u);
    openrac_guest_set_overlay(70);
    CHECK(openrac_hook_in_copy(exe, size, 70, kHome, stub, 0) == 0x0034'0F00u);
    CHECK(openrac_hook_in_copy(exe, size, 70, 0, stub, 1) == stub);
    openrac_guest_set_overlay(-2);
    CHECK(openrac_hook_in_copy(exe, size, 70, kHome, stub, 0) == stub);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
    CHECK(openrac_hook_in_copy(exe, size, 70, kHome, stub, 0) == stub);
}

// ---- Searching a level's program for the code that forms an address ----

// The search's executable code: six words before a lui forming 0x450100, a lui followed by an
// access of each kind on its register (none forming a target), and 0x450200 formed in a call's
// delay slot (the slot's lui is forgotten, so it pairs nothing). `level` gives the copy's, whose
// upper halves are 0x10000 higher.
std::vector<std::uint32_t> search_code(bool level) {
    const int up = level ? 1 : 0;
    std::vector<std::uint32_t> code;

    code.reserve(6);

    // The six words before the lui.
    for (int i = 0; i < 6; ++i) {
        code.push_back(addiu(kT0, kT0, i + 1));
    }

    const std::initializer_list<std::uint32_t> rest = {
        lui(kA0, 0x45 + up),
        lw(kT0, 0x100, kA0),
        lui(kA1, 0x47 + up),
        i_type(0x20, kA1, kT0, 0),
        i_type(0x31, kA1, 0, 0),
        i_type(0x39, kA1, 0, 0),
        i_type(0x37, kA1, kT0, 0),
        i_type(0x3F, kA1, kT0, 0),
        i_type(0x1E, kA1, kT0, 0),
        i_type(0x1F, kA1, kT0, 0),
        ori(kT0, kA1, 0x10),
        addiu(kT0, kA1, 0x20),
        i_type(0x0A, kA1, kT0, 0),
        lw(kT0, 0, kA2),
        jal(kExeBase),
        lui(kA2, 0x45 + up),
        addiu(kA2, kA2, 0x200),
        kJrRa,
        kNop,
    };

    code.insert(code.end(), rest.begin(), rest.end());
    // The image's zeros after it, which the second address's pattern takes in.
    code.resize(code.size() + 16, 0);

    return code;
}

// Hands `code` over as a piece of level 64's program at `base`, and puts it in memory there (the
// level is loaded: the pairing reads its copy in memory).
void program_code(gaddr base, const std::vector<std::uint32_t>& code) {
    program(64, base, code);
    put(base, code);
}

// An executable address no pair is near is found by the code that forms it: its 24 words around
// the lui, addresses aside, found once in the level's program and paired there. Found twice,
// nowhere, or not paired there, it stays.
void test_a_search_finds_the_code_that_forms_an_address() {
    const gaddr s = kExeBase + 0x6000;
    const gaddr t = kExeBase + 0x6100;
    const gaddr end = kExeBase + kExeSize;
    const std::vector<std::uint32_t> exe = search_code(false);
    // Six adds, then 0x450300 formed: in the level twice, with the image's zeros after it.
    std::vector<std::uint32_t> twice(6, r_type(kT1, kT1, kT1, 0x21));

    twice.insert(twice.end(), {lui(kA3, 0x45), addiu(kA3, kA3, 0x300), kJrRa, kNop});
    twice.resize(24, 0);

    std::memcpy(exe_image().data() + (s - kExeBase), exe.data(), exe.size() * 4);
    std::memcpy(exe_image().data() + (t - kExeBase), twice.data(), twice.size() * 4);
    // The image's last two words form 0x450400: its pattern is cut to the 8 words left.
    const std::initializer_list<std::uint32_t> last =
        {kNop, kNop, kNop, kNop, kNop, kNop, lui(kA0, 0x45), addiu(kA0, kA0, 0x400)};

    std::memcpy(exe_image().data() + (end - 32 - kExeBase), last.begin(), last.size() * 4);
    program_code(0x0036'0000u, search_code(true));
    std::vector<std::uint32_t> both = twice;

    both.insert(both.end(), twice.begin(), twice.end());
    program_code(0x0036'1000u, both);  // two matches in one piece: the search stops there
    program_code(0x0036'2000u, twice);
    program_code(0x0036'3000u, {kNop, kNop, kNop, kNop});  // shorter than any pattern
    program_code(
        0x0036'4000u, {kNop, kNop, kNop, kNop, kNop, kNop, lui(kA0, 0x46), addiu(kA0, kA0, 0x400)}
    );
    // No executable code yet: nothing to search.
    openrac_guest_set_relocation(
        0x0040'0000u, 0x0050'0000u, kGpValue, exe_image().data(), kExeBase, 0
    );
    openrac_guest_set_overlay(64);
    CHECK(OPENRAC_DATA(0x0045'0500u) == 0x0045'0500u);
    relocate(0x0040'0000u, 0x0050'0000u, kGpValue);
    CHECK(OPENRAC_DATA(0x0045'0100u) == 0x0046'0100u);
    CHECK(OPENRAC_DATA(0x0045'0200u) == 0x0045'0200u);  // formed in a call's slot
    CHECK(OPENRAC_DATA(0x0045'0300u) == 0x0045'0300u);  // two matches
    CHECK(OPENRAC_DATA(0x0045'0400u) == 0x0046'0400u);
    CHECK(OPENRAC_DATA(lui_global(1)) == lui_global(1));  // the image's first word: no match
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// ---- Going Commando's pairing (openrac_guest_set_level_range) ----

// With the level range set, a pair formed from a global's own halves replaces one formed by an
// offset from a whole address that disagrees; two from their own halves keep the first.
void test_a_globals_own_halves_win() {
    const gaddr e0 = kExeBase + 0x7000;
    const gaddr c0 = 0x0037'7000u;
    const openrac_fn_entry exe_fns[] = {{e0, fn<60>(), "anchor"}};
    const openrac_fn_entry level_fns[] = {{c0, fn<60>(), "anchor"}};

    // 0x490100 from its halves (+0x40); 0x490300 by an offset (+0x40), then from its halves
    // (+0x80); 0x490100 again from its halves (+0xC0, then +0x40); 0x490300 by the offset again.
    write_both(
        e0,
        {lui(kA0, 0x49),
         addiu(kA0, kA0, 0x100),
         lw(kT0, 0x200, kA0),
         lui(kA1, 0x49),
         addiu(kA1, kA1, 0x300),
         lui(kA2, 0x49),
         addiu(kA2, kA2, 0x100),
         lui(kA3, 0x49),
         addiu(kA3, kA3, 0x100),
         lw(kT1, 0x200, kA0),
         kJrRa,
         kNop},
        c0,
        {lui(kA0, 0x49),
         addiu(kA0, kA0, 0x140),
         lw(kT0, 0x200, kA0),
         lui(kA1, 0x49),
         addiu(kA1, kA1, 0x380),
         lui(kA2, 0x49),
         addiu(kA2, kA2, 0x1C0),
         lui(kA3, 0x49),
         addiu(kA3, kA3, 0x140),
         lw(kT1, 0x200, kA0),
         kJrRa,
         kNop}
    );
    openrac_guest_register(OPENRAC_OVERLAY_EXE, exe_fns, std::size(exe_fns));
    openrac_guest_register(65, level_fns, std::size(level_fns));
    openrac_guest_set_level_range(0x0015'F000u, 0x0050'0000u);
    relocate(0x0040'0000u, 0x0050'0000u, kGpValue);
    openrac_guest_set_overlay(65);
    CHECK(OPENRAC_DATA(0x0049'0100u) == 0x0049'0140u);
    CHECK(OPENRAC_DATA(0x0049'0300u) == 0x0049'0380u);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// Writes a function forming 0x490000 + `low` from `reg` into the image at `exe`, and its copy
// (0x40 higher) into memory at `level`.
void write_former(gaddr exe, gaddr level, std::uint32_t reg, int low) {
    write_both(
        exe,
        {lui(reg, 0x49), addiu(reg, reg, low), kJrRa, kNop},
        level,
        {lui(reg, 0x49), addiu(reg, reg, low + 0x40), kJrRa, kNop}
    );
}

// A function the catalogue left out is paired where it sits as far after a neighbour with one
// copy, when its code is that place's: not when it is too small, too large, other code or past
// memory; the copy at its own place is no move to note.
void test_left_out_functions_pair_through_their_neighbours() {
    const gaddr e = kExeBase + 0x7200;
    const gaddr c = 0x0037'8200u;
    const openrac_fn_entry exe_fns[] = {
        {e, fn<62>(), "anchor"},
        {e + 0x40, fn<63>(), "next"},
        {e + 0x80, fn<64>(), "small"},
        {e + 0x88, fn<65>(), "other"},
        {e + 0x100, fn<66>(), "folded"},
        {e + 0x140, fn<67>(), "after"},
        {e + 0x400, fn<68>(), "home"},
        {e + 0x440, fn<69>(), "at home"},
        {e + 0x600, fn<70>(), "top"},
        {e + 0x800, fn<71>(), "past"},
        {e + 0xD00, fn<72>(), "large"},
    };
    const openrac_fn_entry level_fns[] = {
        {c, fn<62>(), "anchor"},
        {0x0037'9100u, fn<66>(), "folded"},
        {0x0037'9200u, fn<66>(), "folded"},
        {e + 0x400, fn<68>(), "home"},
        {0x01FF'FE00u, fn<70>(), "top"},
    };

    write_former(e, c, kT2, 0x400);
    write_former(e + 0x40, c + 0x40, kT2, 0x500);
    write_both(e + 0x88, {r_type(kT1, kT1, kT1, 0x21)}, c + 0x88, {r_type(kT1, kT1, kT1, 0x23)});
    write_former(e + 0x140, c + 0x140, kT2, 0x600);
    write_former(e + 0x400, e + 0x400, kT3, 0x700);
    write_former(e + 0x440, e + 0x440, kT3, 0x800);
    // The top anchor's copy ends 0x200 below RAM's end: its third word differs, so its pairing
    // stops there; its neighbour would be past RAM.
    write_both(e + 0x600, {kJrRa, kNop, kNop}, 0x01FF'FE00u, {kJrRa, kNop, lui(kT0, 0)});
    openrac_guest_register(OPENRAC_OVERLAY_EXE, exe_fns, std::size(exe_fns));
    openrac_guest_register(66, level_fns, std::size(level_fns));
    relocate(0x0040'0000u, 0x0050'0000u, kGpValue);
    openrac_guest_set_overlay(66);
    CHECK(OPENRAC_CODE(e + 0x40) == c + 0x40);
    CHECK(OPENRAC_CODE(e + 0x88) == e + 0x88);
    CHECK(OPENRAC_CODE(e + 0x140) == c + 0x140);
    CHECK(OPENRAC_CODE(e + 0x440) == e + 0x440);
    CHECK(OPENRAC_CODE(e + 0x800) == e + 0x800);

    // Each global the pairs give, 0x40 higher.
    for (const gaddr a : {0x0049'0500u, 0x0049'0600u, 0x0049'0800u}) {
        CHECK(OPENRAC_DATA(a) == a + 0x40);
    }

    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// Between levels too, a function left out pairs through its neighbour, and its place is noted
// even where it does not move.
void test_level_functions_pair_through_their_neighbours() {
    const openrac_fn_entry level78[] =
        {{0x0038'0000u, fn<73>(), "anchor"}, {0x0038'0010u, fn<74>(), "next"}};
    const openrac_fn_entry level79[] = {{0x0039'0000u, fn<73>(), "anchor"}};

    program(
        78,
        0x0038'0000u,
        {lui(kA0, 0x3A),
         addiu(kA0, kA0, 0x100),
         kJrRa,
         kNop,
         lui(kA1, 0x3A),
         addiu(kA1, kA1, 0x200),
         kJrRa,
         kNop}
    );
    put(0x0039'0000u,
        {lui(kA0, 0x3B),
         addiu(kA0, kA0, 0x100),
         kJrRa,
         kNop,
         lui(kA1, 0x3B),
         addiu(kA1, kA1, 0x200),
         kJrRa,
         kNop});
    openrac_guest_register(78, level78, std::size(level78));
    openrac_guest_register(79, level79, std::size(level79));
    openrac_guest_set_overlay(79);
    CHECK(OPENRAC_LCODE(78, 0x0038'0010u) == 0x0039'0010u);
    CHECK(OPENRAC_LDATA(78, 0x003A'0200u) == 0x003B'0200u);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// ---- Foreign programs (foreign.h) ----

// Level 80's program run in level 81: both load their data at 0x400000 (0x100 bytes from the
// disc), 80's code at kCode80 and 81's at kCode81 (in memory, loaded). Their engine function forms
// 0x400010, 0x400030, 0x400031 and 0x400080 in 80 and the same 0x40 higher in 81, 0x400014 0x44
// higher, 0x400300 at 0x409300 (past 80's data), 0x400200 at 0x3FF200 (below it), and 0x3F0010
// and 0x408010 (outside 80's data).
constexpr gaddr kData = 0x0040'0000u, kCode80 = 0x0040'8000u, kCode81 = 0x0041'0000u;

// Returns the engine function's code in level 80 (`moved` 0) or 81 (`moved` 0x40).
std::vector<std::uint32_t> engine_code(int moved) {
    const int other = moved != 0 ? 4 : 0;

    return {
        lui(kA0, 0x40),
        addiu(kA1, kA0, 0x10 + moved),
        addiu(kA2, kA0, 0x14 + moved + other),
        addiu(kA3, kA0, 0x30 + moved),
        addiu(kT0, kA0, 0x31 + moved),
        addiu(kT1, kA0, 0x80 + moved),
        lui(kT3, moved != 0 ? 0x41 : 0x40),
        addiu(kT2, kT3, moved != 0 ? -0x6D00 : 0x300),  // 0x409300 is 0x410000 - 0x6D00
        lui(kT4, 0x3F),
        addiu(kT5, kT4, 0x10 + moved),
        lui(kT7, 0x41),
        addiu(kT6, kT7, -0x7FF0 + moved),  // 0x408010 is 0x410000 - 0x7FF0
        lui(kT9, 0x40),
        addiu(kS0, kT9, moved != 0 ? -0xE00 : 0x200),  // 0x400200, 0x3FF200 in 81
        kJrRa,
        kNop
    };
}

// Returns level `level`'s data as the disc has it: 64 words, the engine's in 81 0x40 above 80's.
std::vector<std::uint32_t> foreign_data(int level) {
    std::vector<std::uint32_t> d(64, 0);

    // Level 80: two words that agree with 81's, one its own, two pointers that agree once moved,
    // and the first table carried whole.
    if (level == 80) {
        d[0x10 / 4] = 0x11;
        d[0x14 / 4] = 0x22;
        d[0x18 / 4] = 5;
        d[0x1C / 4] = 6;
        d[0x20 / 4] = kCode80;
        d[0x24 / 4] = kData + 0x10;
        d[0x28 / 4] = 9;
        d[0x2C / 4] = 1;
        d[0xF0 / 4] = 0xBBBB'0001u;
    } else {
        // From 0x400058 on, 80's words 0x44 lower.
        d[0x50 / 4] = 0x1234;
        d[0x58 / 4] = 0x99;
        d[0x5C / 4] = 5;
        d[0x60 / 4] = 7;
        d[0x64 / 4] = kCode81;
        d[0x68 / 4] = kData + 0x50;
        d[0x6C / 4] = 9;
        d[0x70 / 4] = 2;
    }

    return d;
}

// Sets levels 80 and 81 up once, with 81 loaded, and the tables carried whole: 0x4000F0 of 80's,
// an executable one outside both, 0x400140 of 81's, 0x400310 of 80's (0x409310 in 81), one of
// 80's below its data, and 0x400210 of 80's (0x3FF210 in 81).
void set_up_foreign() {
    static bool done = false;

    // Once for the whole run.
    if (done) {
        return;
    }

    done = true;
    const openrac_fn_entry level80[] =
        {{kCode80, fn<80>(), "engine"}, {kCode80 + 0x100, fn<82>(), "callback"}};
    const openrac_fn_entry level81[] = {
        {kCode81, fn<80>(), "engine"},
        {kCode81 + 0x100, fn<82>(), "callback"},
        {kCode81 + 0x200, fn<84>(), "apart"},
        {kCode81 + 0x400, fn<85>(), "in place"},
    };
    // Copies translated apart: 81's 0x410200 at 80's 0x408200 and 81's 0x410400 at its own place,
    // neither a function of 80.
    const openrac_level_copy copies[] =
        {{80, kCode80 + 0x200, 81, kCode81 + 0x200}, {80, kCode81 + 0x400, 81, kCode81 + 0x400}};

    program(80, kData, foreign_data(80));
    program(80, kCode80, engine_code(0));
    program(81, kData, foreign_data(81));
    program(81, kCode81, engine_code(0x40));
    put(kData, foreign_data(81));
    put(kCode81, engine_code(0x40));
    put(kCode81 + 0x200, {kJrRa, kNop});
    put(kCode81 + 0x400, {kJrRa, kNop});
    put(kData + 0x130, {0xAAAA'0001u, 0xAAAA'0002u, 0, 0, 0xAAAA'0003u});
    put(0x0040'9310u, {0xCCCC'0001u});
    put(0x003F'F210u, {0xF0F0'0001u});
    openrac_guest_register(80, level80, std::size(level80));
    openrac_guest_register(81, level81, std::size(level81));
    openrac_guest_add_level_copies(copies, std::size(copies));
    openrac_guest_foreign_carry_whole(80, kData + 0xF0, 8);
    openrac_guest_foreign_carry_whole(OPENRAC_OVERLAY_EXE, 0x0045'0000u, 8);
    openrac_guest_foreign_carry_whole(81, kData + 0x140, 4);
    openrac_guest_foreign_carry_whole(80, kData + 0x310, 4);
    openrac_guest_foreign_carry_whole(80, 0x0030'0000u, 4);
    openrac_guest_foreign_carry_whole(80, kData + 0x210, 4);
}

// A level does not run in itself or with a negative number, nor without a program, nor where its
// program is not all in memory or its data would pass the loaded program's end; with no call
// running, leaving does nothing.
void test_a_foreign_program_is_refused_where_it_cannot_run() {
    const std::vector<std::uint32_t> big(0x800, 0);

    set_up_foreign();
    program(83, 0x01FF'F000u, big);
    program(83, 0x0200'2000u, {kJrRa});
    program(84, kData, {1, 2, 3, 4});
    program(84, 0x0042'0000u, {kJrRa});
    openrac_guest_set_overlay(81);
    CHECK(openrac_guest_foreign_enter(81, 81) == -1);
    CHECK(openrac_guest_foreign_enter(-1, 81) == -1);
    CHECK(openrac_guest_foreign_enter(80, -1) == -1);
    CHECK(openrac_guest_foreign_enter(82, 81) == -1);  // no program
    CHECK(openrac_guest_foreign_enter(82, 81) == -1);  // the same, as laid out before
    CHECK(openrac_guest_foreign_enter(83, 81) == -1);  // past RAM's end
    CHECK(openrac_guest_foreign_enter(84, 81) == -1);  // its code at 0x420000, past 81's 0x410024
    openrac_guest_foreign_leave();
    CHECK(openrac_guest_overlay() == 81);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// Entering swaps the foreign data in with the loaded level's engine globals carried over (moved
// to the foreign program's places), its own words kept, and the tables carried whole; a call
// through a loaded level's callback finds its copy in the foreign program.
void test_a_foreign_call_carries_the_engines_globals_in() {
    set_up_foreign();
    openrac_guest_set_overlay(81);
    CHECK(openrac_guest_foreign_enter(80, 81) == 0);
    CHECK(openrac_guest_overlay() == 80);
    CHECK(guest_ref<std::uint32_t>(kData + 0x10) == 0x1234u);
    CHECK(guest_ref<std::uint32_t>(kData + 0x14) == 0x99u);
    CHECK(guest_ref<std::uint32_t>(kData + 0x18) == 5u);
    CHECK(guest_ref<std::uint32_t>(kData + 0x1C) == 6u);            // 80's own
    CHECK(guest_ref<std::uint32_t>(kData + 0x20) == kCode80);       // 81's engine, moved to 80's
    CHECK(guest_ref<std::uint32_t>(kData + 0x24) == kData + 0x10);  // 0x400050 moved by its pair
    CHECK(guest_ref<std::uint32_t>(kData + 0x28) == 9u);
    CHECK(guest_ref<std::uint32_t>(kData + 0x2C) == 1u);
    CHECK(guest_ref<std::uint32_t>(kData + 0xF0) == 0xAAAA'0001u);   // whole, from 0x400130
    CHECK(guest_ref<std::uint32_t>(kData + 0x100) == 0xAAAA'0003u);  // whole, from 0x400140
    CHECK(guest_ref<std::uint32_t>(kData + 0x310) == 0xCCCC'0001u);  // whole, from 0x409310
    CHECK(guest_ref<std::uint32_t>(kData + 0x210) == 0xF0F0'0001u);  // whole, from 0x3FF210
    CHECK(openrac_guest_function(kCode81 + 0x100) == fn<82>());
    // Copies of 81's that are no function of 80: the code in memory (jr ra) does nothing.
    CHECK(openrac_guest_function(kCode81 + 0x200) == openrac_guest_function(kCode81 + 0x400));
    CHECK(call(kCode81 + 0x400) == 0);
    openrac_guest_foreign_leave();
    CHECK(openrac_guest_overlay() == 81);
    CHECK(guest_ref<std::uint32_t>(kData + 0x10) == 0u);  // 81's own again
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// Leaving carries back only what the foreign code changed, moved to the loaded program's places,
// and the tables carried whole; the foreign data stays for the next call, which carries in again
// only the globals that changed.
void test_a_foreign_call_carries_what_changed_back() {
    set_up_foreign();
    openrac_guest_set_overlay(81);
    CHECK(openrac_guest_foreign_enter(80, 81) == 0);
    guest_ref<std::uint32_t>(kData + 0x10) = 0x2222u;
    guest_ref<std::uint32_t>(kData + 0x24) = kData + 0x14;  // 80's 0x400014: 81's 0x400058
    guest_ref<std::uint32_t>(kData + 0x300) = 0x3333u;
    guest_ref<std::uint32_t>(kData + 0xF0) = 0xDDDD'0001u;
    guest_ref<std::uint32_t>(kData + 0x310) = 0xEEEE'0001u;
    guest_ref<std::uint32_t>(kData + 0x1C) = 0x66u;  // 80's own: kept in its image
    guest_ref<std::uint32_t>(kData + 0x200) = 0x4444u;
    guest_ref<std::uint32_t>(kData + 0x210) = 0xF0F0'0002u;
    openrac_guest_foreign_leave();
    CHECK(guest_ref<std::uint32_t>(kData + 0x50) == 0x2222u);
    CHECK(guest_ref<std::uint32_t>(kData + 0x68) == kData + 0x58);
    CHECK(guest_ref<std::uint32_t>(0x0040'9300u) == 0x3333u);
    CHECK(guest_ref<std::uint32_t>(kData + 0x130) == 0xDDDD'0001u);
    CHECK(guest_ref<std::uint32_t>(0x0040'9310u) == 0xEEEE'0001u);
    CHECK(guest_ref<std::uint32_t>(0x003F'F200u) == 0x4444u);
    CHECK(guest_ref<std::uint32_t>(0x003F'F210u) == 0xF0F0'0002u);
    CHECK(guest_ref<std::uint32_t>(kData + 0x58) == 0x99u);
    guest_ref<std::uint32_t>(kData + 0x58) = 0x77u;
    CHECK(openrac_guest_foreign_enter(80, 81) == 0);
    CHECK(guest_ref<std::uint32_t>(kData + 0x14) == 0x77u);
    CHECK(guest_ref<std::uint32_t>(kData + 0x10) == 0x2222u);
    CHECK(guest_ref<std::uint32_t>(kData + 0x1C) == 0x66u);
    openrac_guest_foreign_leave();
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// A program whose data runs into its code swaps in whole; its last pair is inside its data.
void test_a_program_with_data_over_its_code_swaps_whole() {
    const openrac_fn_entry level85[] = {{kData + 0x100, fn<86>(), "small"}};
    const openrac_fn_entry level81[] = {{kCode81 + 0x500, fn<86>(), "small"}};

    set_up_foreign();
    program(85, kData + 0x100, {lui(kA0, 0x40), addiu(kA1, kA0, 0x10), kJrRa, kNop});
    program(85, kData, std::vector<std::uint32_t>(0x80, 0));
    put(kCode81 + 0x500, {lui(kA0, 0x40), addiu(kA1, kA0, 0x50), kJrRa, kNop});
    openrac_guest_register(85, level85, std::size(level85));
    openrac_guest_register(81, level81, std::size(level81));
    openrac_guest_set_overlay(81);
    CHECK(openrac_guest_foreign_enter(85, 81) == 0);
    CHECK(
        guest_ref<std::uint32_t>(kData + 0x10) == 0x2222u
    );  // 81's 0x400050, as the test before left it
    openrac_guest_foreign_leave();
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// Globals added in the middle of a call (a copy of 80's function the port translated apart,
// then a table carried whole) are not carried by the calls already running: each leaves with the
// runs it entered with, and the loaded program's word stays. The next call carries them.
void test_globals_added_during_a_call_wait_for_the_next() {
    const openrac_fn_entry level80[] = {{kCode80 + 0x300, fn<87>(), "late"}};
    const openrac_level_copy copies[] = {
        {80, kCode80 + 0x200, 81, kCode81 + 0x200},
        {80, kCode81 + 0x400, 81, kCode81 + 0x400},
        {81, kCode81 + 0x600, 80, kCode80 + 0x300},
    };

    set_up_foreign();
    program(80, kCode80 + 0x300, {lui(kA0, 0x40), addiu(kA1, kA0, 0x400), kJrRa, kNop});
    program(81, kCode81 + 0x600, {lui(kA0, 0x40), addiu(kA1, kA0, 0x440), kJrRa, kNop});
    openrac_guest_register(80, level80, std::size(level80));
    openrac_guest_set_overlay(81);
    guest_ref<std::uint32_t>(kData + 0x440) = 0x1234u;
    CHECK(openrac_guest_foreign_enter(80, 81) == 0);
    openrac_guest_add_level_copies(copies, std::size(copies));
    openrac_guest_foreign_carry_whole(80, 0x0030'0010u, 4);
    CHECK(openrac_guest_foreign_enter(80, 81) == 0);
    guest_ref<std::uint32_t>(kData + 0x400) = 0x5555u;
    openrac_guest_foreign_leave();
    openrac_guest_foreign_leave();
    CHECK(openrac_guest_overlay() == 81);
    CHECK(guest_ref<std::uint32_t>(kData + 0x440) == 0x1234u);
    // The next call carries the new global in and its change back.
    CHECK(openrac_guest_foreign_enter(80, 81) == 0);
    CHECK(guest_ref<std::uint32_t>(kData + 0x400) == 0x1234u);
    guest_ref<std::uint32_t>(kData + 0x400) = 0x5555u;
    openrac_guest_foreign_leave();
    CHECK(guest_ref<std::uint32_t>(kData + 0x440) == 0x5555u);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// A copy called from C (no place of its own) whose place in the loaded level holds that level's own
// function, translated apart (level_copies): its calls are the copy's there. Up Your Arsenal's
// level 40 runs level 39's weapon select from C, and its call went to level 39's address.
void test_a_copy_called_from_c_finds_its_place_translated_apart() {
    constexpr gaddr caller = 0x0036'6400u;
    constexpr gaddr a = 0x0036'6800u;
    constexpr gaddr copy = 0x0036'7400u;
    constexpr gaddr b = 0x0036'7800u;
    constexpr int from = 88;
    constexpr int loaded = 89;
    constexpr std::uint32_t size = 16;
    const openrac_fn_entry source[] = {
        {caller, fn<188>(), "caller"},
        {a, fn<189>(), "target"},
    };
    const openrac_fn_entry own[] = {
        {copy, fn<190>(), "own caller"},
        {b, fn<191>(), "own target"},
    };
    const openrac_level_copy copies[] = {{loaded, copy, from, caller}};

    program(from, caller, {jal(a), kNop, kJrRa, kNop});
    program(from, a, {addiu(kA0, kZero, 7), kJrRa, kNop});
    program(loaded, copy, {jal(b), kNop, kJrRa, kNop});
    program(loaded, b, {lui(kA1, 0x20), kJrRa, kNop});
    openrac_guest_register(from, source, std::size(source));
    openrac_guest_register(loaded, own, std::size(own));
    openrac_guest_add_level_copies(copies, std::size(copies));
    put(copy, {jal(b), kNop, kJrRa, kNop});
    put(b, {lui(kA1, 0x20), kJrRa, kNop});
    openrac_guest_set_overlay(loaded);
    CHECK(openrac_call_in_copy(from, caller, size, 0, a) == b);
    CHECK(openrac_call_in_copy(from, caller, size, copy, a) == b);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// Runs every test of the suite, in the order they are written.
void run_all() {
    test_metadata_save_refuses_what_does_not_fit();
    test_metadata_load_takes_an_empty_map();
    test_metadata_load_refuses_a_bad_header();
    test_metadata_load_refuses_a_bad_literal();
    test_metadata_load_refuses_a_bad_static();
    test_metadata_load_refuses_a_bad_block();
    test_metadata_load_takes_the_blocks();
    test_metadata_load_takes_a_whole_map();
    test_a_folded_wrapper_goes_to_its_target();
    test_wrappers_across_programs_and_in_a_row();
    test_a_wrapper_in_two_programs_needs_sd();
    test_the_loaded_level_is_searched_first();
    test_a_leaf_that_only_returns();
    test_the_reach_file_starts_with_an_unknown_call();
    test_the_reach_file_starts_with_a_missing_function();
    test_a_link_is_the_loaded_programs();
    test_a_link_of_a_copy_is_its_own();
    test_a_folded_call_follows_the_callers_code();
    test_a_folded_address_follows_the_callers_code();
    test_the_reach_file_lists_what_was_reached();
#if !defined(_WIN32)
    test_a_reach_file_not_written_whole_is_dropped();
#endif
    test_the_kitchen_sink_pairs_what_its_code_forms();
    test_pieces_run_on_and_copies_pair_in_order();
    test_folded_copies_keep_what_they_agree_on();
    test_the_last_piece_runs_to_the_end();
    test_level_code_finds_its_copy_or_twin();
    test_level_pairs_need_both_levels_and_a_program();
    test_a_copy_without_a_place_finds_its_one_copy();
    test_data_in_copy_reads_the_nearest_address_formed();
    test_data_in_copy_without_an_exact_address();
    test_code_in_copy_reads_the_copys_address();
    test_code_formed_finds_the_place_it_forms();
    test_call_in_copy_reads_the_copys_call();
    test_same_address_in_different_level_programs();
    test_hook_in_copy_reads_the_copys_call();
    test_a_search_finds_the_code_that_forms_an_address();
    test_a_globals_own_halves_win();
    test_left_out_functions_pair_through_their_neighbours();
    test_level_functions_pair_through_their_neighbours();
    test_a_foreign_program_is_refused_where_it_cannot_run();
    test_a_foreign_call_carries_the_engines_globals_in();
    test_a_foreign_call_carries_what_changed_back();
    test_a_program_with_data_over_its_code_swaps_whole();
    test_globals_added_during_a_call_wait_for_the_next();
    test_metadata_save_refuses_a_map_past_four_mib();
    test_a_copy_called_from_c_finds_its_place_translated_apart();
}

#if !defined(_WIN32)

// Runs this program again as `mode` and returns its exit status, -1 when it did not exit. A new
// program rather than a fork, so each reads the environment and writes its own coverage.
int in_child(const char* self, const char* mode) {
    // posix_spawn takes writable arguments, so it gets copies of the two names.
    std::string self_arg(self);
    std::string mode_arg(mode);
    const std::array<char*, 3> args{self_arg.data(), mode_arg.data(), nullptr};
    pid_t pid = 0;

    std::fflush(nullptr);

    // The program could not be started.
    if (::posix_spawn(&pid, self, nullptr, nullptr, args.data(), environ) != 0) {
        return -1;
    }

    int status = 0;

    ::waitpid(pid, &status, 0);

    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// The suite with the tracing switches on (their branches only log), and a soft fault in the reach
// file. Returns the child's result.
int traced() {
    ::setenv("OPENRAC_TRACE_RELOCATION", "1", 1);
    ::setenv("OPENRAC_SOFT_FAULTS", "1", 1);
    CHECK(openrac::env::flag(openrac::env::Var::TraceRelocation));
    Memory::create();
    openrac::runtime::install_crash_handler();
    // A read and a write of RAM's first missing page (0x02000000): two soft faults.
    const std::uint32_t read = *static_cast<volatile std::uint32_t*>(guest_pointer(GUEST_RAM_SIZE));

    *static_cast<volatile std::uint32_t*>(guest_pointer(GUEST_RAM_SIZE + 0x1'0000u)) = read;
    run_all();
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / ("openrac-split-faults-" + unique());

    CHECK(openrac_guest_write_reach(path.string().c_str(), "faults", 1) == 1);
    const std::string text = read_file(path);

    CHECK(
        text.find("{\"page\": \"0x02000000\", \"write\": false, \"name\": \"(unnamed)\"")
        != std::string::npos
    );
    CHECK(text.find("{\"page\": \"0x02010000\", \"write\": true") != std::string::npos);
    std::filesystem::remove(path);

    return openrac::test::result();
}

// With OPENRAC_STRICT, a call through an unknown code address ends the program (fatal: exit 1).
int strict() {
    ::setenv("OPENRAC_STRICT", "1", 1);
    Memory::create();
    openrac_guest_function(0x0024'0000u);

    return 0;
}

#endif

}  // namespace

int main(int argc, char** argv) {
#if !defined(_WIN32)
    const std::string mode = argc > 1 ? argv[1] : "";

    // A run of the suite with the tracing switches on.
    if (mode == "traced") {
        return traced();
    }

    // A run that stops on an unknown code address.
    if (mode == "strict") {
        return strict();
    }

    const int traced_result = in_child(argv[0], "traced");
    const int strict_result = in_child(argv[0], "strict");
#else
    (void)argc;
    (void)argv;
#endif
    Memory::create();
    run_all();
#if !defined(_WIN32)
    CHECK(traced_result == 0);
    CHECK(strict_result == 1);
#endif

    return openrac::test::result();
}
