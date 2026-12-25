// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A texture pack's pictures that are not PNGs (docs/port/TEXTURE_PACKS.md), read into RGBA8 on
// the CPU so that a pack works the same on every platform and GPU:
// - KTX2 with Basis Universal (UASTC or ETC1S), or plain RGBA8 (Zstandard or none). Basis is also
//   transcoded to the block format the GPU reads (BC7 or ASTC 4x4), which the GPU keeps instead.
//   Formats only some GPUs read (BC1-BC7, ASTC, ETC2) are refused in a file, so no pack works on
//   one device only.
// - SVG, drawn at four times the size of the texture it replaces (ThorVG), with blur, text and
//   pictures embedded in the file. It cannot reach outside its file: no links to other files,
//   fonts or scripts are read. Its alpha is scaled to the game's: full opacity is 128.
// Pack files are untrusted: sizes are capped, and a bad file gives nothing, with the reason in
// `why`.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "polaris/assets/textures/texture.h"
#include "polaris/assets/textures/texture_pack.h"

namespace openrac::renderer::pack_pictures {

// A pack picture: RGBA8 texels, and GPU blocks when made.
using texture_pack::Picture;

// The largest picture side and texel count read (4096 x 4096 is 64 MB of RGBA8).
inline constexpr int kMaxSide = 8192;
inline constexpr std::uint64_t kMaxTexels = std::uint64_t{4096} * 4096;

// The largest files read: a KTX2 holds at most an uncompressed picture of kMaxTexels (with room
// for its mips). An SVG is text, but it may hold embedded pictures, which take room.
inline constexpr std::uintmax_t kMaxKtx2Bytes = std::uintmax_t{128} << 20;
inline constexpr std::uintmax_t kMaxSvgBytes = std::uintmax_t{16} << 20;

// A KTX2 file's bytes: its first mip level in RGBA8 and, when `blocks` names a format and the file
// is UASTC or ETC1S with sides that are multiples of 4, all its levels in that format too (the
// GPU keeps those instead of RGBA8: a quarter of the memory).
std::optional<Picture> decode_ktx2(
    std::span<const std::uint8_t> bytes, BlockFormat blocks, std::string& why
);

// The game reads texture alpha 0-128: 128 is opaque. An SVG's full opacity becomes
// kSvgMaxAlpha, unless its <svg> tag says another with data-max-alpha="0".."255".
inline constexpr int kSvgMaxAlpha = 128;

// An SVG's text drawn into width x height texels, stretched to fill them, its alpha scaled.
std::optional<Rgba8Image> rasterize_svg(std::string text, int width, int height, std::string& why);

// The max alpha an SVG asks for (see kSvgMaxAlpha).
int svg_max_alpha(std::string_view text);

// A font (TTF or OTF) that SVG text may use, by its family name. The first one added draws text
// whose font is not added.
void add_svg_font(const char* family, std::span<const std::uint8_t> bytes);

// A pack's own fonts: each .ttf or .otf file in `folder`, named by its file name without the
// extension (fonts/SimianDisplay.ttf is font-family SimianDisplay). Up to kMaxSvgFonts files of
// kMaxSvgFontBytes each.
inline constexpr int kMaxSvgFonts = 64;
inline constexpr std::uintmax_t kMaxSvgFontBytes = std::uintmax_t{16} << 20;
void add_svg_fonts(const std::filesystem::path& folder);

// The size an SVG replacing a texture of width x height is drawn at: kSvgScale times a small
// texture's size (an icon), kBigSvgScale times a bigger one's, lower where that would pass
// kMaxSvgTexels, but at least kLeastSvgScale. The longest side is at most kMaxSvgSide, and never
// below the texture's own size.
inline constexpr double kSvgScale = 8.0;
inline constexpr double kSmallTextureTexels = 128.0 * 128.0;
#if defined(__ANDROID__)
// A phone's memory is shared and its screen smaller.
inline constexpr double kBigSvgScale = 4.0;
#else
// A font page (512 x 256) stays sharp at 1440p, for 24 MB with its mip levels.
inline constexpr double kBigSvgScale = 6.0;
#endif
inline constexpr double kLeastSvgScale = 4.0;
inline constexpr double kMaxSvgTexels = 3072.0 * 1536.0;
inline constexpr int kMaxSvgSide = 4096;
std::pair<int, int> svg_size(int width, int height);

// The files, read with the caps above; the log says why one fails. An SVG is drawn at svg_size()
// of the texture it replaces, `width` x `height`.
std::optional<Picture> load_ktx2(const std::filesystem::path& file, BlockFormat blocks);
// The same for an SVG, drawn for a texture of `width` x `height`.
std::optional<Rgba8Image> load_svg(const std::filesystem::path& file, int width, int height);

}  // namespace openrac::renderer::pack_pictures
