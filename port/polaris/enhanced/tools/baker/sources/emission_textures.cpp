// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Composes and publishes generated material textures before the bake checks its cache.

#include "polaris/enhanced/tools/baker/sources/emission_textures.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <initializer_list>
#include <map>
#include <memory>
#include <span>
#include <stb_image.h>
#include <stb_image_write.h>
#include <stdexcept>
#include <string>
#include <vector>

#include "assets/disc/checksum.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/pipeline/stage_file.h"

namespace openrac::lighting {
namespace {
struct Image {
    int width = 0;
    int height = 0;
    std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels{nullptr, stbi_image_free};
};

using TextureOutputs = std::map<std::string, std::string>;

std::string_view byte_view(std::span<const std::uint8_t> bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

void check_fields(const json::Value& object, std::initializer_list<std::string_view> allowed) {
    // Every field must be one the recipe knows.
    for (const auto& [key, value] : object.members()) {
        // An unknown field is a bad recipe.
        if (std::ranges::find(allowed, key) == allowed.end()) {
            throw std::runtime_error("unknown emission recipe field: " + key);
        }
    }
}

// Authored paths are names within known folders, including on case-insensitive filesystems.
std::string png_name(std::string_view name) {
    // Outputs are lowercase PNG names of letters, digits, _ and -.
    if (!name.ends_with(".png") || name.size() <= 4
        || name.substr(0, name.size() - 4)
                   .find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-")
               != std::string_view::npos) {
        throw std::runtime_error("expected a lowercase PNG filename in emission texture recipe");
    }

    return std::string(name);
}

std::filesystem::path source_texture(std::string_view path) {
    constexpr std::string_view kFolder = "textures/";

    // Sources must be exported textures of the level.
    if (!path.starts_with(kFolder)) {
        throw std::runtime_error("emission source must be a local exported texture");
    }

    return std::filesystem::path(kFolder) / png_name(path.substr(kFolder.size()));
}

Image read_image(const std::filesystem::path& path, int requested_channels) {
    const auto bytes = bake_json::source_bytes(path);

    // A mask must be an 8-bit grayscale PNG.
    if (requested_channels == 1) {
        // PNG's IHDR stores sample depth and colour type at bytes 24 and 25.
        const auto encoded = byte_view(bytes);

        // The PNG signature, then bit depth 8 and colour type 0 in the IHDR.
        if (!encoded.starts_with("\x89PNG\r\n\x1a\n") || encoded.size() < 26 || encoded[24] != 8
            || encoded[25] != 0) {
            throw std::runtime_error(
                "emission mask must be an 8-bit grayscale PNG: " + path.string()
            );
        }
    }

    const int size = static_cast<int>(bytes.size());
    Image image;
    int channels = 0;
    constexpr int kMaximumExtent = 4096;

    // Images are at most 4096 texels a side.
    if (!stbi_info_from_memory(bytes.data(), size, &image.width, &image.height, &channels)
        || image.width <= 0 || image.height <= 0 || image.width > kMaximumExtent
        || image.height > kMaximumExtent) {
        throw std::runtime_error("invalid emission image: " + path.string());
    }

    image.pixels.reset(stbi_load_from_memory(
        bytes.data(), size, &image.width, &image.height, &channels, requested_channels
    ));

    // A failed decode is an error.
    if (!image.pixels) {
        throw std::runtime_error("cannot decode emission image: " + path.string());
    }

    return image;
}

std::array<double, 3> recipe_colour(const json::Value& value) {
    // A colour has three channels.
    if (value.items().size() != 3) {
        throw std::runtime_error("emission colour requires three channels in the range 0 to 255");
    }

    std::array<double, 3> result{};

    // Each channel is from 0 to 255.
    for (std::size_t channel = 0; channel < result.size(); ++channel) {
        const auto component = value[channel].number(-1);

        // A channel out of range is a bad recipe.
        if (!std::isfinite(component) || component < 0 || component > 255) {
            throw std::runtime_error("invalid emission colour channel");
        }

        result[channel] = component;
    }

    return result;
}

// Round ties to even regardless of the baker's configured floating-point rounding mode.
std::uint8_t colour_byte(double value) {
    const double clamped = std::clamp(value, 0.0, 255.0);
    const auto lower = static_cast<unsigned>(clamped);
    const double fraction = clamped - lower;

    return static_cast<std::uint8_t>(lower + (fraction > .5 || (fraction == .5 && lower % 2)));
}

void append_png(void* context, void* bytes, int size) {
    static_cast<std::string*>(context)
        ->append(static_cast<const char*>(bytes), static_cast<std::size_t>(size));
}

// Checks the recipe's fields and the mode against its colour and source, and returns the mode.
const std::string& recipe_mode(const json::Value& recipe) {
    check_fields(recipe, {"output", "mask", "cyan_range", "mode", "source", "colour", "gain"});
    const auto& mode = recipe["mode"].string();

    // The mode is source, tint or solid.
    if (mode != "source" && mode != "tint" && mode != "solid") {
        throw std::runtime_error("unknown emission texture mode");
    }

    // Source mode takes no colour and solid mode no source.
    if ((mode == "source" && !recipe["colour"].is_null())
        || (mode == "solid" && !recipe["source"].is_null())) {
        throw std::runtime_error("emission colour or source does not apply to this mode");
    }

    return mode;
}

// Reads the recipe's cyan range, which picks glowing texels by colour; `mode` is the recipe's mode.
std::array<double, 2> cyan_range(const json::Value& recipe, std::string_view mode) {
    const auto& limits = recipe["cyan_range"];
    const std::array<double, 2> range{limits[0].number(-1), limits[1].number(-1)};

    // The range needs source mode, no mask and two rising thresholds.
    if (mode != "source" || !recipe["mask"].is_null() || limits.items().size() != 2
        || !(0 <= range[0] && range[0] < range[1] && range[1] <= 255)) {
        throw std::runtime_error(
            "cyan_range requires source mode and two increasing thresholds from 0 to 255"
        );
    }

    return range;
}

// Reads the recipe's gain, 1 when it has none.
double recipe_gain(const json::Value& recipe) {
    const double gain = recipe["gain"].is_null() ? 1.0 : recipe["gain"].number(-1);

    // The gain is from 0 to 16.
    if (!std::isfinite(gain) || gain < 0 || gain > 16) {
        throw std::runtime_error("emission texture gain must be in the range 0 to 16");
    }

    return gain;
}

// What one recipe's pixels are made from.
struct Composition {
    bool cyan = false;               // True when the cyan range, not the mask, sets the weight.
    std::array<double, 2> range{};   // The cyan range's thresholds.
    Image mask;                      // The mask, without a cyan range.
    Image source;                    // The source image, but in solid mode.
    std::array<double, 3> colour{};  // The colour each channel is scaled by.
    double gain = 1;                 // The recipe's gain.
};

// Returns the weight of texel `pixel`: from its cyan score with a cyan range, else from the mask.
double pixel_weight(const Composition& composition, std::size_t pixel) {
    // The cyan score sets the weight; otherwise the mask does.
    if (composition.cyan) {
        const auto* rgb_source = composition.source.pixels.get() + pixel * 3;
        const int score = std::min(rgb_source[1], rgb_source[2]) - rgb_source[0];
        const auto& range = composition.range;
        const double t = std::clamp((score - range[0]) / (range[1] - range[0]), 0.0, 1.0);

        return std::pow(t * t * (3 - 2 * t), 1.0 / 2.2);
    }

    return composition.mask.pixels.get()[pixel] / 255.0;
}

// Works out the RGB bytes of every texel of a `width` by `height` texture.
std::vector<std::uint8_t> compose_rgb(const Composition& composition, int width, int height) {
    const auto count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    std::vector<std::uint8_t> rgb(count * 3);
    const auto& colour = composition.colour;

    // Work out each output pixel.
    for (std::size_t pixel = 0; pixel < count; ++pixel) {
        const double weight = pixel_weight(composition, pixel);

        // Scale each channel by the colour and the weight.
        for (std::size_t channel = 0; channel < colour.size(); ++channel) {
            const std::size_t at = pixel * 3 + channel;

            const double base = composition.source.pixels ? composition.source.pixels.get()[at]
                                                                * (colour[channel] / 255.0)
                                                          : colour[channel];
            rgb[at] = colour_byte(base * composition.gain * weight);
        }
    }

    return rgb;
}

std::string generate_png(
    const std::filesystem::path& level,
    const std::filesystem::path& profile,
    const json::Value& recipe
) {
    const auto& mode = recipe_mode(recipe);
    Composition composition;

    composition.cyan = !recipe["cyan_range"].is_null();

    // A cyan range picks the glowing texels by colour instead of a mask.
    if (composition.cyan) {
        composition.range = cyan_range(recipe, mode);
    } else {
        composition.mask =
            read_image(profile / "emission-masks" / png_name(recipe["mask"].string()), 1);
    }

    composition.colour =
        mode == "source" ? std::array<double, 3>{255, 255, 255} : recipe_colour(recipe["colour"]);
    composition.gain = recipe_gain(recipe);

    // Solid mode has no source image.
    if (mode != "solid") {
        composition.source = read_image(level / source_texture(recipe["source"].string()), 3);

        // Without a cyan range the source must match the mask's size.
        if (!composition.cyan
            && (composition.source.width != composition.mask.width
                || composition.source.height != composition.mask.height)) {
            throw std::runtime_error("emission source and mask dimensions differ");
        }
    }

    const auto& size = composition.cyan ? composition.source : composition.mask;
    const int width = size.width;
    const int height = size.height;
    const auto rgb = compose_rgb(composition, width, height);
    std::string png;

    // A failed encode is an error.
    if (!stbi_write_png_to_func(append_png, &png, width, height, 3, rgb.data(), width * 3)) {
        throw std::runtime_error("cannot encode emission texture");
    }

    return png;
}

const json::Value& recipe_list(const json::Value& document, const std::filesystem::path& path) {
    check_fields(document, {"version", "textures"});
    const auto& recipes = document["textures"];

    // The recipe list is version 1 with at most 64 textures.
    if (document["version"].number() != 1 || !recipes.is_array() || recipes.items().size() > 64) {
        throw std::runtime_error("invalid emission texture recipe list: " + path.string());
    }

    return recipes;
}

TextureOutputs generate_textures(
    const std::filesystem::path& level, const std::filesystem::path& profile
) {
    const auto path = profile / "emission-textures.json";

    // A profile without recipes makes no textures.
    if (!std::filesystem::exists(path)) {
        return {};
    }

    const auto document = bake_json::document(path);
    const auto& recipes = recipe_list(document, path);

    // Decode every recipe before publishing any output from this profile.
    TextureOutputs textures;
    std::size_t bytes = 0;

    // Make each recipe's texture.
    for (const auto& recipe : recipes.items()) {
        auto name = png_name(recipe["output"].string());

        // Each output name is used once, and not by an authored texture.
        if (textures.contains(name)
            || std::filesystem::exists(profile / "material-textures" / name)) {
            throw std::runtime_error("duplicate emission texture output: " + name);
        }

        auto png = generate_png(level, profile, recipe);

        bytes += png.size();

        // The generated textures are capped at 64 MiB together.
        if (bytes > 64ull * 1024 * 1024) {
            throw std::runtime_error("generated emission textures exceed the profile size limit");
        }

        textures.emplace(std::move(name), std::move(png));
    }

    return textures;
}

void install_texture(const std::filesystem::path& destination, std::string_view png) {
    // An unchanged texture is not written again.
    if (std::filesystem::is_regular_file(destination)) {
        const auto previous = bake_json::source_bytes(destination);

        // Same bytes.
        if (byte_view(previous) == png) {
            return;
        }
    }

    std::filesystem::create_directories(destination.parent_path());

    // A failed write is an error.
    if (const auto written = write_stage_file(destination, png); !written) {
        throw std::runtime_error(written.error().message);
    }
}

// Adds the recipes of `layer`, read from `profile`, and every file they read to `fingerprint`.
void fingerprint_layer(
    assets::disc::Sha256& fingerprint,
    const std::filesystem::path& level,
    std::string_view layer,
    const std::filesystem::path& profile
) {
    const auto path = profile / "emission-textures.json";
    const auto installed = level / "materials" / layer;

    fingerprint.update(layer);
    fingerprint.update(bake_json::file_hash(path));
    fingerprint.update(bake_json::file_hash(profile / "material-overrides.json"));
    fingerprint.update(bake_json::file_hash(installed / "material-overrides.json"));
    const auto document = bake_json::document(path);

    // Hash each recipe's inputs.
    for (const auto& recipe : recipe_list(document, path).items()) {
        // Without a cyan range the mask is an input.
        if (recipe["cyan_range"].is_null()) {
            fingerprint.update(
                bake_json::file_hash(profile / "emission-masks" / png_name(recipe["mask"].string()))
            );
        }

        // Every mode but solid has a source image.
        if (recipe["mode"].string() != "solid") {
            fingerprint.update(
                bake_json::file_hash(level / source_texture(recipe["source"].string()))
            );
        }

        fingerprint.update(
            bake_json::file_hash(installed / "textures" / png_name(recipe["output"].string()))
        );
    }
}
}  // namespace

void prepare_material_textures(
    const std::filesystem::path& level,
    const std::filesystem::path& profile,
    const std::filesystem::path& output
) {
    // Install every generated texture.
    for (const auto& [name, png] : generate_textures(level, profile)) {
        install_texture(output / name, png);
    }

    const auto authored = profile / "material-textures";

    // Without authored textures there is nothing more to install.
    if (!std::filesystem::is_directory(authored)) {
        return;
    }

    // Install every authored PNG.
    for (const auto& entry : std::filesystem::directory_iterator(authored)) {
        // Only PNG files.
        if (entry.is_regular_file() && entry.path().extension() == ".png") {
            const auto bytes = bake_json::source_bytes(entry.path());

            install_texture(output / entry.path().filename(), byte_view(bytes));
        }
    }
}

std::string emission_texture_fingerprint(
    const std::filesystem::path& level, const std::filesystem::path& profiles
) {
    const auto manifest = bake_json::document(level / "manifest.json");
    const auto& game = manifest["game"].string();
    const auto& version = manifest["version"].string();

    const auto valid = [](std::string_view component) {
        return !component.empty()
               && component.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-")
                      == std::string_view::npos;
    };
    const auto number = manifest["level"].number(-1);

    // Only a valid game, version and level have a fingerprint.
    if (!valid(game) || !valid(version) || !(number >= 0 && number <= 999)) {
        return {};
    }

    const auto material_version =
        game == "rac2" && (version == "pal" || version == "ntsc2") ? "ntsc" : version;
    const auto version_root = profiles / (game + '-' + material_version);

    const std::pair<std::string_view, std::filesystem::path> layers[] = {
        {"shared", profiles / game},
        {"version", version_root},
        {"level", version_root / std::format("level_{:02}", static_cast<int>(number))},
    };
    assets::disc::Sha256 fingerprint;
    bool has_recipes = false;

    // Hash every layer's recipes.
    for (const auto& [layer, profile] : layers) {
        // A layer without recipes adds nothing.
        if (!std::filesystem::is_regular_file(profile / "emission-textures.json")) {
            continue;
        }

        has_recipes = true;
        fingerprint_layer(fingerprint, level, layer, profile);
    }

    return has_recipes ? assets::disc::to_hex(fingerprint.finish()) : std::string{};
}

}  // namespace openrac::lighting
