// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests a game's small text files (openrac/data_file.h): kept whole, replaced whole, and an error
// where they cannot be.

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "openrac/data_file.h"
#include "program/options.h"
#include "tests/check.h"

namespace fs = std::filesystem;

namespace {

fs::path g_home;

}  // namespace

fs::path openrac::program::data_home() {
    return g_home;
}

int main() {
    std::array<char, 16> text{};

    g_home = fs::temp_directory_path() / "openrac-data-file-test";
    fs::remove_all(g_home);

    // A home that is not there yet has no files, and gets its first.
    CHECK(openrac_data_file_read("a.txt", text.data(), text.size()) == 0 && text[0] == 0);
    CHECK(openrac_data_file_write("a.txt", "one\ttwo\n") == 1);
    CHECK(openrac_data_file_read("a.txt", text.data(), text.size()) == 8);
    CHECK(std::strcmp(text.data(), "one\ttwo\n") == 0);
    CHECK(openrac_data_file_write("a.txt", "") == 1);
    CHECK(openrac_data_file_read("a.txt", text.data(), text.size()) == 0);

    // One that does not fit is not read in part.
    CHECK(openrac_data_file_write("a.txt", "0123456789012345") == 1);
    CHECK(openrac_data_file_read("a.txt", text.data(), text.size()) == -1 && text[0] == 0);
    CHECK(openrac_data_file_write("a.txt", "012345678901234") == 1);
    CHECK(openrac_data_file_read("a.txt", text.data(), text.size()) == 15);

    // Nothing else stays in the folder, and a folder in the file's place is an error.
    CHECK(std::distance(fs::directory_iterator(g_home), fs::directory_iterator()) == 1);
    fs::create_directories(g_home / "b.txt" / "inside");
    CHECK(openrac_data_file_write("b.txt", "text") == 0);
    CHECK(openrac_data_file_read("b.txt", text.data(), text.size()) <= 0);
    fs::remove_all(g_home);

    return openrac::test::result();
}
