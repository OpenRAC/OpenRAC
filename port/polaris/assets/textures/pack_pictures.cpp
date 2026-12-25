// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reading a texture pack's KTX2 and SVG pictures (pack_pictures.h): KTX2 through the Basis
// Universal transcoder, SVG through ThorVG, which is used from one thread at a time under a lock
// (the port does not start its worker threads).

#include "polaris/assets/textures/pack_pictures.h"

#include <algorithm>
#include <array>
#include <basisu_transcoder.h>
#include <cctype>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>
#include <thorvg.h>
#include <vector>
#include <zstd.h>

#include "common/log.h"

namespace openrac::renderer::pack_pictures {
namespace {

namespace fs = std::filesystem;

std::uint64_t le(std::span<const std::uint8_t> bytes, std::size_t at, int size) {
    std::uint64_t value = 0;

    // The value is little-endian: byte i holds bits 8i to 8i+7.
    for (int i = 0; i < size; ++i) {
        value |= std::uint64_t{bytes[at + static_cast<std::size_t>(i)]} << (8 * i);
    }

    return value;
}

// Whether a picture of width x height may be read.
bool size_ok(std::uint64_t width, std::uint64_t height) {
    return width > 0 && height > 0 && width <= kMaxSide && height <= kMaxSide
           && width * height <= kMaxTexels;
}

// A whole file, or nothing when it cannot be read or is larger than `cap`.
std::optional<std::vector<std::uint8_t>> read_file(
    const fs::path& file, std::uintmax_t cap, std::string& why
) {
    std::error_code e;
    const std::uintmax_t size = fs::file_size(file, e);

    // A file whose size cannot be read is refused with the system's reason.
    if (e) {
        why = e.message();
        return std::nullopt;
    }

    // A file past the cap is refused before any of it is read.
    if (size > cap) {
        why = std::format("it is larger than {} MB", cap >> 20);
        return std::nullopt;
    }

    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    std::ifstream in(file, std::ios::binary);

    // A file shorter than its size said is refused.
    if (!in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))) {
        why = "it cannot be read";
        return std::nullopt;
    }

    return bytes;
}

// KTX2's file identifier and the parts of its header read here (the KTX 2.0 specification).
constexpr std::array<std::uint8_t, 12> kKtx2Identifier{
    0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, '\r', '\n', 0x1A, '\n'
};
constexpr std::size_t kKtx2HeaderBytes = 80;
constexpr std::size_t kKtx2LevelBytes = 24;
constexpr std::uint64_t kVkFormatUndefined = 0;  // Basis Universal: the format is in the data
constexpr std::uint64_t kVkFormatRgba8Unorm = 37;
constexpr std::uint64_t kVkFormatRgba8Srgb = 43;
constexpr std::uint64_t kSupercompressionNone = 0;
constexpr std::uint64_t kSupercompressionZstd = 2;

// The levels of a Basis Universal KTX2 (UASTC or ETC1S) in block format `format`, every level the
// file has; null when any level cannot be transcoded.
std::shared_ptr<const CompressedImage> transcode_blocks(
    basist::ktx2_transcoder& transcoder, BlockFormat format
) {
    const auto target = format == BlockFormat::Bc7
                            ? basist::transcoder_texture_format::cTFBC7_RGBA
                            : basist::transcoder_texture_format::cTFASTC_LDR_4x4_RGBA;
    auto blocks = std::make_shared<CompressedImage>();

    blocks->format = format;
    blocks->width = static_cast<int>(transcoder.get_width());
    blocks->height = static_cast<int>(transcoder.get_height());

    // Transcode every mip level the file has, base first.
    for (std::uint32_t level = 0; level < transcoder.get_levels(); ++level) {
        basist::ktx2_image_level_info info{};
        // Each level is half the one before, as KTX2 lays a chain out; one that is not ends it.
        const int width = std::max(blocks->width >> level, 1);
        const int height = std::max(blocks->height >> level, 1);

        // A level the transcoder cannot describe, or of the wrong size, refuses the whole chain.
        if (!transcoder.get_image_level_info(info, level, 0, 0)
            || info.m_orig_width != static_cast<std::uint32_t>(width)
            || info.m_orig_height != static_cast<std::uint32_t>(height)) {
            return nullptr;
        }

        std::vector<std::uint8_t> bytes(block_bytes(width, height));
        const auto count = static_cast<std::uint32_t>(bytes.size() / 16);

        // A level that fails to transcode refuses the whole chain.
        if (!transcoder.transcode_image_level(level, 0, 0, bytes.data(), count, target)) {
            return nullptr;
        }

        blocks->levels.push_back(std::move(bytes));
    }

    return blocks->levels.empty() ? nullptr : blocks;
}

// A Basis Universal KTX2 (UASTC or ETC1S) turned into RGBA8 by its transcoder, and into `blocks`
// as well when a block format is asked and the picture can be one (UASTC or ETC1S, its sides
// multiples of 4).
std::optional<Picture> transcode_basis(
    std::span<const std::uint8_t> bytes,
    std::uint32_t width,
    std::uint32_t height,
    BlockFormat blocks,
    std::string& why
) {
    static std::once_flag tables;

    std::call_once(tables, [] { basist::basisu_transcoder_init(); });
    basist::ktx2_transcoder transcoder;

    // Bytes the KTX2 transcoder does not take are not Basis Universal.
    if (!transcoder.init(bytes.data(), static_cast<std::uint32_t>(bytes.size()))) {
        why = "it is not a Basis Universal KTX2 file the port can read";
        return std::nullopt;
    }

    // The game's textures are 8-bit colours: an HDR picture has no place in them.
    if (transcoder.is_hdr()) {
        why = "it holds HDR colours; use UASTC or ETC1S (LDR)";
        return std::nullopt;
    }

    // The transcoder reads its global data here; data it cannot read is refused.
    if (!transcoder.start_transcoding()) {
        why = "its Basis Universal data cannot be read";
        return std::nullopt;
    }

    Picture picture;

    picture.image = Rgba8Image(static_cast<int>(width), static_cast<int>(height));

    // The RGBA8 copy is always made, whether or not blocks are made too.
    if (!transcoder.transcode_image_level(
            0,
            0,
            0,
            picture.image.pixels.data(),
            width * height,
            basist::transcoder_texture_format::cTFRGBA32
        )) {
        why = "its Basis Universal data cannot be transcoded";
        return std::nullopt;
    }

    // Whole blocks only: the GPU formats are 4x4, and a game texture is a power of two.
    constexpr std::uint32_t kBlockSide = 4;

    // Blocks are made only when the caller wants them, from UASTC or ETC1S, for whole blocks.
    if (blocks != BlockFormat::None && (transcoder.is_uastc() || transcoder.is_etc1s())
        && width % kBlockSide == 0 && height % kBlockSide == 0) {
        picture.blocks = transcode_blocks(transcoder, blocks);
    }

    return picture;
}

// The first level of a plain RGBA8 KTX2 of `width` x `height`, stored with `scheme` (none or
// Zstandard); nothing, with `why`, when it cannot be read.
std::optional<Picture> read_rgba8_level(
    std::span<const std::uint8_t> bytes,
    std::array<std::uint32_t, 2> size,
    std::uint64_t scheme,
    std::string& why
) {
    // The first level index entry is the full-size picture.
    const std::uint64_t offset = le(bytes, kKtx2HeaderBytes, 8);
    const std::uint64_t length = le(bytes, kKtx2HeaderBytes + 8, 8);
    const std::uint64_t texel_bytes = std::uint64_t{size[0]} * size[1] * 4;

    // The level's bytes must lie inside the file.
    if (offset > bytes.size() || length > bytes.size() - offset) {
        why = "it is cut short";
        return std::nullopt;
    }

    const auto data =
        bytes.subspan(static_cast<std::size_t>(offset), static_cast<std::size_t>(length));
    Rgba8Image image(static_cast<int>(size[0]), static_cast<int>(size[1]));

    // Zstandard data must unpack to exactly the texels; plain data is copied.
    if (scheme == kSupercompressionZstd) {
        const std::size_t made =
            ZSTD_decompress(image.pixels.data(), image.pixels.size(), data.data(), data.size());

        // A stream that fails or gives the wrong size is refused.
        if (ZSTD_isError(made) || made != texel_bytes) {
            why = "its Zstandard data cannot be read";
            return std::nullopt;
        }
    } else {
        // Plain data must hold every texel.
        if (data.size() < texel_bytes) {
            why = "it is cut short";
            return std::nullopt;
        }

        std::memcpy(image.pixels.data(), data.data(), static_cast<std::size_t>(texel_bytes));
    }

    // Plain texels are uploaded as they are: no blocks.
    return Picture{std::move(image), nullptr};
}

}  // namespace

namespace {

// Whether `bytes` is a KTX2 file of one flat picture of a size the pack may use; false, with
// `why`, when it is not.
bool usable_ktx2(std::span<const std::uint8_t> bytes, std::string& why) {
    // A file shorter than its header and first level index, or without the KTX2 identifier, is
    // refused.
    if (bytes.size() < kKtx2HeaderBytes + kKtx2LevelBytes
        || !std::equal(kKtx2Identifier.begin(), kKtx2Identifier.end(), bytes.begin())) {
        why = "it is not a KTX2 file";
        return false;
    }

    const std::uint64_t width = le(bytes, 20, 4);
    const std::uint64_t height = le(bytes, 24, 4);
    const std::uint64_t depth = le(bytes, 28, 4);
    const std::uint64_t layers = le(bytes, 32, 4);
    const std::uint64_t faces = le(bytes, 36, 4);

    // One flat picture: a cube map, an array or a volume replaces no texture of the game.
    if (depth > 1 || layers > 1 || faces != 1) {
        why = "it is not one flat picture (a cube map, an array or a volume)";
        return false;
    }

    // A size past the limits is refused before any texel is read.
    if (!size_ok(width, height)) {
        why = std::format(
            "it is {}x{}; a picture may be up to {} texels a side and {} in all",
            width,
            height,
            kMaxSide,
            kMaxTexels
        );
        return false;
    }

    return true;
}

}  // namespace

std::optional<Picture> decode_ktx2(
    std::span<const std::uint8_t> bytes, BlockFormat blocks, std::string& why
) {
    // A file that is not one usable flat picture is refused.
    if (!usable_ktx2(bytes, why)) {
        return std::nullopt;
    }

    const std::uint64_t format = le(bytes, 12, 4);
    const std::uint64_t width = le(bytes, 20, 4);
    const std::uint64_t height = le(bytes, 24, 4);
    const std::uint64_t scheme = le(bytes, 44, 4);
    const auto w = static_cast<std::uint32_t>(width);
    const auto h = static_cast<std::uint32_t>(height);

    // An undefined format marks Basis Universal data.
    if (format == kVkFormatUndefined) {
        return transcode_basis(bytes, w, h, blocks, why);
    }

    // Formats only some GPUs read (BC1-BC7 on desktops, ASTC and ETC2 on phones) would make a
    // pack that works on one device and not another.
    if (format != kVkFormatRgba8Unorm && format != kVkFormatRgba8Srgb) {
        why = std::format(
            "its format (Vulkan format {}) is read by some GPUs only; use Basis Universal (UASTC "
            "or ETC1S) or RGBA8",
            format
        );
        return std::nullopt;
    }

    // Plain RGBA8 is read only uncompressed or with Zstandard.
    if (scheme != kSupercompressionNone && scheme != kSupercompressionZstd) {
        why = std::format("its supercompression ({}) is not Zstandard or none", scheme);
        return std::nullopt;
    }

    return read_rgba8_level(bytes, {w, h}, scheme, why);
}

std::pair<int, int> svg_size(int width, int height) {
    const double longest = std::max({width, height, 1});
    const double texels = std::max(1.0, static_cast<double>(width) * static_cast<double>(height));
    const double wanted = texels <= kSmallTextureTexels ? kSvgScale : kBigSvgScale;
    const double fits = std::max(kLeastSvgScale, std::sqrt(kMaxSvgTexels / texels));
    const double scale = std::max(1.0, std::min({wanted, fits, kMaxSvgSide / longest}));

    return {
        std::max(1, static_cast<int>(std::lround(width * scale))),
        std::max(1, static_cast<int>(std::lround(height * scale)))
    };
}

int svg_max_alpha(std::string_view text) {
    // Only the <svg> tag itself is read: data-max-alpha="N", N from 0 to 255.
    const std::size_t tag = text.find("<svg");

    // A file without an <svg> tag keeps the default top.
    if (tag == std::string_view::npos) {
        return kSvgMaxAlpha;
    }

    const std::string_view head = text.substr(tag, text.find('>', tag) - tag);
    constexpr std::string_view kName = "data-max-alpha";
    const std::size_t at = head.find(kName);

    // A tag without the attribute keeps the default top.
    if (at == std::string_view::npos) {
        return kSvgMaxAlpha;
    }

    std::size_t i = at + kName.size();

    // Skip the spaces, the equals sign and the quote before the number.
    while (i < head.size()
           && (head[i] == ' ' || head[i] == '=' || head[i] == '"' || head[i] == '\'')) {
        ++i;
    }

    int value = 0;
    int digits = 0;

    // Read at most four digits of the number.
    for (; i < head.size() && head[i] >= '0' && head[i] <= '9' && digits < 4; ++i, ++digits) {
        value = value * 10 + (head[i] - '0');
    }

    return digits > 0 ? std::min(value, 255) : kSvgMaxAlpha;
}

namespace {

// ThorVG is used from one thread at a time: its caches are locked only when it runs its own
// worker threads, which the port does not start.
std::mutex& thorvg_lock() {
    static std::mutex lock;

    return lock;
}

// Starts ThorVG once; the caller holds thorvg_lock().
bool thorvg_ready() {
    static const bool ready = tvg::Initializer::init(0) == tvg::Result::Success;

    return ready;
}

}  // namespace

void add_svg_font(const char* family, std::span<const std::uint8_t> bytes) {
    const std::scoped_lock hold(thorvg_lock());

    // A font is added only when the SVG renderer runs and takes it; otherwise the failure is
    // logged.
    if (!thorvg_ready()
        || tvg::Text::load(
               family,
               reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::uint32_t>(bytes.size()),
               nullptr,
               true
           ) != tvg::Result::Success) {
        log::warn("texture pack: the font {} cannot be used for SVG text", family);
    }
}

void add_svg_fonts(const fs::path& folder) {
    std::error_code e;
    std::vector<fs::path> files;

    // Collect the folder's regular .ttf and .otf files, the extension compared without case.
    for (const auto& entry : fs::directory_iterator(folder, e)) {
        auto ext = entry.path().extension().string();

        std::ranges::transform(ext, ext.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });

        // Only regular files with a font's extension are kept.
        if (entry.is_regular_file(e) && (ext == ".ttf" || ext == ".otf")) {
            files.push_back(entry.path());
        }
    }

    std::ranges::sort(files);

    // Only the first kMaxSvgFonts fonts by name are loaded.
    if (files.size() > static_cast<std::size_t>(kMaxSvgFonts)) {
        log::warn("texture pack: {} has more than {} fonts", folder.string(), kMaxSvgFonts);
        files.resize(kMaxSvgFonts);
    }

    // Load each font; one that cannot be read is logged and skipped.
    for (const auto& file : files) {
        std::string why;

        // A font file that could be read is added; the reason it could not is logged.
        if (const auto bytes = read_file(file, kMaxSvgFontBytes, why)) {
            add_svg_font(file.stem().string().c_str(), *bytes);
        } else {
            log::warn("texture pack: {}: {}", file.string(), why);
        }
    }
}

namespace {

// A ThorVG canvas drawing into `image`; null when the SVG renderer cannot start one.
std::unique_ptr<tvg::SwCanvas> canvas_for(Rgba8Image& image) {
    // ABGR8888S: R, G, B, A bytes in memory on a little-endian CPU, not premultiplied. The target
    // is set first: ThorVG decodes embedded pictures in the colour order of the last target.
    std::unique_ptr<tvg::SwCanvas> canvas(tvg::SwCanvas::gen());

    // A canvas that cannot be made or aimed at the image refuses the draw.
    if (canvas == nullptr
        || canvas->target(
               reinterpret_cast<std::uint32_t*>(image.pixels.data()),
               static_cast<std::uint32_t>(image.width),
               static_cast<std::uint32_t>(image.width),
               static_cast<std::uint32_t>(image.height),
               tvg::ColorSpace::ABGR8888S
           ) != tvg::Result::Success) {
        return nullptr;
    }

    return canvas;
}

// The SVG `text` put on `canvas`, stretched to `width` x `height`; false, with `why`, when it
// cannot be.
bool add_svg(tvg::SwCanvas& canvas, std::string& text, std::array<int, 2> size, std::string& why) {
    auto* picture = tvg::Picture::gen();

    // A picture the canvas did not take is released here.
    if (picture == nullptr || canvas.add(picture) != tvg::Result::Success) {
        tvg::Paint::rel(picture);
        why = "the SVG renderer cannot start";
        return false;
    }

    // The canvas owns the picture now. The text is copied, so it keeps no pointer into it.
    float svg_w = 0.0f;
    float svg_h = 0.0f;

    // SVG text that does not load or has no positive size is refused.
    if (picture->load(text.data(), static_cast<std::uint32_t>(text.size()), "svg", "", true)
            != tvg::Result::Success
        || picture->size(&svg_w, &svg_h) != tvg::Result::Success || !(svg_w > 0.0f)
        || !(svg_h > 0.0f)) {
        why = "it is not an SVG with a size (width and height, or a viewBox)";
        return false;
    }

    // Stretched to the texture's shape: the game samples the whole picture over its area.
    picture->transform(
        {static_cast<float>(size[0]) / svg_w,
         0.0f,
         0.0f,
         0.0f,
         static_cast<float>(size[1]) / svg_h,
         0.0f,
         0.0f,
         0.0f,
         1.0f}
    );

    return true;
}

// Gives each texel the SVG left clear the colour of the nearest drawn texel, still clear. The
// GPU's filtering at a shape's edge then blends towards the shape's colour, not towards black,
// which drew a dark fringe around every shape, darker still in the picture's mip levels.
void bleed_into_clear(Rgba8Image& image) {
    constexpr std::size_t kTexelBytes = 4;   // R, G, B, A
    constexpr std::size_t kColourBytes = 3;  // R, G, B
    constexpr std::size_t kAlpha = 3;        // A's byte in a texel
    const auto width = static_cast<std::size_t>(image.width);
    const std::size_t texels = width * static_cast<std::size_t>(image.height);
    std::vector<bool> coloured(texels);
    std::vector<std::uint32_t> queue;

    // The drawn texels, those with any alpha, keep their colour and spread it.
    for (std::size_t i = 0; i < texels; ++i) {
        // A clear texel waits for a colour.
        if (image.pixels[i * kTexelBytes + kAlpha] != 0) {
            coloured[i] = true;
            queue.push_back(static_cast<std::uint32_t>(i));
        }
    }

    // Breadth first, so each clear texel takes the colour of a drawn texel nearest to it.
    for (std::size_t next = 0; next < queue.size(); ++next) {
        const std::size_t from = queue[next];
        const std::size_t x = from % width;

        const std::array<bool, 4> inside{
            x > 0, x + 1 < width, from >= width, from + width < texels
        };
        const std::array<std::size_t, 4> to{from - 1, from + 1, from - width, from + width};

        // The texel's four neighbours: left, right, above and below.
        for (std::size_t n = 0; n < to.size(); ++n) {
            // One outside the picture, or coloured already, is left as it is.
            if (!inside[n] || coloured[to[n]]) {
                continue;
            }

            coloured[to[n]] = true;
            std::copy_n(
                image.pixels.begin() + static_cast<std::ptrdiff_t>(from * kTexelBytes),
                kColourBytes,
                image.pixels.begin() + static_cast<std::ptrdiff_t>(to[n] * kTexelBytes)
            );
            queue.push_back(static_cast<std::uint32_t>(to[n]));
        }
    }
}

}  // namespace

std::optional<Rgba8Image> rasterize_svg(std::string text, int width, int height, std::string& why) {
    // A size past the limits is refused before any drawing.
    if (!size_ok(
            static_cast<std::uint64_t>(std::max(width, 0)),
            static_cast<std::uint64_t>(std::max(height, 0))
        )) {
        why = std::format("{}x{} is too large to draw", width, height);
        return std::nullopt;
    }

    const std::scoped_lock hold(thorvg_lock());

    // Nothing is drawn when the SVG renderer cannot start.
    if (!thorvg_ready()) {
        why = "the SVG renderer cannot start";
        return std::nullopt;
    }

    Rgba8Image image(width, height);
    const std::unique_ptr<tvg::SwCanvas> canvas = canvas_for(image);

    // Without a canvas nothing is drawn.
    if (canvas == nullptr) {
        why = "the SVG renderer cannot start";
        return std::nullopt;
    }

    // An SVG the canvas cannot take is refused.
    if (!add_svg(*canvas, text, {width, height}, why)) {
        return std::nullopt;
    }

    // A draw that fails or does not finish is refused.
    if (canvas->draw(true) != tvg::Result::Success || canvas->sync() != tvg::Result::Success) {
        why = "it cannot be drawn";
        return std::nullopt;
    }

    bleed_into_clear(image);

    // The game's alpha: 128 is opaque (kSvgMaxAlpha), unless the file asks for another top.
    const int top = svg_max_alpha(text);

    // Scale each texel's alpha from 0-255 to 0-top, rounded.
    for (std::size_t a = 3; a < image.pixels.size(); a += 4) {
        image.pixels[a] = static_cast<std::uint8_t>((image.pixels[a] * top + 127) / 255);
    }

    return image;
}

std::optional<Picture> load_ktx2(const fs::path& file, BlockFormat blocks) {
    std::string why;
    std::optional<Picture> picture;

    // Decode the file only when it could be read.
    if (const auto bytes = read_file(file, kMaxKtx2Bytes, why)) {
        picture = decode_ktx2(*bytes, blocks, why);
    }

    // A file that gave no picture is logged with the reason.
    if (!picture) {
        log::warn("texture pack: {}: {}", file.string(), why);
    }

    return picture;
}

std::optional<Rgba8Image> load_svg(const fs::path& file, int width, int height) {
    std::string why;
    std::optional<Rgba8Image> image;

    // Draw the file only when it could be read.
    if (const auto bytes = read_file(file, kMaxSvgBytes, why)) {
        const auto [w, h] = svg_size(width, height);
        image = rasterize_svg(std::string(bytes->begin(), bytes->end()), w, h, why);
    }

    // A file that gave no picture is logged with the reason.
    if (!image) {
        log::warn("texture pack: {}: {}", file.string(), why);
    }

    return image;
}

}  // namespace openrac::renderer::pack_pictures
