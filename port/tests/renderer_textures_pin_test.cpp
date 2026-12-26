// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Characterisation tests for the renderer's textures (polaris/assets/textures/), written before the
// refactor that splits their long functions: conversion and the chip's layout, the pool's
// conversions, fields and retirement, the sharper cells, the PCSX2 pack's names, crops, regions
// and cache, the texture pack's replacements, dumps and animations, and the KTX2, SVG and DDS
// pictures. The expected values were copied from a run of the code as it is today
// (CODING_CONVENTIONS.md 20.4 and 24.2): they say what the code does, not what it should do. A
// value marked "pinned as found" looks wrong and is kept so a refactor that changes it is noticed.
// Pixels are pinned by a hash of their bytes; floats are printed to four places.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// xxHash's own switch for its header-only build.
// NOLINTNEXTLINE(readability-identifier-naming): xxHash's macro keeps its spelling.
#define XXH_INLINE_ALL
#include <xxhash.h>

#include "check.h"
#include "common/log.h"
#include "polaris/assets/textures/pack_pictures.h"
#include "polaris/assets/textures/pcsx2_pack.h"
#include "polaris/assets/textures/sharp_cells.h"
#include "polaris/assets/textures/texture.h"
#include "polaris/assets/textures/texture_pack.h"
#include "polaris/assets/textures/texture_pool.h"
#include "polaris/core/frame/ui_records.h"
#include "tests/pcsx2_indexed8.h"

namespace {

using namespace openrac::renderer;
namespace fs = std::filesystem;

// The 64-bit FNV-1a offset basis and prime the pins hash with.
constexpr std::uint64_t kFnvOffset = 0xCBF29CE484222325ull;
constexpr std::uint64_t kFnvPrime = 0x100000001B3ull;

// Returns `hash` with `bytes` mixed in, FNV-1a.
std::uint64_t mix(std::uint64_t hash, std::span<const std::uint8_t> bytes) {
    // One byte at a time.
    for (const std::uint8_t byte : bytes) {
        hash = (hash ^ byte) * kFnvPrime;
    }

    return hash;
}

// Returns `hash` with the four bytes of `value` mixed in.
std::uint64_t mix_int(std::uint64_t hash, int value) {
    std::array<std::uint8_t, 4> bytes{};

    std::memcpy(bytes.data(), &value, bytes.size());
    return mix(hash, bytes);
}

// Returns the FNV-1a hash of `bytes`.
std::uint64_t fnv(std::span<const std::uint8_t> bytes) {
    return mix(kFnvOffset, bytes);
}

// Returns a hash as 16 hex digits.
std::string hex(std::uint64_t value) {
    return std::format("{:016x}", value);
}

// Returns a float to four places, with no sign on a value that rounds to zero.
std::string number(double value) {
    // A value that rounds to zero prints without its sign.
    if (std::fabs(value) < 0.000'05) {
        value = 0.0;
    }

    return std::format("{:.4f}", value);
}

// Returns `size` bytes of a xorshift sequence started from `seed`.
std::vector<std::uint8_t> noise(std::size_t size, std::uint32_t seed) {
    std::vector<std::uint8_t> out(size);
    std::uint32_t x = (seed * 0x9E3779B1u) | 1u;

    // Each byte the top of the next state.
    for (std::uint8_t& byte : out) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        byte = static_cast<std::uint8_t>(x >> 24);
    }

    return out;
}

// Returns an image of `width` x `height` texels of noise from `seed`.
Rgba8Image noise_image(int width, int height, std::uint32_t seed) {
    Rgba8Image image(width, height);

    image.pixels = noise(image.pixels.size(), seed);
    return image;
}

// Returns an image as "WxH hash".
std::string image_text(const Rgba8Image& image) {
    return std::format("{}x{} {}", image.width, image.height, hex(fnv(image.pixels)));
}

// Returns `text` with each line longer than 80 characters broken, its rest on lines of their own
// that start with "~", so a pinned line fits the source's width.
std::string wrapped(std::string_view text) {
    constexpr std::size_t kWidth = 80;
    std::string out;

    // One line at a time, up to its newline.
    while (!text.empty()) {
        const std::size_t end = std::min(text.find('\n'), text.size());
        std::string_view line = text.substr(0, end);

        out += line.substr(0, kWidth);
        line.remove_prefix(std::min(line.size(), kWidth));

        // The rest of a long line, a piece at a time.
        while (!line.empty()) {
            out += "\n~";
            out += line.substr(0, kWidth - 1);
            line.remove_prefix(std::min(line.size(), kWidth - 1));
        }

        out += '\n';
        text.remove_prefix(std::min(text.size(), end + 1));
    }

    return out;
}

// Checks `got` (its long lines wrapped) against the pinned text; on a mismatch prints what the
// code gave between markers, so it can be compared or pinned again.
void pin(const char* name, const std::string& got, std::string_view expected) {
    const std::string text = wrapped(got);

    // A mismatch is a failure, with the text the code gave.
    if (text != expected) {
        std::fprintf(stderr, "pin %s differs\n", name);
        std::printf("@@PIN %s\n%s@@END\n", name, text.c_str());
        ++openrac::test::failures();
    }
}

// Returns `kept` with each occurrence of `root` replaced by "<tmp>".
std::string without_root(std::string kept, const std::string& root) {
    // The temporary folder differs from run to run.
    for (std::size_t from = kept.find(root); !root.empty() && from != std::string::npos;
         from = kept.find(root)) {
        kept.replace(from, root.size(), "<tmp>");
    }

    return kept;
}

// Returns the log's recent lines that contain one of `keys`, from where the key starts, each
// occurrence of `root` replaced by "<tmp>"; the lines counted before `skip` are left out.
std::string log_lines(
    std::initializer_list<std::string_view> keys, const std::string& root, std::size_t& skip
) {
    struct Found {
        std::initializer_list<std::string_view> keys;
        std::string root;
        std::vector<std::string> lines;
    } found{keys, openrac::log::tidy(root), {}};

    openrac::log::recent_lines(
        [](const char* text, std::size_t length, void* context) {
            auto& f = *static_cast<Found*>(context);
            const std::string_view line(text, length);

            // The first key the line holds, from where it starts.
            for (const std::string_view key : f.keys) {
                const std::size_t at = line.find(key);

                // A line with the key is kept from it on.
                if (at != std::string_view::npos) {
                    f.lines.push_back(without_root(std::string(line.substr(at)), f.root));
                    break;
                }
            }
        },
        &found
    );
    std::string out;

    // Only the lines logged since the last call.
    for (std::size_t i = std::min(skip, found.lines.size()); i < found.lines.size(); ++i) {
        out += found.lines[i] + "\n";
    }

    skip = found.lines.size();

    return out;
}

// A storage format with its name.
struct Format {
    // The GS's PSM code.
    std::uint8_t psm;
    // The format's short name, for the messages.
    const char* name;
};

// Every storage format the GS has, colour, palette indices and depth.
constexpr std::array kFormats{
    Format{gs::kPsmct32, "ct32"},
    Format{gs::kPsmct24, "ct24"},
    Format{gs::kPsmct16, "ct16"},
    Format{gs::kPsmct16s, "ct16s"},
    Format{gs::kPsmt8, "t8"},
    Format{gs::kPsmt8h, "t8h"},
    Format{gs::kPsmt4, "t4"},
    Format{gs::kPsmt4hl, "t4hl"},
    Format{gs::kPsmt4hh, "t4hh"},
    Format{gs::kPsmz32, "z32"},
    Format{gs::kPsmz24, "z24"},
    Format{gs::kPsmz16, "z16"},
    Format{gs::kPsmz16s, "z16s"},
};

// Returns an image transfer of `width` x `height` pixels at `dbp`, placed at `x`, `y`.
ImageUpload upload(
    std::uint32_t dbp,
    std::uint8_t psm,
    std::array<std::uint32_t, 2> size,
    std::vector<std::uint8_t> data,
    std::array<std::uint32_t, 3> place = {1, 0, 0}
) {
    ImageUpload u;

    u.dbp = dbp;
    u.dbw = place[0];
    u.dpsm = psm;
    u.x = place[1];
    u.y = place[2];
    u.width = size[0];
    u.height = size[1];
    u.data = std::move(data);

    return u;
}

// Returns a texture of 2^tw x 2^th texels at `tbp` with its CLUT at `cbp`.
gs::Tex0 tex0(
    std::uint32_t tbp, std::uint8_t psm, std::uint32_t tw, std::uint32_t th, std::uint32_t cbp = 0
) {
    gs::Tex0 t{};

    t.tbp0 = tbp;
    t.tbw = 1;
    t.psm = psm;
    t.tw = tw;
    t.th = th;
    t.tcc = true;
    t.cbp = cbp;
    t.cpsm = gs::kPsmct32;

    return t;
}

// Returns the pool's texture as "WxH hash uv U V" and what replaced it.
std::string described(const TexturePool& pool, TextureHandle h) {
    // The placeholder is named.
    if (h == pool.placeholder()) {
        return "placeholder\n";
    }

    const auto uv = pool.uv_scale(h);

    return std::format(
        "{} uv {} {}{}{}{}\n",
        image_text(pool.image(h)),
        number(uv[0]),
        number(uv[1]),
        pool.has_pack_replacement(h) ? " pack" : "",
        pool.has_pcsx2_replacement(h) ? " pcsx2" : "",
        pool.has_cropped_replacement(h) ? " cropped" : ""
    );
}

// Writes `text` to `file`, making its folder.
void write_file(const fs::path& file, std::string_view text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

// A picture read by the fake loaders: the file holds "width height seed", or anything else for a
// file that cannot be read.
std::optional<Rgba8Image> fake_picture(const fs::path& file) {
    std::ifstream in(file);
    int width = 0;
    int height = 0;
    std::uint32_t seed = 0;

    // A file that does not hold the three numbers cannot be read.
    if (!(in >> width >> height >> seed)) {
        return std::nullopt;
    }

    return noise_image(width, height, seed);
}

// ---- texture.cpp ----

// Returns the hash of convert() of `data` as `psm` in two sizes, for two TEXAs, both alpha scales
// and the palettes `full` and `short_palette`.
std::uint64_t convert_hash(
    const std::vector<std::uint8_t>& data,
    std::uint8_t psm,
    std::span<const std::uint32_t> full,
    std::span<const std::uint32_t> short_palette
) {
    std::uint64_t h = kFnvOffset;

    // Two TEXAs, the second with AEM.
    for (const gs::Texa texa : {gs::Texa{0x10, false, 0x70}, gs::Texa{0x33, true, 0x7F}}) {
        // Both alpha scales.
        for (const AlphaScale scale : {AlphaScale::Gs, AlphaScale::Full}) {
            // A whole palette and a short one.
            for (const auto pal : {full, short_palette}) {
                const Rgba8Image odd = convert(data, psm, 5, 3, pal, texa, scale);
                const Rgba8Image even = convert(data, psm, 16, 8, pal, texa, scale);

                h = mix(mix(mix_int(h, odd.width), odd.pixels), even.pixels);
            }
        }
    }

    return h;
}

// Returns the hash of clut_csm1() of `colours` as `cpsm`, for 16 and 256 entries and images 8
// and 16 wide.
std::uint64_t clut_hash(const std::vector<std::uint8_t>& colours, std::uint8_t cpsm) {
    std::uint64_t h = kFnvOffset;

    // 16 and 256 entries.
    for (const int entries : {16, 256}) {
        // A CLUT image 8 and 16 wide.
        for (const int width : {8, 16}) {
            const auto out = clut_csm1(colours, cpsm, width, entries, {0x22, true, 0x66});

            h =
                mix(h,
                    std::span(reinterpret_cast<const std::uint8_t*>(out.data()), out.size() * 4));
        }
    }

    return h;
}

// convert() of every format, size, TEXA, alpha scale and palette length, and clut_csm1().
void test_convert() {
    const auto data = noise(std::size_t{32} * 32 * 4, 1);
    const auto colours = noise(std::size_t{256} * 4, 2);
    std::vector<std::uint32_t> palette(256);

    std::memcpy(palette.data(), colours.data(), colours.size());
    const std::span<const std::uint32_t> full(palette);
    const std::span<const std::uint32_t> short_palette(palette.data(), 16);
    std::string text;

    // Each format, its images of every variant hashed together.
    for (const Format& f : kFormats) {
        text += std::format("{} {}\n", f.name, hex(convert_hash(data, f.psm, full, short_palette)));
    }

    text += std::format(
        "out of range {} {} {} {}\n",
        convert(data, gs::kPsmct32, 0, 4, {}, {}, AlphaScale::Gs).pixels.size(),
        convert(data, gs::kPsmct32, 1025, 1, {}, {}, AlphaScale::Gs).pixels.size(),
        convert(data, gs::kPsmct32, -1, 3, {}, {}, AlphaScale::Gs).pixels.size(),
        convert(data, 0x3F, 2, 2, {}, {}, AlphaScale::Gs).pixels.size()
    );

    // clut_csm1 in every CLUT format, size and image width.
    for (const std::uint8_t cpsm : {gs::kPsmct32, gs::kPsmct16, gs::kPsmct16s}) {
        text += std::format("clut {:#x} {}\n", cpsm, hex(clut_hash(colours, cpsm)));
    }

    pin("convert",
        text,
        "ct32 c2cc66f528be405d\n"
        "ct24 5ea8c12d60de2159\n"
        "ct16 88bf09b9db07c271\n"
        "ct16s 88bf09b9db07c271\n"
        "t8 8edc2d1a030ab5d5\n"
        "t8h 8edc2d1a030ab5d5\n"
        "t4 66480017bb2838ad\n"
        "t4hl 66480017bb2838ad\n"
        "t4hh 66480017bb2838ad\n"
        "z32 9163c4818b86d725\n"
        "z24 9163c4818b86d725\n"
        "z16 9163c4818b86d725\n"
        "z16s 9163c4818b86d725\n"
        "out of range 0 0 0 16\n"
        "clut 0x0 ad3a701d3c8c2b00\n"
        "clut 0x2 b0610699503cd1a1\n"
        "clut 0xa b0610699503cd1a1\n");
}

// reinterpret() and reinterpret_at() from every format to every other.
void test_reinterpret() {
    std::string text;

    // Each source format, its results into every format hashed together.
    for (const Format& from : kFormats) {
        const auto source = noise(image_bytes(from.psm, 24, 20), from.psm + 7u);
        std::uint64_t h = kFnvOffset;

        // Into each format: from a placed rectangle, and from a whole one.
        for (const Format& to : kFormats) {
            h = mix(h, reinterpret_at(source, from.psm, 8, 4, 24, 20, 2, 3, to.psm, 20, 12, 1));
            h = mix(h, reinterpret(source, from.psm, 16, 8, 1, to.psm, 16, 8, 1));
            h = mix(h, reinterpret(source, from.psm, 24, 20, 2, to.psm, 32, 16, 2));
        }

        text += std::format("{} {}\n", from.name, hex(h));
    }

    pin("reinterpret",
        text,
        "ct32 c0b73344b3ad6781\n"
        "ct24 149894db77afabcf\n"
        "ct16 224901e434f2db08\n"
        "ct16s 6c3629c632dee0d4\n"
        "t8 8919e0b058ec447a\n"
        "t8h aa8ae1995fa6d9a8\n"
        "t4 4223487d645f9e32\n"
        "t4hl 3bc0c0c6d3a3fa7d\n"
        "t4hh e3967dc7f2dbab3e\n"
        "z32 bb3a214eac0215a7\n"
        "z24 8352dc7bb39b33d2\n"
        "z16 792b8036b43cf8a0\n"
        "z16s 96d5606c5909ea17\n");
}

// ---- texture_pool.cpp ----

// Uploads the textures and CLUTs the pool's conversions read: every format, a CLUT inside a larger
// transfer, placed transfers, other formats and sizes.
void upload_the_conversions(TexturePool& pool) {
    pool.upload(upload(0x400, gs::kPsmct32, {64, 32}, noise(std::size_t{64} * 32 * 4, 10)));
    pool.upload(upload(0x800, gs::kPsmct32, {16, 16}, noise(std::size_t{16} * 16 * 4, 11)));
    pool.upload(upload(0x840, gs::kPsmct16, {8, 2}, noise(std::size_t{8} * 2 * 2, 12)));
    pool.upload(upload(0x900, gs::kPsmct32, {64, 32}, noise(std::size_t{64} * 32 * 4, 13)));
    pool.upload(upload(0xA00, gs::kPsmct16, {16, 16}, noise(std::size_t{16} * 16 * 2, 14)));
    pool.upload(upload(0xA40, gs::kPsmct24, {16, 16}, noise(std::size_t{16} * 16 * 3, 15)));
    pool.upload(upload(0xB00, gs::kPsmt4, {32, 16}, noise(std::size_t{32} * 16 / 2, 16)));
    pool.upload(
        upload(0xC00, gs::kPsmct32, {16, 8}, noise(std::size_t{16} * 8 * 4, 17), {1, 8, 4})
    );
    pool.upload(upload(0xD00, gs::kPsmt8, {16, 8}, noise(std::size_t{16} * 8, 18), {2, 0, 0}));
}

// A texture the pool resolves, by name.
struct PoolCase {
    const char* name;  // For the messages.
    gs::Tex0 tex0;     // The texture's TEX0.
    gs::Texa texa;     // The TEXA it is read with.
};

// Returns `t` with its buffer width `tbw` and its CLUT's format `cpsm` and storage mode `csm`.
gs::Tex0 with_clut(gs::Tex0 t, std::uint32_t tbw, std::uint8_t cpsm, bool csm) {
    t.tbw = tbw;
    t.cpsm = cpsm;
    t.csm = csm;
    return t;
}

// Returns the textures the pool's conversions resolve, read with `texa` or with AEM `aem`.
std::vector<PoolCase> pool_cases(const gs::Texa& texa, const gs::Texa& aem) {
    return {
        {"ct32", tex0(0x400, gs::kPsmct32, 6, 5), texa},
        {"ct32 inside", tex0(0x404, gs::kPsmct32, 3, 3), texa},
        {"t8", with_clut(tex0(0x400, gs::kPsmt8, 6, 5, 0x800), 2, gs::kPsmct32, false), texa},
        {"t8 csm2", with_clut(tex0(0x400, gs::kPsmt8, 6, 5, 0x800), 2, gs::kPsmct32, true), texa},
        {"t8h", tex0(0x400, gs::kPsmt8h, 6, 5, 0x800), texa},
        {"t4", with_clut(tex0(0x400, gs::kPsmt4, 6, 5, 0x840), 2, gs::kPsmct16, false), aem},
        {"t4hl", with_clut(tex0(0x400, gs::kPsmt4hl, 6, 5, 0x840), 1, gs::kPsmct16, false), texa},
        {"t4hh", with_clut(tex0(0x400, gs::kPsmt4hh, 6, 5, 0x840), 1, gs::kPsmct16, false), texa},
        {"t8 clut inside",
         with_clut(tex0(0x400, gs::kPsmt8, 5, 5, 0x904), 2, gs::kPsmct32, false),
         texa},
        {"t4 clut inside",
         with_clut(tex0(0x400, gs::kPsmt4, 5, 5, 0x902), 2, gs::kPsmct16, false),
         texa},
        {"t8 no clut",
         with_clut(tex0(0x400, gs::kPsmt8, 5, 5, 0x3000), 2, gs::kPsmct32, false),
         texa},
        {"ct16 aem", tex0(0xA00, gs::kPsmct16, 4, 4), aem},
        {"ct16s", tex0(0xA00, gs::kPsmct16s, 4, 4), texa},
        {"ct24", tex0(0xA40, gs::kPsmct24, 4, 4), aem},
        {"t4 same", tex0(0xB00, gs::kPsmt4, 5, 4, 0x840), texa},
        {"t4 wider", tex0(0xB00, gs::kPsmt4, 6, 4, 0x840), texa},
        {"t8 taller",
         with_clut(tex0(0xD00, gs::kPsmt8, 4, 4, 0x800), 2, gs::kPsmct32, false),
         texa},
        {"ct32 placed", tex0(0xC00, gs::kPsmct32, 4, 4), texa},
        {"z32", tex0(0x400, gs::kPsmz32, 4, 4), texa},
        {"too big", tex0(0x400, gs::kPsmct32, 11, 4), texa},
        {"nothing", tex0(0x2000, gs::kPsmct32, 4, 4), texa},
    };
}

// The pool's conversions: every format, CLUTs whole, inside a larger transfer, in CSM2 and missing,
// textures inside an upload, placed transfers, other formats and sizes.
void test_pool_conversions() {
    TexturePool pool;

    upload_the_conversions(pool);
    const gs::Texa texa{0x10, false, 0x70};
    const gs::Texa aem{0x10, true, 0x70};
    const std::vector<PoolCase> cases = pool_cases(texa, aem);
    std::string text;

    // Each case's texture.
    for (const PoolCase& c : cases) {
        text += std::format("{}: {}", c.name, described(pool, pool.resolve(c.tex0, c.texa)));
    }

    const TextureHandle first = pool.resolve(cases[0].tex0, cases[0].texa);

    text += std::format(
        "again {} other texa {}\n",
        first == pool.resolve(cases[0].tex0, cases[0].texa) ? "same" : "new",
        first == pool.resolve(cases[0].tex0, aem) ? "same" : "new"
    );
    pin("pool conversions",
        text,
        "ct32: 64x32 b55bf92d710068a9 uv 1.0000 1.0000\n"
        "ct32 inside: 8x8 61056b3810ab2c73 uv 1.0000 1.0000\n"
        "t8: 64x32 345618d83409c184 uv 1.0000 1.0000\n"
        "t8 csm2: 64x32 345618d83409c184 uv 1.0000 1.0000\n"
        "t8h: 64x32 e7eaab15a74dc900 uv 1.0000 1.0000\n"
        "t4: 64x32 913b36d14df03ddd uv 1.0000 1.0000\n"
        "t4hl: 64x32 2ea82db500ad3c8d uv 1.0000 1.0000\n"
        "t4hh: 64x32 e18c04a6e9690b75 uv 1.0000 1.0000\n"
        "t8 clut inside: 32x32 a7f74d48baa19eb0 uv 1.0000 1.0000\n"
        "t4 clut inside: 32x32 5a71ef0fde191675 uv 1.0000 1.0000\n"
        "t8 no clut: 32x32 b93a0c83ce3b6325 uv 1.0000 1.0000\n"
        "ct16 aem: 16x16 308a01db422fafed uv 1.0000 1.0000\n"
        "ct16s: 16x16 308a01db422fafed uv 1.0000 1.0000\n"
        "ct24: 16x16 92360a68849d3c5b uv 1.0000 1.0000\n"
        "t4 same: 32x16 d215f2205fdf4695 uv 1.0000 1.0000\n"
        "t4 wider: 64x16 f23f6e349f867695 uv 1.0000 1.0000\n"
        "t8 taller: 16x16 a4e6bf11e3db3b65 uv 1.0000 1.0000\n"
        "ct32 placed: 16x16 4c1cb2eef47c814c uv 1.0000 1.0000\n"
        "z32: 16x16 51d88627df287325 uv 1.0000 1.0000\n"
        "too big: placeholder\n"
        "nothing: placeholder\n"
        "again same other texa new\n");
}

// Returns a glyph page: RGB noise under a ring, a line and an alpha ramp.
Rgba8Image glyph_page(int width, int height, int opaque) {
    Rgba8Image image = noise_image(width, height, 40);

    // Every texel's alpha from the shapes.
    for (int y = 0; y < height; ++y) {
        // Across the row.
        for (int x = 0; x < width; ++x) {
            const int dx = x - 16;
            const int dy = y - 16;
            const int d2 = dx * dx + dy * dy;
            int alpha = 0;

            // The ring, the diagonal line and the ramp.
            if (d2 >= 36 && d2 <= 81) {
                alpha = opaque;
            } else if (x == y + 30) {
                alpha = opaque * 3 / 4;
            } else if (x >= 40 && x < 60 && y >= 4 && y < 12) {
                alpha = (x - 40) * opaque / 20;
            }

            image.pixels[static_cast<std::size_t>(y * width + x) * 4 + 3] =
                static_cast<std::uint8_t>(alpha);
        }
    }

    return image;
}

// distance_field() of an upload, of an added full-scale texture and of tiny ones.
void test_distance_fields() {
    TexturePool pool;
    const Rgba8Image page = glyph_page(64, 32, 0x80);

    pool.upload(upload(0x600, gs::kPsmct32, {64, 32}, page.pixels));
    const TextureHandle gs_page = pool.resolve(tex0(0x600, gs::kPsmct32, 6, 5), {});

    const TextureHandle full_page =
        pool.add(glyph_page(64, 32, 0xFF), AlphaScale::Full, "full page");
    Rgba8Image one(1, 1);

    one.pixels = {1, 2, 3, 0x80};
    const TextureHandle tiny = pool.add(one, AlphaScale::Gs, "tiny");
    const TextureHandle small = pool.add(glyph_page(3, 2, 0x80), AlphaScale::Gs, "small");
    std::string text;

    // Each source's field.
    for (const TextureHandle source : {gs_page, full_page, tiny, small}) {
        const TextureHandle field = pool.distance_field(source);

        text += std::format(
            "{} -> {} {} {}\n",
            pool.name(source),
            image_text(pool.image(field)),
            pool.name(field),
            pool.alpha_scale(field) == AlphaScale::Full ? "full" : "gs"
        );
    }

    text += std::format(
        "made {} again {}\n",
        pool.fields_made(),
        pool.distance_field(gs_page) == pool.distance_field(gs_page) ? "same" : "new"
    );
    pin("distance fields",
        text,
        "upload -> 256x128 dc209c87cb2fdb2b upload (distance field) full\n"
        "full page -> 256x128 97b45d77d7631889 full page (distance field) full\n"
        "tiny -> 4x4 e97b040679825f05 tiny (distance field) full\n"
        "small -> 12x8 c86ec345c0ee8125 small (distance field) full\n"
        "made 4 again same\n");
}

// end_frame(): textures and fields retire when unused, fields rest and come back.
void test_retirement() {
    TexturePool pool;

    pool.upload(upload(0x400, gs::kPsmct32, {16, 16}, glyph_page(16, 16, 0x80).pixels));
    pool.upload(upload(0x500, gs::kPsmct32, {16, 16}, noise(std::size_t{16} * 16 * 4, 51)));
    const gs::Tex0 a = tex0(0x400, gs::kPsmct32, 4, 4);
    const gs::Tex0 b = tex0(0x500, gs::kPsmct32, 4, 4);
    const TextureHandle ha = pool.resolve(a, {});
    const TextureHandle hb = pool.resolve(b, {});
    const TextureHandle field = pool.distance_field(ha);
    std::string text = std::format("start {} handles {} {} {}\n", pool.size(), ha, hb, field);

    // A while of frames that draw only the first texture.
    for (std::uint32_t i = 0; i <= TexturePool::kKeepFrames; ++i) {
        pool.resolve(a, {});
        pool.end_frame();
    }

    text += std::format("after {} a {}\n", pool.size(), pool.resolve(a, {}));
    const TextureHandle again = pool.distance_field(ha);

    text += std::format("field {} made {} size {}\n", again, pool.fields_made(), pool.size());
    const auto restored = pool.resolve(b, {});
    text += std::format("b {} size {}\n", restored, pool.size());
    pin("retirement",
        text,
        "start 4 handles 2 3 4\n"
        "after 2 a 2\n"
        "field 4 made 1 size 3\n"
        "b 3 size 4\n");
}

// A film's pictures go once they are over; the one still drawn and the game's own images stay.
void test_passing_images() {
    TexturePool pool;
    const Rgba8Image picture(16, 16);
    const TextureHandle kept = pool.ui_image(1, picture);
    const std::size_t before = pool.size();

    // Each picture is drawn for two frames.
    for (std::uint64_t i = 0; i < 100; ++i) {
        // Two frames.
        for (int frame = 0; frame < 2; ++frame) {
            pool.set_passing(pool.ui_image(1000 + i, picture));
            pool.end_frame();
        }

        CHECK(pool.size() <= before + TexturePool::kKeepPassingFrames);
    }

    const TextureHandle last = pool.ui_image(1099, picture);

    // The last picture stays up as long as it is drawn.
    for (std::uint32_t i = 0; i < TexturePool::kKeepPassingFrames * 4; ++i) {
        CHECK(pool.ui_image(1099, picture) == last);
        pool.end_frame();
    }

    CHECK(pool.size() == before + 1);

    // Then it goes too.
    for (std::uint32_t i = 0; i <= TexturePool::kKeepPassingFrames; ++i) {
        pool.end_frame();
    }

    CHECK(pool.size() == before);
    CHECK(pool.ui_image(1, picture) == kept);
}

// ---- sharp_cells.cpp ----

// Returns a cell of `texture` (16 wide) at x, y, w x h, its pictures of `scale` from `seed`.
sharp_cells::Cell cell_of(
    const std::vector<std::uint8_t>& texture, std::array<int, 4> box, int scale, std::uint32_t seed
) {
    const auto [x, y, w, h] = box;
    sharp_cells::Cell c;

    c.x = x;
    c.y = y;
    c.w = w;
    c.h = h;

    // The cell's colours as the texture holds them.
    for (int row = y; row < y + h; ++row) {
        // Across the row.
        for (int column = x; column < x + w; ++column) {
            const std::size_t at = static_cast<std::size_t>(row * 16 + column) * 4;

            c.rgb.insert(c.rgb.end(), texture.begin() + at, texture.begin() + at + 3);
        }
    }

    const auto sharp_size = static_cast<std::size_t>(w) * scale * h * scale * 3;

    c.sharp = noise(sharp_size, seed);
    c.game = noise(static_cast<std::size_t>(w) * h * 4, seed + 1);
    c.blank = noise(sharp_size, seed + 2);

    return c;
}

// Returns a picture of `width` x `height` texels of noise, clear in its top left quarter unless
// `whole`.
std::shared_ptr<const sharp_cells::Picture> sharp_picture(
    int width, int height, std::uint32_t seed, bool whole = false
) {
    auto picture = std::make_shared<sharp_cells::Picture>();

    picture->width = width;
    picture->height = height;
    picture->pixels = noise(static_cast<std::size_t>(width) * height * 4, seed);

    // The top left quarter is clear, unless the picture is whole.
    for (int y = 0; y < (whole ? 0 : height / 2); ++y) {
        // Across its row.
        for (int x = 0; x < width / 2; ++x) {
            picture->pixels[static_cast<std::size_t>(y * width + x) * 4 + 3] = 0;
        }
    }

    return picture;
}

// The pages the sharp cells tests set: a matching page of scale 2 with an atlas, a shown atlas
// and a font; one of scale 3 (skipped) and one of another size (skipped).
std::vector<sharp_cells::Page> builtin_pages(const std::vector<std::uint8_t>& texture) {
    sharp_cells::Page a;

    a.width = 16;
    a.height = 8;
    a.scale = 2;
    a.cells = {cell_of(texture, {2, 1, 4, 3}, 2, 60), cell_of(texture, {9, 2, 5, 4}, 2, 63)};
    a.cells[1].sharp.resize(5);  // the wrong size: left as the scaled texture shows it
    a.cells[0].glyphs = {
        {0, 0, 8, 8, 0.5f, 0.25f, 2.5f, 2.0f, false},
        {8, 0, 6, 7, 2.0f, 1.0f, 1.75f, 1.5f, true},
        {20, 8, 4, 4, 0.0f, 0.0f, 0.0f, 1.0f, false},
        {0, 0, 0, 0, 1.0f, 0.0f, 3.0f, 3.0f, false, 0, {20, 12, 8, 8}},
    };
    a.cells[1].glyphs = {
        {16, 0, 8, 8, 1.0f, 1.0f, 3.0f, 2.0f, false},
        {0, 0, 0, 0, 0.0f, 0.0f, 4.0f, 4.0f, false, 1},
    };
    a.atlas = sharp_picture(32, 16, 70);
    a.shown = sharp_picture(32, 16, 71);
    auto font = std::make_shared<sharp_cells::GlyphFont>();

    font->width = 16;
    font->height = 16;
    font->rgba = noise(std::size_t{16} * 16 * 4, 72);
    font->glyphs = {
        {0, 0, 5, 6, false, 0, 1},
        {6, 2, 4, 5, true, 1, 2},
    };
    a.font = font;
    a.old = {1, 32, 24};
    sharp_cells::Page c = a;

    c.scale = 3;
    c.cells = {cell_of(texture, {12, 0, 3, 3}, 3, 80)};
    sharp_cells::Page d = a;

    d.width = 8;

    return {a, c, d};
}

// Returns the lines of each cell of `cells`.
std::string cell_lines(const std::vector<sharp_cells::Found>& cells) {
    std::string text;

    // Each cell found.
    for (const sharp_cells::Found& c : cells) {
        text += std::format(
            "  {} {} {} {} scale {} glyphs {} atlas {}\n",
            c.x,
            c.y,
            c.w,
            c.h,
            c.scale,
            c.glyphs.size(),
            c.atlas != nullptr
        );
    }

    return text;
}

// Returns the lines of the glyphs of `cells` drawn over noise twice their size from a pack's atlas,
// older atlas and font, each alone, all, and none.
std::string packed_lines(const std::vector<sharp_cells::Found>& cells) {
    std::string text;
    const auto atlas = sharp_picture(64, 32, 97);
    const auto old = sharp_picture(64, 48, 99);
    const auto font = sharp_picture(32, 32, 98, true);

    // Each set of the pack's pictures.
    for (const sharp_cells::PackPictures& pack :
         {sharp_cells::PackPictures{atlas.get(), nullptr, nullptr},
          sharp_cells::PackPictures{nullptr, old.get(), nullptr},
          sharp_cells::PackPictures{nullptr, nullptr, font.get()},
          sharp_cells::PackPictures{atlas.get(), old.get(), font.get()},
          sharp_cells::PackPictures{}}) {
        text += "packed";

        // Each cell's glyphs.
        for (const sharp_cells::Found& c : cells) {
            auto rgba = noise(static_cast<std::size_t>(c.w) * 2 * c.h * 2 * 4, 95);

            sharp_cells::draw_glyphs(c, pack, c.w * 2, c.h * 2, rgba.data());
            text += std::format(" {}", hex(fnv(rgba)));
        }

        text += "\n";
    }

    return text;
}

// picture(), unpainted() and draw_glyphs() over two owners' pages.
void test_sharp_cells() {
    const auto texture = noise(std::size_t{16} * 8 * 4, 59);
    const auto pages = builtin_pages(texture);
    sharp_cells::Page mod;

    mod.width = 16;
    mod.height = 8;
    mod.scale = 2;
    mod.cells = {cell_of(texture, {0, 5, 3, 2}, 2, 90)};
    const int owner = 0;

    sharp_cells::set(pages);
    sharp_cells::set(&owner, {mod});
    std::string text;
    sharp_cells::Picture picture;

    const bool made = sharp_cells::picture(16, 8, texture.data(), picture);

    text += std::format(
        "picture {} {}x{} {}\n", made, picture.width, picture.height, hex(fnv(picture.pixels))
    );
    const auto other = noise(std::size_t{16} * 8 * 4, 58);

    text += std::format("other {}\n", sharp_cells::picture(16, 8, other.data(), picture));
    std::vector<std::uint8_t> game;
    std::vector<sharp_cells::Found> cells;

    const bool found = sharp_cells::unpainted(16, 8, texture.data(), game, cells);

    text += std::format("unpainted {} {} {}\n", found, cells.size(), hex(fnv(game)));

    text += cell_lines(cells);
    text += packed_lines(cells);
    sharp_cells::set({});
    sharp_cells::set(&owner, {});
    text += std::format("cleared {}\n", sharp_cells::picture(16, 8, texture.data(), picture));
    pin("sharp cells",
        text,
        "picture true 32x16 8547c08314ec82e9\n"
        "other false\n"
        "unpainted true 4 401565d041a385a3\n"
        "  2 1 4 3 scale 2 glyphs 4 atlas true\n"
        "  9 2 5 4 scale 2 glyphs 2 atlas true\n"
        "  12 0 3 3 scale 3 glyphs 0 atlas true\n"
        "  0 5 3 2 scale 2 glyphs 0 atlas false\n"
        "packed 1ce2827a5717d9c7 89c24d175ebd27ca 10907ca7a622f0c6 d6e3a70eaad57e5c\n"
        "packed ed423cf995e0ee74 c61a85f6491d84b3 10907ca7a622f0c6 d6e3a70eaad57e5c\n"
        "packed 886040d76030f1b2 cfd9738b21b2b225 10907ca7a622f0c6 d6e3a70eaad57e5c\n"
        "packed 886040d76030f1b2 cf5278af20c7a827 10907ca7a622f0c6 d6e3a70eaad57e5c\n"
        "packed 1ce2827a5717d9c7 c61a85f6491d84b3 10907ca7a622f0c6 d6e3a70eaad57e5c\n"
        "cleared false\n");
}

// ---- pcsx2_pack.cpp and pcsx2_dds.cpp ----

// A block of a raster: its place, its size in texels, a texel's bits and the swizzle's units.
struct RasterBlock {
    int bx;                   // The block's left texel.
    int by;                   // The block's top texel.
    std::array<int, 2> size;  // The block's width and height.
    int bits;                 // A texel's bits: 4, 8 or 32.
    std::uint32_t units;      // The swizzle's units, 2 for the indexed formats.
};

// Returns the bytes of block `b` of `raster` (`width` texels wide, of `psm`) as memory holds them.
std::array<std::uint8_t, 256> block_memory(
    std::span<const std::uint8_t> raster, std::uint8_t psm, int width, const RasterBlock& b
) {
    std::array<std::uint8_t, 256> memory{};

    // Each texel of the block at its place in memory.
    for (int y = 0; y < b.size[1]; ++y) {
        // Across the block's row.
        for (int x = 0; x < b.size[0]; ++x) {
            const auto nibble = swizzle::nibble_address(psm, x, y, 0, b.units);
            const auto n = static_cast<std::size_t>(b.by + y) * width + b.bx + x;

            // Four bits, a byte or four bytes a texel.
            if (b.bits == 4) {
                const std::uint8_t index = (n & 1) != 0 ? raster[n / 2] >> 4 : raster[n / 2] & 15;

                memory[nibble / 2] |= static_cast<std::uint8_t>(index << ((nibble & 1) * 4));
            } else if (b.bits == 8) {
                memory[nibble / 2] = raster[n];
            } else {
                std::memcpy(&memory[nibble / 2], &raster[n * 4], 4);
            }
        }
    }

    return memory;
}

// PCSX2's hash of whole GS blocks of `raster` (`width` x `rows` texels of `psm`), worked out here
// through the chip's layout: each block's bytes as memory holds them, blocks in raster order.
std::uint64_t pcsx2_block_hash(
    std::span<const std::uint8_t> raster, std::uint8_t psm, int width, int rows
) {
    const bool four = psm == gs::kPsmt4;
    const bool eight = psm == gs::kPsmt8;

    std::array<int, 2> block{8, 8};
    int bits = 32;

    // PSMT4 and PSMT8 have bigger blocks and fewer bits a texel than the colour formats.
    if (four) {
        block = {32, 16};
        bits = 4;
    } else if (eight) {
        block = {16, 16};
        bits = 8;
    }

    const std::uint32_t units = four || eight ? 2 : 1;
    std::vector<std::uint8_t> bytes;

    // Blocks in raster order.
    for (int by = 0; by < rows; by += block[1]) {
        // Across the row of blocks.
        for (int bx = 0; bx < width; bx += block[0]) {
            const auto memory = block_memory(raster, psm, width, {bx, by, block, bits, units});

            bytes.insert(bytes.end(), memory.begin(), memory.end());
        }
    }

    return XXH3_64bits(bytes.data(), bytes.size());
}

// Returns the XXH3 hash of a palette.
std::uint64_t palette_hash(std::span<const std::uint32_t> palette) {
    return XXH3_64bits(palette.data(), palette.size_bytes());
}

// The PCSX2 pack's folder of pictures, made by test_pcsx2_pack.
struct Pcsx2Pack {
    // The folder the pack's pictures are written into.
    fs::path folder;
    std::vector<std::uint8_t> t8;         // 16 x 16 indices at 0x1000
    std::vector<std::uint8_t> clut8;      // its CLUT at 0x1100
    std::vector<std::uint8_t> t4;         // 32 x 16 nibbles at 0x1200
    std::vector<std::uint8_t> clut4;      // its CLUT at 0x1280
    std::vector<std::uint8_t> ct32;       // 16 x 8 colours at 0x1300
    std::vector<std::uint8_t> region;     // 16 x 16 colours at 0x1400
    std::vector<std::uint8_t> cropped;    // 16 x 16 indices at 0x1500
    std::vector<std::uint8_t> border;     // 16 x 16 indices at 0x1501
    std::vector<std::uint8_t> clut_crop;  // its CLUT at 0x1600
    std::vector<std::uint8_t> indexed;    // 32 x 16 indices for the CPU calls
    std::vector<std::uint32_t> palette;   // their palette
};

// Writes a picture file of the pack, `width` x `height` from `seed`.
void picture_file(const fs::path& file, int width, int height, std::uint32_t seed) {
    write_file(file, std::format("{} {} {}", width, height, seed));
}

// Returns a CLUT's colours as the pool reads them (CSM1, 32-bit).
std::vector<std::uint32_t> colours_of(std::span<const std::uint8_t> clut, int entries) {
    return clut_csm1(clut, gs::kPsmct32, entries == 256 ? 16 : 8, entries, {});
}

// Writes the pack's pictures named by whole blocks of the 8, 4 and 32-bit textures of `p`, and by
// the region's rows.
void write_block_pictures(const Pcsx2Pack& p) {
    const fs::path& f = p.folder;

    picture_file(
        f
            / std::format(
                "{:x}-{:x}-00001113.png",
                pcsx2_block_hash(p.t8, gs::kPsmt8, 16, 16),
                palette_hash(colours_of(p.clut8, 256))
            ),
        24,
        20,
        111
    );
    picture_file(
        f
            / std::format(
                "{:x}-{:x}-00001154.PNG",
                pcsx2_block_hash(p.t4, gs::kPsmt4, 32, 16),
                palette_hash(colours_of(p.clut4, 16))
            ),
        40,
        24,
        112
    );
    picture_file(
        f / "a" / std::format("{:x}-00000d00.png", pcsx2_block_hash(p.ct32, gs::kPsmct32, 16, 8)),
        32,
        16,
        113
    );
    picture_file(
        f / "b" / std::format("{:x}-00000d00.png", pcsx2_block_hash(p.ct32, gs::kPsmct32, 16, 8)),
        32,
        16,
        114
    );
    std::vector<std::uint8_t> rows;

    // Columns 4 to 11 of every row of the region's texture.
    for (int y = 0; y < 16; ++y) {
        rows.insert(
            rows.end(),
            p.region.begin() + (std::ptrdiff_t{y} * 16 + 4) * 4,
            p.region.begin() + (std::ptrdiff_t{y} * 16 + 12) * 4
        );
    }

    picture_file(
        f / std::format("{:x}-r8x0-00001100.png", XXH3_64bits(rows.data(), rows.size())),
        24,
        20,
        115
    );
}

// Writes the pack's two crops of the 8-bit texture of `p`, one past its size.
void write_crop_pictures(const Pcsx2Pack& p) {
    const fs::path& f = p.folder;

    // The crops' indices: the texture's own on the left, the next block's on the right.
    std::vector<std::uint8_t> extended(std::size_t{24} * 16);

    // Each texel of the 24 x 16 extent.
    for (int y = 0; y < 16; ++y) {
        // Across the row.
        for (int x = 0; x < 24; ++x) {
            extended[static_cast<std::size_t>(y) * 24 + x] =
                x < 16 ? p.cropped[static_cast<std::size_t>(y) * 16 + x]
                       : p.border[static_cast<std::size_t>(y * 16 + x - 16)];
        }
    }

    const std::uint64_t crop_palette = palette_hash(colours_of(p.clut_crop, 256));

    // Two crops: one past the texture's right edge, one in its top left.
    for (const auto& [left, top, right, bottom, seed] :
         {std::array{8, 0, 24, 16, 116}, std::array{0, 0, 8, 8, 117}}) {
        XXH3_state_t state;

        XXH3_64bits_reset(&state);

        // The crop's rows of indices.
        for (int y = top; y < bottom; ++y) {
            XXH3_64bits_update(
                &state,
                extended.data() + std::ptrdiff_t{y} * 24 + left,
                static_cast<std::size_t>(right - left)
            );
        }

        const std::uint64_t area =
            static_cast<std::uint64_t>(left) | (static_cast<std::uint64_t>(right) << 16)
            | (static_cast<std::uint64_t>(top) << 32) | (static_cast<std::uint64_t>(bottom) << 48);

        picture_file(
            f / "crops"
                / std::format(
                    "{:x}-{:x}-r{:x}-00001113.png", XXH3_64bits_digest(&state), crop_palette, area
                ),
            (right - left) * 3,
            (bottom - top) * 2,
            static_cast<std::uint32_t>(seed)
        );
    }
}

// Makes the pack: whole-block names of 8, 4 and 32-bit textures, a region's, two crops of an 8-bit
// texture past its size, the CPU calls' 8-bit picture, and names the pack does not use.
Pcsx2Pack make_pcsx2_pack() {
    Pcsx2Pack p;

    p.folder = fs::temp_directory_path() / "openrac_textures_pin_pcsx2";
    fs::remove_all(p.folder);
    p.t8 = noise(std::size_t{16} * 16, 100);
    p.clut8 = noise(std::size_t{16} * 16 * 4, 101);
    p.t4 = noise(std::size_t{32} * 16 / 2, 102);
    p.clut4 = noise(std::size_t{8} * 2 * 4, 103);
    p.ct32 = noise(std::size_t{16} * 8 * 4, 104);
    p.region = noise(std::size_t{16} * 16 * 4, 105);
    p.cropped = noise(std::size_t{16} * 16, 106);
    p.border = noise(std::size_t{16} * 16, 107);
    p.clut_crop = noise(std::size_t{16} * 16 * 4, 108);
    p.indexed = noise(std::size_t{32} * 16, 109);
    const auto colours = noise(std::size_t{256} * 4, 110);

    p.palette.resize(256);
    std::memcpy(p.palette.data(), colours.data(), colours.size());
    const fs::path& f = p.folder;

    write_block_pictures(p);
    write_crop_pictures(p);
    picture_file(
        f
            / std::format(
                "{:x}-{:x}-00001153.png",
                pcsx2_block_hash(p.indexed, gs::kPsmt8, 32, 16),
                palette_hash(p.palette)
            ),
        64,
        32,
        118
    );
    // Names the pack does not use: a fifth part, a bad hex, an old corner name of a 32-bit texture
    // (read by its size), a text file.
    picture_file(f / "123-456-r1-2-00001113.png", 4, 4, 119);
    picture_file(f / "12g-00000d00.png", 4, 4, 120);
    picture_file(f / "abc-r00080000000c0004-00001100.png", 4, 4, 121);
    picture_file(f / "abc-00000d00.txt", 4, 4, 122);
    write_file(f / "bad-00000d00.png", "nothing");

    return p;
}

// Uploads the textures of `p` to `pool` and returns the lines of the pack's replacements of them:
// whole blocks, a region, a crop.
std::string pool_lines(const Pcsx2Pack& p, TexturePool& pool) {
    std::string text;

    pool.upload(upload(0x1000, gs::kPsmt8, {16, 16}, p.t8, {2, 0, 0}));
    pool.upload(upload(0x1100, gs::kPsmct32, {16, 16}, p.clut8));
    pool.upload(upload(0x1200, gs::kPsmt4, {32, 16}, p.t4));
    pool.upload(upload(0x1280, gs::kPsmct32, {8, 2}, p.clut4));
    pool.upload(upload(0x1300, gs::kPsmct32, {16, 8}, p.ct32));
    pool.upload(upload(0x1400, gs::kPsmct32, {16, 16}, p.region));
    pool.upload(upload(0x1500, gs::kPsmt8, {16, 16}, p.cropped, {2, 0, 0}));
    pool.upload(upload(0x1501, gs::kPsmt8, {16, 16}, p.border, {2, 0, 0}));
    pool.upload(upload(0x1600, gs::kPsmct32, {16, 16}, p.clut_crop));
    gs::Tex0 t8 = tex0(0x1000, gs::kPsmt8, 4, 4, 0x1100);
    gs::Tex0 cropped = tex0(0x1500, gs::kPsmt8, 4, 4, 0x1600);

    t8.tbw = 2;
    cropped.tbw = 2;
    gs::Clamp clamp{};

    clamp.wms = gs::Wrap::RegionClamp;
    clamp.minu = 4;
    clamp.maxu = 11;
    text += "t8: " + described(pool, pool.resolve(t8, {}));
    text += "t4: " + described(pool, pool.resolve(tex0(0x1200, gs::kPsmt4, 5, 4, 0x1280), {}));
    text += "ct32: " + described(pool, pool.resolve(tex0(0x1300, gs::kPsmct32, 4, 3), {}));
    text += "region: "
            + described(pool, pool.resolve(tex0(0x1400, gs::kPsmct32, 4, 4), {}, nullptr, clamp));
    text += "whole: " + described(pool, pool.resolve(tex0(0x1400, gs::kPsmct32, 4, 4), {}));
    text += "cropped: " + described(pool, pool.resolve(cropped, {}));
    text += std::format(
        "crops {} extent {}\n",
        pcsx2_pack::may_have_crops(cropped),
        pcsx2_pack::crop_extent(cropped, colours_of(p.clut_crop, 256))[0]
    );

    return text;
}

// Returns the lines of the pack's CPU calls on the 8-bit picture of `p`, its UI image in `pool`
// and its cache.
std::string indexed_lines(const Pcsx2Pack& p, TexturePool& pool) {
    std::string text;
    Rgba8Image image = convert(p.indexed, gs::kPsmt8, 32, 16, p.palette, {}, AlphaScale::Gs);

    const bool replaced =
        openrac::test::replace_indexed8(image, p.indexed, p.palette, AlphaScale::Gs);

    text += std::format("replace_indexed8 {} {}\n", replaced, image_text(image));
    image = convert(p.indexed, gs::kPsmt8, 32, 16, p.palette, {}, AlphaScale::Gs);
    const bool high =
        openrac::test::replace_indexed8(image, p.indexed, p.palette, AlphaScale::Gs, true);
    const bool full = openrac::test::replace_indexed8(image, p.indexed, p.palette);

    text += std::format("replace_indexed8 high {} full {}\n", high, full);
    text += std::format("full {}\n", image_text(image));
    const auto held = pcsx2_pack::find_indexed8(
        32, 16, p.indexed, p.palette, AlphaScale::Gs, pcsx2_pack::Hold::UntilReleased
    );

    text +=
        std::format("find_indexed8 {}\n", held.image != nullptr ? image_text(*held.image) : "none");
    pcsx2_pack::release_held();
    const UiIndexed indexed{p.indexed, p.palette};
    const Rgba8Image ui = convert(p.indexed, gs::kPsmt8, 32, 16, p.palette, {}, AlphaScale::Gs);

    text += "ui image: " + described(pool, pool.ui_image(1234, ui, &indexed));
    const auto stats = pcsx2_pack::cache_stats();

    text += std::format(
        "cache {} pictures {} read {} queued {}\n",
        stats.bytes,
        stats.pictures,
        stats.read,
        stats.queued
    );

    return text;
}

// Returns the line of the pack read in the background for the 8-bit picture of `p`: pending until
// the readers have it, then found.
std::string background_lines(const Pcsx2Pack& p) {
    std::string text;

    // In the background: pending until the readers have it, then found.
    pcsx2_pack::set_loading(true, false);
    pcsx2_pack::configure(p.folder, fake_picture);
    const std::uint64_t version = pcsx2_pack::ready_version();
    bool pending = false;

    Rgba8Image image = convert(p.indexed, gs::kPsmt8, 32, 16, p.palette, {}, AlphaScale::Gs);

    const bool at_once = openrac::test::replace_indexed8(
        image, p.indexed, p.palette, AlphaScale::Gs, false, &pending
    );
    const auto start = std::chrono::steady_clock::now();

    // Wait for the readers, at most ten seconds.
    while (pcsx2_pack::ready_version() == version
           && std::chrono::steady_clock::now() - start < std::chrono::seconds(10)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    pending = false;
    const bool later = openrac::test::replace_indexed8(
        image, p.indexed, p.palette, AlphaScale::Gs, false, &pending
    );
    text += std::format(
        "background {} then {} {} pending {}\n", at_once, later, image_text(image), pending
    );

    return text;
}

// The PCSX2 pack through the pool and its CPU calls, its cache, and the DDS alpha doubling.
void test_pcsx2_pack() {
    const Pcsx2Pack p = make_pcsx2_pack();
    std::size_t lines = 0;

    log_lines({"PCSX2"}, p.folder.string(), lines);
    pcsx2_pack::take_blocks(false);
    pcsx2_pack::set_loading(false, false);
    pcsx2_pack::configure(p.folder, fake_picture);
    std::string text = std::format("enabled {}\n", pcsx2_pack::enabled());
    TexturePool pool;

    text += pool_lines(p, pool);
    text += indexed_lines(p, pool);
    text += background_lines(p);
    pcsx2_pack::set_loading(true, false);
    pcsx2_pack::configure({}, nullptr);
    text += std::format("cleared {}\n", pcsx2_pack::enabled());
    text += log_lines({"PCSX2"}, p.folder.string(), lines);
    fs::remove_all(p.folder);
    pin("pcsx2 pack",
        text,
        "enabled true\n"
        "t8: 24x20 8458d2870c2921e8 uv 1.0000 1.0000 pcsx2\n"
        "t4: 40x24 dcf2fabebb0aeea9 uv 1.0000 1.0000 pcsx2\n"
        "ct32: 32x16 046821d222a99d94 uv 1.0000 1.0000 pcsx2\n"
        "region: 48x32 1e748215fd1d564a uv 1.0000 1.0000 pcsx2 cropped\n"
        "whole: 16x16 8751547e8e8d6c03 uv 1.0000 1.0000\n"
        "cropped: 72x32 a35e3694b0bf1022 uv 0.6667 1.0000 pcsx2 cropped\n"
        "crops true extent 24\n"
        "replace_indexed8 true 64x32 802e504fd2076859\n"
        "replace_indexed8 high false full true\n"
        "full 64x32 4f210ac41335dff7\n"
        "find_indexed8 64x32 802e504fd2076859\n"
        "ui image: 64x32 802e504fd2076859 uv 1.0000 1.0000 pcsx2\n"
        "cache 33792 pictures 8 read 8 queued 0\n"
        "background false then true 64x32 802e504fd2076859 pending false\n"
        "cleared false\n"
        "PCSX2 texture pack <tmp>: 7 indexed replacements, 2 cropped\n"
        "PCSX2 texture pack: first texture replaced\n"
        "PCSX2 texture pack <tmp>: 7 indexed replacements, 2 cropped\n"
        "PCSX2 texture pack: first texture replaced\n");
}

// double_block_alpha() of each block format: BC1 as it is, BC2's nibbles, BC3's ends or refused.
void test_double_block_alpha() {
    std::string text;

    // Each format, with ends that can be doubled and, for BC3, one that cannot.
    for (const BlockFormat format :
         {BlockFormat::Bc1, BlockFormat::Bc2, BlockFormat::Bc3, BlockFormat::Bc7}) {
        // Small ends, then an end past 128.
        for (const std::uint8_t end : {std::uint8_t{0x40}, std::uint8_t{0x90}}) {
            CompressedImage blocks;

            blocks.format = format;
            blocks.width = 8;
            blocks.height = 4;
            blocks.levels = {noise(40, 130), noise(16, 131)};
            blocks.levels[0][0] = end;
            blocks.levels[0][16] = 0x20;
            blocks.levels[0][17] = 0x30;
            blocks.levels[1][0] = 0x10;
            blocks.levels[1][1] = 0x80;
            const bool doubled = pcsx2_pack::double_block_alpha(blocks);

            text += std::format(
                "{} {:#x} {} {} {}\n",
                static_cast<int>(format),
                end,
                doubled,
                hex(fnv(blocks.levels[0])),
                hex(fnv(blocks.levels[1]))
            );
        }
    }

    pin("double block alpha",
        text,
        "3 0x40 true 8ac4593cd317a4c0 669df8c7ea598eaa\n"
        "3 0x90 true 660bcfd4b1232230 669df8c7ea598eaa\n"
        "4 0x40 true 845c1522c85328ac 08b1a8212da5b5df\n"
        "4 0x90 true 2872b1608999631c 08b1a8212da5b5df\n"
        "5 0x40 true 7b11d371dd2d7634 6586d785d1dd92eb\n"
        "5 0x90 false 660bcfd4b1232230 669df8c7ea598eaa\n"
        "1 0x40 false 8ac4593cd317a4c0 669df8c7ea598eaa\n"
        "1 0x90 false 660bcfd4b1232230 669df8c7ea598eaa\n");
}

// ---- texture_pack.cpp ----

// What the fake saver wrote, relative to the dump folder, with each picture's hash.
std::vector<std::string>& saved() {
    static std::vector<std::string> lines;

    return lines;
}

// The dump folder the fake saver writes under.
fs::path& dump_root() {
    static fs::path root;

    return root;
}

// Notes the picture and writes a file, so that a later move or removal finds it.
bool fake_save(const fs::path& file, const Rgba8Image& image) {
    saved().push_back(
        std::format(
            "{} {}", file.lexically_relative(dump_root()).generic_string(), image_text(image)
        )
    );
    write_file(file, "saved");

    return true;
}

// A GIF of three frames, or nothing for a file that cannot be read.
std::optional<texture_pack::Animation> fake_gif(const fs::path& file) {
    const auto first = fake_picture(file);

    // A file the fake loader cannot read is no GIF.
    if (!first) {
        return std::nullopt;
    }

    texture_pack::Animation animation;

    animation.frames =
        {*first,
         noise_image(first->width, first->height, 140),
         noise_image(first->width, first->height, 141)};
    animation.durations_us = {20'000, 30'000, 40'000};

    return animation;
}

// Names the levels: 1 and 3 have names (the second with characters a folder cannot hold).
std::string level_name(int level) {
    // Two named levels; the rest are numbered.
    if (level == 1) {
        return "Veldin";
    }

    // The name a folder cannot hold as it is.
    if (level == 3) {
        return "Novalis: <South>.";
    }

    return "";
}

// Returns the dump's files as the fake saver wrote them, and clears the list.
std::string saved_text() {
    std::vector<std::string> lines = saved();
    std::string out;

    std::ranges::sort(lines);

    // One line a file.
    for (const std::string& line : lines) {
        out += "  saved " + line + "\n";
    }

    saved().clear();

    return out;
}

// Returns whether `replace` gave a picture, and its size, hash and what came with it.
std::string replaced_text(const char* name, Rgba8Image image, const texture_pack::Origin& origin) {
    texture_pack::Replacement found;
    const bool done = texture_pack::replace(image, origin, &found);

    return std::format(
        "{}: {} {} frames {} blocks {}\n",
        name,
        done,
        image_text(image),
        found.animation != nullptr ? found.animation->frames.size() : 0,
        found.blocks != nullptr
    );
}

// Writes the pack's pictures for the game textures `game` into `pack`: stills of every kind, an
// animation folder, a GIF, unreadable files, a level's texture; and the play list `play_list`.
void write_pack(
    const fs::path& pack, const fs::path& play_list, const std::vector<Rgba8Image>& game
) {
    const auto name = [&](int i) {
        return std::format("{:016x}", texture_pack::image_hash(game[static_cast<std::size_t>(i)]));
    };

    picture_file(pack / (name(0) + ".png"), 16, 16, 160);
    picture_file(pack / name(1) / "0001.png", 8, 8, 161);
    picture_file(pack / name(1) / "0002.png", 8, 8, 162);
    picture_file(pack / name(1) / "0003.png", 8, 8, 163);
    write_file(pack / name(1) / "animation.json", R"({"fps": 20, "mode": "pingpong"})");
    picture_file(pack / (name(2) + ".gif"), 12, 12, 164);
    write_file(pack / (name(3) + ".svg"), "<svg/>");
    picture_file(pack / (name(3) + ".png"), 4, 4, 165);
    write_file(pack / (name(4) + ".png"), "unreadable");
    picture_file(pack / "Planets" / (name(5) + ".png"), 8, 8, 166);
    picture_file(pack / (name(6) + ".png"), 6, 6, 167);
    picture_file(pack / (name(7) + ".png"), 10, 10, 168);
    picture_file(pack / (name(8) + ".png"), 2, 2, 169);
    picture_file(pack / name(9) / "0001.png", 8, 8, 170);
    picture_file(pack / name(9) / "0002.png", 4, 4, 171);
    write_file(play_list, name(8) + "\nnot a hash\n");
}

// The lines test_texture_pack() pins.
constexpr const char* kTexturePackLines =
    "pictures true dumping true\n"
    "still: true 16x16 29d26550c8ea0939 frames 0 blocks false\n"
    "still again: true 16x16 29d26550c8ea0939 frames 0 blocks false\n"
    "folder: true 8x8 d1089aecf150f3c2 frames 3 blocks false\n"
    "gif: true 12x12 ec4fd60617adb1cd frames 3 blocks false\n"
    "svg then png: true 4x4 176642f52ad4a66f frames 0 blocks false\n"
    "unreadable: false 8x8 bc0cc16e6ff4c7fb frames 0 blocks false\n"
    "level 1: true 8x8 89a17bad1818ec12 frames 0 blocks false\n"
    "level 3: true 8x8 89a17bad1818ec12 frames 0 blocks false\n"
    "later: false 8x8 6f9fa274a41b79f5 frames 0 blocks false\n"
    "kept true\n"
    "later again: true 6x6 a4fe3254534b997f frames 0 blocks false\n"
    "read with level: true 10x10 180d3d20d3961c52 frames 0 blocks false\n"
    "guessed true\n"
    "mixed sizes: false 8x8 2c29a9ce140220dc frames 0 blocks false\n"
    "empty alpha: false 4x4 b9b23f3a46fd0825 frames 0 blocks false\n"
    "opaque: false 4x4 25f738f069e45f86 frames 0 blocks false\n"
    "shown: false 4x4 905869ead999e76c frames 0 blocks false\n"
    "no dump: false 4x4 1dea354ab3d90be6 frames 0 blocks false\n"
    "  saved Interface/98f568fbc30b192c.png 4x4 0c37179a7bbffd58\n"
    "  saved Interface/a2f52ecd1a823bd6.png 4x4 0b9b234d41d409a9\n"
    "  saved Interface/b713e5485ffd666a.png 8x8 9e0f113c232ed2ec\n"
    "  saved Planets/Level 2/ef4f41ca4877d008.png 8x8 22de4272774e640a\n"
    "  saved Planets/Veldin/0b9214800e3c9d05.png 8x8 bc0cc16e6ff4c7fb\n"
    "  saved Planets/Veldin/922160eaba3f48a2.png 8x8 91e6b3062cfc4894\n"
    "  saved Planets/Veldin/a2ffbaf649f4a900.png 8x8 f5684d76297af39e\n"
    "  saved Shared/2ae993a988a11c22.png 8x8 6736d67dc971af80\n"
    "  saved Shared/94f414e7e8bc722f.png 8x8 6f9fa274a41b79f5\n"
    "  saved Shared/bac5d20bcd2bb400.png 8x8 f3b199896b1186e6\n"
    "  saved Shared/e000f69598ef35fa.png 8x8 2c29a9ce140220dc\n"
    "  saved Animated/0000000000000005/0000000000000005.png 2x2 0a5256ba4b1244b0\n"
    "  saved Animated/000000000000004d/fff2b8a19f3c71d7.png 2x2 0e100ab939519215\n"
    "# The frames of one texture the game cycles, in the order it shows them.\n"
    "0000000000000005.png\n"
    "0000000000000009.png\n"
    "0000000000000005.png\n"
    "hidden: false 8x8 9e0f113c232ed2ec frames 0 blocks false\n"
    "shown versions 2\n";

// Returns what the pack dumps after an undump, a cycling texture and an animation, and the
// animation's order file in `dump`.
std::string dumped_lines(const fs::path& dump) {
    std::string text;
    const std::array undone{texture_pack::image_hash(noise_image(4, 4, 180))};

    texture_pack::undump(undone);
    texture_pack::dump_picture(noise_image(2, 2, 184), {.cycle = 77});
    const std::array order{std::uint64_t{5}, std::uint64_t{9}, std::uint64_t{5}};
    const Rgba8Image frame = noise_image(2, 2, 185);
    const std::array<const Rgba8Image*, 3> frames{&frame, nullptr, &frame};

    texture_pack::dump_animated(order, frames);
    texture_pack::dump_animated(order, frames);
    text += saved_text();
    std::ifstream list(dump / "Animated" / "0000000000000005" / "order.txt");

    text += std::string(std::istreambuf_iterator<char>(list), {});

    return text;
}

// Returns how the pack replaces each of the game textures `game` and a few made ones, and what it
// dumps.
std::string replaced_lines(const std::vector<Rgba8Image>& game) {
    std::string text;

    text += replaced_text("still", game[0], {.interface = true});
    text += replaced_text("still again", game[0], {.interface = true});
    text += replaced_text("folder", game[1], {});
    text += replaced_text("gif", game[2], {.level = 1});
    text += replaced_text("svg then png", game[3], {});
    text += replaced_text("unreadable", game[4], {.level = 1});
    text += replaced_text("level 1", game[5], {.level = 1});
    text += replaced_text("level 3", game[5], {.level = 3});
    text += replaced_text("later", game[6], {.later = true});
    texture_pack::finish_preload();
    text += std::format("kept {}\n", texture_pack::is_kept(texture_pack::image_hash(game[6])));
    text += replaced_text("later again", game[6], {.later = true});
    const std::array level{texture_pack::TextureId{texture_pack::image_hash(game[7]), 8, 8}};

    texture_pack::read_level_pictures(level);
    text += replaced_text("read with level", game[7], {.level = 2});
    texture_pack::preload();
    texture_pack::finish_preload();
    text += std::format("guessed {}\n", texture_pack::is_kept(texture_pack::image_hash(game[8])));
    text += replaced_text("mixed sizes", game[9], {});
    const Rgba8Image clear(4, 4);

    text += replaced_text("empty alpha", clear, {.interface = true, .skip_empty_alpha = true});
    text += replaced_text("opaque", noise_image(4, 4, 180), {.interface = true, .opaque = true});
    const Rgba8Image shown = noise_image(4, 4, 182);

    text += replaced_text("shown", noise_image(4, 4, 181), {.interface = true, .dumped = &shown});
    text += replaced_text("no dump", noise_image(4, 4, 183), {.dump = false});
    text += saved_text();

    return text;
}

// The pack's textures: stills of every kind, an animation folder, a GIF, unreadable files, a
// level's texture, one read in the background, one read ahead with its level and one guessed.
void test_texture_pack() {
    const fs::path root = fs::temp_directory_path() / "openrac_textures_pin_pack";
    const fs::path pack = root / "pack";
    const fs::path dump = root / "dump";

    fs::remove_all(root);
    dump_root() = dump;
    std::vector<Rgba8Image> game;

    game.reserve(10);

    // Ten game textures of 8 x 8.
    for (std::uint32_t i = 0; i < 10; ++i) {
        game.push_back(noise_image(8, 8, 150 + i));
    }

    const fs::path play_list = root / "play.txt";

    write_pack(pack, play_list, game);
    texture_pack::Io io;

    io.load = fake_picture;
    io.save = fake_save;
    io.load_gif = fake_gif;
    texture_pack::configure(pack, dump, io, level_name);
    texture_pack::set_play_list(play_list);
    std::string text = std::format(
        "pictures {} dumping {}\n", texture_pack::has_pictures(), texture_pack::dumping()
    );

    text += replaced_lines(game);
    text += dumped_lines(dump);
    const std::uint64_t version = texture_pack::shown_version();

    texture_pack::set_shown(false);
    text += replaced_text("hidden", game[0], {});
    texture_pack::set_shown(false);
    texture_pack::set_shown(true);
    text += std::format("shown versions {}\n", texture_pack::shown_version() - version);
    texture_pack::configure({}, {}, {});
    fs::remove_all(root);
    pin("texture pack", text, kTexturePackLines);
}

// load_folder(): frames with their settings, and each way a folder is refused.
void test_load_folder() {
    const fs::path root = fs::temp_directory_path() / "openrac_textures_pin_folders";
    texture_pack::Io io;

    fs::remove_all(root);
    io.load = fake_picture;
    picture_file(root / "once" / "0001.png", 4, 4, 190);
    picture_file(root / "once" / "0003.png", 4, 4, 191);
    write_file(root / "once" / "animation.json", R"({"fps": 2000, "mode": "once"})");
    picture_file(root / "loop" / "0001.png", 4, 4, 192);
    write_file(root / "loop" / "animation.json", R"({"mode": "sideways"})");
    picture_file(root / "broken json" / "0001.png", 4, 4, 193);
    write_file(root / "broken json" / "animation.json", "{");
    picture_file(root / "sizes" / "0001.png", 4, 4, 194);
    picture_file(root / "sizes" / "0002.png", 2, 4, 195);
    write_file(root / "unreadable" / "0001.png", "nothing");
    fs::create_directories(root / "empty");
    std::string text;

    // Each folder, as read.
    for (const char* folder : {"once", "loop", "broken json", "sizes", "unreadable", "empty"}) {
        std::string why;
        const auto animation = texture_pack::load_folder(root / folder, io, why);

        // A folder read gives its frames and timing; a refused one why.
        if (animation) {
            text += std::format(
                "{}: {} frames mode {}",
                folder,
                animation->frames.size(),
                static_cast<int>(animation->mode)
            );

            // Each frame's duration.
            for (const std::uint32_t length : animation->durations_us) {
                text += std::format(" {}", length);
            }

            text += "\n";
        } else {
            text += std::format("{}: {}\n", folder, why);
        }
    }

    fs::remove_all(root);
    pin("load folder",
        text,
        "once: 2 frames mode 2 1000 1000\n"
        "loop: 1 frames mode 0 100000\n"
        "broken json: 1 frames mode 0 100000\n"
        "sizes: 0002.png is 2x4 but 0001.png is 4x4; all frames of an animation must be o\n"
        "~ne size\n"
        "unreadable: 0001.png cannot be read\n"
        "empty: it has no numbered frames (0001.png, 0002.png...)\n");
}

// Returns each animation mode's frames, every third tick of two seconds.
std::string animation_lines() {
    std::string text;
    texture_pack::Animation animation;

    animation.frames.resize(4);
    animation.durations_us = {100'000, 50'000, 200'000, 25'000};

    // Each mode's frames.
    for (const auto mode :
         {texture_pack::AnimationMode::Loop,
          texture_pack::AnimationMode::PingPong,
          texture_pack::AnimationMode::Once}) {
        animation.mode = mode;
        text += std::format("mode {}:", static_cast<int>(mode));

        // Every third tick of two seconds.
        for (std::uint64_t tick = 0; tick < 120; tick += 3) {
            text += std::format(" {}", texture_pack::frame_at(animation, tick));
        }

        text += "\n";
    }

    return text;
}

// Returns the cycles a watch finds in a slot that cycles three textures every four ticks.
std::string cycle_lines() {
    std::string text;
    texture_pack::CycleWatch cycles;

    // A slot that cycles three textures every four ticks, with a stutter and a same-tick change.
    for (std::uint64_t frame = 0; frame < 40; frame += 4) {
        const std::uint64_t hash = 10 + (frame / 4) % 3;
        const auto cycle = cycles.see(1, hash, frame);

        cycles.see(2, frame % 8 == 0 ? 1 : 2, frame);
        cycles.see(2, 3, frame);

        // A cycle found is listed.
        if (cycle) {
            text += std::format("cycle at {}:", frame);

            // Its frames.
            for (const std::uint64_t f : *cycle) {
                text += std::format(" {}", f);
            }

            text += "\n";
        }
    }

    return text;
}

// frame_at() in each mode over two seconds of ticks, and the watches' sequences.
void test_frames_and_watches() {
    std::string text = animation_lines();

    text += cycle_lines();
    texture_pack::LiveWatch live;
    std::size_t undumped = 0;
    std::uint64_t became = 0;

    // A place that shows a new texture every tick, then pauses.
    for (std::uint64_t tick = 1; tick < 80; ++tick) {
        const auto seen = live.see(7, 1000 + tick, tick);

        // The tick it becomes live.
        if (!seen.undump.empty()) {
            undumped = seen.undump.size();
            became = tick;
        }
    }

    const bool again = live.see(7, 5000, 80).live;
    const bool paused = live.see(7, 5001, 90).live;
    text += std::format(
        "live at {} undump {} again {} after pause {}\n", became, undumped, again, paused
    );
    pin("frames and watches",
        text,
        "mode 0: 0 0 1 2 2 2 2 3 0 0 1 2 2 2 2 0 0 1 2 2 2 2 3 0 0 1 2 2 2 2 0 0 1 2 2 2 \n"
        "~2 3 0 0\n"
        "mode 1: 0 0 1 2 2 2 2 3 2 2 2 2 1 0 0 1 2 2 2 2 2 2 2 2 1 0 0 1 2 2 2 2 3 2 2 2 \n"
        "~2 1 0 0\n"
        "mode 2: 0 0 1 2 2 2 2 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 \n"
        "~3 3 3 3\n"
        "cycle at 20: 10 11 12\n"
        "live at 64 undump 64 again true after pause false\n");
}

// Returns how many pictures `pool` dumped of a place that shows a new picture every tick, and
// what it dumps once the place is past.
std::string changing_lines(TexturePool& pool) {
    std::string text;
    const gs::Tex0 changing = tex0(0x780, gs::kPsmct32, 2, 2);

    // A new picture at one place every tick, until it is live and past.
    for (std::uint32_t tick = 1; tick <= 70; ++tick) {
        pool.set_tick(tick);
        pool.upload(upload(0x780, gs::kPsmct32, {4, 4}, noise(64, 300 + tick)));
        pool.resolve(changing, {});
    }

    text += std::format("dumped while changing: {}\n", saved().size());
    saved().clear();
    pool.set_tick(90);
    pool.resolve(changing, {});
    text += saved_text();

    return text;
}

// Sets the sharp cells of `texture` and writes the pack's pictures, into `pack`, for the game's
// painted texture and the cells' atlas.
void write_painted_pack(const fs::path& pack, const std::vector<std::uint8_t>& texture) {
    sharp_cells::set(builtin_pages(texture));
    std::vector<std::uint8_t> game_texels;
    std::vector<sharp_cells::Found> cells;

    sharp_cells::unpainted(16, 8, texture.data(), game_texels, cells);
    Rgba8Image game(16, 8);

    game.pixels = game_texels;
    Rgba8Image atlas(32, 16);

    atlas.pixels = builtin_pages(texture)[0].atlas->pixels;
    picture_file(pack / std::format("{:016x}.png", texture_pack::image_hash(game)), 32, 16, 200);
    picture_file(pack / std::format("{:016x}.png", texture_pack::image_hash(atlas)), 64, 32, 201);
}

// The pool with a texture pack: a painted texture replaced in the background with its cells
// drawn over the pack's picture, the 2D layer's image of it, and a place that changes every tick.
void test_pool_with_pack() {
    const fs::path root = fs::temp_directory_path() / "openrac_textures_pin_pool_pack";
    const fs::path pack = root / "pack";
    const fs::path dump = root / "dump";

    fs::remove_all(root);
    dump_root() = dump;
    const auto texture = noise(std::size_t{16} * 8 * 4, 59);

    write_painted_pack(pack, texture);
    texture_pack::Io io;

    io.load = fake_picture;
    io.save = fake_save;
    texture_pack::configure(pack, dump, io);
    std::size_t lines = 0;

    log_lines({"textures:"}, root.string(), lines);
    TexturePool pool;

    pool.upload(upload(0x700, gs::kPsmct32, {16, 8}, texture));
    const gs::Tex0 painted = tex0(0x700, gs::kPsmct32, 4, 3);
    std::string text = "first: " + described(pool, pool.resolve(painted, {}));

    // Drawn from the built-in sharper picture (32x16), so smaller than it is: it has mip levels.
    CHECK(pool.has_mipmaps(pool.resolve(painted, {})));
    texture_pack::finish_preload();
    pool.end_frame();
    text += "read: " + described(pool, pool.resolve(painted, {}));
    // The pack's picture, twice the texture's size, is drawn smaller: it has mip levels.
    CHECK(pool.has_mipmaps(pool.resolve(painted, {})));
    Rgba8Image ui(16, 8);

    ui.pixels = texture;
    const TextureHandle ui_handle = pool.ui_image(99, ui);

    text += "ui: " + described(pool, ui_handle);
    // A 2D image's bigger picture has them too.
    CHECK(pool.has_mipmaps(ui_handle));
    CHECK(pool.replaced_levels(ui_handle) > 1);
    const TextureHandle opaque =
        pool.ui_image(98, noise_image(4, 4, 202), nullptr, ImageUse::Opaque);

    text += "ui opaque: " + described(pool, opaque);
    // A 2D image drawn as the game gives it has no mip levels.
    CHECK(!pool.has_mipmaps(opaque));
    CHECK(pool.replaced_levels(opaque) == 0);
    text += saved_text();
    text += changing_lines(pool);
    text += log_lines({"textures:"}, root.string(), lines);
    sharp_cells::set({});
    texture_pack::configure({}, {}, {});
    fs::remove_all(root);
    pin("pool with pack",
        text,
        "first: 16x8 a6b5c195dd14ff0d uv 1.0000 1.0000\n"
        "read: 32x16 18b7d3aab1b58705 uv 1.0000 1.0000 pack\n"
        "ui: 32x16 18b7d3aab1b58705 uv 1.0000 1.0000 pack\n"
        "ui opaque: 4x4 0ecf88c80032d8f4 uv 1.0000 1.0000\n"
        "  saved Interface/58f6f438b72d23ce.png 32x16 9b491f1e37b0c8a9\n"
        "  saved Interface/5bdc05a999e4896e.png 4x4 5ed52045d1ea3620\n"
        "  saved Interface/bc0d3f283402928e.png 16x8 7cf5d9d5c8fbfa90\n"
        "dumped while changing: 63\n"
        "  saved Interface/61e0a6fc838b0dff.png 4x4 01e7010d28487b01\n"
        "textures: the upload at block 0x700 drawn from a sharper picture (32x16)\n"
        "textures: the upload at block 0x780 (4x4) changes every tick; not dumped (64 tak\n"
        "~en back)\n");
}

// ---- pack_pictures.cpp ----

// Returns a KTX2 header of `width` x `height` in `format` with `scheme`, its level at `offset`.
std::vector<std::uint8_t> ktx2(
    std::array<std::uint32_t, 4> shape,
    std::uint32_t format,
    std::uint32_t scheme,
    std::uint64_t offset,
    std::uint64_t length
) {
    constexpr std::array<std::uint8_t, 12> kIdentifier{
        0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A
    };
    std::vector<std::uint8_t> out(104);

    const auto put = [&](std::size_t at, std::uint64_t value, int bytes) {
        // Little end first.
        for (int i = 0; i < bytes; ++i) {
            out[at + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(value >> (8 * i));
        }
    };

    std::copy(kIdentifier.begin(), kIdentifier.end(), out.begin());
    put(12, format, 4);
    put(20, shape[0], 4);
    put(24, shape[1], 4);
    put(28, shape[2], 4);
    put(32, 0, 4);
    put(36, shape[3], 4);
    put(44, scheme, 4);
    put(80, offset, 8);
    put(88, length, 8);

    return out;
}

// Returns each test picture in `data` decoded as texels and in BC7 and ASTC blocks.
std::string ktx2_file_lines(const fs::path& data) {
    std::string text;

    // Each test picture, in blocks and as texels.
    for (const char* file :
         {"quadrants-rgba8-zstd.ktx2", "quadrants-uastc.ktx2", "quadrants-etc1s.ktx2"}) {
        std::ifstream in(data / file, std::ios::binary);
        const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};

        // As texels, then in BC7 and ASTC blocks.
        for (const BlockFormat blocks :
             {BlockFormat::None, BlockFormat::Bc7, BlockFormat::Astc4x4}) {
            std::string why;
            const auto picture = pack_pictures::decode_ktx2(bytes, blocks, why);

            text += std::format(
                "{} {}: {} {}\n",
                file,
                static_cast<int>(blocks),
                picture ? image_text(picture->image) : why,
                picture && picture->blocks != nullptr ? hex(fnv(picture->blocks->levels[0])) : "-"
            );
        }
    }

    return text;
}

// Returns how each made KTX2 file decodes, or why it is refused.
std::string made_ktx2_lines() {
    std::string text;
    constexpr std::uint32_t kRgba8 = 37;
    auto plain = ktx2({2, 2, 0, 1}, kRgba8, 0, 104, 16);
    const auto texels = noise(16, 210);

    plain.insert(plain.end(), texels.begin(), texels.end());
    const std::vector<std::pair<const char*, std::vector<std::uint8_t>>> made{
        {"plain", plain},
        {"short", std::vector<std::uint8_t>(plain.begin(), plain.begin() + 50)},
        {"cube", ktx2({2, 2, 0, 6}, kRgba8, 0, 104, 16)},
        {"huge", ktx2({100'000, 2, 0, 1}, kRgba8, 0, 104, 16)},
        {"bc1", ktx2({2, 2, 0, 1}, 131, 0, 104, 16)},
        {"zlib", ktx2({2, 2, 0, 1}, kRgba8, 3, 104, 16)},
        {"outside", ktx2({2, 2, 0, 1}, kRgba8, 0, 104, 16)},
        {"cut", ktx2({2, 2, 0, 1}, kRgba8, 0, 100, 4)},
        {"zstd", ktx2({2, 2, 0, 1}, kRgba8, 2, 100, 4)},
    };

    // Each made file.
    for (const auto& [label, bytes] : made) {
        std::string why;
        const auto picture = pack_pictures::decode_ktx2(bytes, BlockFormat::None, why);

        text += std::format("{}: {}\n", label, picture ? image_text(picture->image) : why);
    }

    return text;
}

// Returns each SVG drawn, or why it is refused: a square at two sizes, one with another top
// alpha, and the refused ones.
std::string svg_lines() {
    std::string text;

    // SVGs: a square drawn at two sizes, one with another top alpha, and the refused ones.
    for (const auto& [svg, width, height] : {
             std::tuple{
                 std::string(
                     R"(<svg xmlns="http://www.w3.org/2000/svg" width="8" height="8"><rect x="2" y="2" width="4" height="4" fill="#ff8000"/></svg>)"
                 ),
                 8,
                 8
             },
             std::tuple{
                 std::string(
                     R"(<svg xmlns="http://www.w3.org/2000/svg" width="8" height="8"><rect x="2" y="2" width="4" height="4" fill="#ff8000"/></svg>)"
                 ),
                 16,
                 8
             },
             std::tuple{
                 std::string(
                     R"(<svg xmlns="http://www.w3.org/2000/svg" width="8" height="8" data-max-alpha="255"><rect width="8" height="4" fill="#0000ff"/></svg>)"
                 ),
                 8,
                 8
             },
             std::tuple{std::string("not svg"), 8, 8},
             std::tuple{
                 std::string(R"(<svg xmlns="http://www.w3.org/2000/svg" width="8" height="8"/>)"),
                 100'000,
                 8
             },
         }) {
        std::string why;
        const auto image = pack_pictures::rasterize_svg(svg, width, height, why);

        text += std::format("svg {}x{}: {}\n", width, height, image ? image_text(*image) : why);
    }

    return text;
}

// decode_ktx2() of the test pictures and of made headers each way it refuses one; rasterize_svg().
void test_pack_pictures() {
    const fs::path data = PACK_PICTURES_DATA;
    std::string text = ktx2_file_lines(data);

    text += made_ktx2_lines();
    text += svg_lines();
    pin("pack pictures",
        text,
        "quadrants-rgba8-zstd.ktx2 0: 8x8 b4181ceea9259565 -\n"
        "quadrants-rgba8-zstd.ktx2 1: 8x8 b4181ceea9259565 -\n"
        "quadrants-rgba8-zstd.ktx2 2: 8x8 b4181ceea9259565 -\n"
        "quadrants-uastc.ktx2 0: 8x8 b4181ceea9259565 -\n"
        "quadrants-uastc.ktx2 1: 8x8 b4181ceea9259565 17c3f98b1e982e6b\n"
        "quadrants-uastc.ktx2 2: 8x8 b4181ceea9259565 931716430e6103f3\n"
        "quadrants-etc1s.ktx2 0: 8x8 ad8e97b81ebd63e5 -\n"
        "quadrants-etc1s.ktx2 1: 8x8 ad8e97b81ebd63e5 ac2015180a8b66d9\n"
        "quadrants-etc1s.ktx2 2: 8x8 ad8e97b81ebd63e5 202af7ee91500be3\n"
        "plain: 2x2 1b51e3a029cf4295\n"
        "short: it is not a KTX2 file\n"
        "cube: it is not one flat picture (a cube map, an array or a volume)\n"
        "huge: it is 100000x2; a picture may be up to 8192 texels a side and 16777216 in \n"
        "~all\n"
        "bc1: its format (Vulkan format 131) is read by some GPUs only; use Basis Univers\n"
        "~al (UASTC or ETC1S) or RGBA8\n"
        "zlib: its supercompression (3) is not Zstandard or none\n"
        "outside: it is cut short\n"
        "cut: it is cut short\n"
        "zstd: its Zstandard data cannot be read\n"
        "svg 8x8: 8x8 3eb7a2598ca59125\n"
        "svg 16x8: 16x8 ad0220ad6a28ff25\n"
        "svg 8x8: 8x8 6f40b6494bcd80e5\n"
        "svg 8x8: it is not an SVG with a size (width and height, or a viewBox)\n"
        "svg 100000x8: 100000x8 is too large to draw\n");
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): a test; an exception ends it, and ctest counts a failure
int main() {
    test_convert();
    test_reinterpret();
    test_pool_conversions();
    test_distance_fields();
    test_retirement();
    test_passing_images();
    test_sharp_cells();
    test_pcsx2_pack();
    test_double_block_alpha();
    test_texture_pack();
    test_load_folder();
    test_frames_and_watches();
    test_pool_with_pack();
    test_pack_pictures();

    return openrac::test::result();
}
