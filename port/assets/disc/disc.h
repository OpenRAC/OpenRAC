// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-formats/src/disc.rs
// (spec: docs/formats/disc_layout.md sections 1 and 2): ISC License, Copyright (c) 2026
// ReRAC contributors.
//
// A game disc: its ISO 9660 file system, its table of contents and the lumps
// the table points at, read straight from the player's image.
//
// The lump plan (archive_files) is ReRAC's "Tier 0" layout, the one its
// per-file SHA-1 table of the NTSC-U disc names: boot/<file> for every file of
// the file system, toc.bin, global/<field>[/NNN].bin for the global header and
// levels/NN/ per level: level_header.bin, the members of the level's data
// container (overlay.bin, core_index.bin, core_data.bin, ...), the gameplay
// and occlusion ranges, then its audio and scene lumps. Every file is one
// contiguous byte range of the image, kept exactly as on the disc.
//
// Only games whose layout is known can be opened (toc.h: RAC1, both regions).

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "assets/disc/iso9660.h"
#include "assets/disc/level.h"
#include "assets/disc/toc.h"

namespace openrac::assets::disc {

// One level the table of contents names, with its header read.
struct TocLevel {
    std::size_t table_index;  // slot in the level table
    u32 header_sector;        // first sector of the level's header
    LevelHeader header;       // the header, parsed
};

// One file of the lump plan: `bytes` bytes of the image at byte `offset`,
// written as `path` (relative, "/"-separated).
struct DiscFile {
    std::string path;  // where it is written, under the archive's root
    u64 offset;        // first byte in the image
    u64 bytes;         // length in bytes

    bool operator==(const DiscFile&) const = default;
};

// The raw lumps of one level's "level group", as on the disc. A member is
// absent when its range is empty.
struct LevelFiles {
    u32 id = 0;                              // the level's id, NN of levels/NN
    LevelHeader header{};                    // the level's header, parsed
    std::vector<u8> level_header;            // the header's sectors' first 0x2434 bytes
    std::optional<std::vector<u8>> overlay;  // the level's program

    std::optional<std::vector<u8>> sound_bank;  // the level's sound bank
    std::optional<std::vector<u8>> core_index;  // the core header and its tables (level.h)
    std::optional<std::vector<u8>> gs_ram;      // the GS RAM image
    std::optional<std::vector<u8>> hud_header;  // the HUD's header
    std::array<std::optional<std::vector<u8>>, 5> hud_banks;  // the HUD's banks
    std::optional<std::vector<u8>> core_data;                 // still WAD-compressed

    std::optional<std::vector<u8>> gameplay_ntsc;  // whole sectors
    std::optional<std::vector<u8>> gameplay_pal;   // whole sectors
    std::optional<std::vector<u8>> occlusion;      // whole sectors

    // (file name under levels/NN/, bytes) of every present member, in plan order. The views point
    // into this LevelFiles.
    [[nodiscard]] std::vector<std::pair<std::string, ByteView>> files() const;

    // Returns the present member called `name` (as files() names it), or nothing.
    [[nodiscard]] std::optional<ByteView> file(std::string_view name) const;
};

// An opened game disc: the image, its layout and its table of contents with the level headers.
// Move-only, as the image is. Reads go to the image as they are asked for.
class Disc {
public:
    // Reads the table of contents and every level header it names. Throws
    // AssetError when the layout is not known or the table is not there.
    Disc(IsoImage iso, const DiscLayout& layout);

    // Opens the image or set-up folder at `image` (IsoImage::open) and reads it as `layout` says.
    static Disc open(const std::filesystem::path& image, const DiscLayout& layout);

    // Returns the disc's file system.
    [[nodiscard]] const IsoImage& iso() const { return m_iso; }

    // Returns the layout the disc was opened with.
    [[nodiscard]] const DiscLayout& layout() const { return *m_layout; }

    // The table of contents as the game keeps it.
    [[nodiscard]] const std::vector<u8>& toc() const { return m_toc; }

    // Returns the levels the table names, in table order.
    [[nodiscard]] const std::vector<TocLevel>& levels() const { return m_levels; }

    // Level ids (= NN of levels/NN) in table order.
    [[nodiscard]] std::vector<u32> level_ids() const;

    // The boot executable's disc path, from SYSTEM.CNF's BOOT2.
    [[nodiscard]] std::string boot_executable_path() const;

    // The boot executable; falls back to the first root file starting with
    // "\x7fELF" when SYSTEM.CNF names no existing file.
    [[nodiscard]] std::vector<u8> boot_executable() const;

    // The level group of level `id`.
    [[nodiscard]] LevelFiles level(u32 id) const;

    // The level group's files in plan order (levels/NN/level_header.bin, the
    // data container's members, gameplay and occlusion), without reading them.
    [[nodiscard]] std::vector<DiscFile> level_group_files(u32 id) const;

    // Every global lump in table order; `name` is the path under global/
    // without ".bin". Empty entries are skipped; a repeated name gets ".2", ".3".
    [[nodiscard]] std::vector<StreamLump> global_lumps() const;

    // The audio and scene lumps of level `id`.
    [[nodiscard]] std::vector<StreamLump> level_stream_lumps(u32 id) const;

    // Reads the bytes of `lump`.
    [[nodiscard]] std::vector<u8> read_lump(const StreamLump& lump) const;

    // The whole lump plan (header comment), each range checked to lie inside
    // the image.
    [[nodiscard]] std::vector<DiscFile> archive_files() const;

    // The global save_game lump (whole sectors).
    [[nodiscard]] std::vector<u8> save_game_lump() const;

    // Scene k's region file of level `id` (chunks and sentinel), or nothing.
    [[nodiscard]] std::optional<std::vector<u8>> scene_region(
        u32 id, std::size_t k, bool pal
    ) const;

    // Scene k's speech VAG of level `id` in language `lang`, or nothing.
    [[nodiscard]] std::optional<std::vector<u8>> scene_speech(
        u32 id, std::size_t k, std::size_t lang
    ) const;

private:
    // Returns the level `id` of the table; throws when the table has none.
    [[nodiscard]] const TocLevel& toc_level(u32 id) const;

    // Reads the sectors of `r`; nothing when it is empty, a throw when it is negative.
    [[nodiscard]] std::optional<std::vector<u8>> sector_range(SectorRange r) const;

    // Returns the byte length of the lump that starts at `sector`, from its first sector.
    [[nodiscard]] u64 probe(u32 sector) const;

    IsoImage m_iso;                  // The image's file system.
    const DiscLayout* m_layout;      // The layout; one of toc.h's tables, which outlive the disc.
    std::vector<u8> m_toc;           // The table of contents' bytes.
    std::vector<TocLevel> m_levels;  // The levels it names, in table order.
};

}  // namespace openrac::assets::disc
