// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The display list stream (game/common/frontend/list_stream.h): the records write() and
// write_image() put in the file OPENRAC_LIST_STREAM names. The stream keeps its file open until the
// program ends, so the test runs itself a second time to write the file, then reads it.
//
// These pin today's behaviour before the frontend refactor (CODING_CONVENTIONS.md, 24.2). The
// record layout is list_stream.h's; the GS register words are the GS's (documented), worked out
// here from the fields the test passes.

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "check.h"
#include "game/common/frontend/list_stream.h"

namespace {

namespace list_stream = openrac::frontend::list_stream;

// The argument the second run gets, and the file it writes to after it.
constexpr std::string_view kWriterArgument = "--write";

// Bytes in a quadword.
constexpr std::size_t kQuadword = 16;
// The most quadwords one IMAGE tag carries (NLOOP is 15 bits, documented).
constexpr std::size_t kMostImageQuadwords = 0x7FFF;
// The VIF DIRECT code, with its count of quadwords in the low bits (documented).
constexpr std::uint32_t kVifDirect = 0x50000000u;

// The second run: writes the records the checks read, then ends, which closes the file.
int write_records() {
    // An empty rectangle writes nothing.
    list_stream::write_image(1, 2, 0, 0, 0, 0, 4, std::vector<std::uint8_t>(64, 1));

    // 20 bytes: two quadwords, the second padded with zeros.
    std::vector<std::uint8_t> small(20);

    // The pixels count up from 1.
    for (std::size_t n = 0; n < small.size(); ++n) {
        small[n] = static_cast<std::uint8_t>(n + 1);
    }

    list_stream::write_image(0x1234, 4, 0x13, 5, 6, 7, 8, small);
    // One quadword past what one IMAGE tag carries: two tags.
    list_stream::write_image(
        0, 1, 0, 0, 0, 64, 64, std::vector<std::uint8_t>((kMostImageQuadwords + 1) * kQuadword, 9)
    );
    list_stream::write(3, 2, std::vector<std::uint8_t>{0xAA, 0xBB});

    return list_stream::armed() ? 0 : 1;
}

// A file's bytes and a read cursor.
struct Reader {
    std::vector<std::uint8_t> bytes;  // The whole file.
    std::size_t at = 0;               // The next byte to read.

    // The little-endian number of `size` bytes (at most 8) at the cursor, which moves past it.
    std::uint64_t number(std::size_t size) {
        std::uint64_t v = 0;

        // Past the end reads as zeros, and a check fails on the size first.
        for (std::size_t n = 0; n < size && at + n < bytes.size(); ++n) {
            v |= std::uint64_t{bytes[at + n]} << (8 * n);
        }

        at += size;

        return v;
    }

    // `size` bytes at the cursor as text, and the cursor past them.
    std::string text(std::size_t size) {
        std::string out;

        // Past the end reads as nothing.
        if (at + size <= bytes.size()) {
            out.assign(
                bytes.begin() + static_cast<std::ptrdiff_t>(at),
                bytes.begin() + static_cast<std::ptrdiff_t>(at + size)
            );
        }

        at += size;

        return out;
    }
};

// A record's head.
struct Head {
    std::string kind;     // Its four letters.
    std::uint64_t tick;   // The tick of the last write().
    std::uint64_t level;  // The level of the last write().
    std::uint64_t size;   // Bytes after the head.
};

// Reads a record's head.
Head head(Reader& r) {
    Head h{};

    h.kind = r.text(4);
    h.tick = r.number(4);
    h.level = r.number(4);
    h.size = r.number(4);

    return h;
}

// The small image's record: the register quadwords, then one IMAGE tag and its two quadwords.
void test_small_image_record(Reader& r) {
    const Head h = head(r);
    // DIRECT and 5 quadwords of registers, DIRECT and 1 + 2 quadwords of IMAGE.
    const std::size_t size = (1 + 5 + 1 + 1 + 2) * kQuadword;

    CHECK(h.kind == "ORLI");
    CHECK(h.tick == 0u);
    // The level reads -2 until the first write() (as a u32).
    CHECK(h.level == 0xFFFFFFFEu);
    CHECK(h.size == size);

    const std::size_t end = r.at + size;

    CHECK(r.number(8) == 0u);
    CHECK(r.number(4) == 0u);
    CHECK(r.number(4) == (kVifDirect | 5u));
    // The A+D GIF tag: NREG 1 (bit 60), NLOOP 4, the register field A+D (0xE).
    CHECK(r.number(8) == ((1ull << 60) | 4u));
    CHECK(r.number(8) == 0xEu);
    // BITBLTBUF (0x50): DBP at 32, DBW at 48, DPSM at 56.
    CHECK(r.number(8) == ((0x1234ull << 32) | (4ull << 48) | (0x13ull << 56)));
    CHECK(r.number(8) == 0x50u);
    // TRXPOS (0x51): DSAX at 32, DSAY at 48.
    CHECK(r.number(8) == ((5ull << 32) | (6ull << 48)));
    CHECK(r.number(8) == 0x51u);
    // TRXREG (0x52): RRW at 0, RRH at 32.
    CHECK(r.number(8) == (7ull | (8ull << 32)));
    CHECK(r.number(8) == 0x52u);
    // TRXDIR (0x53): 0, host to GS.
    CHECK(r.number(8) == 0u);
    CHECK(r.number(8) == 0x53u);
    // The IMAGE tag: NLOOP 2, EOP (bit 15), FLG IMAGE (2 at bit 58).
    CHECK(r.number(8) == 0u);
    CHECK(r.number(4) == 0u);
    CHECK(r.number(4) == (kVifDirect | 3u));
    CHECK(r.number(8) == (2u | (1ull << 15) | (2ull << 58)));
    CHECK(r.number(8) == 0u);
    CHECK(r.number(1) == 1u);
    r.at += 18;
    CHECK(r.number(1) == 20u);
    CHECK(r.number(8) == 0u);
    CHECK(r.number(4) == 0u);
    CHECK(r.at == end);
}

// The large image's record: a full IMAGE tag without EOP, then one of one quadword with it.
void test_large_image_splits_its_tags(Reader& r) {
    const Head h = head(r);
    const std::size_t first = r.at;

    CHECK(h.kind == "ORLI");
    CHECK(h.size == (6 + 1 + 1 + kMostImageQuadwords + 1 + 1 + 1) * kQuadword);

    // Past the register quadwords to the first IMAGE tag.
    r.at = first + (6 * kQuadword) + 12;
    CHECK(r.number(4) == (kVifDirect | (1u + kMostImageQuadwords)));
    CHECK(r.number(8) == (kMostImageQuadwords | (2ull << 58)));

    // Past the first tag's pixels to the second.
    r.at = first + (6 + 1 + 1 + kMostImageQuadwords) * kQuadword + 12;
    CHECK(r.number(4) == (kVifDirect | 2u));
    CHECK(r.number(8) == (1u | (1ull << 15) | (2ull << 58)));
    r.at = first + h.size;
}

// A tick's list: "ORLT" with the tick, the level and the list's bytes.
void test_tick_record(Reader& r) {
    const Head h = head(r);

    CHECK(h.kind == "ORLT");
    CHECK(h.tick == 3u);
    CHECK(h.level == 2u);
    CHECK(h.size == 2u);
    CHECK(r.number(2) == 0xBBAAu);
    CHECK(r.at == r.bytes.size());
}

// Runs the second run and reads what it wrote; empty when it could not.
std::vector<std::uint8_t> written(const char* program) {
    const std::filesystem::path file =
        std::filesystem::temp_directory_path() / "openrac_list_stream_test.bin";
    const std::string command = "\"" + std::string(program) + "\" " + std::string(kWriterArgument)
                                + " \"" + file.string() + "\"";

    // The second run failed: nothing to read.
#if defined(_WIN32)
    // cmd.exe strips the outer quotes when the command starts with a quote.
    if (std::system(("\"" + command + "\"").c_str()) != 0) {
#else
    if (std::system(command.c_str()) != 0) {
#endif
        return {};
    }

    std::ifstream in(file, std::ios::binary);
    std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};
    std::error_code ignored;

    in.close();
    std::filesystem::remove(file, ignored);

    return bytes;
}

// Sets the variable the stream reads.
void name_stream(const char* file) {
#ifdef _WIN32
    _putenv_s("OPENRAC_LIST_STREAM", file);
#else
    setenv("OPENRAC_LIST_STREAM", file, 1);
#endif
}

}  // namespace

// Writes the records in a second run of itself, then reads them back in order.
int main(int argc, char** argv) {
    // The second run writes the file and ends.
    if (argc == 3 && argv[1] == kWriterArgument) {
        name_stream(argv[2]);
        return write_records();
    }

    Reader r{written(argv[0])};

    CHECK(r.text(8) == "ORLSTRM1");
    test_small_image_record(r);
    test_large_image_splits_its_tags(r);
    test_tick_record(r);

    return openrac::test::result();
}
