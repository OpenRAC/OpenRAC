// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The draw coverage counts (game/common/frontend/draw_coverage.h) and the JSON file they are
// written to when OPENRAC_DRAW_COVERAGE names one. The counts are written when the program ends,
// so the test runs itself a second time to count, then reads the file it left.
//
// These pin today's behaviour before the frontend refactor (CODING_CONVENTIONS.md, 24.2): the
// expected text is the file's form as draw_coverage.cpp writes it now. The microcode hash is
// FNV-1a (documented), worked out by hand for the three bytes the test loads.

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "check.h"
#include "game/common/frontend/draw_coverage.h"

namespace {

namespace draw_coverage = openrac::frontend::draw_coverage;

// The argument the second run gets, and the file it writes to after it.
constexpr std::string_view kWriterArgument = "--count";

// The VIF commands that start a program: MSCAL, MSCALF and MSCNT.
constexpr std::uint32_t kMscal = 0x14;
constexpr std::uint32_t kMscalf = 0x15;
constexpr std::uint32_t kMscnt = 0x17;

// The 64-bit FNV-1a hash of the bytes 1, 2, 3.
constexpr std::string_view kCodeHash = "d0aa6218672cf5ab";

// The second run: counts two levels' starts and particles, then ends, which writes the file.
int count() {
    const std::vector<std::uint8_t> code{1, 2, 3};
    const std::vector<std::uint8_t> data{0xAB, 0xCD, 0xEF};

    draw_coverage::begin_tick(1, 10);
    draw_coverage::program(0x100, code);
    // One unpack of each field width: 32, 5, 16 and 8 bits.
    draw_coverage::unpack(0x0, 3, 0, 1, 0x1000, data);
    draw_coverage::unpack(0x10, 1, 3, 4, 0x2000, data);
    draw_coverage::unpack(0x20, 0, 1, 2, 0x3000, data);
    draw_coverage::unpack(0x30, 2, 2, 3, 0x4000, data);
    draw_coverage::start(kMscal, 0x108, true, 0x44, 0x5, 0x0123456789ABCDEFull);
    // Two MSCNT starts at different entries count as one program.
    draw_coverage::start(kMscnt, 0x50, false, 0x48, 0, 0);
    draw_coverage::start(kMscnt, 0x60, false, 0x48, 0, 0);
    draw_coverage::start(kMscalf, 0x200, false, 0x44, 0x5, 0);
    draw_coverage::particle(5, "", "upd");
    draw_coverage::particle(5, "far", "other");
    draw_coverage::particle(5, "far", "other");
    draw_coverage::particle(2, "near", "u2");
    draw_coverage::begin_tick(2, 11);
    draw_coverage::start(kMscal, 0x100, true, 0, 0, 0);

    return draw_coverage::armed() ? 0 : 1;
}

// The file the second run should leave.
std::string expected() {
    const std::string hash(kCodeHash);
    std::string out = "{\"levels\": {";

    // Level 1: the MSCNT program (2 undrawn) first, then MSCALF (1), then MSCAL (0).
    out += "\n \"1\": {\"ticks\": 1, \"programs\": [";
    out += "\n  {\"command\": \"MSCNT\", \"entry\": \"0x0\", \"code\": \"0000000000000000\", "
           "\"layout\": \"\", \"calls\": 2, \"drawn\": 0, \"ticks\": 1, \"ram\": \"0x0\", "
           "\"alpha\": \"0x48\", \"test\": \"0x0\", \"tex0\": \"0x0\", \"sample\": \"\"}";
    out += ",\n  {\"command\": \"MSCALF\", \"entry\": \"0x200\", \"code\": \"" + hash
           + "\", \"layout\": \"\", \"calls\": 1, \"drawn\": 0, \"ticks\": 1, \"ram\": \"0x0\", "
             "\"alpha\": \"0x44\", \"test\": \"0x5\", \"tex0\": \"0x0\", \"sample\": \"\"}";
    out += ",\n  {\"command\": \"MSCAL\", \"entry\": \"0x108\", \"code\": \"" + hash
           + "\", \"layout\": \"0:V4-32x1 10:V4-5 20:V1-16 30:V3-8\", \"calls\": 1, "
             "\"drawn\": 1, \"ticks\": 1, \"ram\": \"0x1000\", \"alpha\": \"0x44\", "
             "\"test\": \"0x5\", \"tex0\": \"0x123456789abcdef\", \"sample\": \"abcdef\"}";
    // The states in the order of their command; TEX0 keeps only its format bits
    // (0x0123456789ABCDEF & ((0x3F << 20) | (0x7 << 34) | (0x1F << 51)) = 0x20000401A00000).
    out += "], \"states\": [";
    out += "\n  {\"entry\": \"0x108\", \"code\": \"" + hash
           + "\", \"alpha\": \"0x44\", \"test\": \"0x5\", \"tex\": \"0x20000401a00000\", "
             "\"calls\": 1, \"drawn\": 1}";
    out += ",\n  {\"entry\": \"0x200\", \"code\": \"" + hash
           + "\", \"alpha\": \"0x44\", \"test\": \"0x5\", \"tex\": \"0x0\", \"calls\": 1, "
             "\"drawn\": 0}";
    out += ",\n  {\"entry\": \"0x0\", \"code\": \"0000000000000000\", \"alpha\": \"0x48\", "
           "\"test\": \"0x0\", \"tex\": \"0x0\", \"calls\": 2, \"drawn\": 0}";
    // The particles by type; the first update named stays.
    out += "], \"particles\": [";
    out += "\n  {\"type\": 2, \"update\": \"u2\", \"drawn\": 0, \"left_out\": {\"near\": 1}}";
    out += ",\n  {\"type\": 5, \"update\": \"upd\", \"drawn\": 1, \"left_out\": {\"far\": 2}}";
    out += "]}";
    // Level 2: one start with no unpacks before it.
    out += ",\n \"2\": {\"ticks\": 1, \"programs\": [";
    out += "\n  {\"command\": \"MSCAL\", \"entry\": \"0x100\", \"code\": \"" + hash
           + "\", \"layout\": \"\", \"calls\": 1, \"drawn\": 1, \"ticks\": 1, \"ram\": \"0x0\", "
             "\"alpha\": \"0x0\", \"test\": \"0x0\", \"tex0\": \"0x0\", \"sample\": \"\"}";
    out += "], \"states\": [";
    out += "\n  {\"entry\": \"0x100\", \"code\": \"" + hash
           + "\", \"alpha\": \"0x0\", \"test\": \"0x0\", \"tex\": \"0x0\", \"calls\": 1, "
             "\"drawn\": 1}";
    out += "], \"particles\": []}";
    out += "\n}}\n";

    return out;
}

// Runs the second run and reads the file it left; empty when it could not.
std::string written(const char* program) {
    const std::filesystem::path file =
        std::filesystem::temp_directory_path() / "openrac_draw_coverage_test.json";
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
    std::string text{std::istreambuf_iterator<char>(in), {}};
    std::error_code ignored;

    in.close();
    std::filesystem::remove(file, ignored);

    return text;
}

// Sets the variable the counts read.
void name_file(const char* file) {
#ifdef _WIN32
    _putenv_s("OPENRAC_DRAW_COVERAGE", file);
#else
    setenv("OPENRAC_DRAW_COVERAGE", file, 1);
#endif
}

// The file holds every count, sorted as the reader wants them.
void test_the_file_holds_the_counts(const char* program) {
    const std::string text = written(program);

    CHECK(text == expected());
}

}  // namespace

int main(int argc, char** argv) {
    // The second run counts and ends.
    if (argc == 3 && argv[1] == kWriterArgument) {
        name_file(argv[2]);
        return count();
    }

    test_the_file_holds_the_counts(argv[0]);

    return openrac::test::result();
}
