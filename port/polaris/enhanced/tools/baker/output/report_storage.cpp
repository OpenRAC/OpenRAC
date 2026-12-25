// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "polaris/enhanced/tools/baker/output/report_storage.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <stb_image.h>
#include <stdexcept>

#include "common/zip_writer.h"
#include "polaris/enhanced/tools/baker/pipeline/stage_file.h"
#include "polaris/features/scene/stb_extra.h"

namespace openrac::lighting {
namespace {

constexpr std::size_t kMinimumCompressedSize = 64 * 1024;
constexpr std::size_t kMaximumReportSize = 512 * 1024 * 1024;
constexpr std::array<char, 10> kGzipHeader{char(0x1F), char(0x8B), 8, 0, 0, 0, 0, 0, 0, char(0xFF)};
constexpr std::size_t kGzipTrailerSize = 8;

// Returns the compressed sibling without changing the logical report name.
std::filesystem::path compressed_path(std::filesystem::path path) {
    path += ".gz";
    return path;
}

// Appends a gzip trailer word in little-endian order.
void append_word(std::string& text, std::uint32_t word) {
    for (unsigned shift = 0; shift < 32; shift += 8) {
        text.push_back(static_cast<char>((word >> shift) & 255));
    }
}

// Reads a little-endian word from a validated gzip trailer.
std::uint32_t trailer_word(std::string_view text, std::size_t offset) {
    std::uint32_t value = 0;

    for (unsigned index = 0; index < 4; ++index) {
        value |= std::uint32_t(static_cast<unsigned char>(text[offset + index])) << (8 * index);
    }

    return value;
}

// Computes the CRC of the exact bytes stored in the report.
std::uint32_t report_crc(std::string_view text) {
    return zip_writer::crc32({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
}

// Loads either representation through the same size and short-read checks.
std::string read_bytes(const std::filesystem::path& path) {
    const auto length = std::filesystem::file_size(path);

    // A malformed file must not request an unbounded allocation.
    if (length > kMaximumReportSize) {
        throw std::runtime_error("bake report exceeds size limit: " + path.string());
    }

    std::ifstream input(path, std::ios::binary);
    std::string text(static_cast<std::size_t>(length), '\0');

    // A short read means the report is incomplete.
    if (!input.read(text.data(), static_cast<std::streamsize>(text.size()))) {
        throw std::runtime_error("cannot read bake report: " + path.string());
    }

    return text;
}

// Decodes the single-member gzip form emitted by the baker, with no optional header fields.
std::string gunzip_report(std::string_view data) {
    // Check the magic, compression method, flags and room for the trailer.
    if (data.size() <= kGzipHeader.size() + kGzipTrailerSize
        || !data.starts_with(std::string_view(kGzipHeader.data(), 4))) {
        throw std::runtime_error("invalid compressed bake report header");
    }

    const auto trailer = data.size() - kGzipTrailerSize;
    const auto size = trailer_word(data, trailer + 4);

    // Never trust the gzip trailer to size the allocation by itself.
    if (size > kMaximumReportSize) {
        throw std::runtime_error("compressed bake report exceeds size limit");
    }

    std::string text(size, '\0');

    const auto decoded = stbi_zlib_decode_noheader_buffer(
        text.data(),
        static_cast<int>(size),
        data.data() + kGzipHeader.size(),
        static_cast<int>(trailer - kGzipHeader.size())
    );

    // Verify both uncompressed length and CRC before handing the text to a reader.
    if (decoded != static_cast<int>(size) || report_crc(text) != trailer_word(data, trailer)) {
        throw std::runtime_error("invalid compressed bake report payload");
    }

    return text;
}

}  // namespace

std::string gzip_report(std::string_view text) {
    if (text.size() > kMaximumReportSize) {
        throw std::runtime_error("bake report exceeds compression size limit");
    }

    int size = 0;

    // stb accepts a non-const pointer but leaves its input unchanged.
    const std::unique_ptr<unsigned char, decltype(&std::free)> encoded(
        stbi_zlib_compress(
            reinterpret_cast<unsigned char*>(const_cast<char*>(text.data())),
            static_cast<int>(text.size()),
            &size,
            5
        ),
        &std::free
    );

    // Strip the zlib header and Adler checksum. Gzip stores the same raw deflate payload.
    if (!encoded || size <= 6) {
        throw std::runtime_error("cannot compress bake report");
    }

    std::string data(kGzipHeader.data(), kGzipHeader.size());

    data.append(
        reinterpret_cast<const char*>(encoded.get() + 2), static_cast<std::size_t>(size - 6)
    );
    append_word(data, report_crc(text));
    append_word(data, static_cast<std::uint32_t>(text.size()));

    return data;
}

bool report_exists(const std::filesystem::path& path) {
    return std::filesystem::exists(compressed_path(path)) || std::filesystem::exists(path);
}

std::string read_report(const std::filesystem::path& path) {
    const auto compressed = path.extension() == ".gz" ? path : compressed_path(path);

    if (std::filesystem::exists(compressed)) {
        return gunzip_report(read_bytes(compressed));
    }

    return read_bytes(path);
}

json::Value read_report_object(const std::filesystem::path& path) {
    json::Value value;
    std::string error;

    // Keep diagnostics for invalid reports tied to their logical filename.
    if (!json::parse(read_report(path), value, error) || !value.is_object()) {
        throw std::runtime_error("invalid bake report " + path.string() + ": " + error);
    }

    return value;
}

void write_report(const std::filesystem::path& path, std::string_view text) {
    const auto compressed = compressed_path(path);
    const bool large = text.size() >= kMinimumCompressedSize;

    const auto result =
        large ? write_stage_file(compressed, gzip_report(text)) : write_stage_file(path, text);

    // Preserve the old representation until the replacement has been published.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }

    std::filesystem::remove(large ? path : compressed);
}

void write_report(
    const std::filesystem::path& path, const std::function<void(std::ostream&)>& write
) {
    std::ostringstream out;

    write(out);

    if (!out) {
        throw std::runtime_error("cannot serialize bake report: " + path.string());
    }

    write_report(path, out.view());
}

}  // namespace openrac::lighting
