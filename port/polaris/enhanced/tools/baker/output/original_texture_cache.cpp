// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "polaris/enhanced/tools/baker/output/original_texture_cache.h"

#include <algorithm>
#include <astcenc.h>
#include <format>
#include <memory>
#include <set>
#include <stb_image.h>
#include <stdexcept>
#include <vector>

#include "polaris/assets/textures/original_texture_cache.h"
#include "polaris/enhanced/lighting/bake_workers.h"
#include "polaris/enhanced/tools/baker/pipeline/stage_file.h"

namespace openrac::lighting {
namespace fs = std::filesystem;
namespace cache = renderer::original_texture_cache;

namespace {
using renderer::Rgba8Image;

Rgba8Image read_image(const fs::path& path) {
    int width = 0, height = 0, channels = 0;

    const std::unique_ptr<unsigned char, decltype(&stbi_image_free)> pixels{
        stbi_load(path.string().c_str(), &width, &height, &channels, 4), stbi_image_free
    };

    if (!pixels) {
        return {};
    }

    Rgba8Image image(width, height);

    std::copy_n(pixels.get(), image.pixels.size(), image.pixels.begin());

    return image;
}

Rgba8Image next_mip(const Rgba8Image& source) {
    Rgba8Image image(std::max(1, source.width / 2), std::max(1, source.height / 2));

    for (int y = 0; y < image.height; ++y) {
        for (int x = 0; x < image.width; ++x) {
            for (int c = 0; c < 4; ++c) {
                unsigned sum = 0;

                for (int dy = 0; dy < 2; ++dy) {
                    for (int dx = 0; dx < 2; ++dx) {
                        const int sx = std::min(2 * x + dx, source.width - 1);
                        const int sy = std::min(2 * y + dy, source.height - 1);

                        sum += source.pixels[4 * (std::size_t(sy) * source.width + sx) + c];
                    }
                }

                image.pixels[4 * (std::size_t(y) * image.width + x) + c] =
                    static_cast<std::uint8_t>((sum + 2) / 4);
            }
        }
    }

    return image;
}

using Context = std::unique_ptr<astcenc_context, decltype(&astcenc_context_free)>;

Context make_context() {
    astcenc_config config{};
    astcenc_context* context = nullptr;

    if (astcenc_config_init(ASTCENC_PRF_LDR, 4, 4, 1, ASTCENC_PRE_MEDIUM, 0, &config)
            != ASTCENC_SUCCESS
        || astcenc_context_alloc(&config, 1, &context, nullptr) != ASTCENC_SUCCESS) {
        throw std::runtime_error("cannot initialise original texture ASTC encoder");
    }

    return Context(context, astcenc_context_free);
}

constexpr astcenc_swizzle kOpaque{ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, ASTCENC_SWZ_1};

// Require 38 dB PSNR of the original RGB at the base level. Alpha remains constant one.
bool acceptable(
    astcenc_context* context, const Rgba8Image& source, std::span<const std::uint8_t> blocks
) {
    Rgba8Image decoded(source.width, source.height);
    void* slice = decoded.pixels.data();

    astcenc_image image{
        unsigned(source.width), unsigned(source.height), 1, ASTCENC_TYPE_U8, &slice
    };
    astcenc_decompress_reset(context);

    if (astcenc_decompress_image(context, blocks.data(), blocks.size(), &image, &kOpaque, 0)
        != ASTCENC_SUCCESS) {
        throw std::runtime_error("cannot verify original texture ASTC blocks");
    }

    double squared_error = 0;

    for (std::size_t i = 0; i < source.pixels.size(); i += 4) {
        for (unsigned c = 0; c < 3; ++c) {
            const double error = double(source.pixels[i + c]) - decoded.pixels[i + c];

            squared_error += error * error;
        }
    }

    constexpr double max_mean_squared_error = 10.305;  // 255² / 10^(38/10).

    return squared_error <= max_mean_squared_error * double(source.pixels.size() / 4 * 3);
}

std::vector<std::uint8_t> encode(Rgba8Image image) {
    thread_local const Context context = make_context();
    std::vector<std::uint8_t> result;
    std::size_t uncompressed_bytes = 0;

    for (;;) {
        uncompressed_bytes += image.pixels.size();
        const auto offset = result.size();

        const auto size =
            renderer::block_bytes(renderer::BlockFormat::Astc4x4, image.width, image.height);
        result.resize(offset + size);
        void* slice = image.pixels.data();

        astcenc_image mip{
            unsigned(image.width), unsigned(image.height), 1, ASTCENC_TYPE_U8, &slice
        };
        astcenc_compress_reset(context.get());

        if (astcenc_compress_image(context.get(), &mip, &kOpaque, result.data() + offset, size, 0)
            != ASTCENC_SUCCESS) {
            throw std::runtime_error("cannot encode original texture ASTC blocks");
        }

        if (offset == 0 && !acceptable(context.get(), image, result)) {
            return {};
        }

        if (image.width == 1 && image.height == 1) {
            break;
        }

        image = next_mip(image);
    }

    if (result.size() >= uncompressed_bytes) {
        return {};
    }

    return result;
}
}  // namespace

std::string bake_original_textures(
    const fs::path& level, const fs::path& output, BakeThreadPool& workers
) {
    const auto directory = output / cache::kDirectory;

    if (!fs::is_directory(level / "textures")) {
        return "No original textures to compress";
    }

    fs::create_directories(directory);
    std::set<fs::path> seen;
    std::vector<Rgba8Image> images;

    for (const auto& entry : fs::directory_iterator(level / "textures")) {
        if (!entry.is_regular_file() || entry.path().extension() != ".png") {
            continue;
        }

        auto image = read_image(entry.path());

        if (cache::opaque(image) && seen.insert(cache::filename(image)).second) {
            images.push_back(std::move(image));
        }
    }

    std::vector<std::size_t> sizes(images.size());

    parallel_bake_indices(images.size(), {workers.size(), &workers}, [&](std::size_t i) {
        const auto& image = images[i];
        const auto path = directory / cache::filename(image);

        if (const auto existing = cache::read(directory, image)) {
            sizes[i] = existing->bytes();
            return;
        }
        auto rejected = path;
        rejected.replace_extension(".skip");

        if (fs::is_regular_file(rejected)) {
            return;
        }
        const auto blocks = encode(image);
        const auto written =
            blocks.empty() ? write_stage_file(rejected, "Uncompressed\n")
                           : write_stage_file(
                                 path, {reinterpret_cast<const char*>(blocks.data()), blocks.size()}
                             );

        if (!written) {
            throw std::runtime_error(written.error().message);
        }
        sizes[i] = blocks.size();
    });
    std::size_t count = 0, bytes = 0;

    for (const auto size : sizes) {
        count += size != 0;
        bytes += size;
    }

    return std::format(
        "Original textures: {} / {} compressed, {:.1f} MiB",
        count,
        images.size(),
        double(bytes) / (1024 * 1024)
    );
}
}  // namespace openrac::lighting
