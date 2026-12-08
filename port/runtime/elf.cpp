// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The executable's reader and loader that openrac/elf.h declares, and guest.h's
// openrac_guest_restore_executable, which copies the loaded segments back over game memory. It
// reads only what a PS2 executable needs: a 32-bit little-endian MIPS ELF's entry point and its
// loadable segments; sections and symbols are left out.
//
// Sources for the (documented) facts: the ELF specification of the System V ABI (the file header,
// the program header and their offsets).

#include "openrac/elf.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <fstream>

#include "openrac/memory.h"

namespace openrac::runtime {
namespace {

// Returns the little-endian 16-bit value at byte `at` of `f`. The caller checks the bounds.
std::uint16_t u16(const std::vector<std::uint8_t>& f, std::size_t at) {
    return static_cast<std::uint16_t>(f[at] | f[at + 1] << 8);
}

// Returns the little-endian 32-bit value at byte `at` of `f`. The caller checks the bounds.
std::uint32_t u32(const std::vector<std::uint8_t>& f, std::size_t at) {
    return static_cast<std::uint32_t>(f[at]) | static_cast<std::uint32_t>(f[at + 1]) << 8
           | static_cast<std::uint32_t>(f[at + 2]) << 16
           | static_cast<std::uint32_t>(f[at + 3]) << 24;
}

// A program header's type for a segment to load (PT_LOAD), and the file header's machine for MIPS
// (EM_MIPS) (documented).
constexpr std::uint32_t kPtLoad = 1;
constexpr std::uint16_t kMachineMips = 8;

// A segment as load_elf placed it, for openrac_guest_restore_executable. Owns a copy of its bytes.
struct Loaded {
    gaddr address;                    // Where the segment starts in game memory.
    std::vector<std::uint8_t> bytes;  // Its bytes as loaded, the zeroed rest included.
};

// The segments of the executable loaded last, replaced by each load_elf and read by
// openrac_guest_restore_executable. No lock guards it.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): read by openrac_guest_restore_executable, a C entry point that carries no pointer (11.4)
std::vector<Loaded> g_loaded;

// Where the program headers are, as the file header gives them: the table's offset in the file, the
// size of one header and their count.
struct HeaderTable {
    std::uint32_t offset;      // e_phoff: where the first header starts in the file.
    std::uint16_t entry_size;  // e_phentsize: the bytes of one header.
    std::uint16_t count;       // e_phnum: how many headers there are.
};

// Returns the program header table that `file`'s file header describes: the words at 28, 42 and 44
// (documented). The caller checks the bounds.
HeaderTable header_table(const std::vector<std::uint8_t>& file) {
    return {u32(file, 28), u16(file, 42), u16(file, 44)};
}

// Returns whether `file` starts with the file header of a 32-bit little-endian MIPS ELF; false with
// `reason` set when it does not.
bool check_header(const std::vector<std::uint8_t>& file, std::string* reason) {
    // A 32-bit file header is 52 bytes and starts with the magic 0x7f "ELF" (documented).
    if (file.size() < 52
        || std::memcmp(
               file.data(),
               "\x7f"
               "ELF",
               4
           ) != 0) {
        *reason = "not an ELF file";
        return false;
    }

    // Bytes 4 and 5 are the class and the byte order; 1 and 1 are 32-bit and little-endian
    // (documented).
    if (file[4] != 1 || file[5] != 1) {
        *reason = "not a 32-bit little-endian ELF file";
        return false;
    }

    // The machine is at byte 18 (documented).
    if (u16(file, 18) != kMachineMips) {
        *reason = "not a MIPS program";
        return false;
    }

    return true;
}

// Appends to `segments` the loadable segments of `file`'s program headers in `table`, in the
// file's order. False with `reason` set when one runs past the end of the file. The caller checks
// the table fits in the file.
bool read_segments(
    const std::vector<std::uint8_t>& file,
    const HeaderTable& table,
    std::vector<ElfSegment>& segments,
    std::string* reason
) {
    // Each program header in turn; only the loadable ones are kept, in the file's order.
    for (std::uint16_t i = 0; i < table.count; i++) {
        const std::size_t at = table.offset + static_cast<std::size_t>(i) * table.entry_size;

        // The header's type is its first word; other types (notes, the MIPS ones) load nothing.
        if (u32(file, at) != kPtLoad) {
            continue;
        }

        // A program header's offset, address, file size, memory size and flags are the words at
        // 4, 8, 16, 20 and 24 (documented).
        const std::uint32_t offset = u32(file, at + 4);

        const ElfSegment seg{
            u32(file, at + 8), u32(file, at + 16), u32(file, at + 20), u32(file, at + 24)
        };

        // The bytes to copy have to be in the file, and memory has room for at least them.
        if (static_cast<std::uint64_t>(offset) + seg.file_size > file.size()
            || seg.file_size > seg.memory_size) {
            *reason = std::format("segment {} runs past the end of the file", i);
            return false;
        }

        segments.push_back(seg);
    }

    return true;
}

}  // namespace

bool read_elf(const std::vector<std::uint8_t>& file, ElfImage* image, std::string* reason) {
    // A file that is not a MIPS executable has nothing to read.
    if (!check_header(file, reason)) {
        return false;
    }

    // The file header's entry point, and its program headers' offset, size and count (documented).
    image->entry = u32(file, 24);
    const HeaderTable table = header_table(file);

    // A 32-bit program header is 32 bytes (documented); the table has to fit in the file.
    if (table.entry_size < 32
        || table.offset + static_cast<std::uint64_t>(table.entry_size) * table.count
               > file.size()) {
        *reason = "its program headers run past the end of the file";
        return false;
    }

    image->segments.clear();

    // A segment that runs past the end of the file makes the whole file unreadable.
    if (!read_segments(file, table, image->segments, reason)) {
        return false;
    }

    // An executable with nothing to load has no program.
    if (image->segments.empty()) {
        *reason = "no loadable segments";
        return false;
    }

    return true;
}

bool load_elf(const std::vector<std::uint8_t>& file, const ElfImage& image, std::string* reason) {
    Memory& memory = Memory::get();
    const HeaderTable table = header_table(file);
    std::size_t loaded = 0;
    std::vector<Loaded> placed;

    // Walks the program headers again, as read_elf did, to pair each loadable one with its segment
    // and find its offset in the file.
    for (std::uint16_t i = 0; i < table.count && loaded < image.segments.size(); i++) {
        const std::size_t at = table.offset + static_cast<std::size_t>(i) * table.entry_size;

        // The same test as read_elf's, so the pairs line up.
        if (u32(file, at) != kPtLoad) {
            continue;
        }

        const ElfSegment& seg = image.segments[loaded++];

        // A segment has to lie wholly in memory the reservation backs.
        if (!memory.mapped(seg.address, seg.memory_size)) {
            *reason = std::format(
                "segment at {:#x} ({:#x} bytes) is outside game memory",
                seg.address,
                seg.memory_size
            );
            return false;
        }

        auto dst = memory.bytes(seg.address, seg.memory_size);

        // The file's bytes, then zeros for the rest (.bss), then a copy kept for the restore.
        std::memcpy(dst.data(), file.data() + u32(file, at + 4), seg.file_size);
        std::memset(dst.data() + seg.file_size, 0, seg.memory_size - seg.file_size);
        placed.push_back(Loaded{seg.address, std::vector<std::uint8_t>(dst.begin(), dst.end())});
    }

    // Kept only once every segment is in, so a failed load leaves the last good one.
    g_loaded = std::move(placed);

    return true;
}

bool read_file(const std::filesystem::path& path, std::vector<std::uint8_t>* out) {
    std::ifstream in(path, std::ios::binary);

    // A file that cannot be opened has nothing to read.
    if (!in) {
        return false;
    }

    // The size is where the end is; the buffer takes it all before the one read.
    in.seekg(0, std::ios::end);
    const auto size = in.tellg();

    in.seekg(0, std::ios::beg);
    out->resize(static_cast<std::size_t>(size));

    return static_cast<bool>(in.read(reinterpret_cast<char*>(out->data()), size));
}

}  // namespace openrac::runtime

extern "C" uint32_t openrac_guest_restore_executable(gaddr low, gaddr high) {
    using openrac::runtime::Memory;
    std::uint32_t restored = 0;

    // Each loaded segment gives back the part of it inside [low, high).
    for (const auto& seg : openrac::runtime::g_loaded) {
        const gaddr end = seg.address + static_cast<gaddr>(seg.bytes.size());
        const gaddr from = std::max(low, seg.address);
        const gaddr to = std::min(high, end);

        // The segment lies wholly outside the range.
        if (from >= to) {
            continue;
        }

        auto dst = Memory::get().bytes(from, to - from);

        std::memcpy(dst.data(), seg.bytes.data() + (from - seg.address), to - from);
        restored += to - from;
    }

    return restored;
}
