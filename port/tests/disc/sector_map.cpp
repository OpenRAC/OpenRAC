// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The sector map (assets/disc/sector_map.h) on a synthetic image cut into files the way
// tools/openrac_common/disc_files.py cuts one: the file system's files at their paths, every
// other sector a lump. IsoImage reads the folder as it reads the image, byte for byte. The test_
// functions pin today's behaviour for the conventions refactor (characterisation tests).

#include "assets/disc/sector_map.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>

#include "tests/check.h"
#include "tests/disc/synthetic_disc.h"

using namespace openrac::assets;
using namespace openrac::assets::disc;
using namespace openrac::test;

namespace fs = std::filesystem;

namespace {

// Writes `bytes` to `path`, making its folders.
void write(const fs::path& path, std::span<const u8> bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary)
        .write(
            reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())
        );
}

// Returns a new folder under the system's temporary folder, named by the clock.
fs::path scratch() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();

    const fs::path root =
        fs::temp_directory_path() / ("openrac-sector-map-" + std::to_string(stamp));
    fs::create_directories(root);

    return root;
}

// Checks that `map` reads as `image`, across the edge of the sector `last`, the file's last, and
// that a read past its end stops or throws.
void check_map_reads(const SectorMap& map, const std::vector<u8>& image, u32 last) {
    // Every byte as the image has it, across the runs' edges, padding as zeros.
    std::vector<u8> whole(image.size());

    map.read(0, whole);
    CHECK(whole == image);
    std::vector<u8> across(3 * kSectorSize);

    map.read(last * kSectorSize - 100, across);
    CHECK(std::equal(across.begin(), across.end(), image.begin() + last * kSectorSize - 100));

    // read_some stops at the end; read throws past it.
    std::vector<u8> tail(3 * kSectorSize);

    CHECK(map.read_some(map.size() - kSectorSize, tail) == kSectorSize);
    bool threw = false;

    // Reading three sectors from the last one runs past the end.
    try {
        map.read(map.size() - kSectorSize, tail);
    } catch (const IoError&) {
        threw = true;
    }

    CHECK(threw);
}

// Checks that the folder `root`, opened in place of an image, holds DATA.BIN with the bytes `data`.
void check_folder_image(const fs::path& root, const std::vector<u8>& data) {
    // The folder in place of an image: the same file system, the same bytes.
    const IsoImage from_files = IsoImage::open(root);
    const IsoEntry* again = from_files.find("DATA.BIN");

    CHECK(again != nullptr);

    // The file's bytes are read only when it is found.
    if (again != nullptr) {
        CHECK(from_files.read_file(*again) == data);
    }
}

// The image cut into files: its one file of the file system at its path (its padding left
// out), every sector before and after it a lump.
void folder_reads_as_image() {
    std::vector<u8> data(5000);

    // A pattern that repeats only every 256 bytes, so a byte out of place shows.
    for (std::size_t i = 0; i < data.size(); ++i) {
        data[i] = static_cast<u8>(i * 13 + 1);
    }

    std::vector<u8> image = make_iso(40, {{"DATA.BIN", data}});

    // Sectors no file holds, past the file system, as the games keep their data.
    for (std::size_t i = 0; i < 4 * kSectorSize; ++i) {
        image.push_back(static_cast<u8>(i * 7));
    }

    const IsoImage iso(image_in_memory(image));
    const IsoEntry* file = iso.find("DATA.BIN");

    CHECK(file != nullptr);

    // The rest reads the file's record.
    if (file == nullptr) {
        return;
    }

    const u32 sectors = static_cast<u32>(image.size() / kSectorSize);
    const u32 first = file->lba;
    const u32 count = (file->size + kSectorSize - 1) / kSectorSize;
    const fs::path root = scratch();

    // Returns `n` sectors of the image from sector `from`; called for each lump below.
    const auto bytes = [&](u32 from, u32 n) {
        return std::span<const u8>(image).subspan(from * kSectorSize, n * kSectorSize);
    };
    write(root / "lumps/sectors/0000000.bin", bytes(0, first));
    write(root / "DATA.BIN", data);
    write(root / "lumps/sectors/rest.bin", bytes(first + count, sectors - first - count));
    std::ofstream(root / "sectors.tsv")
        << kSectorMapHeader << "\n"
        << "0\t" << first << "\t" << first * kSectorSize << "\tlumps/sectors/0000000.bin\n"
        << first << "\t" << count << "\t" << data.size() << "\tDATA.BIN\n"
        << first + count << "\t" << sectors - first - count << "\t"
        << (sectors - first - count) * kSectorSize << "\tlumps/sectors/rest.bin\n";

    CHECK(SectorMap::present(root));
    const SectorMap map = SectorMap::load(root);

    CHECK(map.sector_count() == sectors);
    CHECK(map.runs().size() == 3);
    check_map_reads(map, image, first + count - 1);
    check_folder_image(root, data);

    std::error_code ignored;

    fs::remove_all(root, ignored);
}

// A map that is not one: the wrong first line, a gap between runs, a path out of the folder.
void refused() {
    const fs::path root = scratch();

    // Returns whether a map of `text` is refused; called for each case below.
    const auto refuses = [&](const std::string& text) {
        std::ofstream(root / "sectors.tsv") << text;

        // Only an IoError counts as a refusal.
        try {
            (void)SectorMap::load(root);
        } catch (const IoError&) {
            return true;
        }

        return false;
    };
    CHECK(!SectorMap::present(root / "none"));
    CHECK(refuses("0\t1\t2048\ta.bin\n"));
    CHECK(refuses(std::string(kSectorMapHeader) + "\n0\t1\t2048\ta.bin\n2\t1\t2048\tb.bin\n"));
    CHECK(refuses(std::string(kSectorMapHeader) + "\n0\t1\t2048\t../a.bin\n"));
    CHECK(refuses(std::string(kSectorMapHeader) + "\n0\t1\t4096\ta.bin\n"));
    CHECK(refuses(std::string(kSectorMapHeader) + "\n"));
    std::error_code ignored;

    fs::remove_all(root, ignored);
}

// Characterisation tests: they pin today's behaviour of the map's reader for the conventions
// refactor.

// Whether loading a map of `text` from a fresh folder throws an IoError.
bool map_refuses(const std::string& text) {
    const fs::path root = scratch();
    bool refused = false;

    std::ofstream(root / "sectors.tsv") << text;

    // Load the map; only an IoError counts.
    try {
        (void)SectorMap::load(root);
    } catch (const IoError&) {
        refused = true;
    }

    std::error_code ignored;

    fs::remove_all(root, ignored);

    return refused;
}

// Carriage returns, "#" comments and blank lines after the first line are read past.
void test_a_map_with_crlf_comments_and_blank_lines_loads() {
    const fs::path root = scratch();

    std::ofstream(root / "sectors.tsv", std::ios::binary)
        << kSectorMapHeader << "\r\n# a comment\r\n\r\n\n0\t2\t4000\ta.bin\r\n2\t1\t10\tb.bin\r\n";
    const SectorMap map = SectorMap::load(root);

    CHECK(map.sector_count() == 3);
    CHECK(map.runs().size() == 2 && map.runs()[1].file == root / "b.bin");
    std::error_code ignored;

    fs::remove_all(root, ignored);
}

// A folder with no map fails to open.
void test_a_missing_map_throws() {
    const fs::path root = scratch();
    bool threw = false;

    // Load a map from a folder that has none.
    try {
        (void)SectorMap::load(root / "none");
    } catch (const IoError&) {
        threw = true;
    }

    CHECK(threw);
    std::error_code ignored;

    fs::remove_all(root, ignored);
}

// Runs that are not numbers, have no file, are empty, name an absolute path or climb out are
// refused.
void test_malformed_runs_are_refused() {
    const std::string header = std::string(kSectorMapHeader) + "\n";

    CHECK(map_refuses(header + "x\t1\t2048\ta.bin\n"));
    CHECK(map_refuses(header + "0\tx\t2048\ta.bin\n"));
    CHECK(map_refuses(header + "0\t1\tx\ta.bin\n"));
    CHECK(map_refuses(header + "0\t1\t2048\t..\n"));
    CHECK(map_refuses(header + "0\t1\t2048\t\n"));
    CHECK(map_refuses(header + "0\t1\t2048\n"));
    CHECK(map_refuses(header + "0\t0\t0\ta.bin\n"));
    CHECK(map_refuses(header + "0\t1\t2048\t/a.bin\n"));
}

// A map may reach sector 0xFFFFFFFF but not run past it.
void test_a_map_past_the_last_sector_is_refused() {
    const std::string header = std::string(kSectorMapHeader) + "\n";

    CHECK(!map_refuses(header + "0\t4294967295\t0\ta.bin\n"));
    CHECK(map_refuses(header + "0\t4294967295\t0\ta.bin\n4294967295\t1\t0\tb.bin\n"));
}

}  // namespace

// Runs the sector map checks.
int main() {
    folder_reads_as_image();
    refused();
    test_a_map_with_crlf_comments_and_blank_lines_loads();
    test_a_missing_map_throws();
    test_malformed_runs_are_refused();
    test_a_map_past_the_last_sector_is_refused();

    return result();
}
