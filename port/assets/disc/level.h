// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-formats/src/level.rs
// (spec: docs/formats/wad_layouts_rac1.md sections 2.3 to 2.5): ISC License,
// Copyright (c) 2026 ReRAC contributors.
//
// RAC1's level data: the uncompressed data container a level header points
// at (its 0x58-byte table of byte ranges: the overlay, sound bank, core index,
// GS RAM image, HUD and the WAD-compressed core data), the core index (the
// 0xbc-byte core header and its tables) and the named blocks of the
// decompressed core data. The same layout holds on NTSC-U and PAL
// (extractor/level.py reads the PAL disc with the same table).

#pragma once

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "assets/bytes.h"

namespace openrac::assets::disc {

// A range of bytes of the data container, as its header stores it.
struct ByteRange {
    s32 offset;  // First byte, from the container's start.
    s32 size;    // Length in bytes.

    // Returns whether the range has bytes in it.
    [[nodiscard]] bool present() const { return offset >= 0 && size > 0; }
};

// The header at the start of a level's data container: one range per member, in the record's
// order (documented: wad_layouts_rac1.md section 2.3).
struct LevelDataHeader {
    ByteRange overlay;                   // the level's program
    ByteRange sound_bank;                // the level's sound bank
    ByteRange core_index;                // the core header and its tables
    ByteRange gs_ram;                    // the GS RAM image
    ByteRange hud_header;                // the HUD's header
    std::array<ByteRange, 5> hud_banks;  // the HUD's banks
    ByteRange core_data;                 // WAD-compressed
};

static_assert(sizeof(LevelDataHeader) == 0x58);

// Reads the header at the start of the data container `data`; throws when it is too short.
LevelDataHeader parse_level_data_header(ByteView data);

// A table as the core header points at it: {count, offset}.
struct ArrayRange {
    s32 count;   // Entries in the table.
    s32 offset;  // First byte of the table.
};

// The core header at byte 0 of the core index. "index" offsets are relative
// to the core index, "data" offsets to the decompressed core data. The fields are in the record's
// order, named as ReRAC names them; `unknown_NN` is one whose meaning is not known, NN its offset
// (documented: wad_layouts_rac1.md section 2.4).
struct LevelCoreHeader {
    ArrayRange gs_ram;
    s32 tfrags;
    s32 occlusion;
    s32 sky;
    s32 collision;
    ArrayRange moby_classes;
    ArrayRange tie_classes;
    ArrayRange shrub_classes;
    ArrayRange tfrag_textures;
    ArrayRange moby_textures;
    ArrayRange tie_textures;
    ArrayRange shrub_textures;
    ArrayRange part_textures;
    ArrayRange fx_textures;
    s32 textures_base_offset;
    s32 part_bank_offset;
    s32 fx_bank_offset;
    s32 part_defs_offset;
    s32 sound_remap_offset;
    s32 unknown_74;
    s32 ratchet_seqs;
    s32 scene_view_size;
    s32 gadget_count;
    s32 gadget_offset;
    s32 assets_compressed_size;
    s32 assets_decompressed_size;
    s32 chrome_map_texture;
    s32 chrome_map_palette;
    s32 glass_map_texture;
    s32 glass_map_palette;
    s32 unknown_a0;
    s32 heightmap_offset;
    s32 occlusion_oct_offset;
    s32 moby_gs_stash_list;
    s32 occlusion_rad_offset;
    s32 moby_sound_remap_offset;
    s32 occlusion_rad2_offset;
};

static_assert(sizeof(LevelCoreHeader) == 0xbc);

// One entry of the core index's GS RAM table: a pixel format (PSM), a size in pixels, a GS address
// and an offset, in the record's order (documented: wad_layouts_rac1.md section 2.4).
struct GsRamEntry {
    s32 psm;      // the GS pixel format
    s16 width;    // width in pixels
    s16 height;   // height in pixels
    s32 address;  // the GS address
    s32 offset;   // offset in the GS RAM image
};

// One entry of a moby, tie or shrub class table: where the class lies in the asset data, its class
// number and the indices of its textures. `unknown_N` fields are not known yet (documented:
// wad_layouts_rac1.md section 2.4).
struct ClassEntry {
    s32 offset_in_asset_wad;      // where the class lies in the core data
    s32 o_class;                  // the class number
    s32 unknown_8;                // not known yet
    s32 unknown_c;                // not known yet
    std::array<u8, 16> textures;  // the class's textures
};

// The far-away picture a shrub class is drawn as: its size, mip levels and where its palette and
// texture lie (documented: wad_layouts_rac1.md section 2.4).
struct ShrubBillboardInfo {
    s16 width;           // width in pixels
    s16 height;          // height in pixels
    s16 max_mip;         // the last mip level
    s16 palette_offset;  // where the palette lies
    s16 texture_offset;  // where the pixels lie
    s16 mip1;            // where mip level 1 lies
    s16 mip2;            // where mip level 2 lies
    s16 mip3;            // where mip level 3 lies
};

// One entry of the shrub class table: a class entry with the shrub's billboard after it.
struct ShrubClassEntry {
    ClassEntry base;               // The class entry every kind has.
    ShrubBillboardInfo billboard;  // The shrub's billboard.
};

static_assert(sizeof(ShrubClassEntry) == 0x30);

// One entry of a texture table: where the texture's pixels lie, its size in pixels, its type, its
// palette and its mipmap (documented: wad_layouts_rac1.md section 2.4).
struct TextureEntry {
    s32 data_offset;  // where the pixels lie
    s16 width;        // width in pixels
    s16 height;       // height in pixels
    s16 type;         // the texture's type
    s16 palette;      // the palette
    s16 mipmap;       // the mipmap
    s16 pad;          // not used
};

// One entry of the gadget table: where a gadget's class lies in the asset data, its class number
// and its compressed size (documented: wad_layouts_rac1.md section 2.4).
struct GadgetEntry {
    s32 offset_in_asset_wad;  // where the class lies in the core data
    s32 class_number;         // the class number
    s32 compressed_size;      // its compressed size in bytes
    s32 pad;                  // not used
};

// A block of the decompressed core data.
struct CoreBlock {
    std::string name;    // tfrags, sky, moby_class/0042, ratchet_seq/007, ...
    std::size_t offset;  // First byte in the decompressed core data.
    std::size_t size;    // Length in bytes.
};

// A level's core index read: the core header, the tables it points at and the blocks of the core
// data they name.
struct LevelCore {
    LevelCoreHeader header;                      // The core header.
    std::vector<GsRamEntry> gs_ram;              // The GS RAM table.
    std::vector<ClassEntry> moby_classes;        // The moby class table.
    std::vector<ClassEntry> tie_classes;         // The tie class table.
    std::vector<ShrubClassEntry> shrub_classes;  // The shrub class table.
    std::vector<TextureEntry> tfrag_textures;    // The tfrags' texture table.
    std::vector<TextureEntry> moby_textures;     // The mobys' texture table.
    std::vector<TextureEntry> tie_textures;      // The ties' texture table.
    std::vector<TextureEntry> shrub_textures;    // The shrubs' texture table.
    std::vector<GadgetEntry> gadgets;            // The gadget table.
    std::vector<s32> ratchet_seqs;               // Ratchet's 256 sequence offsets; empty when none.
    // Every block, sized by the boundary rule: a block runs to the next known
    // start offset.
    std::vector<CoreBlock> blocks;

    // The bytes of the first block named `name` in the decompressed core data `data`. Nothing when
    // there is no such block or it runs past `data`.
    [[nodiscard]] std::optional<ByteView> block(ByteView data, std::string_view name) const;
};

// Reads the core index `index`; `data_size` is the decompressed core data's size, where the last
// block ends. Throws when a table runs past the index.
LevelCore parse_level_core(ByteView index, std::size_t data_size);

// The level height grid (core header +0xa4, a data offset): s32 width, s32
// rows, f32 low, f32 high, then u8 cells[rows][width]. ReRAC finds it on
// levels 08, 12 and 14 of NTSC-U, whose weather reads it (NTSC-U 0x278020).
struct HeightGrid {
    s32 width;              // cells in a row
    s32 rows;               // rows of cells
    f32 low;                // the height of cell value 255
    f32 high;               // the height of cell value 0
    std::vector<u8> cells;  // rows * width cells, row after row

    // Nothing when the offset is 0 or the grid does not fit the data.
    static std::optional<HeightGrid> parse(const LevelCoreHeader& header, ByteView data);

    // (high - low) * (1 - cell / 255) + low of the cell under (x, y), the
    // coordinates truncated as the game's cvt.w.s does. Nothing outside.
    [[nodiscard]] std::optional<f32> height(f32 x, f32 y) const;
};

}  // namespace openrac::assets::disc
