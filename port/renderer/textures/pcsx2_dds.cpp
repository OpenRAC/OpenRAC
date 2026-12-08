// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A PCSX2 texture pack's DDS files: DXT1, DXT3 and DXT5 (BC1 to BC3) kept as their blocks with the
// mip levels the file has, or decoded to RGBA8, and uncompressed 32-bit files. The header layout
// is Microsoft's DDS_HEADER and DDS_PIXELFORMAT (documented: "DDS_HEADER structure" and
// "DDS_PIXELFORMAT structure" on learn.microsoft.com). The block layouts are the S3TC ones
// (documented: the EXT_texture_compression_s3tc specification).

#include <array>
#include <bit>
#include <fstream>

#include "renderer/textures/pcsx2_pack.h"

namespace openrac::renderer::pcsx2_pack {
namespace {

// ---- Header ----

constexpr std::size_t kHeaderBytes = 128;  // "DDS " and the 124-byte DDS_HEADER
constexpr std::size_t kSizeAt = 4;         // dwSize, 124
constexpr std::size_t kFlagsAt = 8;        // dwFlags
constexpr std::size_t kHeightAt = 12;
constexpr std::size_t kWidthAt = 16;
constexpr std::size_t kMipCountAt = 28;     // dwMipMapCount
constexpr std::size_t kFormatSizeAt = 76;   // ddspf.dwSize, 32
constexpr std::size_t kFormatFlagsAt = 80;  // ddspf.dwFlags
constexpr std::size_t kFourCcAt = 84;       // ddspf.dwFourCC
constexpr std::size_t kBitCountAt = 88;     // ddspf.dwRGBBitCount
constexpr std::size_t kMasksAt = 92;        // ddspf.dwRBitMask, then G, B and A
constexpr std::uint32_t kHeaderSize = 124;
constexpr std::uint32_t kFormatSize = 32;
constexpr std::uint32_t kFourCcFlag = 0x4;        // DDPF_FOURCC
constexpr std::uint32_t kRgbFlag = 0x40;          // DDPF_RGB
constexpr std::uint32_t kMipCountFlag = 0x20000;  // DDSD_MIPMAPCOUNT
constexpr std::uint32_t kRgbBits = 32;

// The largest picture read: 8192 texels a side and 16M texels (64 MB as RGBA8) in all.
constexpr std::uint32_t kMostSide = 8192;
constexpr std::uint64_t kMostTexels = std::uint64_t{16} << 20;

std::uint32_t le(const std::uint8_t* data, int bytes) {
    std::uint32_t value = 0;

    // The value is little-endian: byte i holds bits 8i to 8i+7.
    for (int i = 0; i < bytes; ++i) {
        value |= std::uint32_t{data[i]} << (8 * i);
    }

    return value;
}

// What a DDS header says about the picture that follows it.
struct Header {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    BlockFormat format = BlockFormat::None;  // None: uncompressed 32-bit texels
    std::uint32_t levels = 1;                // mip levels the header names, 1 without a count
    std::array<std::uint32_t, 4> masks{};    // R, G, B and A bits of an uncompressed texel
};

// The header at the start of `stream`, or nothing for a file the pack cannot use.
std::optional<Header> read_header(std::istream& stream) {
    std::array<std::uint8_t, kHeaderBytes> bytes{};

    // The magic word and the two structure sizes tell a DDS from anything else.
    if (!stream.read(reinterpret_cast<char*>(bytes.data()), bytes.size())
        || std::string_view(reinterpret_cast<const char*>(bytes.data()), 4) != "DDS "
        || le(bytes.data() + kSizeAt, 4) != kHeaderSize
        || le(bytes.data() + kFormatSizeAt, 4) != kFormatSize) {
        return std::nullopt;
    }

    Header header;

    header.width = le(bytes.data() + kWidthAt, 4);
    header.height = le(bytes.data() + kHeightAt, 4);

    // A side of 0, or a picture past what the pack reads, is refused before anything is allocated.
    if (!header.width || !header.height || header.width > kMostSide || header.height > kMostSide
        || std::uint64_t{header.width} * header.height > kMostTexels) {
        return std::nullopt;
    }

    // The mip count is only meant when its flag is set; a count of 0 means one level.
    if ((le(bytes.data() + kFlagsAt, 4) & kMipCountFlag) != 0) {
        header.levels = std::max<std::uint32_t>(le(bytes.data() + kMipCountAt, 4), 1);
    }

    const auto flags = le(bytes.data() + kFormatFlagsAt, 4);
    const std::string_view fourcc(reinterpret_cast<const char*>(bytes.data() + kFourCcAt), 4);

    // A FourCC names the block format; DXT1, DXT3 and DXT5 are the ones PCSX2 writes.
    if (flags & kFourCcFlag) {
        // Map each FourCC to its block format; any other FourCC is refused.
        if (fourcc == "DXT1") {
            header.format = BlockFormat::Bc1;
        } else if (fourcc == "DXT3") {
            header.format = BlockFormat::Bc2;
        } else if (fourcc == "DXT5") {
            header.format = BlockFormat::Bc3;
        } else {
            return std::nullopt;
        }

        return header;
    }

    // Without one, only 32-bit RGB(A) texels are read.
    if (!(flags & kRgbFlag) || le(bytes.data() + kBitCountAt, 4) != kRgbBits) {
        return std::nullopt;
    }

    // Each mask is one channel of the texel: R, G, B, then A.
    for (std::size_t c = 0; c < header.masks.size(); ++c) {
        header.masks[c] = le(bytes.data() + kMasksAt + c * 4, 4);
    }

    return header;
}

// The mip levels a `width` x `height` picture can have, down to 1 x 1.
std::uint32_t full_chain(std::uint32_t width, std::uint32_t height) {
    return static_cast<std::uint32_t>(std::bit_width(std::max(width, height)));
}

// ---- Blocks ----

using Pixel = std::array<std::uint8_t, 4>;
using BlockAlphas = std::array<std::uint8_t, 16>;

Pixel rgb565(std::uint32_t word) {
    const auto r = (word >> 11) & 31;
    const auto g = (word >> 5) & 63;
    const auto b = word & 31;

    return {
        static_cast<std::uint8_t>((r << 3) | (r >> 2)),
        static_cast<std::uint8_t>((g << 2) | (g >> 4)),
        static_cast<std::uint8_t>((b << 3) | (b >> 2)),
        255
    };
}

// Where a block's colour half starts: BC2 and BC3 put 8 bytes of alpha before it.
const std::uint8_t* colour_half(const std::uint8_t* data, BlockFormat format) {
    constexpr std::size_t kAlphaHalf = 8;

    return data + (format == BlockFormat::Bc1 ? 0 : kAlphaHalf);
}

// Whether a BC1 block is in its three-colour mode, whose fourth colour is transparent black.
bool three_colour(const std::uint8_t* colour) {
    return le(colour, 2) <= le(colour + 2, 2);
}

// The alpha of each of a block's 16 texels, row by row.
BlockAlphas block_alphas(const std::uint8_t* data, BlockFormat format) {
    BlockAlphas result{};

    result.fill(255);
    const auto* colour = colour_half(data, format);
    const auto colour_bits = le(colour + 4, 4);
    constexpr std::uint32_t kTransparentIndex = 3;

    // BC1: only the three-colour mode's fourth colour is see-through.
    if (format == BlockFormat::Bc1) {
        // Each texel by its two-bit colour index.
        for (int i = 0; i < 16; ++i) {
            const bool clear =
                three_colour(colour) && ((colour_bits >> (2 * i)) & 3) == kTransparentIndex;
            result[i] = clear ? 0 : 255;
        }

        return result;
    }

    // BC2: four bits a texel, 17 steps of 15 to reach 255.
    if (format == BlockFormat::Bc2) {
        constexpr int kNibbleScale = 17;

        // Two texels a byte, the low nibble first.
        for (int i = 0; i < 16; ++i) {
            result[i] =
                static_cast<std::uint8_t>(((data[i / 2] >> (4 * (i % 2))) & 15) * kNibbleScale);
        }

        return result;
    }

    // BC3: two end values, then 7 steps between them, or 5 steps and 0 and 255 when the first is
    // not above the second.
    std::array<std::uint8_t, 8> alphas{data[0], data[1]};
    const int count = alphas[0] > alphas[1] ? 7 : 5;

    // The steps between the end values, each a weighted mean of the two.
    for (int i = 1; i < count; ++i) {
        alphas[i + 1] =
            static_cast<std::uint8_t>(((count - i) * alphas[0] + i * alphas[1]) / count);
    }

    alphas[7] = count == 5 ? 255 : alphas[7];
    const auto alpha_bits = std::uint64_t{le(data + 2, 4)} | (std::uint64_t{le(data + 6, 2)} << 32);

    // Each texel by its three-bit alpha index.
    for (int i = 0; i < 16; ++i) {
        result[i] = alphas[(alpha_bits >> (3 * i)) & 7];
    }

    return result;
}

// One 4x4 block of `format` decoded into `image` at `x`, `y`; texels past its edge are dropped.
void decode_block(const std::uint8_t* data, BlockFormat format, Rgba8Image& image, int x, int y) {
    const auto* colour = colour_half(data, format);
    const auto first = le(colour, 2);
    const auto second = le(colour + 2, 2);
    // BC2 and BC3 always use four colours; BC1 uses three and transparent black when ordered so.
    const bool transparent = format == BlockFormat::Bc1 && three_colour(colour);
    std::array<Pixel, 4> colours{rgb565(first), rgb565(second), Pixel{}, Pixel{}};

    // The third colour (and the fourth, below) is mixed from the two end colours, per channel.
    for (int c = 0; c < 3; ++c) {
        colours[2][c] = static_cast<std::uint8_t>(
            transparent ? (colours[0][c] + colours[1][c]) / 2
                        : (2 * colours[0][c] + colours[1][c]) / 3
        );
        colours[3][c] =
            static_cast<std::uint8_t>(transparent ? 0 : (colours[0][c] + 2 * colours[1][c]) / 3);
    }

    const auto alphas = block_alphas(data, format);
    const auto colour_bits = le(colour + 4, 4);

    // Each texel takes two bits of the index word, row by row; texels past the picture's edge are
    // dropped.
    for (int dy = 0; dy < 4 && y + dy < image.height; ++dy) {
        // Walk the texels of this row of the block.
        for (int dx = 0; dx < 4 && x + dx < image.width; ++dx) {
            const int i = dy * 4 + dx;
            auto pixel = colours[(colour_bits >> (2 * i)) & 3];

            pixel[3] = alphas[i];
            const auto offset = (static_cast<std::size_t>(y + dy) * image.width + x + dx) * 4;

            std::copy(pixel.begin(), pixel.end(), image.pixels.data() + offset);
        }
    }
}

// Each block of a level of `width` x `height` texels, with its column and row in blocks.
template <class Visit>
void each_block(std::span<const std::uint8_t> level, BlockFormat format, int width, Visit visit) {
    const std::size_t size = bytes_per_block(format);
    const std::size_t across = (static_cast<std::size_t>(width) + 3) / 4;

    // Blocks lie row by row, left to right.
    for (std::size_t at = 0; at + size <= level.size(); at += size) {
        const std::size_t block = at / size;

        visit(
            level.data() + at, static_cast<int>(block % across), static_cast<int>(block / across)
        );
    }
}

// The 32-bit texels after the header, each channel taken where its mask puts it.
std::optional<Rgba8Image> read_rgba(std::istream& stream, const Header& header) {
    // A mask names one whole byte of the texel; a missing alpha mask reads as opaque (0x80).
    std::array<int, 4> channels{};

    // Find which byte of each texel holds each channel, from the header's masks.
    for (std::size_t c = 0; c < channels.size(); ++c) {
        channels[c] = -1;

        // A channel whose mask is not one whole byte stays -1, which the check below handles.
        for (int b = 0; b < 4; ++b) {
            // This byte is the channel's when the mask covers exactly it.
            if (header.masks[c] == (0xffu << (8 * b))) {
                channels[c] = b;
            }
        }

        // Colour channels must each be a whole byte; alpha may be absent.
        if (channels[c] < 0 && (c < 3 || header.masks[c] != 0)) {
            return std::nullopt;
        }
    }

    const std::size_t stride = std::size_t{header.width} * 4;
    std::vector<std::uint8_t> row(stride);
    Rgba8Image image(static_cast<int>(header.width), static_cast<int>(header.height));
    constexpr std::uint8_t kGsOpaque = 0x80;

    // Row by row, top first, as the file holds them.
    for (std::size_t y = 0; y < header.height; ++y) {
        // A file shorter than its header says is refused.
        if (!stream
                 .read(reinterpret_cast<char*>(row.data()), static_cast<std::streamsize>(stride))) {
            return std::nullopt;
        }

        auto* output = image.pixels.data() + y * stride;

        // Copy each texel's channels to RGBA order; a channel the file lacks is filled with
        // kGsOpaque.
        for (std::size_t x = 0; x < header.width; ++x) {
            // Each of the four output channels comes from its own byte of the texel.
            for (std::size_t c = 0; c < channels.size(); ++c) {
                output[x * 4 + c] = channels[c] < 0 ? kGsOpaque : row[x * 4 + channels[c]];
            }
        }
    }

    return image;
}

// The block levels after a block format's header: the first must be whole; a later level the file
// cuts short ends the chain there.
std::optional<CompressedImage> read_levels(std::istream& stream, const Header& header) {
    CompressedImage blocks;

    blocks.format = header.format;
    blocks.width = static_cast<int>(header.width);
    blocks.height = static_cast<int>(header.height);
    const std::uint32_t levels = std::min(header.levels, full_chain(header.width, header.height));

    // Each level is half the one before, at least one texel a side.
    for (std::uint32_t level = 0; level < levels; ++level) {
        std::vector<std::uint8_t> bytes(block_bytes(
            header.format, std::max(blocks.width >> level, 1), std::max(blocks.height >> level, 1)
        ));

        // A level the file does not hold whole is not used, nor any after it.
        if (!stream.read(
                reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())
            )) {
            break;
        }

        blocks.levels.push_back(std::move(bytes));
    }

    // Not even the first level is whole: the file is cut short.
    if (blocks.levels.empty()) {
        return std::nullopt;
    }

    return blocks;
}

}  // namespace

std::optional<CompressedImage> read_dds_blocks(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary);
    const auto header = read_header(stream);

    // Only a block format has blocks to keep.
    if (!header || header->format == BlockFormat::None) {
        return std::nullopt;
    }

    return read_levels(stream, *header);
}

Rgba8Image decode_blocks(const CompressedImage& blocks) {
    Rgba8Image image(blocks.width, blocks.height);

    // Nothing to decode: an empty picture of the right size.
    if (blocks.levels.empty()) {
        return image;
    }

    each_block(
        blocks.levels[0], blocks.format, blocks.width, [&](const std::uint8_t* data, int x, int y) {
            decode_block(data, blocks.format, image, x * 4, y * 4);
        }
    );

    return image;
}

bool double_block_alpha(CompressedImage& blocks) {
    constexpr std::uint8_t kMostDoubled = 128;  // doubled and clamped, 255
    constexpr std::size_t kBc3Block = 16;
    constexpr std::size_t kBc2AlphaBytes = 8;

    // Each format keeps its alpha in its own form, so each is doubled its own way.
    switch (blocks.format) {
        // BC1's alpha is 0 or 255, which doubling and clamping leave as they are.
        case BlockFormat::Bc1:
            return true;
        // BC2: each four-bit alpha doubled and clamped to 15, the same as doubling its 0-255 value.
        case BlockFormat::Bc2:
            // Every BC2 block of every mip level.
            for (auto& level : blocks.levels) {
                // Step over the picture's blocks; a short tail is left as it is.
                for (std::size_t at = 0; at + kBc3Block <= level.size(); at += kBc3Block) {
                    // The first eight bytes of a BC2 block are its sixteen 4-bit alphas.
                    for (std::size_t n = 0; n < kBc2AlphaBytes; ++n) {
                        const unsigned low = std::min(15u, (level[at + n] & 15u) * 2u);
                        const unsigned high = std::min(15u, (level[at + n] >> 4u) * 2u);

                        level[at + n] = static_cast<std::uint8_t>(low | (high << 4));
                    }
                }
            }

            return true;
        // BC3: both end values doubled (one at 128 becomes 255), which keeps their order and so the
        // block's mode; the steps between them land within 2 of the doubled decode. An end value
        // above 128 cannot be doubled in the block, so the picture is decoded instead.
        case BlockFormat::Bc3:
            // Every end value is checked before any is changed, so a refused picture stays as it
            // was.
            for (const auto& level : blocks.levels) {
                // Every BC3 block of every mip level.
                for (std::size_t at = 0; at + kBc3Block <= level.size(); at += kBc3Block) {
                    // An end value past kMostDoubled cannot be doubled within a byte, so the
                    // picture is refused.
                    if (level[at] > kMostDoubled || level[at + 1] > kMostDoubled) {
                        return false;
                    }
                }
            }

            // The first two bytes of each block are its end values.
            for (auto& level : blocks.levels) {
                // Every BC3 block of every mip level.
                for (std::size_t at = 0; at + kBc3Block <= level.size(); at += kBc3Block) {
                    level[at] = static_cast<std::uint8_t>(std::min(255, level[at] * 2));
                    level[at + 1] = static_cast<std::uint8_t>(std::min(255, level[at + 1] * 2));
                }
            }

            return true;
        // KTX2's formats are never read from a DDS.
        case BlockFormat::None:
        case BlockFormat::Bc7:
        case BlockFormat::Astc4x4:
            return false;
    }

    return false;
}

bool has_alpha_below(const CompressedImage& blocks, std::uint8_t limit) {
    // An empty picture has no texel to show.
    if (blocks.levels.empty()) {
        return false;
    }

    bool below = false;

    each_block(
        blocks.levels[0], blocks.format, blocks.width, [&](const std::uint8_t* data, int x, int y) {
            const auto alphas = block_alphas(data, blocks.format);

            // Texels past the picture's edge, in a block that overhangs it, are not counted.
            for (int dy = 0; dy < 4 && y * 4 + dy < blocks.height; ++dy) {
                // Walk the texels of this row of the block.
                for (int dx = 0; dx < 4 && x * 4 + dx < blocks.width; ++dx) {
                    below = below || alphas[dy * 4 + dx] < limit;
                }
            }
        }
    );

    return below;
}

std::optional<Rgba8Image> load_dds(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary);
    const auto header = read_header(stream);

    // A file that is not a DDS the reader knows gives no picture.
    if (!header) {
        return std::nullopt;
    }

    // Uncompressed texels are read as they are; blocks are decoded from the first level.
    if (header->format == BlockFormat::None) {
        return read_rgba(stream, *header);
    }

    Header first = *header;

    first.levels = 1;
    const auto blocks = read_levels(stream, first);

    // Levels that could not be read give no picture.
    if (!blocks) {
        return std::nullopt;
    }

    return decode_blocks(*blocks);
}

}  // namespace openrac::renderer::pcsx2_pack
