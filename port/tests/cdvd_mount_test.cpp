// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Real disc-read replacement on synthetic sectors: switching off a map must drop cached patches.
// The expected bytes are the letters the test fills each made-up file with.
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "check.h"
#include "openrac/game_host.h"
#include "openrac/memory.h"

extern "C" {
// The game host's globals the disc reader reads, defined here in place of the host program.
const char* openrac_game_disc_files;
const char* openrac_game_mods_dir;
unsigned openrac_game_mods_generation;
int openrac_lib_sceCdRead(unsigned sector, unsigned count, gaddr buffer, gaddr mode);
}

namespace {

namespace fs = std::filesystem;

// Returns the host pointer for the game address `address`: guest.h's G, without its C casts.
void* guest_pointer(gaddr address) {
    return openrac_guest_base + address;
}

// Returns the game memory at `address` as a `T`: guest.h's GREF, without its C casts.
template <typename T>
T& guest_ref(gaddr address) {
    return *static_cast<T*>(guest_pointer(address));
}

// Writes the made-up disc into `root`: a disc of two sectors of 'A', its sector map, and a patch
// of one sector of 'B' for the disc's second sector.
void write_disc(const fs::path& root) {
    const std::string disc = (root / "disc.bin").string();

    std::ofstream(disc, std::ios::binary) << std::string(4096, 'A');
    // The disc's files: one run of two sectors (assets/disc/sector_map.h).
    std::ofstream(root / "sectors.tsv")
        << "# openrac sector map 1: first sector, sectors, bytes, file\n0\t2\t4096\tdisc.bin\n";
    std::ofstream(root / "patch.bin", std::ios::binary) << std::string(2048, 'B');
    std::ofstream(root / "patches.tsv") << "1\t1\tpatch.bin\n";
}

// Switching the mods on and off reads the patch or the disc, and switching off drops the patch.
void test_switching_off_a_map_drops_its_patches(const std::string& folder) {
    // Mods on and off twice over: each switch has to drop or load the patches.
    for (int pass = 0; pass < 4; ++pass) {
        const bool active = pass % 2 != 0;

        openrac_game_mods_dir = active ? folder.c_str() : nullptr;
        ++openrac_game_mods_generation;
        CHECK(openrac_lib_sceCdRead(0, 2, 0x10000, 0) == 1);
        CHECK(guest_ref<char>(0x10000) == 'A');
        CHECK(guest_ref<char>(0x10800) == (active ? 'B' : 'A'));
    }

    // Release cached patch handles before cleanup. The disc's files stay open until process exit.
    openrac_game_mods_dir = nullptr;
    ++openrac_game_mods_generation;
    CHECK(openrac_lib_sceCdRead(1, 1, 0x10000, 0) == 1);
    CHECK(guest_ref<char>(0x10000) == 'A');
}

// A read may cross from a patched physical sector into mod-owned sectors, far past the disc too.
void test_a_read_crosses_into_mod_sectors(const fs::path& root, const std::string& folder) {
    // A read may cross from a patched physical sector into mod-owned sectors.
    std::ofstream(root / "virtual.bin", std::ios::binary) << std::string(4096, 'V');
    {
        std::ofstream virtuals(root / "virtual.tsv");
        virtuals << "2\t1\tvirtual.bin\n";

        // 1,025 mod-owned sectors far past the disc, so the last one can be read below.
        for (unsigned i = 0; i < 1025; ++i) {
            virtuals << 0x10000000u + i << "\t1\tvirtual.bin\n";
        }
    }
    openrac_game_mods_dir = folder.c_str();
    ++openrac_game_mods_generation;
    CHECK(openrac_lib_sceCdRead(1, 2, 0x10000, 0) == 1);
    CHECK(guest_ref<char>(0x10000) == 'B');
    CHECK(guest_ref<char>(0x10800) == 'V');
    // The 1,025th mapping is loaded, and high offsets use 64-bit file seeks.
    CHECK(openrac_lib_sceCdRead(0x10000400u, 1, 0x10000, 0) == 1);
    CHECK(guest_ref<char>(0x10000) == 'V');
    openrac_game_mods_dir = nullptr;
    ++openrac_game_mods_generation;
    CHECK(openrac_lib_sceCdRead(0, 1, 0x10000, 0) == 1);
    CHECK(guest_ref<char>(0x10000) == 'A');
}

// Removes the made-up files and `root`.
void remove_files(const fs::path& root) {
    std::error_code ignored;

    fs::remove(root / "virtual.bin", ignored);
    fs::remove(root / "virtual.tsv", ignored);
    fs::remove(root / "patch.bin", ignored);
    fs::remove(root / "patches.tsv", ignored);
    fs::remove(root / "disc.bin", ignored);
    fs::remove(root / "sectors.tsv", ignored);
    fs::remove(root, ignored);
}

}  // namespace

int main() {
    openrac::runtime::Memory::create();
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root = fs::temp_directory_path() / ("openrac-mount-" + std::to_string(stamp));

    CHECK(fs::create_directory(root));
    const std::string folder = root.string();

    write_disc(root);
    openrac_game_disc_files = folder.c_str();
    test_switching_off_a_map_drops_its_patches(folder);
    test_a_read_crosses_into_mod_sectors(root, folder);
    remove_files(root);

    return openrac::test::result();
}
