// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Characterisation tests for game memory's mapping and snapshot restore (memory.h: Memory::create,
// which runs map_all, and Memory::restore_snapshot) and the executable reader (elf.h: read_elf).
// They reach every branch of those three functions that a test can reach and pin today's
// behaviour, so a refactor that splits them can show it changed nothing.
//
// The expected values are today's results: the bytes a restore leaves, the reasons read_elf gives.
// The ELF images are made by hand here, a few bytes each, laid out as the ELF format documents.
// map_all's fallbacks run in child processes (fork) under a resource limit that makes one step
// fail, before this process maps its own memory; those cases are Linux only.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#if defined(__linux__)
#include <fcntl.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "check.h"
#include "openrac/elf.h"
#include "openrac/guest.h"
#include "openrac/memory.h"

namespace {

using openrac::runtime::ElfImage;
using openrac::runtime::Memory;
using openrac::runtime::read_elf;

// Returns the word at game address `address`.
std::uint32_t word(gaddr address) {
    std::uint32_t value = 0;

    std::memcpy(&value, openrac_guest_base + address, sizeof(value));
    return value;
}

// Writes `value` to the word at game address `address`.
void set_word(gaddr address, std::uint32_t value) {
    std::memcpy(openrac_guest_base + address, &value, sizeof(value));
}

// ---- map_all ----

#if defined(__linux__)

// True when a sanitizer that reserves shadow memory is built in.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr bool kSanitized = true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
constexpr bool kSanitized = true;
#else
constexpr bool kSanitized = false;
#endif
#else
constexpr bool kSanitized = false;
#endif

// Runs `body` in a child process and returns its exit status, or -1 when it did not exit (a signal
// ended it). The child leaves with exit, so a coverage build writes its counts.
int run_child(int (*body)()) {
    // Buffered output is written first, so the child does not write it again.
    std::fflush(nullptr);

    const pid_t pid = fork();

    // The child runs the case, its warnings and crash report kept out of the test's output, and
    // leaves with its own count of failed checks.
    if (pid == 0) {
        const int quiet = open("/dev/null", O_WRONLY);

        dup2(quiet, STDERR_FILENO);
        close(quiet);
        std::exit(body());
    }

    int status = 0;

    // A failed fork or wait is a failed case.
    if (pid < 0 || waitpid(pid, &status, 0) != pid) {
        return -1;
    }

    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// Sets the soft limit `resource` to `soft` and returns the limit it had.
rlimit set_soft_limit(int resource, rlim_t soft) {
    rlimit old{};

    getrlimit(resource, &old);

    rlimit lowered = old;

    lowered.rlim_cur = soft;
    setrlimit(resource, &lowered);

    return old;
}

// Checks what Memory::create leaves when main RAM could not be aliased: no aliases, main RAM and
// the plain regions mapped, and the uncached view not. Returns the failed checks.
int check_ram_without_aliases() {
    const Memory& memory = Memory::create();

    CHECK(!memory.has_aliases());
    CHECK(memory.mapped(GUEST_RAM, GUEST_RAM_SIZE));
    CHECK(memory.mapped(GUEST_SCRATCHPAD, GUEST_SCRATCHPAD_SIZE));
    CHECK(memory.mapped(GUEST_PORT_WORLDS, GUEST_PORT_WORLDS_SIZE));
    CHECK(!memory.mapped(GUEST_RAM_UNCACHED, 4));
    set_word(0x0010'0000u, 0x1234'5678u);
    CHECK(word(0x0010'0000u) == 0x1234'5678u);

    return openrac::test::failures();
}

// Creates game memory with no file descriptor left for main RAM's shared object. Returns the
// failed checks.
int create_without_a_descriptor() {
    // The lowest free descriptor is the one open gives; a limit of it leaves none free.
    const int lowest = open("/dev/null", O_RDONLY);

    close(lowest);

    const rlimit old = set_soft_limit(RLIMIT_NOFILE, static_cast<rlim_t>(lowest));
    const int failed = check_ram_without_aliases();

    setrlimit(RLIMIT_NOFILE, &old);
    return failed;
}

// Creates game memory where main RAM's shared object cannot be sized: a file size limit of 1 MB
// makes ftruncate fail (and raise SIGXFSZ, ignored here). Returns the failed checks.
int create_without_sizing_the_ram_object() {
    signal(SIGXFSZ, SIG_IGN);

    const rlimit old = set_soft_limit(RLIMIT_FSIZE, 0x10'0000u);
    const int failed = check_ram_without_aliases();

    setrlimit(RLIMIT_FSIZE, &old);
    return failed;
}

// Creates game memory with too little address space left for the 4 GB reservation: the process's
// size now and 512 MB more. Ends the program with status 1 (log::fatal).
int create_without_address_space() {
    long pages = 0;
    std::ifstream statm("/proc/self/statm");

    // The first field of statm is the process's size in pages.
    if (!(statm >> pages)) {
        return 2;
    }

    const rlim_t size = static_cast<rlim_t>(pages) * static_cast<rlim_t>(sysconf(_SC_PAGESIZE));

    set_soft_limit(RLIMIT_AS, size + 0x2000'0000u);
    Memory::create();
    return 3;
}

// When main RAM's shared object cannot be made, main RAM is private pages at its cached view only.
void test_ram_falls_back_without_a_descriptor() {
    CHECK(run_child(create_without_a_descriptor) == 0);
}

// When main RAM's shared object cannot be sized, it is closed and main RAM is private pages.
void test_ram_falls_back_when_the_object_cannot_be_sized() {
    CHECK(run_child(create_without_sizing_the_ram_object) == 0);
}

// Without 4 GB of address space game memory cannot be had, and the program ends with status 1.
void test_no_reservation_ends_the_program() {
    // A sanitizer's shadow memory needs address space of its own: the limit would stop it first.
    if (kSanitized) {
        return;
    }

    CHECK(run_child(create_without_address_space) == 1);
}

#endif

// ---- restore_snapshot ----

// A RAM word the restore tests write, away from anything else.
constexpr gaddr kRamWord = 0x0012'3450u;

// Returns this process's allocation state.
openrac_guest_allocation_state allocation_state() {
    openrac_guest_allocation_state state{};

    openrac_guest_get_allocation_state(&state);
    return state;
}

// Returns true when each of the `count` bytes at game address `address` is `value`.
bool all_bytes(gaddr address, unsigned count, std::uint8_t value) {
    const auto* p = openrac_guest_base + address;

    // Byte by byte, so any one that differs shows.
    for (unsigned i = 0; i < count; i++) {
        // One byte off is enough.
        if (p[i] != value) {
            return false;
        }
    }

    return true;
}

// A buffer of any size but snapshot_size() is refused, and game memory is left as it was.
void test_restore_refuses_a_buffer_of_the_wrong_size() {
    Memory& memory = Memory::get();
    const std::vector<std::uint8_t> small(Memory::snapshot_size() - 1, 0xEE);
    const std::vector<std::uint8_t> large(Memory::snapshot_size() + 1, 0xEE);

    set_word(kRamWord, 0x0BAD'F00Du);
    CHECK(!memory.restore_snapshot(small, allocation_state()));
    CHECK(!memory.restore_snapshot(large, allocation_state()));
    CHECK(word(kRamWord) == 0x0BAD'F00Du);
}

// A snapshot's allocation state with an end outside its region, or statics past the static
// sites' start, is refused, and game memory is left as it was.
void test_restore_refuses_a_bad_allocation_state() {
    Memory& memory = Memory::get();
    const std::vector<std::uint8_t> snapshot(Memory::snapshot_size(), 0xEE);
    const openrac_guest_allocation_state good = allocation_state();
    openrac_guest_allocation_state bad[7] = {good, good, good, good, good, good, good};

    bad[0].strings_end = GUEST_STRINGS - 1;
    bad[1].strings_end = GUEST_STRINGS + GUEST_STRINGS_SIZE + 1;
    bad[2].statics_end = GUEST_STATICS - 1;
    bad[3].statics_end = good.static_sites_begin + 16;
    bad[4].static_sites_begin = GUEST_STATICS + GUEST_STATICS_SIZE + 16;
    bad[5].blocks_end = GUEST_MOD_BLOCKS - 1;
    bad[6].blocks_end = GUEST_MOD_BLOCKS + GUEST_MOD_BLOCKS_SIZE + 1;
    set_word(kRamWord, 0x0BAD'F00Du);

    // Each bad state on its own.
    for (const openrac_guest_allocation_state& state : bad) {
        CHECK(!memory.restore_snapshot(snapshot, state));
    }

    CHECK(word(kRamWord) == 0x0BAD'F00Du);
}

// The strings, statics and mods' blocks this process allocated since the snapshot keep their
// contents; the static sites it added since are zeroed; the rest comes from the snapshot.
void test_restore_keeps_allocations_newer_than_the_snapshot() {
    Memory& memory = Memory::get();
    const openrac_guest_allocation_state saved = allocation_state();
    std::vector<std::uint8_t> snapshot(Memory::snapshot_size());

    set_word(kRamWord, 0xAABB'CCDDu);
    CHECK(memory.save_snapshot(snapshot));
    set_word(kRamWord, 0xDEAD'BEEFu);

    // Newer than the snapshot: a string, a static, a static site and a mod's block, each filled.
    static constexpr char kText[] = "memory-elf-newer-string";
    const gaddr string = openrac_guest_string(kText, sizeof(kText));
    const gaddr block = openrac_guest_static(24);
    int fresh = 0;
    const gaddr site = openrac_guest_static_site(32, 0x5EED'0001'0000'0001ull, &fresh);

    std::memset(G(block), 0x5A, 24);
    const gaddr mod_block = openrac_guest_block("mod", "newer", 40, 16);

    std::memset(G(site), 0x6B, 32);
    std::memset(G(mod_block), 0x7C, 40);
    CHECK(fresh == 1 && site < saved.static_sites_begin);

    const openrac_guest_allocation_state now = allocation_state();

    CHECK(memory.restore_snapshot(snapshot, saved));
    CHECK(word(kRamWord) == 0xAABB'CCDDu);
    CHECK(std::strcmp(reinterpret_cast<const char*>(openrac_guest_base + string), kText) == 0);
    CHECK(all_bytes(block, 24, 0x5A));
    CHECK(all_bytes(mod_block, 40, 0x7C));
    CHECK(all_bytes(now.static_sites_begin, saved.static_sites_begin - now.static_sites_begin, 0));
    CHECK(allocation_state().strings_end == now.strings_end);
}

// A snapshot whose state reaches past this process's ends (more strings and statics, more static
// sites below) restores that space from the snapshot, with no tail kept.
void test_restore_takes_space_the_snapshot_allocated() {
    Memory& memory = Memory::get();
    const openrac_guest_allocation_state now = allocation_state();
    openrac_guest_allocation_state larger = now;

    larger.strings_end = now.strings_end + 32;
    larger.statics_end = now.statics_end + 32;
    larger.static_sites_begin = now.static_sites_begin - 32;

    std::vector<std::uint8_t> snapshot(Memory::snapshot_size());
    const gaddr spaces[] = {now.strings_end, now.statics_end, larger.static_sites_begin};

    // The snapshot's bytes in the three spaces.
    for (const gaddr at : spaces) {
        std::memset(G(at), 0x3C, 32);
    }

    CHECK(memory.save_snapshot(snapshot));

    // Other bytes over the spaces, which the restore replaces.
    for (const gaddr at : spaces) {
        std::memset(G(at), 0x99, 32);
    }

    CHECK(memory.restore_snapshot(snapshot, larger));

    // Each space holds the snapshot's bytes.
    for (const gaddr at : spaces) {
        CHECK(all_bytes(at, 32, 0x3C));
    }
}

// ---- read_elf ----

// Writes the little-endian word `v` at `at` of `f`.
void put32(std::vector<std::uint8_t>& f, std::size_t at, std::uint32_t v) {
    // Lowest byte first.
    for (int i = 0; i < 4; i++) {
        f[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
    }
}

// Writes the little-endian halfword `v` at `at` of `f`.
void put16(std::vector<std::uint8_t>& f, std::size_t at, std::uint16_t v) {
    f[at] = static_cast<std::uint8_t>(v);
    f[at + 1] = static_cast<std::uint8_t>(v >> 8);
}

// The ELF header's fields and a program header's, by offset (documented).
constexpr std::size_t kClass = 4, kOrder = 5, kMachine = 18, kEntry = 24, kPhoff = 28;
constexpr std::size_t kPhentsize = 42, kPhnum = 44;
constexpr std::size_t kPhOffset = 4, kPhAddress = 8, kPhFileSize = 16, kPhMemorySize = 20;
// The program header table's offset in the test image, and each header's size (documented).
constexpr std::size_t kTable = 0x34, kEntrySize = 32;

// Returns an executable of 0xA0 bytes with three program headers: a loadable one (8 bytes of data,
// 8 of .bss, at 0x200000), a note, and a loadable one (8 bytes at 0x210000).
std::vector<std::uint8_t> two_segment_elf() {
    std::vector<std::uint8_t> f(0xA0, 0);

    // The magic, 32-bit, little-endian, version 1, an executable for MIPS (8) (documented).
    std::memcpy(
        f.data(),
        "\x7F"
        "ELF",
        4
    );
    f[kClass] = 1;
    f[kOrder] = 1;
    f[6] = 1;
    put16(f, 16, 2);
    put16(f, kMachine, 8);
    put32(f, kEntry, 0x0020'0000u);
    put32(f, kPhoff, kTable);
    put16(f, kPhentsize, kEntrySize);
    put16(f, kPhnum, 3);

    // The headers: PT_LOAD (1), PT_NOTE (4), PT_LOAD, with flags R+X (5) and R+W (6).
    const std::size_t first = kTable;
    const std::size_t note = kTable + kEntrySize;
    const std::size_t last = kTable + 2 * kEntrySize;

    put32(f, first, 1);
    put32(f, first + kPhOffset, 0x80);
    put32(f, first + kPhAddress, 0x0020'0000u);
    put32(f, first + kPhFileSize, 8);
    put32(f, first + kPhMemorySize, 16);
    put32(f, first + 24, 5);
    put32(f, note, 4);
    put32(f, last, 1);
    put32(f, last + kPhOffset, 0x88);
    put32(f, last + kPhAddress, 0x0021'0000u);
    put32(f, last + kPhFileSize, 8);
    put32(f, last + kPhMemorySize, 8);
    put32(f, last + 24, 6);
    return f;
}

// Returns read_elf's reason for refusing `f`, or "read" when it reads it.
std::string refusal(const std::vector<std::uint8_t>& f) {
    ElfImage image;
    std::string reason;

    return read_elf(f, &image, &reason) ? "read" : reason;
}

// A good executable gives its entry and its loadable segments in the file's order, skipping the
// other headers, and leaves the reason alone.
void test_elf_reads_loadable_segments() {
    ElfImage image;
    std::string reason = "untouched";

    image.segments.push_back({1, 2, 3, 4});
    CHECK(read_elf(two_segment_elf(), &image, &reason));
    CHECK(reason == "untouched" && image.entry == 0x0020'0000u);
    CHECK(image.segments.size() == 2);
    CHECK(image.segments[0].address == 0x0020'0000u && image.segments[0].file_size == 8);
    CHECK(image.segments[0].memory_size == 16 && image.segments[0].flags == 5);
    CHECK(image.segments[1].address == 0x0021'0000u && image.segments[1].file_size == 8);
    CHECK(image.segments[1].memory_size == 8 && image.segments[1].flags == 6);
}

// A file shorter than a header, without the magic, of another class or byte order, or for another
// machine is refused with its reason.
void test_elf_refuses_another_kind_of_file() {
    std::vector<std::uint8_t> f = two_segment_elf();

    f.resize(51);
    CHECK(refusal(f) == "not an ELF file");
    f = two_segment_elf();
    f[3] = 'X';
    CHECK(refusal(f) == "not an ELF file");
    f = two_segment_elf();
    f[kClass] = 2;
    CHECK(refusal(f) == "not a 32-bit little-endian ELF file");
    f = two_segment_elf();
    f[kOrder] = 2;
    CHECK(refusal(f) == "not a 32-bit little-endian ELF file");
    f = two_segment_elf();
    put16(f, kMachine, 3);
    CHECK(refusal(f) == "not a MIPS program");
}

// Program headers smaller than 32 bytes, or a table past the end of the file, are refused.
void test_elf_refuses_a_bad_header_table() {
    std::vector<std::uint8_t> f = two_segment_elf();

    put16(f, kPhentsize, kEntrySize - 1);
    CHECK(refusal(f) == "its program headers run past the end of the file");
    f = two_segment_elf();
    put16(f, kPhnum, 4);
    CHECK(refusal(f) == "its program headers run past the end of the file");
}

// A segment whose bytes run past the file (an offset near 4 GB does not wrap), or with more file
// bytes than memory, is refused by its header's index; the segments before it stay in the image.
void test_elf_refuses_a_bad_segment() {
    std::vector<std::uint8_t> f = two_segment_elf();
    ElfImage image;
    std::string reason;

    put32(f, kTable + 2 * kEntrySize + kPhOffset, 0xFFFF'FFFFu);
    CHECK(!read_elf(f, &image, &reason));
    CHECK(reason == "segment 2 runs past the end of the file" && image.segments.size() == 1);
    CHECK(image.entry == 0x0020'0000u);

    // Nine bytes from the file into eight of memory.
    f = two_segment_elf();
    put32(f, kTable + kPhFileSize, 9);
    put32(f, kTable + kPhMemorySize, 8);
    CHECK(refusal(f) == "segment 0 runs past the end of the file");
}

// An executable with no loadable segment is refused, whether its headers are all of other types
// or it has none.
void test_elf_refuses_nothing_to_load() {
    std::vector<std::uint8_t> f = two_segment_elf();

    put32(f, kTable, 6);
    put32(f, kTable + 2 * kEntrySize, 0x7000'0000u);
    CHECK(refusal(f) == "no loadable segments");
    f = two_segment_elf();
    put16(f, kPhnum, 0);
    CHECK(refusal(f) == "no loadable segments");
}

}  // namespace

// Runs the tests in the order they are written, after game memory is created once.
int main() {
#if defined(__linux__)
    // These run first: each child creates game memory itself, which this process has not yet.
    test_ram_falls_back_without_a_descriptor();
    test_ram_falls_back_when_the_object_cannot_be_sized();
    test_no_reservation_ends_the_program();
#endif
    Memory::create();
    test_restore_refuses_a_buffer_of_the_wrong_size();
    test_restore_refuses_a_bad_allocation_state();
    test_restore_keeps_allocations_newer_than_the_snapshot();
    test_restore_takes_space_the_snapshot_allocated();
    test_elf_reads_loadable_segments();
    test_elf_refuses_another_kind_of_file();
    test_elf_refuses_a_bad_header_table();
    test_elf_refuses_a_bad_segment();
    test_elf_refuses_nothing_to_load();
    return openrac::test::result();
}
