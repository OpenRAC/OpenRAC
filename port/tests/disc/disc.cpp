// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-formats/src/disc.rs
// (tests): ISC License, Copyright (c) 2026 ReRAC contributors.
//
// The table of contents, the per-version layouts and the lump plan on a
// synthetic RAC1 disc. The test_ functions pin today's behaviour for the conventions refactor
// (characterisation tests).

#include "assets/disc/disc.h"

#include <span>
#include <tuple>

#include "tests/check.h"
#include "tests/disc/synthetic_disc.h"

using namespace openrac::assets;
using namespace openrac::assets::disc;
using namespace openrac::test;

namespace {

constexpr std::size_t kHeaderSector = 1510;  // the level header (5 sectors), data follows

// A disc with a table of contents at 1500 and one level (id 3) in slot 1.
std::vector<u8> disc_image(std::vector<u8>& elf) {
    elf = fake_elf("Ratchet & Clank", 3000);
    std::vector<u8> img = make_iso(
        1600,
        {{"DATA/A.BIN", bytes_of("hello")},
         {"SCUS_971.99", elf},
         {"SYSTEM.CNF", system_cnf("SCUS_971.99")}}
    );
    const std::size_t toc = 1500 * kSs;

    put32(img, toc, 1);
    put32(img, toc + 4, 0x2960);
    put32(img, toc + 0x28c8 + 8, static_cast<s32>(kHeaderSector));  // table slot 1
    put32(img, toc + 0x28c8 + 12, 1);
    const std::size_t h = kHeaderSector * kSs;

    put32(img, h, 3);
    put32(img, h + 4, 0x2434);
    put32(img, h + 8, kHeaderSector + 5);  // data: 2 sectors
    put32(img, h + 12, 2);
    put32(img, h + 16, kHeaderSector + 7);  // gameplay_ntsc: 1 sector
    put32(img, h + 20, 1);
    put32(img, h + 0x148, kHeaderSector + 8);  // music[0]: a VAG of 0x30 + 0x20 bytes
    const std::size_t d = (kHeaderSector + 5) * kSs;

    // overlay, sound_bank, core_index, gs_ram, hud_header, hud_banks[5], core_data
    const std::pair<s32, s32> ranges[11] = {
        {0x80, 0x10},
        {-1, 0},
        {0x100, 0x44},
        {0x200, 0x300},
        {-1, 0},
        {-1, 0},
        {-1, 0},
        {-1, 0},
        {-1, 0},
        {-1, 0},
        {0x600, 0x123},
    };

    // The eleven ranges of the level's data header, a start and a size each.
    for (std::size_t i = 0; i < 11; ++i) {
        put32(img, d + i * 8, ranges[i].first);
        put32(img, d + i * 8 + 4, ranges[i].second);
    }

    // A pattern through the data, so a slice from the wrong place shows.
    for (std::size_t i = 0x80; i < 0x1000; ++i) {
        img[d + i] = static_cast<u8>(i * 13);
    }

    const std::size_t v = (kHeaderSector + 8) * kSs;

    std::memcpy(img.data() + v, "VAGp", 4);
    img[v + 0x0f] = 0x20;  // big-endian data size

    return img;
}

// Returns `n` bytes of the image from `at`.
std::vector<u8> slice(const std::vector<u8>& img, std::size_t at, std::size_t n) {
    return {
        img.begin() + static_cast<std::ptrdiff_t>(at),
        img.begin() + static_cast<std::ptrdiff_t>(at + n)
    };
}

// Checks that rac1's layouts are known and no other game's is, and that the global fields fit the
// table.
void layouts() {
    const GameVersion* ntsc = find_version("rac1-ntsc");
    const GameVersion* pal = find_version("rac1-pal");

    CHECK(ntsc && pal);

    // The rest reads both versions, so they must be there.
    if (ntsc && pal) {
        CHECK(disc_layout(*ntsc).known && disc_layout(*pal).known);
        CHECK(
            disc_layout(*pal).toc_sector == 1500 && disc_layout(*pal).level_header_size == 0x2434
        );
    }

    // Every version has a layout of its own game; only rac1's is known.
    for (const GameVersion& v : versions()) {
        const DiscLayout& l = disc_layout(v);

        CHECK(l.game == v.game);
        CHECK(l.known == (v.game == Game::Rac1));
    }

    // The global fields lie inside the table, before the level table, in order.
    u32 end = 0;

    // Each field's end, from its kind: four bytes a sector, eight a range.
    for (const GlobalField& f : rac1_layout().global_fields) {
        CHECK(f.offset >= end);
        end = f.offset + f.count * (f.kind == FieldKind::Sector ? 4 : 8);
    }

    CHECK(end <= 0x28c8);
}

// Checks level 3's lumps on `disc`, read from the image `img`, and the names of its files.
void check_level_lumps(const std::vector<u8>& img, const Disc& disc) {
    const LevelFiles l = disc.level(3);
    const std::size_t d = 1515 * kSs;

    CHECK(l.overlay == slice(img, d + 0x80, 0x10));
    CHECK(l.core_index == slice(img, d + 0x100, 0x44));
    CHECK(l.gs_ram == slice(img, d + 0x200, 0x300));
    CHECK(l.core_data == slice(img, d + 0x600, 0x123));
    CHECK(!l.sound_bank && !l.hud_header && !l.gameplay_pal && !l.occlusion);

    // The level has no HUD banks.
    for (const auto& b : l.hud_banks) {
        CHECK(!b);
    }

    CHECK(l.gameplay_ntsc == slice(img, 1517 * kSs, kSs));
    std::vector<std::string> names;

    // The names of the level's files, in order.
    for (const auto& [n, b] : l.files()) {
        names.push_back(n);
    }

    CHECK(
        (names
         == std::vector<std::string>{
             "level_header.bin",
             "overlay.bin",
             "core_index.bin",
             "gs_ram.bin",
             "core_data.bin",
             "gameplay_ntsc.bin"
         })
    );
    const auto gs_ram = l.file("gs_ram.bin");

    CHECK(gs_ram && gs_ram->size() == 0x300);
}

// Checks the table of contents, the boot file, a level's lumps and its music, and a missing level.
void reads_toc_boot_and_level_lumps() {
    std::vector<u8> elf;
    const std::vector<u8> img = disc_image(elf);
    const Disc disc(IsoImage(image_in_memory(img)), rac1_layout());

    CHECK(disc.toc().size() == 0x2960);
    CHECK(disc.level_ids() == std::vector<u32>{3});
    CHECK(disc.levels()[0].table_index == 1);
    CHECK(disc.boot_executable_path() == "/SCUS_971.99");
    CHECK(disc.boot_executable() == elf);

    check_level_lumps(img, disc);

    const auto streams = disc.level_stream_lumps(3);

    CHECK((streams == std::vector<StreamLump>{{"music/000", 1518, 0x50}}));
    CHECK(disc.read_lump(streams[0]) == slice(img, 1518 * kSs, 0x50));
    bool threw = false;

    // A level not on the disc is refused.
    try {
        (void)disc.level(4);
    } catch (const AssetError&) {
        threw = true;
    }

    CHECK(threw);
}

// Returns the test disc with global lumps added: a save_game of 2 sectors, a bare sector, a
// movie and a VAG.
std::vector<u8> global_lumps_image() {
    std::vector<u8> elf;
    std::vector<u8> img = disc_image(elf);
    const std::size_t toc = 1500 * kSs;

    put32(img, toc + 0x10, 1520);  // save_game: 2 sectors
    put32(img, toc + 0x14, 2);
    put32(img, toc + 0xf00, 1541);  // qwark_boss_audio[0]: a bare sector, neither VAG nor WAD
    put32(img, toc + 0x17f8 + std::size_t{3} * 8, 1530);  // mpegs[3]: 100 bytes
    put32(img, toc + 0x17f8 + std::size_t{3} * 8 + 4, 100);
    // help_audio[5]: a VAG of 0x30 + 0x40 bytes.
    put32(img, toc + 0x1ab8 + std::size_t{5} * 4, 1540);
    std::memcpy(img.data() + 1540 * kSs, "VAGp", 4);
    img[1540 * kSs + 0x0f] = 0x40;

    return img;
}

// Checks that `plan`, the plan of global_lumps_image's disc, lists the expected paths in order.
void check_plan_paths(const std::vector<DiscFile>& plan) {
    std::vector<std::string> paths;

    paths.reserve(plan.size());

    // The planned paths, in order.
    for (const DiscFile& f : plan) {
        paths.push_back(f.path);
    }

    CHECK(
        (paths
         == std::vector<std::string>{
             "boot/DATA/A.BIN",
             "boot/SCUS_971.99",
             "boot/SYSTEM.CNF",
             "toc.bin",
             "global/save_game.bin",
             "global/qwark_boss_audio/000.bin",
             "global/mpegs/003.bin",
             "global/help_audio/005.bin",
             "levels/03/level_header.bin",
             "levels/03/overlay.bin",
             "levels/03/core_index.bin",
             "levels/03/gs_ram.bin",
             "levels/03/core_data.bin",
             "levels/03/gameplay_ntsc.bin",
             "levels/03/music/000.bin"
         })
    );
}

// Checks the global lumps of `disc`, global_lumps_image's disc, and its save_game lump.
void check_global_lumps(const Disc& disc) {
    const auto g = disc.global_lumps();

    CHECK(
        (g
         == std::vector<StreamLump>{
             {"save_game", 1520, 0x1000},
             {"qwark_boss_audio/000", 1541, 0x800},
             {"mpegs/003", 1530, 100},
             {"help_audio/005", 1540, 0x70}
         })
    );
    CHECK(disc.save_game_lump().size() == 0x1000);
}

// Checks that the planned file `f`, when it is one of level 3's files `l` has, reads from `disc`
// as the level's reader gives it.
void check_planned_file(const Disc& disc, const LevelFiles& l, const DiscFile& f) {
    // Only level 3's files.
    if (!f.path.starts_with("levels/03/")) {
        return;
    }

    const auto m = l.file(f.path.substr(10));

    // A file the level has.
    if (m) {
        CHECK(disc.iso().read_bytes(f.offset, f.bytes) == m->to_vector());
    }
}

// Checks the global lumps, the plan of every file on the disc, and that its ranges match the
// readers.
void global_lumps_and_plan() {
    const std::vector<u8> img = global_lumps_image();
    const Disc disc(IsoImage(image_in_memory(img)), rac1_layout());

    check_global_lumps(disc);

    const auto plan = disc.archive_files();

    check_plan_paths(plan);

    // Every planned range reproduces what the member readers return.
    const LevelFiles l = disc.level(3);

    // Each planned level file read through the plan matches the level's reader.
    for (const DiscFile& f : plan) {
        check_planned_file(disc, l, f);
    }

    CHECK((plan[3] == DiscFile{"toc.bin", u64{1500} * 2048, 0x2960}));
    CHECK(plan[9].offset == 1515 * 2048 + 0x80);
    const auto group = disc.level_group_files(3);

    CHECK(group.size() == 6 && group.front().path == "levels/03/level_header.bin");
}

// Checks the plan of a disc shaped as rac1's, with its scenes in both regions.
void rac1_shaped_disc() {
    const std::vector<u8> img = rac1_disc("SCES_509.16", fake_elf("Ratchet & Clank"));
    const Disc disc(IsoImage(image_in_memory(img)), rac1_layout());
    std::vector<std::string> paths;

    // The planned paths, in order.
    for (const DiscFile& f : disc.archive_files()) {
        paths.push_back(f.path);
    }

    CHECK(
        (paths
         == std::vector<std::string>{
             "boot/SCES_509.16",
             "boot/SYSTEM.CNF",
             "toc.bin",
             "global/save_game.bin",
             "global/credits_images_pal/000.bin",
             "global/mpegs/021.bin",
             "global/mpegs/040.bin",
             "levels/01/level_header.bin",
             "levels/01/overlay.bin",
             "levels/01/core_data.bin",
             "levels/01/gameplay_ntsc.bin",
             "levels/01/gameplay_pal.bin",
             "levels/01/scene/00_ntsc.bin",
             "levels/01/scene/00_pal.bin"
         })
    );
    const auto region = disc.scene_region(1, 0, false);

    CHECK(region && region->size() == 2 * kSs);
    CHECK(!disc.scene_region(1, 1, false));
    CHECK(!disc.scene_speech(1, 0, 0));
}

// Checks that a disc of a game whose layout is not known is refused.
void unknown_layouts_refuse() {
    const GameVersion* rac2 = find_version("rac2-ntsc");

    CHECK(rac2 != nullptr);

    // Without rac2's version there is nothing more to check.
    if (!rac2) {
        return;
    }

    std::vector<u8> elf;
    bool threw = false;

    // Only an AssetError counts.
    try {
        const Disc d(IsoImage(image_in_memory(disc_image(elf))), disc_layout(*rac2));
    } catch (const AssetError&) {
        threw = true;
    }

    CHECK(threw);
}

// Checks the size probed for a lump: a sector when unknown, the WAD's own size when there is one.
void probes() {
    CHECK(probe_lump_size(std::vector<u8>(64, 0)).bytes == 2048);
    CHECK(!probe_lump_size(std::vector<u8>(64, 0)).exact);
    const std::vector<u8> w = {'W', 'A', 'D', 0x34, 0x12, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

    CHECK(probe_lump_size(w).bytes == 0x1234 && probe_lump_size(w).exact);
}

// Characterisation tests: they pin today's behaviour of the level group's file list and the global
// lumps for the conventions refactor.

// Whether listing level 3's group of files on `img` throws.
bool group_throws(const std::vector<u8>& img) {
    // Open the disc and list the group; only an AssetError counts.
    try {
        const Disc disc(IsoImage(image_in_memory(img)), rac1_layout());

        (void)disc.level_group_files(3);
    } catch (const AssetError&) {
        return true;
    }

    return false;
}

// A level whose data range is empty, or whose member runs past the data container, is refused.
void test_a_level_group_with_a_bad_data_range_throws() {
    std::vector<u8> elf;
    const std::size_t h = kHeaderSector * kSs;
    std::vector<u8> no_size = disc_image(elf);

    put32(no_size, h + 12, 0);
    CHECK(group_throws(no_size));
    std::vector<u8> no_start = disc_image(elf);

    put32(no_start, h + 8, 0);
    CHECK(group_throws(no_start));
    std::vector<u8> past = disc_image(elf);

    put32(past, (kHeaderSector + 5) * kSs + 4, 0x1000);  // the overlay: 0x80 + 0x1000 bytes
    CHECK(group_throws(past));
}

// A negative sector or size in a level's gameplay range is refused.
void test_a_level_group_with_a_negative_range_throws() {
    std::vector<u8> elf;
    const std::size_t h = kHeaderSector * kSs;
    std::vector<u8> start = disc_image(elf);

    put32(start, h + 16, -1);
    CHECK(group_throws(start));
    std::vector<u8> size = disc_image(elf);

    put32(size, h + 20, -1);
    CHECK(group_throws(size));
}

// Global fields at 0x20 on: a byte range twice under one name, an absent bare sector, and a sector
// range with a zero start.
constexpr GlobalField kOddFields[] = {
    {"twice", 0x20, 1, FieldKind::SectorByteRange},
    {"twice", 0x28, 1, FieldKind::SectorByteRange},
    {"absent", 0x30, 1, FieldKind::Sector},
    {"zero_start", 0x34, 1, FieldKind::SectorRange},
};

// A name seen again gets a ".2" suffix, an absent sector is left out, and a zero start with a size
// is kept.
void test_global_lumps_name_repeats_and_keep_a_zero_start() {
    std::vector<u8> elf;
    std::vector<u8> img = disc_image(elf);
    const std::size_t toc = 1500 * kSs;
    DiscLayout layout = rac1_layout();

    layout.global_fields = kOddFields;
    put32(img, toc + 0x20, 1530);
    put32(img, toc + 0x24, 10);
    put32(img, toc + 0x28, 1531);
    put32(img, toc + 0x2c, 20);
    put32(img, toc + 0x38, 2);
    const Disc disc(IsoImage(image_in_memory(img)), layout);

    CHECK(
        (disc.global_lumps()
         == std::vector<StreamLump>{
             {"twice", 1530, 10}, {"twice.2", 1531, 20}, {"zero_start", 0, 2 * kSs}
         })
    );
}

// A negative bare sector, or a range with a negative start or size, is refused.
void test_global_lumps_with_a_negative_entry_throw() {
    static constexpr GlobalField kSector[] = {{"neg", 0x20, 1, FieldKind::Sector}};
    static constexpr GlobalField kRange[] = {{"neg", 0x20, 1, FieldKind::SectorRange}};

    const std::tuple<std::span<const GlobalField>, s32, s32> cases[] = {
        {kSector, -5, 0},
        {kRange, -5, 1},
        {kRange, 5, -1},
    };

    // Each case: the field, then the entry's start and size.
    for (const auto& [fields, start, size] : cases) {
        std::vector<u8> elf;
        std::vector<u8> img = disc_image(elf);
        DiscLayout layout = rac1_layout();
        bool threw = false;

        layout.global_fields = fields;
        put32(img, 1500 * kSs + 0x20, start);
        put32(img, 1500 * kSs + 0x24, size);

        // Open the disc and read its lumps; only an AssetError counts.
        try {
            const Disc disc(IsoImage(image_in_memory(img)), layout);

            (void)disc.global_lumps();
        } catch (const AssetError&) {
            threw = true;
        }

        CHECK(threw);
    }
}

}  // namespace

// Runs each check; the exit code is 1 when any of them failed.
int main() {
    layouts();
    reads_toc_boot_and_level_lumps();
    global_lumps_and_plan();
    rac1_shaped_disc();
    unknown_layouts_refuse();
    probes();
    test_a_level_group_with_a_bad_data_range_throws();
    test_a_level_group_with_a_negative_range_throws();
    test_global_lumps_name_repeats_and_keep_a_zero_start();
    test_global_lumps_with_a_negative_entry_throw();

    return openrac::test::result();
}
