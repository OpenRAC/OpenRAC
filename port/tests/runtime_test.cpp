// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Game memory, the guest contract and the executable loader.

#include <cfenv>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string_view>
#include <vector>

#include "check.h"
#include "common/log.h"
#include "openrac/ee.h"
#include "openrac/elf.h"
#include "openrac/guest.h"
#include "openrac/memory.h"

// The C half of the test (tests/guest_c.c), built as game code is.
extern "C" {
// Returns the frame address of a local whose address the C side takes; `sp_inside` gets the
// stack pointer inside.
gaddr test_frame_address(gaddr* sp_inside);
// Returns the guest address of the C side's string literal "ratchet".
gaddr test_string(void);
// Registers the C side's `add` at 0x00100000 in the executable.
void test_register(void);
// Calls the game function at `fn` with `a` and `b` through the guest contract.
int test_call(gaddr fn, int a, int b);
}

namespace {

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and
// G, guest.h's C macros, cast through void*.

using openrac::runtime::ElfImage;
using openrac::runtime::Memory;

// Checks the guest memory map: RAM, its uncached aliases, the scratchpad, the port's areas and
// the registers.
void test_memory_map() {
    const Memory& m = Memory::get();

    CHECK(openrac_guest_base == m.base());
    CHECK(m.ram_size() == GUEST_RAM_SIZE);
    CHECK(openrac_guest_ram_size == GUEST_RAM_SIZE);
    CHECK(m.mapped(0, GUEST_RAM_SIZE));
    CHECK(!m.mapped(GUEST_RAM_SIZE, 4));
    CHECK(m.mapped(GUEST_SCRATCHPAD, GUEST_SCRATCHPAD_SIZE));
    CHECK(!m.mapped(GUEST_SCRATCHPAD + GUEST_SCRATCHPAD_SIZE, 1));
    CHECK(m.mapped(GUEST_PORT_LOW, GUEST_PORT_LOW_SIZE));
    CHECK(!m.mapped(GUEST_PORT_LOW + GUEST_PORT_LOW_SIZE, 1));
    CHECK(m.mapped(GUEST_PORT_WORLDS, GUEST_PORT_WORLDS_SIZE));
    CHECK(!m.mapped(GUEST_PORT_WORLDS + GUEST_PORT_WORLDS_SIZE, 1));
    CHECK(m.mapped(0x1000A000, 0x100));  // a DMA channel's registers
    CHECK(m.mapped(0x12000000, 0x100));  // GS privileged registers

    GREF(std::uint32_t, 0x00137C80) = 0x12345678u;
    CHECK(*reinterpret_cast<std::uint32_t*>(m.base() + 0x00137C80) == 0x12345678u);

    // Uncached aliases exist only where the platform could map them.
    if (m.has_aliases()) {
        // The same RAM through its uncached addresses.
        CHECK(GREF(std::uint32_t, 0x20137C80) == 0x12345678u);
        GREF(std::uint32_t, 0x30137C80) = 0xCAFEF00Du;
        GBARRIER();
        CHECK(GREF(std::uint32_t, 0x00137C80) == 0xCAFEF00Du);
    }

    gaddr back = 0;

    CHECK(m.contains(G(0x70000010), &back) && back == 0x70000010);
}

// Checks that a game stack frame is aligned and given back, and a string is one copy per text.
void test_frames_and_strings() {
    const gaddr before = openrac_guest_sp;
    gaddr inside = 0;
    const gaddr frame = test_frame_address(&inside);

    CHECK(frame == inside);
    CHECK(frame % 16 == 0);
    CHECK(frame < before && frame >= GUEST_STACK_BOTTOM);
    CHECK(GREF(int, frame + 4) == 7);
    CHECK(openrac_guest_sp == before);  // given back on return

    const gaddr s = test_string();

    CHECK(s >= GUEST_STRINGS && s < GUEST_STRINGS + GUEST_STRINGS_SIZE);
    CHECK(std::strcmp(static_cast<const char*>(G(s)), "ratchet") == 0);
    CHECK(test_string() == s);
    CHECK(openrac_guest_string("ratchet", 8) == s);  // one copy per text
}

// Checks that a new guest string moves the allocation generation on, and a repeated one does not.
void test_guest_allocation_generation() {
    const std::uint64_t before = openrac_guest_allocation_generation();
    static constexpr char kText[] = "snapshot-generation-test";
    const gaddr string = openrac_guest_string(kText, sizeof(kText));

    CHECK(openrac_guest_allocation_generation() == before + 1);
    CHECK(openrac_guest_string(kText, sizeof(kText)) == string);
    CHECK(openrac_guest_allocation_generation() == before + 1);
    CHECK(openrac_guest_static(16) >= GUEST_STATICS);
    CHECK(openrac_guest_allocation_generation() == before + 2);
}

// Checks that a mod's block is zeroed, aligned and found again by its owner and name.
void test_blocks_are_kept_by_name() {
    const gaddr first = openrac_guest_block("mod", "icons", 100, 1);

    CHECK(first >= GUEST_MOD_BLOCKS && first % 16 == 0);
    CHECK(first + 100 <= GUEST_MOD_BLOCKS + GUEST_MOD_BLOCKS_SIZE);
    GREF(std::uint32_t, first) = 0x12345678u;

    // The same name, or fewer bytes of it: the same block, its bytes as they were.
    CHECK(openrac_guest_block("mod", "icons", 100, 16) == first);
    CHECK(openrac_guest_block("mod", "icons", 4, 16) == first);
    CHECK(GREF(std::uint32_t, first) == 0x12345678u);

    // Another owner's block of that name, and a page-aligned one, are apart from it.
    const gaddr other = openrac_guest_block("other", "icons", 100, 16);
    const gaddr page = openrac_guest_block("mod", "page", 100, 4096);

    CHECK(other >= first + 100 && GREF(std::uint32_t, other) == 0);
    CHECK(page >= other + 100 && page % 4096 == 0);
}

// Checks that a block that cannot be given is refused with 0, and that the room is used to its end.
void test_blocks_refuse_what_does_not_fit() {
    CHECK(openrac_guest_block(nullptr, "name", 16, 16) == 0);
    CHECK(openrac_guest_block("", "name", 16, 16) == 0);
    CHECK(openrac_guest_block("mod", nullptr, 16, 16) == 0);
    CHECK(openrac_guest_block("mod", "", 16, 16) == 0);
    CHECK(openrac_guest_block("mod", "empty", 0, 16) == 0);
    CHECK(openrac_guest_block("mod", "unaligned", 16, 0) == 0);
    CHECK(openrac_guest_block("mod", "unaligned", 16, 24) == 0);

    // More bytes, or a stricter alignment, than the block was made with.
    const gaddr made = openrac_guest_block("mod", "grows", 32, 16);

    CHECK(made != 0 && openrac_guest_block("mod", "grows", 33, 16) == 0);
    CHECK(openrac_guest_block("mod", "grows", 32, 0x80000000u) == 0);
    CHECK(openrac_guest_block("mod", "grows", 32, 16) == made);

    // Too large, by size or alignment; then all that is left, after which nothing fits.
    CHECK(openrac_guest_block("mod", "all", UINT32_MAX, 16) == 0);
    CHECK(openrac_guest_block("mod", "all", 16, 0x80000000u) == 0);
    const gaddr end = GUEST_MOD_BLOCKS + GUEST_MOD_BLOCKS_SIZE;

    CHECK(openrac_guest_block("mod", "all", end - (made + 32), 16) == made + 32);
    CHECK(openrac_guest_block("mod", "one more", 1, 1) == 0);
}

// Returns how many of the log's recent lines contain `text`.
int lines_with(const char* text) {
    // The text looked for, and the lines that had it.
    struct Search {
        std::string_view text;
        int count = 0;
    } search{text};

    openrac::log::recent_lines(
        [](const char* line, std::size_t length, void* context) {
            auto& looked_for = *static_cast<Search*>(context);

            looked_for.count +=
                std::string_view(line, length).find(looked_for.text) != std::string_view::npos ? 1
                                                                                               : 0;
        },
        &search
    );

    return search.count;
}

// Checks that the log says once, however often a mod asks, why a block was refused.
void test_a_refused_block_says_why_once() {
    // As a mod that asks each frame; the region is full (test_blocks_refuse_what_does_not_fit).
    for (int frame = 0; frame < 3; ++frame) {
        CHECK(openrac_guest_block("late", "icons", 16, 16) == 0);
        CHECK(openrac_guest_block("mod", "grows", 64, 16) == 0);
    }

    CHECK(lines_with("[mod late] guest_block \"icons\" gives 0: no room left, not an error") == 1);
    CHECK(lines_with("now asks for 64 bytes") == 1);
}

// Checks that a snapshot restore brings back memory and keeps allocations made after it.
void test_snapshots_keep_new_guest_allocations() {
    Memory& memory = Memory::get();
    const gaddr old_static = openrac_guest_static(16);

    *static_cast<std::uint32_t*>(G(old_static)) = 0x12345678u;
    const char old_text[] = "savestate-before-transition";
    const gaddr old_string = openrac_guest_string(old_text, sizeof(old_text));
    openrac_guest_allocation_state allocations{};

    openrac_guest_get_allocation_state(&allocations);

    constexpr gaddr kRamWord = 0x00123450u;

    GREF(std::uint32_t, kRamWord) = 0xAABBCCDDu;
    std::vector<std::uint8_t> snapshot(Memory::snapshot_size());

    CHECK(memory.save_snapshot(snapshot));

    GREF(std::uint32_t, kRamWord) = 0xDEADBEEFu;
    *static_cast<std::uint32_t*>(G(old_static)) = 0x0BADF00Du;
    const gaddr new_static = openrac_guest_static(24);

    std::memset(G(new_static), 0x5A, 24);
    const char new_text[] = "savestate-after-transition";
    const gaddr new_string = openrac_guest_string(new_text, sizeof(new_text));

    CHECK(memory.restore_snapshot(snapshot, allocations));
    CHECK(GREF(std::uint32_t, kRamWord) == 0xAABBCCDDu);
    CHECK(*static_cast<std::uint32_t*>(G(old_static)) == 0x12345678u);
    CHECK(std::strcmp(static_cast<const char*>(G(old_string)), old_text) == 0);
    CHECK(std::strcmp(static_cast<const char*>(G(new_string)), new_text) == 0);

    // Every byte of the allocation made after the snapshot keeps its fill.
    for (unsigned i = 0; i < 24; ++i) {
        CHECK(static_cast<const std::uint8_t*>(G(new_static))[i] == 0x5Au);
    }

    CHECK(openrac_guest_static(8) > new_static);
}

// Checks that a cold snapshot load rebinds a generated static site to its saved address and bytes.
void test_cold_snapshot_rebinds_generated_static_sites() {
    constexpr std::uint64_t kSite = 0xA1B2C3D4E5F60718ull;
    int fresh = 0;
    const gaddr address = openrac_guest_static_site(32, kSite, &fresh);

    CHECK(address != 0 && fresh == 1);
    std::memset(G(address), 0x4C, 32);

    openrac_guest_allocation_state allocations{};

    openrac_guest_get_allocation_state(&allocations);
    std::vector<std::uint8_t> memory(Memory::snapshot_size());

    CHECK(Memory::get().save_snapshot(memory));
    std::vector<std::uint8_t> metadata(openrac_guest_snapshot_metadata_capacity());
    std::size_t used = 0;

    CHECK(openrac_guest_snapshot_metadata_save(metadata.data(), metadata.size(), &used) == 0);

    const std::uint64_t old_generation = openrac_guest_cache_generation();

    CHECK(openrac_guest_static_site(32, 0x1122334455667788ull, &fresh) != 0 && fresh == 1);
    // A later process state can have advanced the ordinary static allocator
    // past the snapshot boundary. Cold metadata restore must rewind it.
    const gaddr later_static = openrac_guest_static(32);

    CHECK(later_static >= allocations.statics_end);
    CHECK(openrac_guest_snapshot_metadata_load(metadata.data(), used, &allocations) == 0);
    CHECK(openrac_guest_cache_generation() != old_generation);
    CHECK(Memory::get().restore_snapshot(memory, allocations));

    const gaddr rebound = openrac_guest_static_site(32, kSite, &fresh);

    CHECK(rebound == address && fresh == 0);

    // Every byte of the rebound site keeps what was written before the snapshot.
    for (unsigned i = 0; i < 32; ++i) {
        CHECK(static_cast<const std::uint8_t*>(G(rebound))[i] == 0x4Cu);
    }
}

// A level's function at the executable's address, told apart by the 100 it adds.
int level_add(int a, int b) {
    return a + b + 100;
}

// Checks that functions are called and named by address, and a loaded level's own function wins.
void test_functions() {
    test_register();
    CHECK(test_call(0x00100000u, 2, 3) == 5);
    CHECK(std::strcmp(openrac_guest_function_name(0x00100000u), "add") == 0);

    // A level's function at an address the executable also uses wins while
    // that level is loaded.
    static const openrac_fn_entry level[] = {
        {0x00100000u, reinterpret_cast<openrac_host_fn>(level_add), "level_add"}
    };
    openrac_guest_register(5, level, 1);
    openrac_guest_set_overlay(5);
    CHECK(test_call(0x00100000u, 2, 3) == 105);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
    CHECK(test_call(0x00100000u, 2, 3) == 5);
    CHECK(openrac_guest_function_name(0x00200000u) == nullptr);
}

// The object and the float the last copied call received.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the guest calls copied_mixed
// and copied_six through function pointers, so what they receive is kept here.
gaddr g_copied_call_object;
float g_copied_call_float;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// One level's prototype: floats and integers mixed, the object last in integer register 5.
// NOLINTNEXTLINE(readability-function-size): the parameters are the level's prototype.
void copied_mixed(gaddr, int, float, int, int, float random, float, int, gaddr object) {
    g_copied_call_object = object;
    g_copied_call_float = random;
}

// The other level's prototype: six integers, the object last; writes a byte into it.
// NOLINTNEXTLINE(readability-function-size): the parameters are the level's prototype.
void copied_six(int, int, int, int, int, gaddr object) {
    g_copied_call_object = object;
    GREF(std::uint8_t, object + 0x68u) = 7;
}

// Calls copied_mixed from the integer and float registers, as the guest's thunk does.
std::uint64_t copied_mixed_thunk(const std::uint64_t* i, const float* f, float*) {
    copied_mixed(
        static_cast<gaddr>(i[0]),
        static_cast<int>(i[1]),
        f[0],
        static_cast<int>(i[2]),
        static_cast<int>(i[3]),
        f[1],
        f[2],
        static_cast<int>(i[4]),
        static_cast<gaddr>(i[5])
    );

    return 0;
}

// Calls copied_six from the integer registers, as the guest's thunk does.
std::uint64_t copied_six_thunk(const std::uint64_t* i, const float*, float*) {
    copied_six(
        static_cast<int>(i[0]),
        static_cast<int>(i[1]),
        static_cast<int>(i[2]),
        static_cast<int>(i[3]),
        static_cast<int>(i[4]),
        static_cast<gaddr>(i[5])
    );

    return 0;
}

// A shared call may reach a mixed prototype in one level and six integers in another.
// Both must receive the object from integer register 5, irrespective of float positions.
void test_copied_calls_keep_register_banks() {
    constexpr gaddr kObject = 0x00A01000u;
    constexpr gaddr kTarget = 0x00C01000u;

    const openrac_fn_entry home[] = {
        {kTarget, reinterpret_cast<openrac_host_fn>(copied_mixed), "copied_mixed"}
    };
    const openrac_fn_entry museum[] = {
        {kTarget, reinterpret_cast<openrac_host_fn>(copied_six), "copied_six"}
    };
    const openrac_thunk_entry thunks[] =
        {{reinterpret_cast<openrac_host_fn>(copied_mixed), copied_mixed_thunk},
         {reinterpret_cast<openrac_host_fn>(copied_six), copied_six_thunk}};
    openrac_guest_register(13, home, 1);
    openrac_guest_register(30, museum, 1);
    openrac_guest_register_thunks(thunks, 2);
    const std::uint64_t integers[8] = {kObject + 16u, 5, 95, 3, 2, kObject, 0, 0};
    const float floats[8] = {1.0f, -0.067f, 1.0f};
    float result = 0.0f;

    openrac_guest_set_overlay(13);
    CHECK(openrac_guest_call_regs(kTarget, integers, floats, &result, 0) == 0);
    CHECK(g_copied_call_object == kObject && g_copied_call_float == floats[1]);
    g_copied_call_object = 0;
    openrac_guest_set_overlay(30);
    CHECK(openrac_guest_call_regs(kTarget, integers, floats, &result, 0) == 0);
    CHECK(g_copied_call_object == kObject && GREF(std::uint8_t, kObject + 0x68u) == 7);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// A copy of a function that calls another through a pointer the compiler turned into a jal: the
// address it takes is the one the copy at self calls at the same instruction.
void test_code_in_copy_jal() {
    const auto jal = [](gaddr target) {
        return 0x0C000000u | ((target & 0x0FFFFFFFu) >> 2);
    };
    const std::uint32_t canon[] = {0x27BDFFF0u, jal(0x00310000u), 0, 0x03E00008u};
    const std::uint32_t self[] = {0x27BDFFF0u, jal(0x00330000u), 0, 0x03E00008u};

    std::memcpy(G(0x00300000u), canon, sizeof canon);
    std::memcpy(G(0x00320000u), self, sizeof self);
    openrac_guest_set_overlay(5);
    CHECK(
        openrac_code_in_copy(5, 0x00300000u, sizeof canon, 0x00320000u, 0x00310000u) == 0x00330000u
    );
    // Formed with lui and addiu, the address is read from the copy's own pair, as before.
    const std::uint32_t formed[] = {0x3C040031u, 0x24840010u, jal(0x00310010u), 0};
    const std::uint32_t own[] = {0x3C040034u, 0x24840020u, jal(0x00340020u), 0};

    std::memcpy(G(0x00300100u), formed, sizeof formed);
    std::memcpy(G(0x00320100u), own, sizeof own);
    CHECK(
        openrac_code_in_copy(5, 0x00300100u, sizeof formed, 0x00320100u, 0x00310010u) == 0x00340020u
    );
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// The address of a folded wrapper a function takes: the place its own code forms (rac1's Umbris sea
// classes each register their own wrapper of the liquid grid's draw, one name in the catalogue).
void test_folded_address() {
    const auto jal = [](gaddr target) {
        return 0x0C000000u | ((target & 0x0FFFFFFFu) >> 2);
    };
    // lui a0, 0x0035; jal register; addiu a0, a0, -0x7FF0 (0x00348010): the level 5 wrapper at
    // 0x00348010, not the first place 0x00340000. Then a second address, with ori: 0x00350020.
    const std::uint32_t code[] =
        {0x3C040035u, jal(0x00310000u), 0x24848010u, 0x3C050035u, 0x34A50020u, 0x03E00008u};
    std::memcpy(G(0x00360000u), code, sizeof code);
    const std::uint32_t places[] =
        {0x01200000u, 0x06340000u, 0x06348010u, 0x06350020u, 0x07340000u};
    openrac_guest_set_overlay(5);
    CHECK(
        openrac_folded_address(places, 5, 0x00360000u, sizeof code, 0, 0x00340000u) == 0x00348010u
    );
    CHECK(
        openrac_folded_address(places, 5, 0x00360000u, sizeof code, 1, 0x00340000u) == 0x00350020u
    );
    // No third one formed, or no size known: the fallback.
    CHECK(
        openrac_folded_address(places, 5, 0x00360000u, sizeof code, 2, 0x00340000u) == 0x00340000u
    );
    CHECK(openrac_folded_address(places, 5, 0x00360000u, 0, 0, 0x00340000u) == 0x00340000u);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
}

// A stand-in for the font measurer, registered at its three copies' addresses.
int folded_measure(int a) {
    return a;
}

// A stand-in for the font printer.
int font_printer(int a) {
    return a;
}

// An executable global relocated into a level whose program has three copies of the function that
// names it (rac1: the measurers of the regular, small and large fonts, one name in the catalogue),
// each on a table of its own: the copies disagree on it, so none of them decides where it went;
// the function with a single copy (the printer of the regular font) does, whatever order the
// copies were registered or are kept in.
void test_relocation_with_folded_copies() {
    const auto words = [](gaddr at, std::initializer_list<std::uint32_t> w) {
        std::memcpy(G(at), w.begin(), w.size() * 4);
    };
    // Executable: the measurer at 0x104000 and the printer at 0x104100, both forming 0x150000.
    std::vector<std::uint8_t> exe(0x200, 0);
    const std::uint32_t measure[] = {0x3C040015u, 0x24840000u, 0x03E00008u, 0};
    const std::uint32_t print[] = {0x3C060015u, 0x24C60000u, 0x03E00008u, 0};

    std::memcpy(exe.data(), measure, sizeof measure);
    std::memcpy(exe.data() + 0x100, print, sizeof print);
    // The level: the three measurer copies on 0x160000, 0x160200 and 0x160100 (the regular one's
    // table at 0x160000, the others' after it), the printer's copy on 0x160000.
    words(0x00180000u, {0x3C040016u, 0x24840000u, 0x03E00008u, 0});
    words(0x00180020u, {0x3C040016u, 0x24840200u, 0x03E00008u, 0});
    words(0x00180040u, {0x3C040016u, 0x24840100u, 0x03E00008u, 0});
    words(0x00180100u, {0x3C060016u, 0x24C60000u, 0x03E00008u, 0});
    const auto fn = [](auto f) {
        return reinterpret_cast<openrac_host_fn>(f);
    };
    static const openrac_fn_entry exe_fns[] = {
        {0x00104000u, fn(folded_measure), "measure"},
        {0x00104100u, fn(font_printer), "print"},
    };
    static const openrac_fn_entry level_fns[] = {
        {0x00180040u, fn(folded_measure), "measure"},
        {0x00180000u, fn(folded_measure), "measure"},
        {0x00180020u, fn(folded_measure), "measure"},
        {0x00180100u, fn(font_printer), "print"},
    };
    openrac_guest_register(OPENRAC_OVERLAY_EXE, exe_fns, 2);
    openrac_guest_register(7, level_fns, 4);
    openrac_guest_set_relocation(
        0x00140000u, 0x00170000u, 0, exe.data(), 0x00104000u, static_cast<std::uint32_t>(exe.size())
    );
    openrac_guest_set_overlay(7);
    CHECK(OPENRAC_DATA(0x00150000u) == 0x00160000u);
    CHECK(OPENRAC_DATA(0x00150004u) == 0x00160004u);  // a field of it, from the same pair
    CHECK(OPENRAC_CODE(0x00104100u) == 0x00180100u);
    CHECK(OPENRAC_CODE(0x00104000u) == 0x00180000u);  // a folded one: its lowest copy
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
    openrac_guest_set_relocation(0, 0, 0, exe.data(), 0, 0);
}

// A stand-in for a moby class's update, registered past game memory.
int stand_in_update(int a) {
    return a;
}

// A function the port registers at a code address past game memory (rac1's imported moby
// classes' updates): a call through it finds it and reads no code there.
void test_port_function_past_ram() {
    static const openrac_fn_entry fns[] = {
        {0x0FF00000u, reinterpret_cast<openrac_host_fn>(stand_in_update), "stand_in"},
    };
    openrac_guest_register(OPENRAC_OVERLAY_EXE, fns, 1);
    const auto fn = reinterpret_cast<openrac_host_fn>(stand_in_update);

    CHECK(openrac_guest_function(0x0FF00000u) == fn);
}

// A stand-in for the function that ends before the relocated global.
int block_head(int a) {
    return a;
}

// A stand-in for the function that starts after it.
int block_tail(int a) {
    return a;
}

// A stand-in for the function after that one.
int block_next(int a) {
    return a;
}

// An executable global no code names and no pair is near (rac1: the pause screens, reached through
// a pointer): between two pairs that moved alike, it moved with them; between two that moved apart,
// it is kept as before, since nothing says where it went.
void test_relocation_between_pairs() {
    const auto words = [](gaddr at, std::initializer_list<std::uint32_t> w) {
        std::memcpy(G(at), w.begin(), w.size() * 4);
    };
    // Executable: three functions forming 0x150000, 0x151000 and 0x152000.
    std::vector<std::uint8_t> exe(0x300, 0);
    const std::uint32_t head[] = {0x3C040015u, 0x24840000u, 0x03E00008u, 0};
    const std::uint32_t tail[] = {0x3C040015u, 0x24841000u, 0x03E00008u, 0};
    const std::uint32_t next[] = {0x3C040015u, 0x24842000u, 0x03E00008u, 0};

    std::memcpy(exe.data(), head, sizeof head);
    std::memcpy(exe.data() + 0x100, tail, sizeof tail);
    std::memcpy(exe.data() + 0x200, next, sizeof next);
    // The level: the first two blocks 0x10000 higher, the third 0x10100 higher.
    words(0x001B0000u, {0x3C040016u, 0x24840000u, 0x03E00008u, 0});
    words(0x001B0100u, {0x3C040016u, 0x24841000u, 0x03E00008u, 0});
    words(0x001B0200u, {0x3C040016u, 0x24842100u, 0x03E00008u, 0});
    const auto fn = [](auto f) {
        return reinterpret_cast<openrac_host_fn>(f);
    };
    static const openrac_fn_entry exe_fns[] = {
        {0x0010C000u, fn(block_head), "head"},
        {0x0010C100u, fn(block_tail), "tail"},
        {0x0010C200u, fn(block_next), "next"},
    };
    static const openrac_fn_entry level_fns[] = {
        {0x001B0000u, fn(block_head), "head"},
        {0x001B0100u, fn(block_tail), "tail"},
        {0x001B0200u, fn(block_next), "next"},
    };
    openrac_guest_register(OPENRAC_OVERLAY_EXE, exe_fns, 3);
    openrac_guest_register(10, level_fns, 3);
    openrac_guest_set_relocation(
        0x00140000u, 0x00170000u, 0, exe.data(), 0x0010C000u, static_cast<std::uint32_t>(exe.size())
    );
    openrac_guest_set_overlay(10);
    CHECK(OPENRAC_DATA(0x00150000u) == 0x00160000u);
    CHECK(OPENRAC_DATA(0x00150800u) == 0x00160800u);  // between two pairs of +0x10000
    CHECK(OPENRAC_DATA(0x00151800u) == 0x00151800u);  // between +0x10000 and +0x10100: kept
    CHECK(OPENRAC_DATA(0x00152000u) == 0x00162100u);
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
    openrac_guest_set_relocation(0, 0, 0, exe.data(), 0, 0);
}

// A stand-in for the title's card menu function.
int card_prompt(int a) {
    return a;
}

// A level function the executable also carries (rac1 PAL v1 and NTSC-J: the title's card menu runs
// level 0's code at its boot place). With no level loaded, its level data is the executable's.
void test_level_data_in_the_executable() {
    // Level 0's program: the prompt at 0x1E0000 forms 0x1B9E70, its menu.
    const std::uint32_t level0[] = {0x3C04001Cu, 0x24849E70u, 0x03E00008u, 0};
    // The executable's copy at 0x12F000 forms 0x1D5D70, the executable's menu.
    const std::uint32_t copy[] = {0x3C04001Du, 0x24845D70u, 0x03E00008u, 0};

    std::memcpy(G(0x0012F000u), copy, sizeof copy);
    const auto fn = reinterpret_cast<openrac_host_fn>(card_prompt);
    static const openrac_fn_entry exe_fns[] = {{0x0012F000u, fn, "prompt"}};
    static const openrac_fn_entry level_fns[] = {{0x001E0000u, fn, "prompt"}};

    openrac_guest_register(OPENRAC_OVERLAY_EXE, exe_fns, 1);
    openrac_guest_register(0, level_fns, 1);
    openrac_guest_add_level_program(
        0, 0x001E0000u, reinterpret_cast<const std::uint8_t*>(level0), sizeof level0
    );
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
    CHECK(OPENRAC_LDATA(0, 0x001B9E70u) == 0x001D5D70u);
    CHECK(OPENRAC_LDATA(0, 0x001B9F44u) == 0x001D5E44u);  // a field of it
    CHECK(OPENRAC_LCODE(0, 0x001E0000u) == 0x0012F000u);
    openrac_guest_set_overlay(0);
    CHECK(OPENRAC_LDATA(0, 0x001B9E70u) == 0x001B9E70u);  // its own level: as written
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
    openrac_guest_clear_level_programs();
}

// A stand-in for the particle loop whose end pointer is relocated.
int particle_loop(int a) {
    return a;
}

// A stand-in for the debris spawner, whose slots come after the particle records.
int debris_spawn(int a) {
    return a;
}

// A loop's end pointer (base + the block's size) is the next block's address in the executable, but
// a level can put other data between the two (Going Commando: the particle records' end,
// 0x00232760, is the debris slots in the executable and the fade list in Oozla, whose debris slots
// come 0xA00 later). The function that names the next block by its own lui and low half decides
// where it went, though the loop comes first (openrac_guest_set_level_range: Going Commando's
// rules).
void test_relocation_end_pointer_gives_way() {
    const auto words = [](gaddr at, std::initializer_list<std::uint32_t> w) {
        std::memcpy(G(at), w.begin(), w.size() * 4);
    };
    // Executable: the loop at 0x108000 (lui $s0; addiu $s0; addiu $s1, $s0, 0x100: the end) and the
    // spawner at 0x108100, naming 0x150100 itself.
    std::vector<std::uint8_t> exe(0x200, 0);
    const std::uint32_t loop[] = {0x3C100015u, 0x26100000u, 0x26110100u, 0x03E00008u, 0};
    const std::uint32_t spawn[] = {0x3C040015u, 0x24840100u, 0x03E00008u, 0};

    std::memcpy(exe.data(), loop, sizeof loop);
    std::memcpy(exe.data() + 0x100, spawn, sizeof spawn);
    // The level: the records at 0x160000 to 0x160100, another block, the debris at 0x160200.
    words(0x00190000u, {0x3C100016u, 0x26100000u, 0x26110100u, 0x03E00008u, 0});
    words(0x00190100u, {0x3C040016u, 0x24840200u, 0x03E00008u, 0});
    const auto fn = [](auto f) {
        return reinterpret_cast<openrac_host_fn>(f);
    };
    static const openrac_fn_entry exe_fns[] = {
        {0x00108000u, fn(particle_loop), "loop"},
        {0x00108100u, fn(debris_spawn), "spawn"},
    };
    static const openrac_fn_entry level_fns[] = {
        {0x00190000u, fn(particle_loop), "loop"},
        {0x00190100u, fn(debris_spawn), "spawn"},
    };
    openrac_guest_register(OPENRAC_OVERLAY_EXE, exe_fns, 2);
    openrac_guest_register(8, level_fns, 2);
    openrac_guest_set_relocation(
        0x00140000u, 0x00170000u, 0, exe.data(), 0x00108000u, static_cast<std::uint32_t>(exe.size())
    );
    openrac_guest_set_level_range(0x00140000u, 0x00170000u);
    openrac_guest_set_overlay(8);
    CHECK(OPENRAC_DATA(0x00150000u) == 0x00160000u);
    CHECK(OPENRAC_DATA(0x00150100u) == 0x00160200u);  // not the loop's end, 0x00160100
    CHECK(OPENRAC_DATA(0x00150104u) == 0x00160204u);  // a field of it, from the same pair
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
    openrac_guest_set_relocation(0, 0, 0, exe.data(), 0, 0);
}

// A stand-in for the frame draw, which calls a sky.
int frame_draw(int a) {
    return a;
}

// A stand-in for the title's sky, which the executable's frame draw calls.
int title_sky(int a) {
    return a;
}

// A stand-in for a level's sky, which the level's copy of the frame draw calls.
int level_sky(int a) {
    return a;
}

// A level's copy of a function can call its own routine where the executable's calls another (rac1:
// the frame draw calls the title's sky in the executable, each level's sky in that level's copy).
// openrac_level_call finds it from the copy's own call.
void test_level_call_follows_the_copy() {
    // Executable: the draw at 0x10A000 calls the title's sky at 0x10A100.
    std::vector<std::uint8_t> exe(0x200, 0);
    const std::uint32_t draw[] = {0x0C042840u, 0, 0x03E00008u, 0};

    std::memcpy(exe.data(), draw, sizeof draw);
    // Level 9: the draw's copy at 0x1A0000 calls the level's sky at 0x1A0200.
    const std::uint32_t copy[] = {0x0C068080u, 0, 0x03E00008u, 0};

    std::memcpy(G(0x001A0000u), copy, sizeof copy);
    const auto fn = [](auto f) {
        return reinterpret_cast<openrac_host_fn>(f);
    };
    static const openrac_fn_entry exe_fns[] = {
        {0x0010A000u, fn(frame_draw), "draw"},
        {0x0010A100u, fn(title_sky), "title_sky"},
    };
    static const openrac_fn_entry level_fns[] = {
        {0x001A0000u, fn(frame_draw), "draw"},
        {0x001A0200u, fn(level_sky), "level_sky"},
    };
    openrac_guest_register(OPENRAC_OVERLAY_EXE, exe_fns, 2);
    openrac_guest_register(9, level_fns, 2);
    openrac_guest_set_relocation(
        0x00140000u, 0x00170000u, 0, exe.data(), 0x0010A000u, static_cast<std::uint32_t>(exe.size())
    );
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
    CHECK(openrac_level_call(0x0010A000u, 0x10u, 0x0010A100u) == 0x0010A100u);
    openrac_guest_set_overlay(9);
    CHECK(openrac_level_call(0x0010A000u, 0x10u, 0x0010A100u) == 0x001A0200u);
    CHECK(openrac_guest_function(0x001A0200u) == fn(level_sky));
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
    openrac_guest_set_relocation(0, 0, 0, exe.data(), 0, 0);
}

// Writes `v` little-endian at `at` of `f`.
void put32(std::vector<std::uint8_t>& f, std::size_t at, std::uint32_t v) {
    // One byte at a time, low byte first.
    for (int i = 0; i < 4; i++) {
        f[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
    }
}

// Writes the 16-bit `v` little-endian at `at` of `f`.
void put16(std::vector<std::uint8_t>& f, std::size_t at, std::uint16_t v) {
    f[at] = static_cast<std::uint8_t>(v);
    f[at + 1] = static_cast<std::uint8_t>(v >> 8);
}

// A minimal executable: one segment of 8 bytes of data and 8 of .bss.
std::vector<std::uint8_t> tiny_elf() {
    std::vector<std::uint8_t> f(0x80, 0);

    std::memcpy(
        f.data(),
        "\x7f"
        "ELF",
        4
    );
    f[4] = 1;  // 32-bit
    f[5] = 1;  // little-endian
    f[6] = 1;
    put16(f, 16, 2);  // executable
    put16(f, 18, 8);  // MIPS
    put32(f, 24, 0x00100008);
    put32(f, 28, 0x34);  // program headers
    put16(f, 42, 32);
    put16(f, 44, 1);
    const std::size_t ph = 0x34;

    put32(f, ph + 0, 1);         // PT_LOAD
    put32(f, ph + 4, 0x60);      // offset
    put32(f, ph + 8, 0x200000);  // address
    put32(f, ph + 16, 8);        // file size
    put32(f, ph + 20, 16);       // memory size
    put32(f, ph + 24, 6);

    // The segment's 8 data bytes are 0xA0 to 0xA7, so the load shows where each went.
    for (int i = 0; i < 8; i++) {
        f[0x60 + i] = static_cast<std::uint8_t>(0xA0 + i);
    }

    return f;
}

// Checks that the ELF reader and loader take a MIPS program, zero its .bss and refuse a bad one.
void test_elf() {
    const std::vector<std::uint8_t> f = tiny_elf();
    ElfImage image;
    std::string reason;

    CHECK(openrac::runtime::read_elf(f, &image, &reason));
    CHECK(image.entry == 0x00100008);
    CHECK(image.segments.size() == 1);
    std::memset(G(0x200000), 0xFF, 16);
    CHECK(openrac::runtime::load_elf(f, image, &reason));
    CHECK(GREF(std::uint8_t, 0x200000) == 0xA0);
    CHECK(GREF(std::uint8_t, 0x200007) == 0xA7);
    CHECK(GREF(std::uint8_t, 0x200008) == 0);  // .bss zeroed
    CHECK(GREF(std::uint8_t, 0x20000F) == 0);

    // The image as loaded comes back over what a program wrote since, only inside the range asked.
    std::memset(G(0x200000), 0x55, 16);
    CHECK(openrac_guest_restore_executable(0x200004, 0x200100) == 12);
    CHECK(GREF(std::uint8_t, 0x200003) == 0x55);
    CHECK(GREF(std::uint8_t, 0x200004) == 0xA4);
    CHECK(GREF(std::uint8_t, 0x200007) == 0xA7);
    CHECK(GREF(std::uint8_t, 0x20000F) == 0);
    CHECK(openrac_guest_restore_executable(0x300000, 0x300100) == 0);

    std::vector<std::uint8_t> bad = f;

    put16(bad, 18, 3);  // x86
    CHECK(!openrac::runtime::read_elf(bad, &image, &reason));
    CHECK(reason == "not a MIPS program");

    std::vector<std::uint8_t> outside = f;

    put32(outside, 0x34 + 8, 0x05000000);  // past the end of RAM
    CHECK(openrac::runtime::read_elf(outside, &image, &reason));
    CHECK(!openrac::runtime::load_elf(outside, image, &reason));
}

// Set by ask_caller after its call; volatile so the store stays after the call.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): ask_caller sets it.
volatile bool g_asked = false;

// A function of its own, so its caller is a frame above it; the store after the call keeps the
// call from being its last act, which would drop this frame (a tail call).
[[gnu::noinline]] void ask_caller(char* text, std::size_t size) {
    openrac_host_caller(0, text, size);
    g_asked = true;
}

// Checks that the reach report is replaced whole, and a failed write leaves what was there.
void test_reach_report_updates() {
    namespace fs = std::filesystem;

    const fs::path dir =
        fs::temp_directory_path()
        / ("openrac-reach-"
           + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const bool created = fs::create_directory(dir);

    CHECK(created);

    // The checks below need the folder.
    if (!created) {
        return;
    }

    const std::string path = (dir / "reach.json").string();

    const auto read = [&] {
        std::ifstream f(path);
        return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    };
    CHECK(openrac_guest_write_reach(path.c_str(), "runtime-test", 600) == 1);
    CHECK(read().find("\"frames\": 600") != std::string::npos);
    CHECK(openrac_guest_write_reach(path.c_str(), "runtime-test", 1200) == 1);
    CHECK(read().find("\"frames\": 1200") != std::string::npos);
    CHECK(!fs::exists(path + ".part"));

    // A failed replacement must leave the destination and its contents alone.
    const fs::path blocked = dir / "blocked";

    CHECK(fs::create_directory(blocked));
    std::ofstream(blocked / "keep.txt") << "keep";
    CHECK(openrac_guest_write_reach(blocked.string().c_str(), "runtime-test", 1800) == 0);
    CHECK(fs::is_regular_file(blocked / "keep.txt"));
    CHECK(
        openrac_guest_write_reach(
            (dir / "absent/reach.json").string().c_str(), "runtime-test", 2400
        )
        == 0
    );
    fs::remove_all(dir);
}

// Checks that the host names a function's caller, and a short or deep request overruns nothing.
void test_host_stack() {
    char text[160] = "";

    ask_caller(text, sizeof(text));
    CHECK(g_asked);
    CHECK(text[0] != '\0' && std::strcmp(text, "?") != 0);  // the host names who asked
#if defined(_WIN32)
    // On Windows the name is the module and the offset in it.
    CHECK(std::strstr(text, "runtime_test") != nullptr && std::strstr(text, "+0x") != nullptr);
#endif
    char small[4] = "abc";

    openrac_host_caller(
        64, small, sizeof(small)
    );  // deeper than it looks: no name, nothing overrun
    CHECK(std::strcmp(small, "?") == 0);
    openrac_host_caller(0, small, 0);  // no room: left alone
    CHECK(std::strcmp(small, "?") == 0);
}

// The game thread's floating point (docs/port/HARDWARE_SEMANTICS.md, item 1): toward zero, so
// the animation code's 12582912.0 takes the fraction off 1.5 as the EE does, and no denormals.
void test_ee_float_mode() {
    std::fenv_t saved;

    std::fegetenv(&saved);
    openrac_ee_float_mode(0, 0);
    const volatile float magic = 12582912.0f;
    const volatile float x = 1.5f;
    const volatile float one = 1.0f;
    const volatile float three = 3.0f;
    const float whole = (x + magic) - magic;

    CHECK(whole == 1.0f);  // 2.0 rounded to nearest: the animation ran backwards
    const float third = one / three;
    std::uint32_t bits = 0;

    std::memcpy(&bits, &third, 4);
    CHECK(bits == 0x3EAAAAAAu);          // 0x3EAAAAAB to nearest
    const volatile float tiny = 1e-39f;  // a denormal: zero to the EE
    const float product = tiny * one;
    const float sum = tiny + tiny;

    CHECK(product == 0.0f);
    CHECK(sum == 0.0f);
    std::fesetenv(&saved);
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

}  // namespace

// A stand-in for the function that uses $gp as a work register.
int gp_scratch(int a) {
    return a;
}

// A stand-in for the function that names the table by its address, gp - 0x10.
int gp_table(int a) {
    return a;
}

// Once a function writes $gp (rac2's func_00274D90 uses it as a work register), an access through
// it is no global: it must not pair gp - 0x10 with itself before the table's real pair.
void test_relocation_gp_as_work_register() {
    const auto words = [](gaddr at, std::initializer_list<std::uint32_t> w) {
        std::memcpy(G(at), w.begin(), w.size() * 4);
    };
    std::vector<std::uint8_t> exe(0x200, 0);
    // lw $a0, 0x10($gp); addu $gp, $v1, $t6; sq $zero, -0x10($gp); jr $ra
    const std::uint32_t scratch[] = {0x8F840010u, 0x006EE021u, 0x7F80FFF0u, 0x03E00008u, 0};
    // lui $a1, 0x15; addiu $a1, $a1, 0x7FF0 (gp - 0x10); jr $ra
    const std::uint32_t table[] = {0x3C050015u, 0x24A57FF0u, 0x03E00008u, 0};

    std::memcpy(exe.data(), scratch, sizeof scratch);
    std::memcpy(exe.data() + 0x100, table, sizeof table);
    words(0x001C0000u, {0x8F840020u, 0x006EE021u, 0x7F80FFF0u, 0x03E00008u, 0});
    words(0x001C0100u, {0x3C050015u, 0x24A57F80u, 0x03E00008u, 0});
    const auto fn = [](auto f) {
        return reinterpret_cast<openrac_host_fn>(f);
    };
    static const openrac_fn_entry exe_fns[] = {
        {0x0010D000u, fn(gp_scratch), "scratch"},
        {0x0010D100u, fn(gp_table), "table"},
    };
    static const openrac_fn_entry level_fns[] = {
        {0x001C0000u, fn(gp_scratch), "scratch"},
        {0x001C0100u, fn(gp_table), "table"},
    };
    openrac_guest_register(OPENRAC_OVERLAY_EXE, exe_fns, 2);
    openrac_guest_register(11, level_fns, 2);
    openrac_guest_set_relocation(
        0x00140000u,
        0x00170000u,
        0x00158000u,
        exe.data(),
        0x0010D000u,
        static_cast<std::uint32_t>(exe.size())
    );
    openrac_guest_set_overlay(11);
    CHECK(OPENRAC_DATA(0x00158010u) == 0x00158020u);  // read through $gp before the write
    CHECK(OPENRAC_DATA(0x00157FF0u) == 0x00157F80u);  // the table's own pair, not gp - 0x10's
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
    openrac_guest_set_relocation(0, 0, 0, exe.data(), 0, 0);
}

// Relocatable modules: what a shared function uses is where the table says in the module that is loaded, and an
// address of one module is found in another.
void test_module_places() {
    constexpr int kMenu = 0;
    constexpr int kFirst = 1;
    constexpr int kOther = 2;
    constexpr int kUnknown = 9;
    static constexpr gaddr kInFirst[] = {0x00D18010u, 0x00D000A0u, 0x00D20000u};
    static constexpr gaddr kInOther[] = {0x00C80140u, 0x00C80080u, 0u};
    static constexpr gaddr kInMenu[] = {0u, 0x00F000A0u, 0u};
    constexpr openrac_module_places kModules[] =
        {{kFirst, 0x00D00000u, kInFirst},
         {kOther, 0x00C80000u, kInOther},
         {kMenu, 0x00F00000u, kInMenu}};

    openrac_guest_set_module_places(kModules, std::size(kModules), std::size(kInFirst));
    CHECK(OPENRAC_PLACE(0) == 0x00D18010u);  // a row to read before a module is loaded
    CHECK(openrac_guest_module_base(kOther) == 0x00C80000u);
    CHECK(openrac_guest_module_base(kUnknown) == 0);

    openrac_guest_set_overlay(kOther);
    CHECK(OPENRAC_PLACE(0) == 0x00C80140u);
    CHECK(OPENRAC_PLACE(1) == 0x00C80080u);
    CHECK(OPENRAC_LDATA(kFirst, 0x00D18010u) == 0x00C80140u);
    CHECK(OPENRAC_LCODE(kMenu, 0x00F000A0u) == 0x00C80080u);
    CHECK(OPENRAC_LDATA(kOther, 0x00C81234u) == 0x00C81234u);  // the loaded module's own

    // The executable's code looks nothing up: the row stays the last module's.
    openrac_guest_set_overlay(OPENRAC_OVERLAY_EXE);
    CHECK(OPENRAC_PLACE(1) == 0x00C80080u);

    openrac_guest_set_module_places(nullptr, 0, 0);
    CHECK(openrac_guest_module_base(kOther) == 0);
}

int main() {
    Memory::create();
    test_ee_float_mode();
    test_memory_map();
    test_frames_and_strings();
    test_guest_allocation_generation();
    test_snapshots_keep_new_guest_allocations();
    test_cold_snapshot_rebinds_generated_static_sites();
    test_blocks_are_kept_by_name();
    test_blocks_refuse_what_does_not_fit();
    test_a_refused_block_says_why_once();
    test_functions();
    test_copied_calls_keep_register_banks();
    test_code_in_copy_jal();
    test_folded_address();
    test_relocation_with_folded_copies();
    test_port_function_past_ram();
    test_relocation_between_pairs();
    test_relocation_gp_as_work_register();
    test_level_data_in_the_executable();
    test_module_places();
    test_elf();
    test_reach_report_updates();
    test_host_stack();
    test_level_call_follows_the_copy();
    test_relocation_end_pointer_gives_way();  // last: it turns on Going Commando's pairing rules

    return openrac::test::result();
}
