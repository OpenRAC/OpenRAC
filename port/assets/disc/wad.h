// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-formats/src/wad.rs and
// docs/formats/disc_layout.md section 3: ISC License, Copyright (c) 2026 ReRAC contributors.
//
// Insomniac's "WAD" compression: a byte-oriented LZ77 stream behind a
// 16-byte header ("WAD", the compressed size including the header, nine free
// bytes). It has nothing to do with Doom's WAD archives. Every compressed lump
// of the disc uses it: a level's core data and gameplay files, HUD banks,
// scene chunks, the global lumps.
//
// The decoder follows ReRAC's, which decodes all 4674 streams of the NTSC-U
// disc (each level's decompressed core data has the size its core index
// records). The far-match displacement 0x4000 * (A + 1) is the form verified
// there; A = 1 is never seen on that disc.
//
// The encoder follows the format's rules as ReRAC's spec states them (3.5):
// two literal packets are never adjacent, 1 to 3 literal bytes ride in the
// packet before them (a dummy packet when there is none), no packet crosses
// a 0x2000-byte chunk of the stream (a pad packet and filler before it), and
// far matches never set A. Its output decodes with the decoder here; it is not
// byte-identical to Insomniac's compressor, and whether the game accepts it
// has not been tried.

#pragma once

#include <vector>

#include "assets/bytes.h"

namespace openrac::assets::disc {

// The size of a stream's header ("WAD", its size, nine free bytes) (documented: ReRAC's
// disc_layout.md section 3).
inline constexpr std::size_t kWadHeaderSize = 0x10;

// The first bytes are a WAD header.
bool is_wad(ByteView bytes);

// The whole stream's size in bytes, header included. Throws when `bytes` is
// not a WAD stream.
u32 wad_compressed_size(ByteView bytes);

// Decompresses the stream at the start of `bytes` (bytes after its
// compressed size are ignored). Throws AssetError on a malformed stream.
std::vector<u8> wad_decompress(ByteView bytes);

// What wad_decompress_as_game gives.
struct GameWadOutput {
    std::vector<u8> bytes;  // What the routine writes, the bytes past `size` included.
    std::size_t size = 0;   // The routine's result: the output's size.
};

// Decompresses the stream as the game's own routine reads it (Going Commando's 0x0029D4D0,
// checked against the NTSC-U disc; Deadlocked's routine uses this too, not checked). Clean streams
// give the same output as wad_decompress. On a stream whose header and packets disagree (the
// game's map cache can make one) the routine:
//   - checks the compressed size only between packets, so the last packet may read past it;
//   - goes on at the next 0x2000-byte chunk after a pad packet;
//   - stores 3 little literal bytes, so up to 2 bytes past the output get written;
//   - lets a match reach back before the output.
// It traps on a literal packet right after literal bytes; this throws AssetError there.
// `memory` starts at the header and holds all that may be read; `before` is the memory before
// the output.
GameWadOutput wad_decompress_as_game(ByteView memory, ByteView before);

// Compresses `data` into a WAD stream that wad_decompress turns back into it.
std::vector<u8> wad_compress(ByteView data);

}  // namespace openrac::assets::disc
