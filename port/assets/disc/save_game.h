// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-formats/src/save_game.rs
// (spec: docs/plan/game_state.md sections 1 to 4): ISC License, Copyright (c) 2026 ReRAC
// contributors.
//
// RAC1's saved game as it is on the memory card: the chunk descriptors, the
// save%d.bin file (a header, the global section and 20 level sections), its
// CRC-16 and the disc's save_game lump (the card's icon files and the blank
// template). Nothing here is copied from the disc: only layouts and the CRC
// are code.
//
//   Descriptor (16 bytes): {u32 address, u32 size, s32 id, s32 restore
//     status}, ended by address 0. A per-level chunk of level slot L lives at
//     address + L * size.
//   Section (NTSC-U PrepData 0x20ad78): {u32 data size, u32 crc16(data)}, then
//     chunks {s32 id, u32 size, bytes[size], pad to 4} and the terminator
//     {s32 -1, u32 0}. PrepData does not write the pad bytes (they are whatever
//     the buffer held), so Chunk keeps them for byte-exact round trips.
//   File: {u32 global size, u32 level size}, the global section at 8, level
//     section L at 8 + global size + L * level size.

#pragma once

#include <array>
#include <span>
#include <string>
#include <vector>

#include "assets/bytes.h"

namespace openrac::assets::disc {

inline constexpr std::size_t kSaveLevelSlots = 20;  // 19 levels are used
inline constexpr std::size_t kSaveSlots = 5;        // save0.bin .. save4.bin
// The longest data save_crc16 sums; longer data sums to 0 (seen in game code: memcard_Checksum).
inline constexpr std::size_t kCrcMaxLength = 0x1800;

// The chunk id that ends a section (seen in game code: PrepData).
inline constexpr s32 kChunkEndId = -1;

// One chunk descriptor: where a chunk of game state lies in EE memory and its id (file comment).
struct ChunkDesc {
    u32 address;  // level slot 0 for per-level chunks
    u32 size;     // bytes of one slot's chunk
    s32 id;       // the id the section stores it under

    // Returns the address of the chunk for level slot `slot`.
    [[nodiscard]] u32 address_for(std::size_t slot) const {
        return address + static_cast<u32>(slot) * size;
    }

    bool operator==(const ChunkDesc&) const = default;
};

// NTSC-U memcard_GetDataSize 0x20ac88: 8 + sum(align4(size) + 8) + 8, the
// section's size with its header.
std::size_t section_size(std::span<const ChunkDesc> descs);

// NTSC-U memcard_Checksum 0x20acc0: CRC-16, MSB first, the register seeded
// with 0xedb88320 (only its low 16 bits matter: init 0x8320), polynomial
// 0x1f45, no final xor; 0 above kCrcMaxLength bytes.
u16 save_crc16(std::span<const u8> data);

// One chunk of a section.
struct Chunk {
    s32 id;                // the descriptor's id
    std::vector<u8> data;  // the chunk's bytes
    std::vector<u8> pad;   // the bytes after data up to 4-byte alignment

    // Makes a chunk of `data` with zero pad bytes.
    static Chunk make(s32 id, std::vector<u8> data);

    bool operator==(const Chunk&) const = default;
};

// One section of a save file: its chunks, in order.
struct Section {
    // The chunks, in the order the section holds them.
    std::vector<Chunk> chunks;

    // Decoded: the stored CRC was non-zero and matched (NTSC-U TestChecksum
    // 0x20ad38); the game restores nothing from a section that fails.
    bool crc_ok = true;

    // Returns the first chunk with `id`, or null.
    [[nodiscard]] const Chunk* chunk(s32 id) const;

    // Returns the size encode() gives, header and terminator included.
    [[nodiscard]] std::size_t encoded_size() const;

    // Returns the section's bytes: the header with a fresh CRC, the chunks and the terminator.
    [[nodiscard]] std::vector<u8> encode() const;

    // Reads a section from `bytes`. Throws when a chunk runs past the data; a bad CRC only clears
    // `crc_ok`.
    static Section decode(ByteView bytes);

    bool operator==(const Section&) const = default;
};

// One save%d.bin file: the global section and one section per level slot.
struct SaveFile {
    Section global;                               // the state of the whole game
    std::array<Section, kSaveLevelSlots> levels;  // each level slot's state

    // Reads a save file from its bytes; throws when its sizes do not fit them.
    static SaveFile parse(ByteView bytes);

    // Returns the whole file's bytes.
    [[nodiscard]] std::vector<u8> to_bytes() const;  // NTSC-U MakeWholeSave 0x20abb0

    // The incremental save (NTSC-U memcard_Save 0x20b178): writes the global
    // section at 8 and level section `level` in place; the header and the
    // other level sections keep what the card held.
    void write_incremental(std::size_t level, std::span<u8> card_file) const;
};

// Returns the name of save slot `slot`'s file on the card ("save0.bin").
std::string save_file_name(std::size_t slot);

// The names of the card's icon files, which the save_game lump holds.
inline constexpr std::string_view kIconSysName = "icon.sys";
inline constexpr std::string_view kStaticIcoName = "static.ico";

// NTSC-U memcard_GetName 0x209030: the card directory from SYSTEM.CNF's bytes
// (BOOT2 = cdrom0:\SCUS_971.99;1 gives /BASCUS-97199RATCHET; a 'E' at byte 18
// gives /BE...).
std::string card_directory(ByteView system_cnf);

// The global save_game lump: {icon.sys offset, size, static.ico offset, size,
// template offset, size} then the parts.
struct SaveGameLump {
    std::vector<u8> icon_sys;    // the card's icon.sys
    std::vector<u8> static_ico;  // the card's static.ico
    std::vector<u8> blank_save;  // the template every new save slot starts as

    // Splits the lump into its parts; throws when one runs past it.
    static SaveGameLump parse(ByteView lump);
};

}  // namespace openrac::assets::disc
