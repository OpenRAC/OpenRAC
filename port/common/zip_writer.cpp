// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The zip writer of zip_writer.h: the CRC-32, and the local headers, central directory and its end
// record laid out byte by byte. Sources: PKWARE's APPNOTE.TXT, the zip format's description.

#include "common/zip_writer.h"

#include <array>
#include <fstream>

namespace openrac::zip_writer {

namespace {

// The CRC-32 of each byte value, built at compile time from the reflected IEEE polynomial
// 0xEDB88320 (documented), for crc32() to work a byte at a time.
constexpr std::array<std::uint32_t, 256> kCrcTable = [] {
    std::array<std::uint32_t, 256> table{};

    // One entry for each of the 256 byte values.
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t c = i;

        // One step of the polynomial division for each of the byte's 8 bits, lowest first.
        for (int k = 0; k < 8; ++k) {
            // A set low bit means the polynomial divides in at this step.
            c = (c & 1u) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        }

        table[i] = c;
    }

    return table;
}();

// Appends the low 16 bits of `value` to `out`, little-endian as zip stores every number.
void put16(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value));
    out.push_back(static_cast<std::uint8_t>(value >> 8));
}

// Appends `value` to `out` as 32 bits, little-endian.
void put32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    // The low half first.
    put16(out, value & 0xFFFFu);
    put16(out, value >> 16);
}

// 1980-01-01 00:00, the earliest time zip has: the files' own times say nothing here.
constexpr std::uint32_t kTime = 0;
constexpr std::uint32_t kDate = (0u << 9) | (1u << 5) | 1u;

// What one file is stored as: its CRC, the bytes written, the method that says how and where its
// local header starts.
struct Stored {
    std::uint32_t crc;
    std::span<const std::uint8_t> body;
    std::uint32_t method;
    std::uint32_t offset;
};

// Appends the local header of `entry`, then the file's bytes, to `out`.
void put_local(std::vector<std::uint8_t>& out, const Entry& entry, const Stored& stored) {
    // Its fields in APPNOTE's order, from the signature 0x04034B50 (documented).
    put32(out, 0x04034B50u);
    put16(out, 20);        // the version needed: 2.0, deflate
    put16(out, 1u << 11);  // the name is UTF-8
    put16(out, stored.method);
    put16(out, kTime);
    put16(out, kDate);
    put32(out, stored.crc);
    put32(out, static_cast<std::uint32_t>(stored.body.size()));
    put32(out, static_cast<std::uint32_t>(entry.data.size()));
    put16(out, static_cast<std::uint32_t>(entry.name.size()));
    put16(out, 0);
    out.insert(out.end(), entry.name.begin(), entry.name.end());
    out.insert(out.end(), stored.body.begin(), stored.body.end());
}

// Appends the central directory entry of `entry` to `directory`.
void put_central(std::vector<std::uint8_t>& directory, const Entry& entry, const Stored& stored) {
    // Its fields in APPNOTE's order, from the signature 0x02014B50; the version needed,
    // flags, method, time, CRC and sizes repeat the local header's (documented).
    put32(directory, 0x02014B50u);
    put16(directory, 20);  // made by: 2.0, MS-DOS attributes
    put16(directory, 20);
    put16(directory, 1u << 11);
    put16(directory, stored.method);
    put16(directory, kTime);
    put16(directory, kDate);
    put32(directory, stored.crc);
    put32(directory, static_cast<std::uint32_t>(stored.body.size()));
    put32(directory, static_cast<std::uint32_t>(entry.data.size()));
    put16(directory, static_cast<std::uint32_t>(entry.name.size()));
    put16(directory, 0);  // extra field
    put16(directory, 0);  // comment
    put16(directory, 0);  // disk
    put16(directory, 0);  // internal attributes
    put32(directory, 0);  // external attributes
    put32(directory, stored.offset);
    directory.insert(directory.end(), entry.name.begin(), entry.name.end());
}

// Appends the central directory to `out`, then its end record for `count` files.
void put_end(
    std::vector<std::uint8_t>& out, const std::vector<std::uint8_t>& directory, std::size_t count
) {
    // The central directory follows the files, then its end record (signature 0x06054B50): disk
    // numbers 0, the file count for this disk and in all, the directory's size and offset, and no
    // comment (documented).
    const auto directory_offset = static_cast<std::uint32_t>(out.size());

    out.insert(out.end(), directory.begin(), directory.end());
    put32(out, 0x06054B50u);
    put16(out, 0);
    put16(out, 0);
    put16(out, static_cast<std::uint32_t>(count));
    put16(out, static_cast<std::uint32_t>(count));
    put32(out, static_cast<std::uint32_t>(directory.size()));
    put32(out, directory_offset);
    put16(out, 0);
}

}  // namespace

std::uint32_t crc32(std::span<const std::uint8_t> data) {
    // Zip's CRC-32 starts from all ones and inverts the result (documented).
    std::uint32_t c = 0xFFFFFFFFu;

    // Each byte folds into the CRC by one table look-up, indexed by the CRC's low 8 bits.
    for (const std::uint8_t byte : data) {
        c = kCrcTable[(c ^ byte) & 0xFFu] ^ (c >> 8);
    }

    return c ^ 0xFFFFFFFFu;
}

std::vector<std::uint8_t> archive(const std::vector<Entry>& entries, Deflate deflate) {
    std::vector<std::uint8_t> out;
    std::vector<std::uint8_t> directory;

    // Each file goes to `out` with its local header, and its record to `directory`.
    for (const Entry& entry : entries) {
        const std::uint32_t crc = crc32(entry.data);

        // An empty file, or a writer given no compressor, has nothing to deflate.
        const std::vector<std::uint8_t> packed = deflate != nullptr && !entry.data.empty()
                                                     ? deflate(entry.data)
                                                     : std::vector<std::uint8_t>{};
        // The deflated bytes are kept only when the compressor gave some and they are smaller.
        const bool deflated = !packed.empty() && packed.size() < entry.data.size();

        // The bytes written and the method that says how: 8 is deflate, 0 is stored (documented).
        const std::span<const std::uint8_t> body = deflated
                                                       ? std::span<const std::uint8_t>(packed)
                                                       : std::span<const std::uint8_t>(entry.data);
        const std::uint32_t method = deflated ? 8 : 0;
        // Zip's offsets and sizes are 32 bits (no zip64); archive()'s caller keeps within them.
        const auto offset = static_cast<std::uint32_t>(out.size());
        const Stored stored{crc, body, method, offset};

        put_local(out, entry, stored);
        put_central(directory, entry, stored);
    }

    put_end(out, directory, entries.size());

    return out;
}

bool write(
    const std::filesystem::path& path,
    const std::vector<Entry>& entries,
    Deflate deflate,
    std::string& error
) {
    const std::vector<std::uint8_t> bytes = archive(entries, deflate);
    std::ofstream out(path, std::ios::binary);

    // The bytes are written only when the file opened.
    if (out) {
        out.write(
            reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())
        );
    }

    // A file that did not open, or a write that failed, leaves the stream failed.
    if (!out) {
        const std::u8string name = path.u8string();  // string() throws on Windows off the code page

        error = "could not write " + std::string(name.begin(), name.end());
        return false;
    }

    return true;
}

}  // namespace openrac::zip_writer
