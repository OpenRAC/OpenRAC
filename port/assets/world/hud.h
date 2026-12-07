// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-formats/src/hud.rs:
// ISC License, Copyright (c) 2026 ReRAC contributors.
//
// A level's HUD graphics: the hud_header lump and its five hud banks.
// Specification: ReRAC's docs/plan/hud_text.md section 1. Addresses are
// NTSC-U level01.
//
// The header (copied to the HUD heap by LoadHudBanks, 0x253e28) holds four
// tables, every offset from the header:
// - icons ({u16 id, u16 frame_count, u16 first_frame, u8 anim_mode, u8
//   ticks_per_frame}, ending with id 0xffff): Hud_GetIconIndex (0x24a4e0)
//   scans them; GetIconFrame (0x24fe10) turns (icon, k) into a frame;
// - frames ({s16 palette, s16 texture});
// - palettes ({u32 offset | 0x80000000, u16 runtime CBP, pad}): 256 RGBA32
//   entries in CSM1 order at `offset` in their bank;
// - textures ({u32 offset | 0x80000000, u16 runtime TBP, u8 log2 width, u8
//   log2 height}): 8-bit indices at `offset` in their bank.
// Bank b owns palettes palette_total[b - 1] .. palette_total[b] and the same
// for textures (LinkHudBank, 0x24a848, clears bit 31 and adds the bank's
// address). The banks are WAD-compressed on the disc; these readers take them
// decompressed.

#pragma once

#include <array>
#include <optional>
#include <utility>
#include <vector>

#include "assets/bytes.h"
#include "assets/image.h"
#include "assets/version.h"

namespace openrac::assets {

// The number of hud banks a level has.
inline constexpr std::size_t kHudBanks = 5;
inline constexpr std::size_t kHudHeaderSize = 0xb4;  // the icon table follows on every level

// hud_header +0x00..+0xb4. Every per-bank array has 8 entries of which the
// first 5 are used; +0x74 and +0x94 are run-time fields, 0 on the disc.
struct HudHeader {
    u16 icon_count = 0;                      // including the terminator
    u16 frame_count = 0;                     // +0x02: entries in the frame table
    u32 icon_offset = 0;                     // +0x04: the icon table, from the header's start
    u32 frame_offset = 0;                    // +0x08: the frame table, from the header's start
    u32 palette_offset = 0;                  // +0x0c: the palette table, from the header's start
    u32 texture_offset = 0;                  // +0x10: the texture table, from the header's start
    std::array<u32, 8> palette_total{};      // +0x14: cumulative palettes per bank
    std::array<u32, 8> texture_total{};      // +0x34: cumulative textures per bank
    std::array<u32, 8> bank_size{};          // +0x54: decompressed size, 0 absent
    std::array<u32, 8> runtime_bank_base{};  // +0x74: run time, 0 on the disc
    std::array<u32, 8> runtime_stash{};      // +0x94: run time, 0 on the disc
};

// anim_mode drives the per-slot frame animation: 0 static, 1 loop, 2
// ping-pong, 3 ping-pong with a random pause.
struct HudIcon {
    u16 id = 0;              // the id the game asks for
    u16 frame_count = 0;     // frames in the animation
    u16 first_frame = 0;     // index of its first frame in the frame table
    u8 anim_mode = 0;        // 0 to 3, as above
    u8 ticks_per_frame = 0;  // ticks each frame shows
};

// One frame: the palette and texture entries it draws with (-1 for none).
struct HudFrame {
    s16 palette = 0;  // index into the palette table
    s16 texture = 0;  // index into the texture table
};

// A palette entry: where its colours are in the bank (bit 31 is a flag the loader clears), and
// the GS address the game fills in at run time.
struct HudPalette {
    u32 offset_flags = 0;  // the offset in the bank, with the flag in bit 31
    u16 cbp = 0;           // the GS palette address, set at run time

    // Returns the offset without the flag bit.
    [[nodiscard]] std::size_t offset() const { return offset_flags & 0x7fff'ffff; }
};

// A texture entry: where its pixels are in the bank, the GS address the game fills in at run
// time, and the log2 of each side.
struct HudTexture {
    u32 offset_flags = 0;  // the offset in the bank, with the flag in bit 31
    u16 tbp = 0;           // the GS texture address, set at run time
    u8 log2_width = 0;     // log2 of the width in texels
    u8 log2_height = 0;    // log2 of the height in texels

    // Returns the offset without the flag bit.
    [[nodiscard]] std::size_t offset() const { return offset_flags & 0x7fff'ffff; }

    // Returns the width in texels.
    [[nodiscard]] u32 width() const { return u32{1} << (log2_width & 0x1f); }

    // Returns the height in texels.
    [[nodiscard]] u32 height() const { return u32{1} << (log2_height & 0x1f); }
};

// Reads the header's fixed part; throws when `game`'s layout is unknown or `header` is short.
HudHeader read_hud_header(Game game, ByteView header);

// A level's HUD set with copies of its decompressed banks.
class HudSet {
public:
    // Absent banks are empty views.
    static HudSet read(Game game, ByteView header, const std::array<ByteView, kHudBanks>& banks);

    // Returns the header's fixed part.
    [[nodiscard]] const HudHeader& header() const { return m_header; }

    // Returns the icon table, the terminator included.
    [[nodiscard]] const std::vector<HudIcon>& icons() const { return m_icons; }

    // Returns the frame table.
    [[nodiscard]] const std::vector<HudFrame>& frames() const { return m_frames; }

    // Returns the palette table.
    [[nodiscard]] const std::vector<HudPalette>& palettes() const { return m_palettes; }

    // Returns the texture table.
    [[nodiscard]] const std::vector<HudTexture>& textures() const { return m_textures; }

    // The bank owning palette i, or nothing past the totals.
    [[nodiscard]] std::optional<std::size_t> palette_bank(std::size_t i) const;
    // The bank owning texture i, or nothing past the totals.
    [[nodiscard]] std::optional<std::size_t> texture_bank(std::size_t i) const;

    // Hud_GetIconIndex: a linear scan; a missing id gives the terminator's index.
    [[nodiscard]] std::size_t icon_index(u16 id) const;

    // GetIconFrame(id, k) with every bank resident: first_frame + k when the
    // icon exists and k < frame_count, else frame 0. (The game also gives 0
    // while the frame's bank is not loaded.)
    [[nodiscard]] std::size_t icon_frame(u16 id, s32 k) const;

    // The size of frame i in texels.
    [[nodiscard]] std::optional<std::pair<u32, u32>> frame_size(std::size_t i) const;

    // Frame i's indices and palette, borrowed from this set.
    [[nodiscard]] IndexedImage frame_image(std::size_t i) const;

    // Frame i as RGBA, with `alpha` choosing how the GS alpha maps to 0..255.
    [[nodiscard]] RgbaImage decode_frame(std::size_t i, GsAlpha alpha) const;

private:
    // The header and its four tables, copied so the set outlives the lump it was read from.
    HudHeader m_header;                  // the fixed part
    std::vector<HudIcon> m_icons;        // the icon table
    std::vector<HudFrame> m_frames;      // the frame table
    std::vector<HudPalette> m_palettes;  // the palette table
    std::vector<HudTexture> m_textures;  // the texture table

    // The decompressed banks, copied; an absent bank is empty.
    std::array<std::vector<u8>, kHudBanks> m_banks;
};

}  // namespace openrac::assets
