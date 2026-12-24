// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The level loader that implements level.h: it reads the editor's port export (manifest,
// placements, glTF meshes, PNG textures) into one LevelData, taking mods' files and texture packs'
// pictures in place of the level's own.
//
// Also read here: the PCSX2 pack's look-up of the export's indexed PNGs, pvs.json and pvs.bin,
// directional-lighting.json, atmosphere.json, a mod's classes.json and animated.json, and
// probe-emission.json. It makes no GL calls; uploading is LevelScene's work.

#include "scene/level.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cgltf.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <limits>
#include <map>
#include <stb_image.h>
#include <stdexcept>
#include <thread>
#include <vector>

#include "assets/world/gameplay.h"
#include "common/joining_thread.h"
#include "common/json.h"
#include "common/log.h"
#include "common/profiler.h"
#include "materials/catalog.h"
#include "renderer/settings/atmosphere_settings.h"
#include "renderer/settings/shadow_settings.h"
#include "renderer/textures/original_texture_cache.h"
#include "renderer/textures/pcsx2_pack.h"
#include "renderer/textures/texture_pack.h"
#include "scene/gltf_file.h"
#include "scene/joint_name.h"
#include "scene/lod_source.h"
#include "scene/material_overrides.h"

namespace openrac::scene {

namespace fs = std::filesystem;

namespace {
// The importer maps exported joint_NNN names to the game's stable joint numbers (joint_name.h). The
// palette has 256 slots: a number past 255 is 255, so that joint shares slot 255. Clamped, not
// refused, because every model loads through here (levels, mobys, props); logged.
int skin_joint(const cgltf_node* node, int fallback) {
    const int number =
        node != nullptr && node->name != nullptr ? joint_number(node->name, fallback) : fallback;

    // The palette has 256 slots; a higher joint number would index past it.
    if (number > 255) {
        log::warn(
            "joint {} is past 255: it shares palette slot 255",
            node && node->name ? node->name : "(unnamed)"
        );
        return 255;
    }

    return number;
}

// Retain bind frames so P*S skinning palettes can recover the attachment frame P.
void retain_bones(Model& model, const cgltf_skin& skin) {
    // Each joint of the skin becomes the bone of its game joint number.
    for (cgltf_size j = 0; j < skin.joints_count; ++j) {
        const auto* joint = skin.joints[j];
        const int number = skin_joint(joint, int(j));

        model.bones.resize(std::max(model.bones.size(), std::size_t(number + 1)));
        auto& bone = model.bones[std::size_t(number)];

        bone.name = joint && joint->name ? joint->name : "joint_" + std::to_string(number);
        Mat4 inverse{};

        // A glTF without inverse binds defines identity, not a guessed vertex-space pivot.
        if (skin.inverse_bind_matrices) {
            // A bind matrix that cannot be read leaves the bone unnamed, so it is not used as an
            // attachment.
            if (!cgltf_accessor_read_float(skin.inverse_bind_matrices, j, inverse.data(), 16)) {
                bone.name.clear();
                continue;
            }

            const auto bind = renderer::inverse_affine(inverse);

            // A bind matrix with no inverse also leaves the bone unnamed.
            if (bind) {
                bone.bind = *bind;
            } else {
                bone.name.clear();
            }
        }

        // The parent is the skin joint that is this joint's node parent; a root keeps -1.
        for (cgltf_size p = 0; p < skin.joints_count; ++p) {
            // Found the parent among the skin's joints.
            if (joint && joint->parent == skin.joints[p]) {
                bone.parent = skin_joint(skin.joints[p], int(p));
                break;
            }
        }
    }
}
}  // namespace

const char* layer_name(Layer layer) {
    // Each layer's name as the viewer shows it.
    switch (layer) {
        case Layer::Sky:
            return "sky";
        case Layer::Terrain:
            return "terrain";
        case Layer::Ties:
            return "ties";
        case Layer::Shrubs:
            return "shrubs";
        case Layer::Animated:
            return "animated props";
        case Layer::Mobys:
            return "mobys";
        case Layer::Count:
            break;
    }

    return "?";
}

namespace {

// A level file's path, or a mod's file in its place: the same path under one of
// LevelData::mod_roots, then under LevelData::overrides, when the file is there. `overridden`
// counts the files taken.
fs::path override_of(const fs::path& path, const LevelData& level, int* overridden) {
    // Without any mod folder every file is the level's own.
    if (level.overrides.empty() && level.mod_roots.empty()) {
        return path;
    }

    std::vector<fs::path> mods = level.mod_roots;

    // The --mods folder is searched after the native mods' folders.
    if (!level.overrides.empty()) {
        mods.push_back(level.overrides);
    }

    // The path within the level: from the level's folder, or from a mod's (a mod's model names
    // the textures beside it, and the level's it does not replace, by the same relative path).
    const fs::path normal = path.lexically_normal();

    const auto inside = [](const fs::path& rel) {
        return !rel.empty() && *rel.begin() != "..";
    };
    fs::path rel = normal.lexically_relative(level.dir.lexically_normal());

    // Try each mod folder in turn until the path lies inside one.
    for (std::size_t i = 0; i < mods.size() && !inside(rel); ++i) {
        rel = normal.lexically_relative(mods[i].lexically_normal());
    }

    // A path outside the level and every mod folder is no level file; it is read as it is.
    if (!inside(rel)) {
        return path;
    }

    // The first mod folder holding the file wins.
    for (const fs::path& root : mods) {
        std::error_code ignored;

        // This mod folder has the file.
        if (fs::is_regular_file(root / rel, ignored)) {
            // The caller may not count the files taken.
            if (overridden != nullptr) {
                ++*overridden;
            }

            return (root / rel).lexically_normal();
        }
    }

    return (level.dir / rel).lexically_normal();
}

// A PNG's big-endian 32-bit word at `bytes`.
std::uint32_t png_word(const char* bytes) {
    const auto* b = reinterpret_cast<const unsigned char*>(bytes);

    return (std::uint32_t{b[0]} << 24) | (std::uint32_t{b[1]} << 16) | (std::uint32_t{b[2]} << 8)
           | b[3];
}

// What an editor export's PNG holds for its PCSX2 lookup, read chunk by chunk.
struct IndexedPng {
    // The palette's 256 colours, red, green and blue.
    std::array<std::uint8_t, 768> rgb{};
    // The palette's alpha, scaled for PNG (0 to 255).
    std::array<std::uint8_t, 256> alpha{};
    // The palette's alpha as the game stores it, when the export kept it.
    std::array<std::uint8_t, 256> raw_alpha{};
    // Whether PLTE, tRNS and orAC were read.
    bool has_palette = false;
    bool has_alpha = false;
    bool has_raw_alpha = false;
    // The compressed rows, gathered across the IDAT chunks.
    std::vector<char> compressed;
    // The picture's size in pixels.
    unsigned width = 0;
    unsigned height = 0;
    // The size of the inflated rows, each with its filter byte; 0 before IHDR.
    std::size_t row_bytes = 0;
};

// Reads the IHDR chunk of `size` bytes from `file` into `png`. False when it is not an 8-bit
// indexed picture without interlace whose sides PCSX2 names.
bool read_ihdr(std::ifstream& file, std::uint32_t size, IndexedPng& png) {
    // IHDR: width and height, then bit depth 8, colour type 3 (indexed), no interlace.
    std::array<char, 13> info{};

    // Anything but an 8-bit indexed picture without interlace is not the editor's export.
    if (size != info.size() || !file.read(info.data(), info.size()) || info[8] != 8 || info[9] != 3
        || info[12] != 0) {
        return false;
    }

    png.width = png_word(info.data());
    png.height = png_word(info.data() + 4);

    // PCSX2 names only power-of-two textures up to the GS's largest side.
    if (png.width > renderer::kMaxTextureSide || png.height > renderer::kMaxTextureSide
        || !std::has_single_bit(png.width) || !std::has_single_bit(png.height)) {
        return false;
    }

    png.row_bytes = (std::size_t{png.width} + 1) * png.height;

    return true;
}

// Reads an IDAT chunk of `size` bytes from `file` onto `png`'s compressed rows. False for rows
// before IHDR, or far more data than the rows need.
bool read_idat(std::ifstream& file, std::uint32_t size, IndexedPng& png) {
    // IDAT: the compressed rows, gathered across chunks.
    const auto offset = png.compressed.size();

    // Rows before IHDR, or far more data than the rows need: not the editor's export.
    if (png.row_bytes == 0 || offset + size > png.row_bytes + 65536) {
        return false;
    }

    png.compressed.resize(offset + size);
    file.read(png.compressed.data() + offset, size);

    return true;
}

// Reads the chunks of `file`, past its signature, into `png` until IEND or the end of the file.
// False when a chunk shows the file is not the editor's export.
bool read_png_chunks(std::ifstream& file, IndexedPng& png) {
    std::array<char, 8> header{};

    // Read the chunks until IEND or the end of the file.
    while (file.read(header.data(), header.size())) {
        const std::uint32_t size = png_word(header.data());
        const std::string_view type(header.data() + 4, 4);

        // Each chunk type the picture needs is read; the rest are skipped.
        if (type == "IHDR") {
            // The header that is not the editor's export stops the read.
            if (!read_ihdr(file, size, png)) {
                return false;
            }
        } else if (type == "PLTE" && size == png.rgb.size()) {
            // PLTE: the 256 colours of the palette.
            png.has_palette =
                static_cast<bool>(file.read(reinterpret_cast<char*>(png.rgb.data()), size));
        } else if (type == "tRNS" && size == png.alpha.size()) {
            // tRNS: the palette's alpha, scaled for PNG (0 to 255).
            png.has_alpha =
                static_cast<bool>(file.read(reinterpret_cast<char*>(png.alpha.data()), size));
        } else if (type == "orAC" && size == png.raw_alpha.size()) {
            // orAC: the palette's alpha as the game stores it, when the export kept it.
            png.has_raw_alpha =
                static_cast<bool>(file.read(reinterpret_cast<char*>(png.raw_alpha.data()), size));
        } else if (type == "IDAT") {
            // Rows that are not the editor's export stop the read.
            if (!read_idat(file, size, png)) {
                return false;
            }
        } else if (type == "IEND") {
            // IEND: the last chunk.
            break;
        } else {
            // Any other chunk is skipped.
            file.seekg(size, std::ios::cur);
        }

        file.seekg(4, std::ios::cur);  // CRC
    }

    return true;
}

// Inflates `png`'s rows into `raster`, one palette index a pixel. False when they do not inflate
// to the size IHDR gives, or a row has a filter.
bool inflate_raster(const IndexedPng& png, std::vector<std::uint8_t>& raster) {
    const std::size_t stride = std::size_t{png.width} + 1;
    std::vector<char> rows(png.row_bytes);

    // The rows have to inflate to exactly the size IHDR gives.
    if (stbi_zlib_decode_buffer(
            rows.data(),
            static_cast<int>(rows.size()),
            png.compressed.data(),
            static_cast<int>(png.compressed.size())
        )
        != static_cast<int>(rows.size())) {
        return false;
    }

    raster.reserve(png.row_bytes);

    // Each row starts with its filter byte; the rest are its palette indices.
    for (std::size_t y = 0; y < rows.size(); y += stride) {
        // A row with a filter is not the editor's export.
        if (rows[y] != 0) {
            return false;  // The editor writes unfiltered rows.
        }

        raster.insert(raster.end(), rows.data() + y + 1, rows.data() + y + stride);
    }

    return true;
}

// Editor exports retain the texture's indexed raster and its palette in the PNG. The picture is
// the pack's cached one, not a copy: a level holds hundreds of them, each many times the original.
// `hold` keeps it in the pack's cache while the level loads (read_pack_pictures_ahead).
renderer::pcsx2_pack::Picture pcsx2_picture(
    const fs::path& path, renderer::pcsx2_pack::Hold hold = renderer::pcsx2_pack::Hold::No
) {
    // Without a PCSX2 pack there is nothing to look up.
    if (!renderer::pcsx2_pack::enabled()) {
        return {};
    }

    std::ifstream file(path, std::ios::binary);
    std::array<char, 8> header{};

    // Only a PNG file can be an editor export.
    if (!file.read(header.data(), header.size())
        || std::string_view(header.data(), header.size()) != "\x89PNG\r\n\x1a\n") {
        return {};
    }

    IndexedPng png;

    // A chunk that is not the editor's export means no picture.
    if (!read_png_chunks(file, png)) {
        return {};
    }

    // The picture needs a palette, its alpha and some rows.
    if (!png.has_palette || !png.has_alpha || png.compressed.empty()) {
        return {};
    }

    std::vector<std::uint8_t> raster;

    // Rows that do not inflate to the editor's raster mean no picture.
    if (!inflate_raster(png, raster)) {
        return {};
    }

    std::array<std::uint32_t, 256> palette{};

    // Build the RGBA palette PCSX2 hashes, with the game's alpha (0 to 128).
    for (std::size_t i = 0; i < palette.size(); ++i) {
        const auto a = png.has_raw_alpha ? png.raw_alpha[i] : (png.alpha[i] + 1u) / 2;

        palette[i] = renderer::rgba(png.rgb[i * 3], png.rgb[i * 3 + 1], png.rgb[i * 3 + 2], a);
    }

    return renderer::pcsx2_pack::find_indexed8(
        static_cast<int>(png.width),
        static_cast<int>(png.height),
        raster,
        palette,
        renderer::AlphaScale::Full,
        hold
    );
}

// A level texture's name in the own texture pack, read as image_index() reads it so that the hash
// is the same; a hash of 0 when the file cannot be read.
renderer::texture_pack::TextureId own_pack_id(const fs::path& path) {
    int w = 0;
    int h = 0;
    int channels = 0;
    unsigned char* pixels = stbi_load(path.string().c_str(), &w, &h, &channels, 4);

    // A texture that cannot be read has no pack name.
    if (pixels == nullptr) {
        return {};
    }

    renderer::Rgba8Image image(w, h);

    std::copy(pixels, pixels + static_cast<std::ptrdiff_t>(w) * h * 4, image.pixels.begin());
    stbi_image_free(pixels);

    return {renderer::texture_pack::image_hash(image), w, h};
}

// Returns every PNG file under `dir`, the level's folder.
std::vector<fs::path> level_pngs(const fs::path& dir) {
    std::vector<fs::path> files;
    std::error_code e;

    // Gather every PNG under the level's folder.
    for (auto it = fs::recursive_directory_iterator(dir, e);
         it != fs::recursive_directory_iterator();
         it.increment(e)) {
        // Only PNG files are textures.
        if (it->is_regular_file(e) && it->path().extension() == ".png") {
            files.push_back(it->path());
        }
    }

    return files;
}

// Looks `files` up in the packs on several threads: in the own pack when `own`, returning their
// names there (a hash of 0 for one it does not name), and in the PCSX2 pack when `pcsx2`, holding
// its pictures in the pack's cache.
// Looks `file` up in the own pack (into `id`) and reads its PCSX2 picture, held in the pack's
// cache for the load, as `own` and `pcsx2` ask.
void look_up_one(
    const fs::path& file, renderer::texture_pack::TextureId& id, bool own, bool pcsx2
) {
    // The own pack's name first: image_index() asks it before the PCSX2 pack.
    if (own) {
        id = own_pack_id(file);
    }

    // Reading the PCSX2 picture holds it in the pack's cache for the load.
    if (pcsx2) {
        pcsx2_picture(file, renderer::pcsx2_pack::Hold::UntilReleased);
    }
}

// One worker of look_up_ahead: takes the next of `files` until none is left, looking each up.
void look_up_files(
    const std::vector<fs::path>& files,
    std::vector<renderer::texture_pack::TextureId>& ids,
    std::atomic<std::size_t>& next,
    bool own,
    bool pcsx2
) {
    // Each worker takes the next file until none is left.
    for (std::size_t at = next++; at < files.size(); at = next++) {
        look_up_one(files[at], ids[at], own, pcsx2);
    }
}

std::vector<renderer::texture_pack::TextureId> look_up_ahead(
    const std::vector<fs::path>& files, bool own, bool pcsx2
) {
    std::vector<renderer::texture_pack::TextureId> ids(files.size());
    std::atomic<std::size_t> next{0};

    {
        constexpr unsigned kMostThreads = 8;
        const unsigned count = std::clamp(std::thread::hardware_concurrency(), 1u, kMostThreads);
        std::vector<JoiningThread> workers;

        workers.reserve(count);

        // Start the workers, which the scope's end joins.
        for (unsigned i = 0; i < count; ++i) {
            workers.emplace_back([&] { look_up_files(files, ids, next, own, pcsx2); });
        }
    }

    return ids;
}

// With a texture pack: the level's textures looked up in it all at once, on several threads, so
// that its big pictures are decoded side by side, not one after another while the level loads.
// A PCSX2 pack's pictures stay in its cache until release_held() (load_level), however full.
void read_pack_pictures_ahead(const fs::path& dir) {
    const bool own = renderer::texture_pack::has_pictures();
    const bool pcsx2 = renderer::pcsx2_pack::enabled();

    // Without a pack there is nothing to read ahead.
    if (!own && !pcsx2) {
        return;
    }

    const std::vector<fs::path> files = level_pngs(dir);
    auto ids = look_up_ahead(files, own, pcsx2);

    // The own pack reads its pictures from the names found (a PCSX2 pack's are read already).
    if (own) {
        std::erase_if(ids, [](const renderer::texture_pack::TextureId& id) {
            return id.hash == 0;
        });
        renderer::texture_pack::read_level_pictures(ids);
    }
}

// Reads the texture at `key` into `image` as RGBA; false, logged, when it cannot be read.
bool read_texels(const std::string& key, renderer::Rgba8Image& image) {
    int w = 0;
    int h = 0;
    int channels = 0;
    unsigned char* pixels = stbi_load(key.c_str(), &w, &h, &channels, 4);

    // A missing texture is logged.
    if (pixels == nullptr) {
        log::warn("texture {}: {}", key, stbi_failure_reason());
        return false;
    }

    image = renderer::Rgba8Image(w, h);
    std::copy(pixels, pixels + (static_cast<std::ptrdiff_t>(w) * h * 4), image.pixels.begin());
    stbi_image_free(pixels);

    return true;
}

// True when the picture drawn, a PCSX2 pack's `picture` or else `image`, has a texel below
// opaque: its blocks are read as the GPU reads them, texels one by one.
bool drawn_translucent(
    const renderer::pcsx2_pack::Picture& picture, const renderer::Rgba8Image& image
) {
    constexpr std::uint8_t kOpaqueAlpha = 250;
    const renderer::Rgba8Image& drawn = picture.image != nullptr ? *picture.image : image;

    // A block picture is checked in its blocks.
    if (picture.blocks != nullptr) {
        return renderer::pcsx2_pack::has_alpha_below(*picture.blocks, kOpaqueAlpha);
    }

    // Test every alpha byte (each fourth byte of RGBA) of the drawn picture or the image.
    for (std::size_t i = 3; i < drawn.pixels.size(); i += 4) {
        // One texel below opaque makes the texture translucent.
        if (drawn.pixels[i] < kOpaqueAlpha) {
            return true;
        }
    }

    return false;
}

// Returns the index in LevelData::images of the texture at `requested` (or a mod's in its place),
// reading it the first time and adding its pack picture, identity and translucency. -1 when it
// cannot be read.
int image_index(const fs::path& requested, LevelData& level) {
    int overridden = 0;

    const std::string key =
        override_of(requested, level, &overridden).lexically_normal().generic_string();
    auto it = std::find(level.image_paths.begin(), level.image_paths.end(), key);

    // A texture read before is shared; one that failed stays -1.
    if (it != level.image_paths.end()) {
        const auto index = static_cast<int>(it - level.image_paths.begin());

        return level.images[static_cast<std::size_t>(index)].width > 0 ? index : -1;
    }

    level.image_paths.push_back(key);
    level.overridden_images += overridden;
    renderer::Rgba8Image image;
    const bool read = read_texels(key, image);

    level.missing_images += read ? 0 : 1;  // A missing texture is counted.

    // A texture pack's picture of it (docs/port/TEXTURE_PACKS.md), at any size, and its frames
    // when it is animated.
    renderer::texture_pack::Replacement replaced;
    // The original's texels, while a pack may replace them: its material identity is the original's.
    renderer::Rgba8Image original;

    // The original is kept only when a texture pack may replace it.
    if (renderer::texture_pack::has_pictures()) {
        original = image;
    }

    std::string identity;
    // A PCSX2 pack's picture: the level keeps the original texels, the GPU draws the picture.
    renderer::pcsx2_pack::Picture picture;
    std::shared_ptr<const renderer::CompressedImage> original_blocks;

    // A texture pack's picture replaces the texels; else a PCSX2 pack may draw one in their place.
    if (renderer::texture_pack::replace(image, {.level = level.level}, &replaced)) {
        identity = materials::texture_identity(original.width, original.height, original.pixels);
    } else if (read) {
        // Only a texture that was read can have a PCSX2 picture.
        picture = pcsx2_picture(key);
        if (!overridden && !picture.image && !picture.blocks) {
            original_blocks =
                renderer::original_texture_cache::read(level.original_texture_cache, image);
        }
    }

    level.image_identities.resize(level.images.size());
    level.image_identities.push_back(std::move(identity));
    level.image_animations.resize(level.images.size());
    level.image_animations.push_back(std::move(replaced.animation));
    level.image_blocks.resize(level.images.size());
    level.image_blocks.push_back(std::move(replaced.blocks));
    level.original_image_blocks.resize(level.images.size());
    level.original_image_blocks.push_back(std::move(original_blocks));
    // Translucency is the drawn picture's, as when the picture replaced the texels.
    const bool translucent = drawn_translucent(picture, image);

    level.image_pictures.resize(level.images.size());
    level.image_pictures.push_back(std::move(picture));
    level.images.push_back(std::move(image));
    level.translucent_images.push_back(translucent);

    return read ? static_cast<int>(level.images.size() - 1) : -1;
}

// Reads glTF material `source` into `m`: its name, alpha mode, emission and colour, the extras'
// "added", and its textures from beside `base` into `level`'s images. Returns the export's extras
// "opaque".
bool read_material(
    const cgltf_material& source, const fs::path& base, LevelData& level, Material& m
) {
    bool opaque = false;

    m.name = source.name ? source.name : "";
    m.cutout = source.alpha_mode == cgltf_alpha_mode_mask;
    m.metal = source.name != nullptr && std::strncmp(source.name, "metal_", 6) == 0;
    m.blend = source.alpha_mode == cgltf_alpha_mode_blend;

    // The export's extras are JSON; "opaque" and "added" are read.
    if (source.extras.data != nullptr) {
        json::Value extras;
        std::string ignored;

        // Extras that do not parse say neither.
        if (json::parse(source.extras.data, extras, ignored)) {
            opaque = extras["opaque"].boolean();
            m.added = static_cast<float>(extras["added"].number(0));
            m.cutout = m.cutout || m.added > 0.0f;
        }
    }

    const float strength =
        source.has_emissive_strength ? source.emissive_strength.emissive_strength : 1.0f;

    // Emission is the emissive factor times its strength, per channel.
    for (unsigned c = 0; c < 3; ++c) {
        m.emission[c] = source.emissive_factor[c] * strength;
        // Audits retain explicit material intent even when visible strength is zero.
        m.authored_emission = m.authored_emission || source.emissive_factor[c] > 0;
    }

    const auto* emission = source.emissive_texture.texture;

    // A texture for emission is read like a colour texture.
    if (emission && emission->image && emission->image->uri) {
        // The baker samples emission with the first UV set and no transform.
        if (source.emissive_texture.texcoord != 0 || source.emissive_texture.has_transform) {
            throw std::runtime_error("probe emission requires untransformed TEXCOORD_0");
        }

        m.emission_image = image_index(base / emission->image->uri, level);
    }

    // The base colour factor and texture, and the texture's wrap modes.
    if (source.has_pbr_metallic_roughness) {
        const auto& pbr = source.pbr_metallic_roughness;

        std::copy(pbr.base_color_factor, pbr.base_color_factor + 4, m.colour.begin());
        const cgltf_texture* texture = pbr.base_color_texture.texture;

        // A colour texture given by file is read into the level's images.
        if (texture != nullptr && texture->image != nullptr && texture->image->uri != nullptr) {
            m.image = image_index(base / texture->image->uri, level);
        }

        // The sampler's wrap modes say whether the game clamps the texture.
        if (texture != nullptr && texture->sampler != nullptr) {
            m.clamp_s = texture->sampler->wrap_s == cgltf_wrap_mode_clamp_to_edge;
            m.clamp_t = texture->sampler->wrap_t == cgltf_wrap_mode_clamp_to_edge;
        }
    }

    return opaque;
}

// Returns the index of a material of `level` equal to `m`, emission intent and slot included;
// -1 when there is none.
int find_material(const LevelData& level, const Material& m) {
    // Look through the level's materials for an equal one.
    for (std::size_t i = 0; i < level.materials.size(); ++i) {
        const Material& o = level.materials[i];

        // Shared materials must also agree on the emission intent retained for offline auditing.
        if (o.image == m.image && o.cutout == m.cutout && o.blend == m.blend && o.metal == m.metal
            && o.added == m.added && o.clamp_s == m.clamp_s && o.clamp_t == m.clamp_t
            && o.colour == m.colour && o.emission == m.emission
            && o.emission_image == m.emission_image && o.authored_emission == m.authored_emission
            && o.name == m.name && o.source_slot == m.source_slot) {
            return static_cast<int>(i);
        }
    }

    return -1;
}

// Shares equivalent decoded materials only when their exported slot identities agree.
int material_index(
    const cgltf_primitive& primitive, const cgltf_data& data, const fs::path& base, LevelData& level
) {
    const auto* source = primitive.material;
    Material m;
    // The export's extras "opaque": a material the game blends opaque whatever its texels' alpha
    // (Up Your Arsenal's ties with ALPHA_1 0x20, extractor/ties.py), drawn solid below.
    bool opaque = false;

    // A missing glTF material is the model's implicit slot.
    m.source_slot = source ? static_cast<int>(source - data.materials) : -1;

    // A primitive with no glTF material keeps the defaults.
    if (source != nullptr) {
        opaque = read_material(*source, base, level, m);
    }

    // A texture with texels below full alpha is drawn by the GS as the cutout materials are (the
    // static layers' and mobys' alpha test, GEQUAL 0x80 for the static layers and TEST 0x5360b for
    // mobys: texels at 0x80 written with depth, the others blended, colour only), whatever the
    // export's alpha mode says: the export marks a texture MASK only when it has fully clear texels
    // (extractor/formats.py, Texture.cutout), so a sheet of glass, part-clear all over, came out
    // opaque. Kalebo III's glass sheets (moby class 800, alpha 0x32..0x53) were solid teal walls,
    // Novalis's windows by the plumber (a tie, glass at alpha 0x1F in an opaque frame) solid
    // blue-grey panes; part-clear terrain, tie and shrub textures of other levels (Veldin's,
    // alpha 0x3A all over) drew solid as well. The sky and the collision overlay are BLEND
    // materials and keep their own passes. A material the game blends opaque (extras "opaque")
    // stays solid: the Galactic Rangers' dropship's hull (Veldin's ties 6759, 6760 and 6762, ALPHA_1
    // 0x20 on pictures at alpha 0x0B to 0x1E) was drawn see-through.
    if (!opaque && !m.cutout && !m.metal && !m.blend && m.image >= 0
        && static_cast<std::size_t>(m.image) < level.translucent_images.size()) {
        m.cutout = level.translucent_images[static_cast<std::size_t>(m.image)];
    }

    const int found = find_material(level, m);

    // Reuse an equal material already in the level, so primitives share it.
    if (found >= 0) {
        return found;
    }

    level.materials.push_back(m);

    return static_cast<int>(level.materials.size() - 1);
}

// Returns the primitive's first accessor of `type` (set 0), or null when it has none.
const cgltf_accessor* attribute(const cgltf_primitive& p, cgltf_attribute_type type) {
    // Look through the attributes for set 0 of the type.
    for (cgltf_size i = 0; i < p.attributes_count; ++i) {
        // Found the attribute.
        if (p.attributes[i].type == type && p.attributes[i].index == 0) {
            return p.attributes[i].data;
        }
    }

    return nullptr;
}

// Reads a placement's 16-number matrix from `value` into `out`. False when it does not have 16
// numbers.
bool read_matrix(const json::Value& value, Mat4& out) {
    // A matrix is 4 x 4 numbers.
    if (value.items().size() != 16) {
        return false;
    }

    // Copy the numbers in the file's (column-major) order.
    for (std::size_t i = 0; i < 16; ++i) {
        out[i] = static_cast<float>(value[i].number());
    }

    return true;
}

// A colour per class number, for boxes: the golden-ratio hue walk the
// OpenRAC Editor's level export uses for its markers.
std::array<float, 4> class_colour(int class_id) {
    const double hue = std::fmod(class_id * 0.618034, 1.0) * 6.0;
    const double s = 0.65;
    const double v = 0.95;
    const int sector = static_cast<int>(hue) % 6;
    const double f = hue - std::floor(hue);
    const auto p = static_cast<float>(v * (1 - s));
    const auto q = static_cast<float>(v * (1 - s * f));
    const auto t = static_cast<float>(v * (1 - s * (1 - f)));
    const auto vv = static_cast<float>(v);

    // One sector of the HSV hue circle per sixth, each with its own order of v, p, q and t.
    switch (sector) {
        case 0:
            return {vv, t, p, 1.0f};
        case 1:
            return {q, vv, p, 1.0f};
        case 2:
            return {p, vv, t, 1.0f};
        case 3:
            return {p, q, vv, 1.0f};
        case 4:
            return {t, p, vv, 1.0f};
        default:
            return {vv, p, q, 1.0f};
    }
}

// Grows the box from `low` to `high` to hold `p`.
void grow(Vec3& low, Vec3& high, const Vec3& p) {
    // Each axis on its own.
    for (int i = 0; i < 3; ++i) {
        low[i] = std::min(low[i], p[i]);
        high[i] = std::max(high[i], p[i]);
    }
}

// A tie's or shrub's draw distance as Ratchet & Clank's loader and renderer leave it
// (LevelData::draw_distances): `stored` is the placement's, `fade` the shrub class's billboard fade
// distance (-1 none). A placement without one is drawn as far as any.
float game_draw_distance(Layer layer, const json::Value& stored, int fade) {
    constexpr float kTieCap = 720.0f;    // TieProc's (draw_data.h kRac1Constants)
    constexpr float kShrubCap = 500.0f;  // ShrubProc's
    constexpr float kShrubMin = 16.0f;   // the loader's minimum
    constexpr float kFadeBand = 24.0f;   // a billboard class's: its fade distance + 24

    // A placement with no stored distance is drawn as far as the layer's cap.
    if (!stored.is_number()) {
        return layer == Layer::Ties ? kTieCap : kShrubCap;
    }

    const auto d = static_cast<float>(stored.number());

    // A tie's distance is only capped.
    if (layer == Layer::Ties) {
        return std::min(d, kTieCap);
    }

    const float raised = std::max(d, fade >= 0 ? static_cast<float>(fade) + kFadeBand : kShrubMin);

    return std::min(std::max(raised, kShrubMin), kShrubCap);
}

}  // namespace

Result<int> load_material_image(LevelData& level, const std::string& path) {
    // image_index throws on a malformed emission texture; that comes back as an error.
    try {
        const int image =
            image_index(level.dir / fs::path(std::u8string(path.begin(), path.end())), level);

        // A texture that cannot be read fails the material.
        if (image < 0) {
            return unexpected(Error{"cannot load material emission texture: " + path});
        }

        return image;
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

cgltf_data* open_gltf(const std::string& name, std::string& error) {
    const cgltf_options options{};
    cgltf_data* data = nullptr;

    // A file that does not parse fails the load.
    if (cgltf_parse_file(&options, name.c_str(), &data) != cgltf_result_success) {
        error = std::format("cannot read glTF {}", name);
        return nullptr;
    }

    // Buffers that cannot be read fail the load.
    if (cgltf_load_buffers(&options, data, name.c_str()) != cgltf_result_success) {
        cgltf_free(data);
        error = std::format("cannot read the buffers of {}", name);
        return nullptr;
    }

    // Accessors past their buffers, joints with no matrix: read nothing of a broken file.
    if (cgltf_validate(data) != cgltf_result_success) {
        cgltf_free(data);
        error = std::format("{} is not valid glTF", name);
        return nullptr;
    }

    return data;
}

namespace {

// What load_model's steps share while they read one glTF file.
struct GltfRead {
    // The parsed file.
    const cgltf_data& data;
    // The file's folder, which its textures are named from.
    const fs::path& base;
    // The file's path, for the errors.
    const std::string& name;
    // The level the vertices, indices and materials go into.
    LevelData& level;
    // Why the read failed.
    std::string& error;
    // The model being filled.
    Model& model;
};

// The accessors of one triangle primitive that a vertex is read from; null for those it lacks.
struct VertexSources {
    // Positions, normals, texture coordinates and colours.
    const cgltf_accessor* positions = nullptr;
    const cgltf_accessor* normals = nullptr;
    const cgltf_accessor* uvs = nullptr;
    const cgltf_accessor* colours = nullptr;
    // The tie light slots, the export's own attribute.
    const cgltf_accessor* light_slots = nullptr;
    // A skinned mesh's joints and weights.
    const cgltf_accessor* joints = nullptr;
    const cgltf_accessor* weights = nullptr;
};

// The game joint number of each of `node`'s skin joints, in skin order (the exporter names them
// joint_NNN); none for an unskinned node. A skinned node's bones go into `model`.
std::vector<std::uint8_t> node_skin_joints(Model& model, const cgltf_node& node) {
    std::vector<std::uint8_t> skin_joints;

    // A skinned mesh keeps its bones and maps its skin joints to the game's joint numbers.
    if (node.skin != nullptr) {
        retain_bones(model, *node.skin);

        // One game joint number per skin joint, in skin order.
        for (cgltf_size j = 0; j < node.skin->joints_count; ++j) {
            const cgltf_node* joint = node.skin->joints[j];

            skin_joints.push_back(static_cast<std::uint8_t>(skin_joint(joint, int(j))));
        }
    }

    return skin_joints;
}

// The accessors `prim` reads its vertices from; joints and weights only when `skinned`.
VertexSources vertex_sources(const cgltf_primitive& prim, bool skinned) {
    VertexSources sources;

    sources.positions = attribute(prim, cgltf_attribute_type_position);
    sources.normals = attribute(prim, cgltf_attribute_type_normal);
    sources.uvs = attribute(prim, cgltf_attribute_type_texcoord);
    sources.colours = attribute(prim, cgltf_attribute_type_color);

    // The tie light slots are the export's own attribute, found by name.
    for (cgltf_size a = 0; a < prim.attributes_count; ++a) {
        // The export calls it _LIGHT_SLOT.
        if (prim.attributes[a].name != nullptr
            && std::strcmp(prim.attributes[a].name, "_LIGHT_SLOT") == 0) {
            sources.light_slots = prim.attributes[a].data;
        }
    }

    sources.joints = skinned ? attribute(prim, cgltf_attribute_type_joints) : nullptr;
    sources.weights = skinned ? attribute(prim, cgltf_attribute_type_weights) : nullptr;

    return sources;
}

// Reads vertex `i`'s joints and weights into `v`, each skin joint as the game's joint number;
// weighted joints raise `model`'s joint count.
void read_vertex_skin(
    const VertexSources& sources,
    cgltf_size i,
    const std::vector<std::uint8_t>& skin_joints,
    Vertex& v,
    Model& model
) {
    cgltf_uint js[4] = {0, 0, 0, 0};

    cgltf_accessor_read_uint(sources.joints, i, js, 4);
    cgltf_accessor_read_float(sources.weights, i, v.weights, 4);

    // Map each of the four skin joints to the game's joint number.
    for (int k = 0; k < 4; ++k) {
        v.joints[k] = js[k] < skin_joints.size() ? skin_joints[js[k]] : 0;

        // A skin index past the skin's joints has no weight; a weighted one raises the joint
        // count.
        if (js[k] >= skin_joints.size()) {
            v.weights[k] = 0.0f;
        } else if (v.weights[k] > 0.0f) {
            model.joints = std::max(model.joints, v.joints[k] + 1);
        }
    }
}

// Reads vertex `i`'s position and normal into `v`, placed by `world`; the position grows `model`'s
// bounds.
void read_vertex_place(
    const VertexSources& sources, cgltf_size i, const Mat4& world, Vertex& v, Model& model
) {
    Vec3 position{};

    cgltf_accessor_read_float(sources.positions, i, position.data(), 3);
    position = renderer::transform_point(world, position);
    std::copy(position.begin(), position.end(), v.position);
    grow(model.min, model.max, position);
    Vec3 normal{0.0f, 0.0f, 1.0f};

    // A vertex without a normal faces +z; a normal is turned by the node's rotation only.
    if (sources.normals != nullptr) {
        cgltf_accessor_read_float(sources.normals, i, normal.data(), 3);
        Mat4 rotation = world;

        rotation[12] = rotation[13] = rotation[14] = 0.0f;
        normal = renderer::normalize(renderer::transform_point(rotation, normal));
    }

    std::copy(normal.begin(), normal.end(), v.normal);
}

// Vertex `i` of a primitive read from `sources`, placed in model space by `world`.
Vertex read_vertex(
    const VertexSources& sources,
    cgltf_size i,
    const Mat4& world,
    const std::vector<std::uint8_t>& skin_joints,
    Model& model
) {
    Vertex v{};

    read_vertex_place(sources, i, world, v, model);

    // Texture coordinates, when the primitive has them.
    if (sources.uvs != nullptr) {
        cgltf_accessor_read_float(sources.uvs, i, v.uv, 2);
    }

    v.colour[0] = v.colour[1] = v.colour[2] = v.colour[3] = 1.0f;

    // A vertex colour, RGB or RGBA; white when the primitive has none.
    if (sources.colours != nullptr) {
        cgltf_accessor_read_float(
            sources.colours, i, v.colour, sources.colours->type == cgltf_type_vec3 ? 3 : 4
        );
    }

    v.light_slot = -1.0f;

    // A tie vertex's light slot; -1 when the primitive has none.
    if (sources.light_slots != nullptr) {
        cgltf_accessor_read_float(sources.light_slots, i, &v.light_slot, 1);
    }

    // A skinned vertex takes its joints and weights.
    if (sources.joints != nullptr && sources.weights != nullptr) {
        read_vertex_skin(sources, i, skin_joints, v, model);
    }

    return v;
}

// Adds `prim`'s indices to `level`, moved past `base_vertex`; an unindexed primitive draws its
// `vertex_count` vertices in order.
void add_indices(
    LevelData& level,
    const cgltf_primitive& prim,
    cgltf_size vertex_count,
    std::uint32_t base_vertex
) {
    // Indexed primitives keep their indices, moved past the vertices already in the level.
    if (prim.indices != nullptr) {
        // One index per index of the primitive.
        for (cgltf_size i = 0; i < prim.indices->count; ++i) {
            level.indices.push_back(
                base_vertex + static_cast<std::uint32_t>(cgltf_accessor_read_index(prim.indices, i))
            );
        }
    } else {
        // An unindexed primitive draws its vertices in order.
        // One index per vertex.
        for (cgltf_size i = 0; i < vertex_count; ++i) {
            level.indices.push_back(base_vertex + static_cast<std::uint32_t>(i));
        }
    }
}

// Sets `out`'s terrain fragment and chunk from a node named Terrain_MMM, or Terrain_cN_MMM for a
// streamed chunk's (OpenRAC Editor's openrac/tools/godot.py chunk_terrain).
void read_terrain_name(const char* name, Primitive& out) {
    const char* at = name + 8;
    long chunk = 0;

    // A 'c' marks a chunk number before the fragment's.
    if (*at == 'c') {
        // NOLINTNEXTLINE(misc-const-correctness): strtol takes a char**
        char* after = nullptr;

        chunk = std::strtol(at + 1, &after, 10);
        at = after != at + 1 && *after == '_' ? after + 1 : name;
    }

    // NOLINTNEXTLINE(misc-const-correctness): strtol takes a char**
    char* end = nullptr;
    const long fragment = std::strtol(at, &end, 10);

    // Only a whole, sane fragment number, and a chunk under 16, are kept.
    if (at != name && end != at && *end == 0 && fragment >= 0 && fragment < 1000000 && chunk >= 0
        && chunk < 16) {
        out.terrain_fragment = static_cast<int>(fragment);
        out.terrain_chunk = static_cast<int>(chunk);
    }
}

// Sets `out`'s sky shell or terrain fragment from its node's name.
void read_node_name(const cgltf_node& node, Primitive& out) {
    // A sky node is named Sky_N, N its shell number.
    if (node.name != nullptr && std::strncmp(node.name, "Sky_", 4) == 0) {
        out.shell = std::atoi(node.name + 4);
    }

    // A terrain node names its fragment and, for a streamed level, its chunk.
    if (node.name != nullptr && std::strncmp(node.name, "Terrain_", 8) == 0) {
        read_terrain_name(node.name, out);
    }
}

// Returns the middle of the box around `level`'s vertices from `first` to the last.
Vec3 middle_of(const LevelData& level, std::size_t first) {
    Vec3 middle{};

    // Each axis on its own.
    for (std::size_t axis = 0; first < level.vertices.size() && axis < 3; ++axis) {
        float low = level.vertices[first].position[axis];
        float high = low;

        // Grow the range by every vertex.
        for (std::size_t i = first; i < level.vertices.size(); ++i) {
            low = std::min(low, level.vertices[i].position[axis]);
            high = std::max(high, level.vertices[i].position[axis]);
        }

        middle[axis] = (low + high) / 2.0f;
    }

    return middle;
}

// Adds triangle primitive `prim` of `node` to the model, its vertices placed by `world`. False,
// with the error set, when its material cannot be read.
bool add_primitive(
    GltfRead& read,
    const cgltf_node& node,
    const cgltf_primitive& prim,
    const Mat4& world,
    const std::vector<std::uint8_t>& skin_joints
) {
    const VertexSources sources = vertex_sources(prim, !skin_joints.empty());
    const auto base_vertex = static_cast<std::uint32_t>(read.level.vertices.size());

    // Copy each vertex into the level's array, placed in model space.
    for (cgltf_size i = 0; i < sources.positions->count; ++i) {
        read.level.vertices.push_back(read_vertex(sources, i, world, skin_joints, read.model));
    }

    Primitive out;

    out.first_index = static_cast<std::uint32_t>(read.level.indices.size());
    add_indices(read.level, prim, sources.positions->count, base_vertex);
    out.index_count = static_cast<std::uint32_t>(read.level.indices.size()) - out.first_index;

    // material_index throws on an emission texture the baker cannot sample; that fails the load.
    try {
        out.material = material_index(prim, read.data, read.base, read.level);
    } catch (const std::runtime_error& failure) {
        read.error = std::format("{}: {}", read.name, failure.what());
        return false;
    }

    read_node_name(node, out);

    // A terrain primitive's middle, by which its chunk is told from another of the same size.
    if (out.terrain_fragment >= 0) {
        out.terrain_middle = middle_of(read.level, base_vertex);
    }

    read.model.primitives.push_back(out);

    return true;
}

// Adds the triangle primitives of `node`'s mesh to the model. False, with the error set, when a
// material cannot be read.
bool add_node(GltfRead& read, const cgltf_node& node) {
    // A skinned mesh is stored in its bind pose: its vertices as stored, with their skin.
    Mat4 world = renderer::identity();

    // An unskinned mesh is placed by its node's world transform.
    if (node.skin == nullptr) {
        cgltf_node_transform_world(&node, world.data());
    }

    const std::vector<std::uint8_t> skin_joints = node_skin_joints(read.model, node);

    // Each triangle primitive with positions becomes one Primitive of the model.
    for (cgltf_size p = 0; p < node.mesh->primitives_count; ++p) {
        const cgltf_primitive& prim = node.mesh->primitives[p];

        // Only triangle lists with positions are drawn.
        if (prim.type != cgltf_primitive_type_triangles
            || attribute(prim, cgltf_attribute_type_position) == nullptr) {
            continue;
        }

        // A material that cannot be read fails the load.
        if (!add_primitive(read, node, prim, world, skin_joints)) {
            return false;
        }
    }

    return true;
}

}  // namespace

std::optional<std::uint32_t> load_model(
    const fs::path& path, LevelData& level, std::string& error
) {
    const std::string name = path.string();
    cgltf_data* data = open_gltf(name, error);

    // A file that cannot be read fails the load.
    if (data == nullptr) {
        return std::nullopt;
    }

    const fs::path base = path.parent_path();
    Model model;

    model.name = path.filename().string();
    constexpr float kHuge = 3.0e38f;

    model.min = {kHuge, kHuge, kHuge};
    model.max = {-kHuge, -kHuge, -kHuge};
    GltfRead read{*data, base, name, level, error, model};

    // Every node with a mesh adds its primitives to the model; nodes without one (joints, empties)
    // add nothing.
    for (cgltf_size n = 0; n < data->nodes_count; ++n) {
        // A material that cannot be read fails the load.
        if (data->nodes[n].mesh != nullptr && !add_node(read, data->nodes[n])) {
            cgltf_free(data);
            return std::nullopt;
        }
    }

    cgltf_free(data);

    // A model with no primitives has no bounds.
    if (model.primitives.empty()) {
        model.min = model.max = Vec3{};
    }

    level.models.push_back(std::move(model));

    return static_cast<std::uint32_t>(level.models.size() - 1);
}

namespace {

// The keys of a sampler either side of a time, and how far the time is from the first to the
// second.
struct KeyPair {
    // The last key at or before the time, and the one after it (the last key at the end).
    cgltf_size a = 0;
    cgltf_size b = 0;
    // Their times.
    float ta = 0;
    float tb = 0;
    // 0 at the first key, 1 at the second; 0 for a step sampler.
    float weight = 0;
};

// The animation of `data` named `clip`; the last of that name wins. Null when there is none.
const cgltf_animation* find_clip(const cgltf_data& data, const char* clip) {
    const cgltf_animation* animation = nullptr;

    // Each animation of the file.
    for (cgltf_size i = 0; i < data.animations_count; ++i) {
        // This animation has the clip's name.
        if (data.animations[i].name && std::strcmp(data.animations[i].name, clip) == 0) {
            animation = &data.animations[i];
        }
    }

    return animation;
}

// How long `animation` lasts: as long as its longest sampler. Empty when a sampler has fewer keys
// than times, is a cubic spline, or its last time is not a real number.
std::optional<float> clip_duration(const cgltf_animation& animation) {
    float duration = 0;

    // Each sampler's last key.
    for (cgltf_size i = 0; i < animation.samplers_count; ++i) {
        const auto& sampler = animation.samplers[i];

        // Each sampler needs as many keys as times; cubic splines are not read.
        if (!sampler.input || !sampler.output || sampler.input->count == 0
            || sampler.output->count != sampler.input->count
            || sampler.interpolation == cgltf_interpolation_type_cubic_spline) {
            return std::nullopt;
        }

        float last = 0;

        // The last key's time has to be a real number.
        if (!cgltf_accessor_read_float(sampler.input, sampler.input->count - 1, &last, 1)
            || !std::isfinite(last)) {
            return std::nullopt;
        }

        duration = std::max(duration, last);
    }

    return duration;
}

// The keys of `sampler` either side of `time`.
KeyPair keys_around(const cgltf_animation_sampler& sampler, float time) {
    KeyPair keys;

    cgltf_accessor_read_float(sampler.input, 0, &keys.ta, 1);

    // Find the last key at or before `time`; the loop stops at the first later key or the end.
    while (keys.a + 1 < sampler.input->count) {
        cgltf_accessor_read_float(sampler.input, keys.a + 1, &keys.tb, 1);

        // The next key is past `time`, so `a` is the key before it.
        if (keys.tb > time) {
            break;
        }

        keys.ta = keys.tb;
        ++keys.a;
    }

    keys.b = std::min(keys.a + 1, sampler.input->count - 1);
    cgltf_accessor_read_float(sampler.input, keys.b, &keys.tb, 1);
    keys.weight = sampler.interpolation == cgltf_interpolation_type_step || keys.tb <= keys.ta
                      ? 0
                      : std::clamp((time - keys.ta) / (keys.tb - keys.ta), 0.0f, 1.0f);

    return keys;
}

// Blends the values of `sampler`'s `keys` into `value` (four numbers for a `rotation`, three
// otherwise), a second rotation flipped so it goes the short way round; `norm` is the squared
// length of the blend. False when a key's value cannot be read.
bool blend_keys(
    const cgltf_animation_sampler& sampler,
    const KeyPair& keys,
    bool rotation,
    std::array<float, 4>& value,
    float& norm
) {
    const int count = rotation ? 4 : 3;
    float from[4]{};
    float to[4]{};

    // Read the values of the keys on either side of the time.
    if (!cgltf_accessor_read_float(sampler.output, keys.a, from, count)
        || !cgltf_accessor_read_float(sampler.output, keys.b, to, count)) {
        return false;
    }

    const float weight = keys.weight;
    float dot = 0;

    // The dot product of the two keys, to tell which way round a rotation goes.
    for (int j = 0; j < count; ++j) {
        dot += from[j] * to[j];
    }

    // Blend the two keys, flipping the second rotation so it goes the short way round.
    for (int j = 0; j < count; ++j) {
        value[j] = from[j] * (1 - weight) + to[j] * weight * (rotation && dot < 0 ? -1 : 1);
        norm += value[j] * value[j];
    }

    return true;
}

// Sets the property of `node` that `path` names to `value`, a rotation normalised by its squared
// length `norm`. False for two opposite rotations blended to nothing, or a weight channel.
bool set_channel_value(
    cgltf_node& node, cgltf_animation_path_type path, const std::array<float, 4>& value, float norm
) {
    // A rotation is normalised; a translation or a scale is used as it is.
    if (path == cgltf_animation_path_type_rotation) {
        // Two opposite keys blended to nothing have no rotation.
        if (norm <= 0) {
            return false;
        }

        // Store the unit quaternion.
        for (int j = 0; j < 4; ++j) {
            node.rotation[j] = value[j] / std::sqrt(norm);
        }

        node.has_rotation = true;
    } else if (path == cgltf_animation_path_type_translation) {
        // A translation channel.
        std::copy_n(value.data(), 3, node.translation);
        node.has_translation = true;
    } else if (path == cgltf_animation_path_type_scale) {
        // A scale channel.
        std::copy_n(value.data(), 3, node.scale);
        node.has_scale = true;
    } else {
        // Weight channels are not read.
        return false;
    }

    return true;
}

// Sets the node property `channel` animates to its value at `time`. False when the channel is
// malformed or not one that is read.
bool sample_channel(const cgltf_animation_channel& channel, float time) {
    auto* node = channel.target_node;

    // A channel without a node or a sampler is malformed.
    if (!node || !channel.sampler) {
        return false;
    }

    const KeyPair keys = keys_around(*channel.sampler, time);
    const bool rotation = channel.target_path == cgltf_animation_path_type_rotation;
    std::array<float, 4> value{};
    float norm = 0;

    // Keys whose values cannot be read fail the clip.
    if (!blend_keys(*channel.sampler, keys, rotation, value, norm)) {
        return false;
    }

    node->has_matrix = false;

    return set_channel_value(*node, channel.target_path, value, norm);
}

// The skinning matrix of each of `skin`'s joints as the nodes are posed now (its world matrix times
// its inverse bind), by game joint number, for `bones` bones. Empty when a joint is missing or
// past the bones, or an inverse bind cannot be read.
std::optional<std::vector<Mat4>> skin_pose(const cgltf_skin& skin, std::size_t bones) {
    std::vector<Mat4> pose(bones, renderer::identity());

    // Each skin joint's skinning matrix is its world matrix times its inverse bind.
    for (cgltf_size j = 0; j < skin.joints_count; ++j) {
        const auto number = std::size_t(skin_joint(skin.joints[j], int(j)));

        // A missing joint or one past the bones fails the clip.
        if (!skin.joints[j] || number >= pose.size()) {
            return std::nullopt;
        }

        Mat4 world{};
        Mat4 inverse = renderer::identity();

        cgltf_node_transform_world(skin.joints[j], world.data());

        // An inverse bind that cannot be read fails the clip; without one it is identity.
        if (skin.inverse_bind_matrices
            && !cgltf_accessor_read_float(skin.inverse_bind_matrices, j, inverse.data(), 16)) {
            return std::nullopt;
        }

        pose[number] = renderer::multiply(world, inverse);
    }

    return pose;
}

// Samples `animation`, `duration` seconds long, at each 60 Hz frame onto `poses`: `skin`'s
// skinning matrices for `bones` bones. False when a channel or a joint cannot be read.
bool sample_poses(
    const cgltf_animation& animation,
    const cgltf_skin& skin,
    std::size_t bones,
    float duration,
    std::vector<std::vector<Mat4>>& poses
) {
    const int frames = std::max(1, int(std::ceil(duration * 60)));

    // Sample the clip at each 60 Hz frame.
    for (int frame = 0; frame < frames; ++frame) {
        const float time = float(frame) / 60;

        // Each channel sets one property of one node at this frame's time.
        for (cgltf_size i = 0; i < animation.channels_count; ++i) {
            // A channel that cannot be sampled fails the clip.
            if (!sample_channel(animation.channels[i], time)) {
                return false;
            }
        }

        auto pose = skin_pose(skin, bones);

        // A pose that cannot be made fails the clip.
        if (!pose) {
            return false;
        }

        poses.push_back(std::move(*pose));
    }

    return true;
}

// The vertices of `geometry` that `model`'s primitives use, sorted, each once.
std::vector<std::uint32_t> used_vertices(const Model& model, const LevelData& geometry) {
    std::vector<std::uint32_t> vertices;

    // Gather the vertices the model's primitives use.
    for (const auto& primitive : model.primitives) {
        // Each index of the primitive.
        for (std::uint32_t i = 0; i < primitive.index_count; ++i) {
            vertices.push_back(geometry.indices[primitive.first_index + i]);
        }
    }

    std::sort(vertices.begin(), vertices.end());
    vertices.erase(std::unique(vertices.begin(), vertices.end()), vertices.end());

    return vertices;
}

// `vertex` skinned by its four joints in `pose`; as it is when no joint of the pose weighs on it.
Vec3 posed_vertex(const Vertex& vertex, const std::vector<Mat4>& pose) {
    const Vec3 position{vertex.position[0], vertex.position[1], vertex.position[2]};
    Vec3 skinned{};
    float weight = 0;

    // Skin the vertex by its four joints.
    for (int j = 0; j < 4; ++j) {
        // A joint with no weight or not in the pose does not move the vertex.
        if (vertex.weights[j] <= 0 || vertex.joints[j] >= pose.size()) {
            continue;
        }

        const auto point = renderer::transform_point(pose[vertex.joints[j]], position);

        // Add the joint's weighted point.
        for (int axis = 0; axis < 3; ++axis) {
            skinned[axis] += point[axis] * vertex.weights[j];
        }

        weight += vertex.weights[j];
    }

    return weight > 0 ? skinned : position;
}

// Sets `model`'s preview bounds to those of its vertices in `geometry` posed in every one of
// `poses`; a model with no vertices keeps its bind-pose bounds.
void take_preview_bounds(
    Model& model, const std::vector<std::vector<Mat4>>& poses, const LevelData& geometry
) {
    const std::vector<std::uint32_t> vertices = used_vertices(model, geometry);
    Vec3 low{3.0e38f, 3.0e38f, 3.0e38f};
    Vec3 high{-3.0e38f, -3.0e38f, -3.0e38f};

    // Pose every used vertex in every frame and grow the bounds.
    for (const auto& pose : poses) {
        // Each vertex the model uses.
        for (const auto index : vertices) {
            grow(low, high, posed_vertex(geometry.vertices[index], pose));
        }
    }

    // A model with no vertices keeps its bind-pose bounds.
    if (!vertices.empty()) {
        model.preview_min = low;
        model.preview_max = high;
        model.preview_bounds = true;
    }
}

}  // namespace

bool load_preview_animation(
    const fs::path& path, Model& model, const char* clip, const LevelData* geometry
) {
    const cgltf_options options{};
    cgltf_data* raw = nullptr;
    const auto name = path.string();

    // A file that does not parse has no animation.
    if (cgltf_parse_file(&options, name.c_str(), &raw) != cgltf_result_success) {
        return false;
    }

    const std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data(raw, cgltf_free);

    // The poses need the buffers, one skin and the model's bones.
    if (cgltf_load_buffers(&options, raw, name.c_str()) != cgltf_result_success
        || raw->skins_count != 1 || model.bones.empty()) {
        return false;
    }

    const cgltf_animation* animation = find_clip(*raw, clip);

    // A file without the clip leaves the model's pose as it was.
    const std::optional<float> duration =
        animation ? clip_duration(*animation) : std::optional<float>{};

    // No clip, a sampler that is not read, or a clip past 30 seconds: retail weapon display
    // sequences can be a single authored pose at time zero.
    if (!duration || *duration < 0 || *duration > 30) {
        return false;
    }

    std::vector<std::vector<Mat4>> poses;

    // A channel or a joint that cannot be read fails the clip.
    if (!sample_poses(*animation, raw->skins[0], model.bones.size(), *duration, poses)) {
        return false;
    }

    // With the level's geometry, take the bounds of the posed vertices.
    if (geometry) {
        take_preview_bounds(model, poses, *geometry);
    }

    model.preview_poses = std::move(poses);

    return true;
}

std::uint32_t add_box_model(LevelData& level) {
    Model model;

    model.name = "box";
    model.min = {-0.25f, -0.25f, 0.0f};
    model.max = {0.25f, 0.25f, 0.5f};
    const Material plain;

    level.materials.push_back(plain);
    const int material = static_cast<int>(level.materials.size() - 1);

    // Six faces, each its own four corners so every face has its normal.
    const float faces[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    Primitive prim;

    prim.first_index = static_cast<std::uint32_t>(level.indices.size());
    prim.material = material;

    // Each face of the box, by its outward normal.
    for (const auto& n : faces) {
        // Two axes across the face.
        const Vec3 normal{n[0], n[1], n[2]};
        const Vec3 a = std::abs(n[2]) > 0.5f ? Vec3{1, 0, 0} : Vec3{0, 0, 1};
        const Vec3 b = renderer::cross(normal, a);
        const auto first = static_cast<std::uint32_t>(level.vertices.size());

        // The face's four corners, at -1 or +1 along each of its two axes.
        for (int corner = 0; corner < 4; ++corner) {
            const float u = (corner & 1) != 0 ? 1.0f : -1.0f;
            const float w = (corner & 2) != 0 ? 1.0f : -1.0f;
            Vertex v{};

            v.light_slot = -1.0f;

            // Place the corner on a 0.5 cube centred at the origin.
            for (int i = 0; i < 3; ++i) {
                v.position[i] = 0.25f * (normal[i] + u * a[i] + w * b[i]);
                v.normal[i] = normal[i];
            }

            v.position[2] += 0.25f;
            v.uv[0] = (u + 1.0f) / 2.0f;
            v.uv[1] = (w + 1.0f) / 2.0f;
            v.colour[0] = v.colour[1] = v.colour[2] = v.colour[3] = 1.0f;
            level.vertices.push_back(v);
        }

        // Two triangles per face.
        for (const std::uint32_t i : {0u, 1u, 2u, 1u, 3u, 2u}) {
            level.indices.push_back(first + i);
        }
    }

    prim.index_count = static_cast<std::uint32_t>(level.indices.size()) - prim.first_index;
    model.primitives.push_back(prim);
    level.models.push_back(std::move(model));

    return static_cast<std::uint32_t>(level.models.size() - 1);
}

std::vector<renderer::Rgba8Image> load_sky_textures(
    const fs::path& dir, const fs::path& overrides
) {
    std::vector<renderer::Rgba8Image> out;
    LevelData level;

    level.dir = dir;
    level.overrides = overrides;

    // Sky textures are numbered from 0 with no gap; 64 is the most read.
    for (int i = 0; i < 64; ++i) {
        const fs::path original = dir / "textures" / std::format("sky_{:04d}.png", i);

        // The first missing number ends the list.
        if (!fs::exists(original)) {
            break;
        }

        // The sprites' corners take the whole picture (0..1), so a replacement may be any size.
        const fs::path path = override_of(original, level, nullptr);
        int w = 0;
        int h = 0;
        int channels = 0;
        renderer::Rgba8Image image;

        // A picture that cannot be read stays an empty image.
        if (unsigned char* pixels = stbi_load(path.string().c_str(), &w, &h, &channels, 4)) {
            image = renderer::Rgba8Image(w, h);
            std::copy(
                pixels, pixels + static_cast<std::ptrdiff_t>(w) * h * 4, image.pixels.begin()
            );
            stbi_image_free(pixels);
        }

        out.push_back(std::move(image));
    }

    return out;
}

Vec3 bounds_centre(const Model& model, const Mat4& matrix) {
    return renderer::transform_point(
        matrix,
        {(model.min[0] + model.max[0]) * 0.5f,
         (model.min[1] + model.max[1]) * 0.5f,
         (model.min[2] + model.max[2]) * 0.5f}
    );
}

namespace {

// Frees the pack's pictures read ahead for a level and not used, when it goes.
struct DropPictures {
    DropPictures() = default;
    DropPictures(const DropPictures&) = delete;
    DropPictures& operator=(const DropPictures&) = delete;
    DropPictures(DropPictures&&) = delete;
    DropPictures& operator=(DropPictures&&) = delete;

    ~DropPictures() {
        renderer::texture_pack::drop_level_pictures();
        renderer::pcsx2_pack::release_held();
    }
};

// Reads a light's vector `value` into `output`: three numbers each between `min` and 1. True
// when it is absent (`output` keeps its default) or read; false when it is malformed.
bool read_light_vector(const json::Value& value, std::optional<Vec3>& output, double min) {
    // An absent vector keeps the default.
    if (value.is_null()) {
        return true;
    }

    // A vector is three numbers.
    if (!value.is_array() || value.items().size() != 3) {
        return false;
    }

    Vec3 vector{};

    // Each component has to lie between `min` and 1.
    for (unsigned i = 0; i < vector.size(); ++i) {
        const auto component = value[i].number(-2);

        // A component out of range, or not a number, fails the light.
        if (!(component >= min && component <= 1)) {
            return false;
        }

        vector[i] = static_cast<float>(component);
    }

    output = vector;

    return true;
}

// Makes a light's `direction`, when it has one, a unit vector; false when it is of about zero
// length.
bool normalise_direction(std::optional<Vec3>& direction) {
    // A light without a direction keeps the default.
    if (!direction) {
        return true;
    }

    const float norm = std::sqrt(renderer::dot(*direction, *direction));

    // A direction of about zero length has no direction.
    if (norm < 1e-4f) {
        return false;
    }

    // Divide each component by the length.
    for (float& component : *direction) {
        component /= norm;
    }

    return true;
}

// Reads one light of directional-lighting.json. An absent light gives the defaults; an empty result
// when a field is out of range or malformed.
std::optional<DirectionalLightDefaults> read_directional_light(const json::Value& light) {
    DirectionalLightDefaults result;

    // A light the file leaves out keeps every default.
    if (light.is_null()) {
        return result;
    }

    // Anything but an object is malformed.
    if (!light.is_object()) {
        return std::nullopt;
    }

    const auto& intensity = light["intensity"];
    const double gain = intensity.is_null() ? 1. : intensity.number(-1);

    // The intensity, colour and direction have to be in range.
    if (!(gain >= 0 && gain <= DirectionalLightDefaults::kMaxIntensity)
        || !read_light_vector(light["colour"], result.colour, 0)
        || !read_light_vector(light["direction"], result.direction, -1)) {
        return std::nullopt;
    }

    // A direction is made a unit vector; one of about zero length has no direction.
    if (!normalise_direction(result.direction)) {
        return std::nullopt;
    }

    result.intensity = static_cast<float>(gain);

    // A shadow distance, when given, has to lie in the renderer's range.
    if (const auto& shadow = light["shadow_distance"]; !shadow.is_null()) {
        const auto distance = shadow.number();

        // A distance out of range fails the light.
        if (!(distance >= renderer::kMinDirectionalShadowDistance
              && distance <= renderer::kMaxDirectionalShadowDistance)) {
            return std::nullopt;
        }

        result.shadow_distance = static_cast<float>(distance);
    }

    return result;
}

// Reads atmosphere profile `doc`'s quality and skybox colour into `result`; false, logged against
// `path`, when one is invalid.
bool read_atmosphere_choices(
    const json::Value& doc, const fs::path& path, renderer::AtmosphereSettings& result
) {
    // The quality, when given, is one of the renderer's quality names.
    if (const auto& quality = doc["quality"]; !quality.is_null()) {
        const auto& keys = renderer::kVolumetricQualityKeys;

        const auto match = std::ranges::find_if(keys, [&](std::string_view key) {
            return key == quality.string();
        });

        // An unknown name fails the profile.
        if (match == std::end(keys)) {
            log::warn("{}: invalid atmosphere quality", path.string());
            return false;
        }

        result.quality = static_cast<renderer::VolumetricQuality>(match - std::begin(keys));
    }

    // skybox_colour, when given, is a boolean.
    if (const auto& colour = doc["skybox_colour"]; !colour.is_null()) {
        // Anything but a boolean fails the profile.
        if (colour.type() != json::Value::Type::Bool) {
            log::warn("{}: skybox_colour must be a boolean", path.string());
            return false;
        }

        result.skybox_colour = colour.boolean();
    }

    return true;
}

// Reads atmosphere profile `doc`'s numbers into `result`; false, logged against `path`, when one
// is out of its range.
bool read_atmosphere_numbers(
    const json::Value& doc, const fs::path& path, renderer::AtmosphereSettings& result
) {
    const struct {
        const char* key;
        float& output;
        float min, max;
    } fields[] = {
        {"haze", result.haze, 0, 4},
        {"distance", result.distance, 10, 2000},
        {"depth_falloff", result.depth_falloff, 0, 8},
        {"height_density", result.height_density, 0, 1},
        {"base_height", result.base_height, -100000, 100000},
        {"height_falloff", result.height_falloff, 0, 4},
        {"sun_strength", result.sun_strength, 0, 1},
        {"jitter_size", result.jitter_size, 0, 1},
        {"anisotropy", result.anisotropy, -.8f, .8f},
    };

    // Each number the file gives has to lie in its field's range.
    for (const auto& field : fields) {
        const auto& entry = doc[field.key];

        // A field the file leaves out keeps its default.
        if (entry.is_null()) {
            continue;
        }

        const double number = entry.number(std::numeric_limits<double>::quiet_NaN());

        // A number out of range, or not a number, fails the profile.
        if (!(number >= field.min && number <= field.max)) {
            log::warn("{}: invalid atmosphere {}", path.string(), field.key);
            return false;
        }

        field.output = static_cast<float>(number);
    }

    return true;
}

// Reads the level's atmosphere.json, or null when there is none or it is malformed (logged).
std::shared_ptr<const renderer::AtmosphereSettings> read_atmosphere(const fs::path& path) {
    std::error_code ignored;

    // A level without the file has no atmosphere profile.
    if (!fs::is_regular_file(path, ignored)) {
        return {};
    }

    json::Value doc;
    std::string error;

    // A file that does not parse is logged and ignored.
    if (!json::parse_file(path.string(), doc, error)) {
        log::warn("{}: {}", path.string(), error);
        return {};
    }

    // Only version 1 of the profile is read.
    if (doc["version"].number() != 1) {
        log::warn("{}: expected atmosphere profile version 1", path.string());
        return {};
    }

    renderer::AtmosphereSettings result;

    // The quality and skybox colour, then each number, when given, must be valid.
    if (!read_atmosphere_choices(doc, path, result)
        || !read_atmosphere_numbers(doc, path, result)) {
        return {};
    }

    log::info("Loaded atmosphere profile {}", path.string());

    return std::make_shared<const renderer::AtmosphereSettings>(result);
}

}  // namespace

namespace {

// A class's model, its scale, and whether the model is the stand-in box.
struct ClassModel {
    std::uint32_t model;
    float scale;
    bool box;
};

// What the steps of load_level share: the level's files, and what its classes gave.
struct LevelLoad {
    // A load of the level in `level_dir` into `level`, with a mod's placements file
    // `mod_placements` (empty for none); `why` says why it failed.
    LevelLoad(
        const fs::path& level_dir,
        const fs::path& mod_placements,
        LevelData& level,
        std::string& why
    )
        : dir(level_dir),
          edited(mod_placements),
          out(level),
          error(why) {}

    // The level's folder.
    const fs::path& dir;
    // A mod's placements file; empty for none.
    const fs::path& edited;
    // The level being read.
    LevelData& out;
    // Why the load failed.
    std::string& error;
    // The level's manifest.
    json::Value manifest;
    // A rac1 level's pvs.json as parsed; null when there is none.
    json::Value pvs;
    // The tie, shrub and moby classes, by class number.
    std::map<int, ClassModel> ties;
    std::map<int, ClassModel> shrubs;
    std::map<int, ClassModel> mobys;
    // The tie classes' relighting data (format 16), by class: their entry in tie_relight_classes;
    // the shrub classes' normals (format 17): their entry in shrub_relight_classes.
    std::map<int, int> tie_relight_class;
    std::map<int, int> shrub_relight_class;
    // The shrub classes' billboard fade distances ("billboard_fade", -1 none), and whether every
    // class has one.
    std::map<int, int> billboard_fades;
    bool fades_known = true;
    // The shrub classes' billboard sprites (a "billboard" with a "mesh"), by class.
    std::map<int, std::uint32_t> billboard_models;
    // The box model every class without a mesh shares, once one is added.
    std::optional<std::uint32_t> box;
    // probe-emission.json, and the moby classes it opts into the bake as static scenery.
    json::Value emission_edits;
    std::vector<int> emission_statics;
    assets::DobboBuildingScenery dobbo_buildings;
    // The level's placements file and what it holds, then the mod's placements.
    std::string placements_file;
    json::Value placements;
    json::Value edits;
};

// The tie, shrub and moby class tables of `load`, by their key in the manifest's "classes".
std::array<std::pair<const char*, std::map<int, ClassModel>*>, 3> class_families(LevelLoad& load) {
    return {{{"tie", &load.ties}, {"shrub", &load.shrubs}, {"moby", &load.mobys}}};
}

// Loads the model a manifest entry names (or a mod's in its place); empty, with the error set, when
// it cannot be read.
std::optional<std::uint32_t> model_at(LevelLoad& load, const json::Value& file) {
    // An entry that is not a file name names no model.
    if (!file.is_string()) {
        return std::nullopt;
    }

    return load_model(
        override_of(load.dir / file.string(), load.out, &load.out.overridden_models),
        load.out,
        load.error
    );
}

// Starts `out` afresh for `dir`, with the native mods' folders in `mod_roots` that exist and the
// folder of a mod's placements file `edited` as the override folder, all as absolute paths.
void start_level(
    LevelData& out,
    const fs::path& dir,
    const fs::path& edited,
    const std::vector<fs::path>& mod_roots
) {
    out = LevelData{};
    out.dir = dir;

    // Keep the native mods' folders that exist, as absolute paths.
    for (const fs::path& root : mod_roots) {
        std::error_code ignored;

        // A mod without a folder for this level adds nothing.
        if (fs::is_directory(root, ignored)) {
            out.mod_roots.push_back(fs::absolute(root, ignored));
        }
    }

    // A mod's placements file makes its folder the level's override folder.
    if (!edited.empty()) {
        std::error_code ignored;

        // Only when that folder exists.
        if (fs::is_directory(edited.parent_path(), ignored)) {
            out.overrides = fs::absolute(edited.parent_path(), ignored);
        }
    }
}

// Sets the bake and fill switches and the main and fill lights' defaults from `lighting`, a good
// directional-lighting.json at `path`; a light that does not read is logged and keeps the defaults.
void read_lighting_defaults(const json::Value& lighting, const fs::path& path, LevelData& out) {
    out.fill_light = lighting["fill_light"].boolean();
    out.bake_directional_lights = true;
    out.ship_shadows = lighting["ship_shadows"].boolean(out.fill_light);
    if (const auto& cascades = lighting["shadow_cascades"]; !cascades.is_null()) {
        const double main = cascades["main"].number(-1);
        const double fill = cascades["fill"].number(-1);
        if (main >= 1 && fill >= 0 && main + fill <= renderer::kDirectionalCascadeSlots
            && std::floor(main) == main && std::floor(fill) == fill) {
            out.directional_shadow_cascades =
                renderer::DirectionalShadowCascades{static_cast<int>(main), static_cast<int>(fill)};
        } else {
            log::warn("{}: invalid shadow cascade allocation", path.string());
        }
    }
    constexpr std::array kNames{"main", "fill"};

    // The main light, then the fill light.
    for (unsigned i = 0; i < kNames.size(); ++i) {
        // A light that reads keeps its settings; a bad one is logged and keeps the defaults.
        if (auto light = read_directional_light(lighting[kNames[i]])) {
            out.directional_lights[i] = *light;
        } else {
            log::warn("{}: invalid {} light defaults", path.string(), kNames[i]);
        }
    }
}

// Reads directional-lighting.json, when the level or a mod has one: the two lights' defaults.
void read_lighting(const fs::path& dir, LevelData& out) {
    const auto lighting_path = override_of(dir / "directional-lighting.json", out, nullptr);
    std::error_code lighting_error;

    // Without the file the lights keep their defaults.
    if (!fs::is_regular_file(lighting_path, lighting_error)) {
        return;
    }

    json::Value lighting;
    std::string parse_error;

    // A file that does not parse, is not version 1 or has no boolean fill_light is logged and
    // ignored.
    if (!json::parse_file(lighting_path.string(), lighting, parse_error)) {
        log::warn("{}: {}", lighting_path.string(), parse_error);
    } else if (lighting["version"].number() != 1
               || lighting["fill_light"].type() != json::Value::Type::Bool) {
        // The version or fill_light is wrong.
        log::warn("{}: expected version 1 and a boolean fill_light", lighting_path.string());
    } else {
        // A good file: the fill light switch, then the main and fill lights.
        read_lighting_defaults(lighting, lighting_path, out);
    }
}

// Going Commando's gameplay loader reads radial gravity and its centre from the world header.
// The first section pointer locates that header. Older exports may omit the gameplay file.
void read_gravity_centre(const fs::path& dir, LevelData& out) {
    if (out.game != "rac2") {
        return;
    }

    std::ifstream file(
        override_of(dir / "bake-inputs/gameplay.bin", out, nullptr), std::ios::binary
    );
    std::uint32_t header = 0;
    if (!file.read(reinterpret_cast<char*>(&header), sizeof(header)) || header < 0xa0) {
        return;
    }

    constexpr std::streamoff kGravityOffset = 0x2c;
    file.seekg(static_cast<std::streamoff>(header) + kGravityOffset);
    std::array<std::uint32_t, 4> gravity{};
    if (!file.read(reinterpret_cast<char*>(gravity.data()), sizeof(gravity)) || gravity[0] == 0) {
        return;
    }

    const Vec3 centre{
        std::bit_cast<float>(gravity[1]),
        std::bit_cast<float>(gravity[2]),
        std::bit_cast<float>(gravity[3])
    };
    if (std::ranges::all_of(centre, [](float axis) { return std::isfinite(axis); })) {
        out.gravity_centre = centre;
    }
}

// The review camera evaluates the same authored fog and hero-light volumes as the game.
void read_environment_transitions(const fs::path& dir, LevelData& out, std::string_view version) {
    const auto* disc = assets::find_version(out.game + "/" + std::string(version));
    if (!disc || disc->game == assets::Game::Rac4) {
        return;
    }
    const auto path = override_of(dir / "bake-inputs/gameplay.bin", out, nullptr);
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if (size <= 0 || size > 64 * 1024 * 1024 || !file.seekg(0)) {
        return;
    }
    std::vector<assets::u8> bytes(static_cast<std::size_t>(size));
    if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))) {
        return;
    }
    try {
        out.environment_transitions = assets::read_env_transitions({disc->game, bytes}).transitions;
    } catch (const assets::AssetError& error) {
        log::warn("{}: could not read review environment volumes: {}", path.string(), error.what());
    }
}

// Use the stock gameplay that the stock placement indices refer to.
bool read_destructible_scenery(LevelLoad& load) {
    if (assets::dobbo_building_transport_version(load.out.game, load.out.level) == 0) {
        return true;
    }

    const auto path = load.dir / "bake-inputs/gameplay.bin";
    if (!fs::is_regular_file(path)) {
        load.error = std::format(
            "{}: missing gameplay data for destructible scenery; re-export the level before baking",
            path.string()
        );
        return false;
    }

    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if (size < 0 || !file.seekg(0)) {
        load.error = std::format("{}: could not open gameplay data", path.string());
        return false;
    }

    std::vector<assets::u8> bytes(static_cast<std::size_t>(size));
    if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))) {
        load.error = std::format("{}: could not read gameplay data", path.string());
        return false;
    }

    try {
        load.dobbo_buildings = assets::read_dobbo_building_scenery(bytes);
        return true;
    } catch (const assets::AssetError& error) {
        load.error = std::format("{}: {}", path.string(), error.what());
        return false;
    }
}

// Whether `format`, the manifest format of the level in `dir`, is one this build reads; when it is
// not, `error` says why.
bool format_read(int format, const fs::path& dir, std::string& error) {
    // Newer levels than the game: the game is the old part, and reading the levels again would not
    // help.
    if (format > kManifestFormatNewest) {
        error = std::format(
            "{}: manifest format {}, newer than this game "
            "reads ({}): build the game again",
            dir.string(),
            format,
            kManifestFormatNewest
        );
        return false;
    }

    // Older levels than this viewer reads.
    if (format < kManifestFormat) {
        error = std::format(
            "{}: manifest format {} (this viewer reads {})",
            dir.string(),
            format,
            kManifestFormatNewest
        );
        return false;
    }

    return true;
}

// Reads a rac1 level's PVS grid, only when pvs.json matches this export's game, version and level.
// Optional extension: older exports remain readable and draw conservatively.
void read_pvs(LevelLoad& load) {
    const json::Value& manifest = load.manifest;
    std::string pvs_error;

    // Anything but a pvs.json that matches the export leaves the level without a grid.
    if (manifest["game"].string() != "rac1"
        || !json::parse_file((load.dir / "pvs.json").string(), load.pvs, pvs_error)
        || load.pvs["format"].number() != 1 || load.pvs["game"].string() != "rac1"
        || load.pvs["version"].string() != manifest["version"].string()
        || load.pvs["level"].number(-1) != load.out.level
        || load.pvs["grid"].string() != "pvs.bin") {
        return;
    }

    std::ifstream file(load.dir / "pvs.bin", std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    auto& grid = load.out.pvs.grid;

    // A grid file that is empty, unreadable or past 64 MiB is left out.
    if (file && size > 0 && size <= std::streamoff{64} * 1024 * 1024) {
        grid.resize(static_cast<std::size_t>(size));
        file.seekg(0);

        // A short read leaves the level without a grid, so everything draws.
        if (!file.read(reinterpret_cast<char*>(grid.data()), size)) {
            grid.clear();
        }
    }
}

// Reads the light sets: per set four vectors (two colours, two directions) of four numbers.
// Anything but 16 sets of 16 numbers is not the game's light sets, and is left out.
void read_light_sets(const json::Value& manifest, LevelData& out) {
    // Each set of the manifest.
    for (const json::Value& set : manifest["lights"].items()) {
        // Each vector of the set.
        for (const json::Value& v : set.items()) {
            // Each number of the vector.
            for (const json::Value& x : v.items()) {
                out.light_sets.push_back(static_cast<float>(x.number(0)));
            }
        }
    }

    // Anything but 16 sets of 16 numbers is not the game's light sets.
    if (out.light_sets.size() != std::size_t{16} * 16) {
        out.light_sets.clear();
    }
}

// Reads the editor's sky panorama, the file `file` names; one that cannot be read is logged and
// counted as missing.
void read_sky_panorama(LevelLoad& load, const json::Value& file) {
    LevelData& out = load.out;
    const auto path = override_of(load.dir / file.string(), out, &out.overridden_images);
    int width = 0;
    int height = 0;
    int channels = 0;

    // A panorama that cannot be read is logged and counted as missing.
    if (auto* pixels = stbi_load(path.string().c_str(), &width, &height, &channels, 4)) {
        out.sky_panorama = renderer::Rgba8Image(width, height);
        std::copy_n(pixels, out.sky_panorama.pixels.size(), out.sky_panorama.pixels.begin());
        stbi_image_free(pixels);
    } else {
        ++out.missing_images;
        log::warn("sky panorama {}: {}", path.string(), stbi_failure_reason());
    }
}

// Reads the sky: its panorama, its background colour and its shells' mesh. False, with the error
// set, when the mesh cannot be read.
bool read_sky(LevelLoad& load) {
    const json::Value& sky = load.manifest["sky"];

    // A level without a sky has nothing to read.
    if (!sky.is_object()) {
        return true;
    }

    // The editor's sky panorama, when the export has one.
    if (sky["panorama"].is_string()) {
        read_sky_panorama(load, sky["panorama"]);
    }

    // The background colour, from RGB bytes.
    for (std::size_t i = 0; i < 3; ++i) {
        load.out.background[i] = static_cast<float>(sky["background"][i].number()) / 255.0f;
    }

    // The sky shells' mesh, when the level has one.
    if (sky["mesh"].is_string()) {
        auto model = model_at(load, sky["mesh"]);

        // A sky mesh that cannot be read fails the load.
        if (!model) {
            return false;
        }

        load.out.instances[static_cast<std::size_t>(Layer::Sky)].push_back(
            {*model, renderer::identity(), {1, 1, 1, 1}}
        );
    }

    return true;
}

// Reads the terrain, one model with one primitive per fragment. False, with the error set, when it
// cannot be read.
bool read_terrain(LevelLoad& load) {
    // A level without terrain has nothing to read.
    if (!load.manifest["terrain"].is_string()) {
        return true;
    }

    auto model = model_at(load, load.manifest["terrain"]);

    // A terrain that cannot be read fails the load.
    if (!model) {
        return false;
    }

    // Each terrain fragment takes its visibility word from pvs.json; others stay always visible.
    for (auto& primitive : load.out.models[*model].primitives) {
        // Only primitives with a fragment number have a word.
        if (primitive.terrain_fragment >= 0) {
            primitive.occlusion = static_cast<std::uint16_t>(
                load.pvs["terrain"][static_cast<std::size_t>(primitive.terrain_fragment)].number(
                    Pvs::kAlways
                )
            );
        }
    }

    load.out.instances[static_cast<std::size_t>(Layer::Terrain)].push_back(
        {*model, renderer::identity(), {1, 1, 1, 1}}
    );

    return true;
}

// Records shrub class `id`'s billboard fade distance and loads its billboard's mesh. False, with
// the error set, when the mesh cannot be read.
bool read_shrub_billboard(LevelLoad& load, int id, const json::Value& cls) {
    load.fades_known = load.fades_known && cls["billboard_fade"].is_number();
    load.billboard_fades[id] = static_cast<int>(cls["billboard_fade"].number(-1));

    // A shrub class with a billboard sprite has its own mesh for it.
    if (cls["billboard"]["mesh"].is_string()) {
        auto model = model_at(load, cls["billboard"]["mesh"]);

        // A billboard mesh that cannot be read fails the load.
        if (!model) {
            return false;
        }

        load.billboard_models[id] = *model;
    }

    return true;
}

// Reads shrub class `id`'s 24 relighting normals from `normals`, its 96 numbers (format 17).
void read_shrub_relight(LevelLoad& load, int id, const std::vector<json::Value>& numbers) {
    std::array<std::array<std::int16_t, 4>, 24> normals{};

    // Unpack the 96 numbers into 24 normals.
    for (std::size_t j = 0; j < 96; ++j) {
        normals[j / 4][j % 4] = static_cast<std::int16_t>(numbers[j].number(0));
    }

    load.shrub_relight_class[id] = static_cast<int>(load.out.shrub_relight_classes.size());
    load.out.shrub_relight_classes.push_back(normals);
}

// Reads tie class `id`'s relighting data `r`, for Going Commando's ties the game moves.
void read_tie_relight(LevelLoad& load, int id, const json::Value& r) {
    TieRelightClass relight;

    // The normal of each light slot.
    for (const json::Value& n : r["slot_normals"].items()) {
        relight.normals.push_back(static_cast<std::uint16_t>(n.number(0)));
    }

    // The light slot of each vertex.
    for (const json::Value& n : r["vertex_slots"].items()) {
        relight.vertices.push_back(static_cast<std::uint16_t>(n.number(0)));
    }

    // The class's flat colour, when it has one.
    if (r["flat_colour"].is_number()) {
        relight.flat = static_cast<std::uint32_t>(r["flat_colour"].number(0));
    }

    // The position of each light slot.
    for (const json::Value& n : r["slot_positions"].items()) {
        relight.positions.push_back(static_cast<std::int16_t>(n.number(0)));
    }

    relight.scale = static_cast<float>(r["scale"].number(1.0));
    load.tie_relight_class[id] = static_cast<int>(load.out.tie_relight_classes.size());
    load.out.tie_relight_classes.push_back(std::move(relight));
}

// Reads class `key` of the manifest into `table`, one of the class tables of `load`: its
// billboard and relighting data, and its model, or the stand-in box when it has no mesh. False,
// with the error set, when a mesh cannot be read.
bool read_class(
    LevelLoad& load,
    std::map<int, ClassModel>* table,
    const std::string& key,
    const json::Value& cls
) {
    const int id = std::atoi(key.c_str());
    const auto scale = static_cast<float>(cls["scale"].number(1.0));

    // A shrub class records its billboard's fade distance and loads the billboard's mesh.
    if (table == &load.shrubs && !read_shrub_billboard(load, id, cls)) {
        return false;
    }

    // A shrub class's 24 relighting normals, four numbers each (format 17).
    if (table == &load.shrubs && cls["relight"]["normals"].items().size() == 96) {
        read_shrub_relight(load, id, cls["relight"]["normals"].items());
    }

    // A tie class's relighting data, for Going Commando's ties the game moves.
    if (table == &load.ties && cls["relight"].is_object()) {
        read_tie_relight(load, id, cls["relight"]);
    }

    // A class with a mesh loads it; one without is drawn as the stand-in box.
    if (cls["mesh"].is_string()) {
        auto model = model_at(load, cls["mesh"]);

        // A class mesh that cannot be read fails the load.
        if (!model) {
            return false;
        }

        (*table)[id] = {*model, scale, false};
    } else {
        // Every class without a mesh shares one box model, added the first time.
        // The first class without a mesh adds the box.
        if (!load.box) {
            load.box = add_box_model(load.out);
        }

        (*table)[id] = {*load.box, 1.0f, true};
    }

    return true;
}

// Loads every tie, shrub and moby class the manifest lists. False, with the error set, when a mesh
// cannot be read.
bool read_classes(LevelLoad& load) {
    const json::Value& classes = load.manifest["classes"];

    // Each family of classes.
    for (const auto& [family, table] : class_families(load)) {
        // Each class of the family, by its class number.
        for (const auto& [key, cls] : classes[family].members()) {
            // A class that cannot be read fails the load.
            if (!read_class(load, table, key, cls)) {
                return false;
            }
        }
    }

    return true;
}

// Reads the classes of a mod's classes.json `added`, read from `file`, into the class tables. False,
// with the error set, when a class has no mesh or its mesh cannot be read.
bool read_mod_class_file(LevelLoad& load, const fs::path& file, const json::Value& added) {
    // The mod's ties, shrubs and mobys, as in the manifest.
    for (const auto& [family, table] : class_families(load)) {
        // Each class of the family, by its class number.
        for (const auto& [key, cls] : added[family].members()) {
            // A mod's class has to have a mesh.
            if (!cls["mesh"].is_string()) {
                load.error = std::format("{}: {} class {} has no mesh", file.string(), family, key);
                return false;
            }

            auto model = model_at(load, cls["mesh"]);

            // A mod's class mesh that cannot be read fails the load.
            if (!model) {
                return false;
            }

            (*table)[std::atoi(key.c_str())] =
                {*model, static_cast<float>(cls["scale"].number(1.0)), false};

            // A shrub class records its billboard's fade distance.
            if (table == &load.shrubs) {
                load.billboard_fades[std::atoi(key.c_str())] =
                    static_cast<int>(cls["billboard_fade"].number(-1));
                load.fades_known = load.fades_known && cls["billboard_fade"].is_number();
            }
        }
    }

    return true;
}

// Reads each mod's classes.json (its assets' level_NN, MODS.md section 3): it adds classes, or
// replaces the level's of the same id, in the manifest's "classes" form; its meshes are read from
// the mod's folder by the same path. The last mod in the list first, so the first wins. False,
// with the error set, when a file or a class cannot be read.
bool read_mod_classes(LevelLoad& load) {
    // Each mod, the last first.
    for (auto root = load.out.mod_roots.rbegin(); root != load.out.mod_roots.rend(); ++root) {
        std::error_code ignored;
        const fs::path file = *root / "classes.json";

        // A mod without classes.json adds no classes.
        if (!fs::is_regular_file(file, ignored)) {
            continue;
        }

        json::Value added;

        // A mod's classes.json that does not parse fails the load.
        if (!json::parse_file(file.string(), added, load.error)) {
            load.error = std::format("{}: {}", file.string(), load.error);
            return false;
        }

        // A class that cannot be read fails the load.
        if (!read_mod_class_file(load, file, added)) {
            return false;
        }
    }

    return true;
}

// Imports moby class `id` from level `from`, as that level's manifest has it; a class that cannot
// be read is logged and left out.
void import_class(LevelLoad& load, int id, int from) {
    const fs::path other = load.dir.parent_path() / std::format("level_{:02}", from);

    // A class from this same level is not imported.
    if (other.filename() == load.dir.filename()) {
        return;  // its own level's: the runtime leaves it out too (foreign_class.c)
    }

    json::Value other_manifest;
    std::string other_error;

    // A level whose manifest cannot be read is logged and skipped.
    if (!json::parse_file((other / "manifest.json").string(), other_manifest, other_error)) {
        log::warn("imported moby class {}: {}", id, other_error);
        return;
    }

    const json::Value& cls = other_manifest["classes"]["moby"][std::to_string(id)];

    // A class the other level has no mesh for adds no model.
    if (!cls["mesh"].is_string()) {
        // A class with no data (a controller or trigger) has no model, and says so by its empty
        // blob; any other is worth a warning.
        std::error_code e;
        const auto blob = load.out.overrides / "classes" / std::format("{}.bin", id);

        // A class whose blob is not empty should have had a model.
        if (fs::file_size(blob, e) != 0 || e) {
            log::warn("imported moby class {}: level {} has no model of it", id, from);
        }

        return;
    }

    std::string model_error;
    auto model = load_model(other / cls["mesh"].string(), load.out, model_error);

    // A mesh that cannot be read is logged and skipped.
    if (!model) {
        log::warn("imported moby class {}: {}", id, model_error);
        return;
    }

    load.mobys[id] = {*model, static_cast<float>(cls["scale"].number(1.0)), false};
}

// Imports the moby classes the level takes from other levels (the editor's classes.tsv beside the
// edited placements, "class<TAB>level" lines; rac1/host/foreign_class.c runs them): each class's
// model as its own level's manifest has it.
void import_classes(LevelLoad& load) {
    // Only a mod's folder has the file.
    if (load.out.overrides.empty()) {
        return;
    }

    std::ifstream imported(load.out.overrides / "classes.tsv");
    std::string line;

    // One line per imported class.
    while (std::getline(imported, line)) {
        int id = -1;
        int from = -1;

        // Skip comments, malformed lines and classes the level already has.
        if (line.empty() || line[0] == '#' || std::sscanf(line.c_str(), "%d\t%d", &id, &from) != 2
            || id < 0 || from < 0 || load.mobys.contains(id)) {
            continue;
        }

        import_class(load, id, from);
    }
}

// Whether `item` is the number of a moby class the level has loaded.
bool loaded_class(const LevelLoad& load, const json::Value& item) {
    const double number = item.number(-1);

    return item.is_number() && std::isfinite(number) && number >= 0
           && number <= std::numeric_limits<int>::max() && std::floor(number) == number
           && load.mobys.contains(static_cast<int>(number));
}

// Reads probe-emission.json, which is optional, and the moby classes it opts into the bake as
// static scenery. False, with the error set, when it does not parse or names a class the level
// does not have.
bool read_emission_edits(LevelLoad& load) {
    const auto emission_file = override_of(load.dir / "probe-emission.json", load.out, nullptr);

    // probe-emission.json is optional; one that does not parse fails the load.
    if (fs::exists(emission_file)
        && !json::parse_file(emission_file.string(), load.emission_edits, load.error)) {
        return false;
    }

    const auto& static_classes = load.emission_edits["static_mobys"];

    // Source profiles may opt reviewed scenery into the bake, but cannot invent missing classes.
    if (!static_classes.is_null() && !static_classes.is_array()) {
        load.error = "static_mobys must be an array of loaded class IDs";
        return false;
    }

    // Only reviewed classes present in this export can opt their scenery into transport.
    for (const auto& item : static_classes.items()) {
        // Reject malformed IDs before converting to the instance class type.
        if (!loaded_class(load, item)) {
            load.error = "invalid loaded class ID in static_mobys";
            return false;
        }

        load.emission_statics.push_back(static_cast<int>(item.number(-1)));
    }

    return true;
}

// Reads the level's placements and a mod's placements file, whose lists stand for the level's
// own. False, with the error set, when either does not parse.
bool read_placements(LevelLoad& load) {
    const json::Value& name = load.manifest["placements"];

    load.placements_file = name.is_string() ? name.string() : "placements.json";

    // A level without readable placements fails to load.
    if (!json::parse_file(
            (load.dir / load.placements_file).string(), load.placements, load.error
        )) {
        return false;
    }

    // A mod's placements file that does not parse fails the load.
    return load.edited.empty() || !fs::exists(load.edited)
           || json::parse_file(load.edited.string(), load.edits, load.error);
}

// Whether `path` steps out of its folder: one of its parts is "..".
bool steps_out(const fs::path& path) {
    return std::any_of(path.begin(), path.end(), [](const fs::path& part) { return part == ".."; });
}

// The file animated object `object` names as its model, inside the mod folder `mod_root`. Empty,
// with the error set, when the path is not relative, the file is missing, or it lies outside the
// mod folder once links are followed.
std::optional<fs::path> animated_model_path(
    LevelLoad& load, const json::Value& object, const fs::path& mod_root
) {
    const std::string& model_uri = object["model"].string();
    const fs::path relative(model_uri);

    // A model path has to be relative and stay inside the mod folder.
    if (model_uri.empty() || relative.is_absolute() || relative.has_root_name()
        || steps_out(relative)) {
        load.error = "animated object model must be a relative path inside the mod folder";
        return std::nullopt;
    }

    std::error_code file_error;
    fs::path model_path = fs::canonical(mod_root / relative, file_error);

    // The model has to be a file that exists.
    if (file_error || !fs::is_regular_file(model_path, file_error)) {
        load.error = std::format("animated object model {} is missing", model_uri);
        return std::nullopt;
    }

    const fs::path contained = model_path.lexically_relative(mod_root);

    // After links are followed, the model still has to lie inside the mod folder.
    if (contained.empty() || contained.is_absolute() || steps_out(contained)) {
        load.error = "animated object model resolves outside the mod folder";
        return std::nullopt;
    }

    return model_path;
}

// The model of animated object `object`, inside the mod folder `mod_root`; objects that name the
// same file share one model, through `cache`. Empty, with the error set, when it cannot be read.
std::optional<std::uint32_t> animated_model(
    LevelLoad& load,
    const json::Value& object,
    const fs::path& mod_root,
    std::map<std::string, std::uint32_t>& cache
) {
    const auto model_path = animated_model_path(load, object, mod_root);

    // A model path that is not allowed fails the load.
    if (!model_path) {
        return std::nullopt;
    }

    const std::string cache_key = model_path->string();

    // Objects that name the same file share one model.
    if (const auto found = cache.find(cache_key); found != cache.end()) {
        return found->second;
    }

    // A model not loaded yet is loaded and cached.
    const auto loaded = load_model(*model_path, load.out, load.error);

    // A model that cannot be read fails the load.
    if (loaded) {
        cache.emplace(cache_key, *loaded);
    }

    return loaded;
}

// Reads animated object `object`'s placement, 16 numbers each finite and within a million, into
// `matrix`. False, with the error set, when it is not.
bool read_animated_matrix(LevelLoad& load, const json::Value& object, Mat4& matrix) {
    const json::Value& numbers = object["matrix"];

    // The placement is 16 numbers.
    if (!numbers.is_array() || numbers.items().size() != 16) {
        load.error = "animated object matrix must contain 16 numbers";
        return false;
    }

    // Each matrix number has to be finite and within a million.
    for (std::size_t i = 0; i < matrix.size(); ++i) {
        const json::Value& value = numbers[i];
        const double number = value.number(std::numeric_limits<double>::quiet_NaN());

        // A value that is not a sane number fails the load.
        if (!value.is_number() || !std::isfinite(number) || std::abs(number) > 1.0e6) {
            load.error = "animated object matrix contains an invalid value";
            return false;
        }

        matrix[i] = static_cast<float>(number);
    }

    return true;
}

// Reads animated object `object`'s spin axis, three finite numbers of real length, made a unit
// vector, into `axis`. False, with the error set, when it is not, or the object has no spin speed.
bool read_spin_axis(LevelLoad& load, const json::Value& object, Vec3& axis) {
    const json::Value& numbers = object["spin_axis"];

    // The spin needs an axis of three numbers and a speed.
    if (!numbers.is_array() || numbers.items().size() != 3 || !object["spin_speed"].is_number()) {
        load.error = "animated object needs a three-number spin_axis and spin_speed";
        return false;
    }

    // Each axis component has to be a finite number.
    for (std::size_t i = 0; i < axis.size(); ++i) {
        axis[i] = static_cast<float>(numbers[i].number(std::numeric_limits<double>::quiet_NaN()));

        // A component that is not a finite number fails the load.
        if (!std::isfinite(axis[i])) {
            load.error = "animated object spin_axis contains an invalid value";
            return false;
        }
    }

    const float axis_length = renderer::dot(axis, axis);

    // An axis of about zero length has no direction.
    if (!std::isfinite(axis_length) || axis_length < 1.0e-8f) {
        load.error = "animated object spin_axis must have non-zero length";
        return false;
    }

    axis = renderer::normalize(axis);

    return true;
}

// Reads animated object `object`'s move axis, which is optional (zero without one), into `axis`.
// False, with the error set, when it is not three finite numbers.
bool read_move_axis(LevelLoad& load, const json::Value& object, Vec3& axis) {
    const json::Value& move_axis_json = object["move_axis"];

    // move_axis is optional; when given it is three numbers.
    if (!move_axis_json.is_null()
        && (!move_axis_json.is_array() || move_axis_json.items().size() != 3)) {
        load.error = "animated object move_axis must contain three numbers";
        return false;
    }

    // Each move axis component has to be a finite number; no move axis is zero.
    for (std::size_t i = 0; i < axis.size(); ++i) {
        axis[i] = move_axis_json.is_array()
                      ? static_cast<float>(
                            move_axis_json[i].number(std::numeric_limits<double>::quiet_NaN())
                        )
                      : 0.0f;

        // A component that is not a finite number fails the load.
        if (!std::isfinite(axis[i])) {
            load.error = "animated object move_axis contains an invalid value";
            return false;
        }
    }

    return true;
}

// Reads animated object `object`'s move (its axis, distance, speed and phase) into `spin`. False,
// with the error set, when a value is not valid or out of range, or a distance has no axis.
bool read_spin_move(LevelLoad& load, const json::Value& object, SpinAnimation& spin) {
    Vec3 move_axis{};

    // A move axis that is not valid fails the load.
    if (!read_move_axis(load, object, move_axis)) {
        return false;
    }

    const float move_axis_length = renderer::dot(move_axis, move_axis);

    // The move axis's length has to be finite.
    if (!std::isfinite(move_axis_length)) {
        load.error = "animated object move_axis contains an invalid value";
        return false;
    }

    const double move_distance = object["move_distance"].number(0.0);
    const double move_speed = object["move_speed"].number(1.0);
    const double move_phase = object["move_phase"].number(0.0);

    // The move's distance, speed and phase have to be in range, and a distance needs an axis.
    if (!std::isfinite(move_distance) || std::abs(move_distance) > 1000000.0
        || !std::isfinite(move_speed) || std::abs(move_speed) > 100.0 || !std::isfinite(move_phase)
        || std::abs(move_phase) > 1000000.0
        || (move_axis_length < 1.0e-8f && move_distance != 0.0)) {
        load.error = "animated object movement values are outside their supported range";
        return false;
    }

    // A move axis of real length is made a unit vector.
    if (move_axis_length >= 1.0e-8f) {
        move_axis = renderer::normalize(move_axis);
    }

    spin.move_axis = move_axis;
    spin.move_distance = static_cast<float>(move_distance);
    spin.move_radians_per_second = static_cast<float>(move_speed);
    spin.move_phase = static_cast<float>(move_phase);

    return true;
}

// Reads animated object `object`'s spin speed and phase into `spin`. False, with the error set,
// when either is out of range.
bool read_spin_speed(LevelLoad& load, const json::Value& object, SpinAnimation& spin) {
    const double speed = object["spin_speed"].number();
    const double phase = object["phase"].number(0.0);

    // The spin's speed and phase have to be in range.
    if (!std::isfinite(speed) || std::abs(speed) > 100.0 || !std::isfinite(phase)
        || std::abs(phase) > 1000000.0) {
        load.error = "animated object spin_speed or phase is outside its supported range";
        return false;
    }

    spin.radians_per_second = static_cast<float>(speed);
    spin.phase = static_cast<float>(phase);

    return true;
}

// Adds animated object `object` as one instance of the animated layer and its spin; its model
// lies inside the mod folder `mod_root`, shared through `cache`. False, with the error set, when
// any of it is not valid.
bool read_animated_object(
    LevelLoad& load,
    const json::Value& object,
    const fs::path& mod_root,
    std::map<std::string, std::uint32_t>& cache
) {
    // An entry that is not an object fails the load.
    if (!object.is_object()) {
        load.error = "animated.json objects must be objects";
        return false;
    }

    const auto model = animated_model(load, object, mod_root, cache);

    // A model that cannot be read fails the load.
    if (!model) {
        return false;
    }

    Instance instance;
    SpinAnimation spin;

    instance.model = *model;

    // The placement, the spin's axis, its move, then its speed: the first that is not valid fails
    // the load.
    if (!read_animated_matrix(load, object, instance.matrix)
        || !read_spin_axis(load, object, spin.axis) || !read_spin_move(load, object, spin)
        || !read_spin_speed(load, object, spin)) {
        return false;
    }

    auto& instances = load.out.instances[static_cast<std::size_t>(Layer::Animated)];

    spin.instance = instances.size();
    load.out.spins.push_back(spin);
    instances.push_back(instance);

    return true;
}

// Reads the mod's animated.json: creator-authored spinning scenery lives in the mod folder; the
// retail manifests and placements do not know about this optional, mod-only stream. False, with
// the error set, when the file or one of its objects is not valid.
bool read_animated(LevelLoad& load) {
    const fs::path animation_file = load.out.overrides / "animated.json";
    std::error_code file_error;

    // Without a mod folder, or without animated.json in it, there is nothing to read.
    if (load.out.overrides.empty() || !fs::is_regular_file(animation_file, file_error)) {
        return true;
    }

    json::Value animation;

    // An animated.json that does not parse fails the load.
    if (!json::parse_file(animation_file.string(), animation, load.error)) {
        return false;
    }

    // Only format 1 with an objects array is read.
    if (animation["format"].number(-1) != 1 || !animation["objects"].is_array()) {
        load.error = "animated.json must use format 1 and contain an objects array";
        return false;
    }

    // The animated layer's instance count has to fit the renderer's int.
    if (animation["objects"].items().size()
        > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        load.error = "animated.json exceeds the renderer's signed instance-count limit";
        return false;
    }

    std::map<std::string, std::uint32_t> model_cache;
    const fs::path mod_root = fs::canonical(load.out.overrides, file_error);

    // The mod folder has to resolve, so the models can be checked to lie inside it.
    if (file_error) {
        load.error = "cannot resolve the mod folder for animated.json";
        return false;
    }

    // Each object is one animated instance and its spin.
    for (const json::Value& object : animation["objects"].items()) {
        // An object that is not valid fails the load.
        if (!read_animated_object(load, object, mod_root, model_cache)) {
            return false;
        }
    }

    return true;
}

// One family of placements: its key in the placements files, its layer, its classes, and whether
// its list is the mod's.
struct PlacedFamily {
    const char* key;
    Layer layer;
    const std::map<int, ClassModel>& table;
    bool from_mod;
};

// The visibility word from pvs.json of placement `p` of class `cls`: a tie of the level's own
// placements by its occlusion index and, where pvs.json lists one, by its placement index; a moby
// of the level's own placements whose occlusion field is 0 by its spawn id; Pvs::kAlways for any
// other.
std::uint16_t placement_occlusion(
    const LevelLoad& load, const PlacedFamily& family, const json::Value& p, const ClassModel& cls
) {
    const json::Value& pvs = load.pvs;

    // A tie of the level's own placements takes its word by its occlusion index.
    if (family.layer == Layer::Ties && !family.from_mod && p["occlusion_index"].is_number()) {
        const auto occlusion_key =
            std::to_string(static_cast<int>(p["occlusion_index"].number(-1)));
        const auto placement_index = p["index"].number(-1);

        // A per-placement word, when pvs.json has one, comes before the occlusion index's.
        if (placement_index >= 0
            && placement_index < static_cast<double>(pvs["tie_words"].items().size())) {
            return static_cast<std::uint16_t>(
                pvs["tie_words"][static_cast<std::size_t>(placement_index)].number(Pvs::kAlways)
            );
        }

        return static_cast<std::uint16_t>(pvs["ties"][occlusion_key].number(Pvs::kAlways));
    }

    // A moby of the level's own placements whose occlusion field is 0 takes its word by its spawn
    // id.
    if (family.layer == Layer::Mobys && !family.from_mod && p["fields"]["occlusion"].number(1) == 0
        && p["fields"]["spawn_id"].is_number() && !cls.box) {
        const auto occlusion_key =
            std::to_string(static_cast<int>(p["fields"]["spawn_id"].number(-1)));

        return static_cast<std::uint16_t>(pvs["mobys"][occlusion_key].number(Pvs::kAlways));
    }

    return Pvs::kAlways;
}

// Whether moby placement `p` of class `id` is static scenery for the bake: the placement's own
// choice, else its class's, else whether it is reviewed scenery or probe-emission.json names it.
bool moby_bake_static(const LevelLoad& load, int id, const json::Value& p) {
    const bool rac1 = load.manifest["game"].string() == "rac1";
    // Reviewed initial-state scenery. Both classes can break; no characters, crates, traffic,
    // rotating signs or platforms. Classes and level numbers are the same on the PAL and NTSC-U
    // discs.
    const bool metropolis_scenery = rac1 && load.out.level == 3 && (id == 817 || id == 1827);
    const bool orxon_lamp = rac1 && load.out.level == 10 && id == 1855;
    const auto& selection = load.manifest["classes"]["moby"][std::to_string(id)]["bake_static"];

    const bool emission_static =
        std::find(load.emission_statics.begin(), load.emission_statics.end(), id)
        != load.emission_statics.end();

    return p["bake_static"].boolean(
        selection.boolean(metropolis_scenery || orxon_lamp || emission_static)
    );
}

// Keeps lit placement `p`'s colours in light_colours, with `instance` pointing at them: a tie's
// (Going Commando's one per vertex of its class, the manifest's tie_vertex_colours; Ratchet &
// Clank's one per light slot, 64) or a shrub's 24.
void add_light_colours(LevelLoad& load, Layer layer, const json::Value& p, Instance& instance) {
    const bool vertex_tie_colours = load.manifest["tie_vertex_colours"].boolean(false);
    const std::size_t lit = p["colours"].items().size();
    const bool tie_lit = vertex_tie_colours ? lit > 0 : lit == 64;

    // Only a lit tie or a lit shrub (24 colours) keeps its colours.
    if ((layer != Layer::Ties || !tie_lit) && (layer != Layer::Shrubs || lit != 24)) {
        return;
    }

    instance.lights = static_cast<int>(load.out.light_colours.size());

    // Each colour of the placement, as RGBA bytes.
    for (const json::Value& c : p["colours"].items()) {
        load.out.light_colours.push_back(static_cast<std::uint32_t>(c.number(0)));
    }
}

// The instance placement `p` of class `cls` (number `id`) makes. False, with the error set, when
// the placement has no 4 x 4 matrix.
bool make_instance(
    LevelLoad& load, const PlacedFamily& family, const json::Value& p, int id, Instance& instance
) {
    const ClassModel& cls = family.table.at(id);

    instance.model = cls.model;
    instance.occlusion = placement_occlusion(load, family, p, cls);
    instance.stand_in = cls.box;

    // Mobys pick whether the bake treats them as static scenery.
    if (family.layer == Layer::Mobys) {
        instance.bake_static = moby_bake_static(load, id, p);
    } else if (!family.from_mod) {
        const auto& buildings =
            family.layer == Layer::Ties ? load.dobbo_buildings.ties : load.dobbo_buildings.shrubs;
        const auto index = p["index"].number(-1);
        instance.exclude_from_bake = index >= 0 && index < static_cast<double>(buildings.size())
                                     && buildings[static_cast<std::size_t>(index)];
    }

    // A placement without a 4 x 4 matrix fails the load.
    if (!read_matrix(p["matrix"], instance.matrix)) {
        load.error = std::format(
            "{}: {} placement {} has no 4 x 4 matrix",
            load.placements_file,
            family.key,
            p["index"].number(-1)
        );
        return false;
    }

    // A class with a scale is drawn scaled.
    if (cls.scale != 1.0f) {
        instance.matrix = renderer::multiply(instance.matrix, renderer::scale(cls.scale));
    }

    // A stand-in box takes its class's colour.
    if (cls.box) {
        instance.tint = class_colour(id);
    }

    add_light_colours(load, family.layer, p, instance);

    return true;
}

// Adds what tie placement `p` of class `id` is lit again from when the game moves it; only a
// level's own tie of a relit class with slots has relighting data, others keep an empty entry.
void add_tie_relight(LevelLoad& load, const PlacedFamily& family, int id, const json::Value& p) {
    TieRelight relight;
    const auto relit = load.tie_relight_class.find(id);
    const auto& slots = p["slots"].items();

    // A level's own tie of a relit class with slots keeps its slots before lighting.
    if (relit != load.tie_relight_class.end() && !slots.empty() && !family.from_mod) {
        relight.cls = relit->second;
        relight.first = static_cast<std::uint32_t>(load.out.tie_slots.size());
        relight.count = static_cast<std::uint16_t>(slots.size());
        relight.light_set =
            static_cast<std::uint8_t>(static_cast<int>(p["directional_lights"].number(0)) & 0xF);

        // The tie's slots before lighting.
        for (const json::Value& c : slots) {
            load.out.tie_slots.push_back(static_cast<std::uint32_t>(c.number(0)));
        }
    }

    load.out.tie_relight.push_back(relight);
}

// Adds what shrub placement `p` of class `id` is lit again from; only a level's own shrub of a
// relit class with a base colour has relighting data, others keep an empty entry.
void add_shrub_relight(LevelLoad& load, const PlacedFamily& family, int id, const json::Value& p) {
    LevelData::ShrubRelight relight;
    const auto relit = load.shrub_relight_class.find(id);

    // A level's own shrub of a relit class with a base colour keeps it and its light selection.
    if (relit != load.shrub_relight_class.end() && !family.from_mod
        && p["colour"].items().size() == 3) {
        relight.cls = relit->second;

        // The base colour's three channels.
        for (std::size_t c = 0; c < 3; ++c) {
            relight.colour[c] = static_cast<std::int32_t>(p["colour"].items()[c].number(0));
        }

        relight.select = static_cast<std::int32_t>(p["directional_lights"].number(0));
    }

    load.out.shrub_relight.push_back(relight);
}

// Adds what placement `p` of class `id` keeps beside its instance, after the instance: a shrub's
// billboard, in the game's order only when they are the level's own shrubs, and its draw distance.
void add_draw_data(LevelLoad& load, const PlacedFamily& family, int id, const json::Value& p) {
    const Layer layer = family.layer;

    // In the game's order only when they are the level's own shrubs.
    if (layer == Layer::Shrubs && !family.from_mod) {
        const auto billboard = load.billboard_models.find(id);

        load.out.shrub_billboards.push_back(
            billboard != load.billboard_models.end() ? static_cast<int>(billboard->second) : -1
        );
    }

    const bool known_caps = load.manifest["game"].string() == "rac1";

    // Draw distances are kept when the game's caps are known (Ratchet & Clank's,
    // renderer/world/draw_data.h) and every shrub class has its fade.
    if (known_caps && (layer == Layer::Ties || (layer == Layer::Shrubs && load.fades_known))) {
        load.out.draw_distances[static_cast<std::size_t>(layer)].push_back(
            game_draw_distance(layer, p["draw_distance"], load.billboard_fades[id])
        );
    }
}

// Places placement `p` of `family` as one instance of its class's model, with its lighting and
// draw data. A placement of a class the level does not have is logged and left out. False, with
// the error set, when it has no 4 x 4 matrix.
bool place(LevelLoad& load, const PlacedFamily& family, const json::Value& p) {
    const int id = static_cast<int>(p["class"].number(-1));

    // A placement's class has to be one the level has.
    if (!family.table.contains(id)) {
        // A placement of a class the level does not have; the editor refuses those, so a
        // hand-edited file.
        log::warn("{} placement {} has unknown class {}", family.key, p["index"].number(-1), id);
        return true;
    }

    Instance instance;

    // A placement without a matrix fails the load.
    if (!make_instance(load, family, p, id, instance)) {
        return false;
    }

    // What the tie is lit again from when the game moves it (its own placements only).
    if (family.layer == Layer::Ties && !load.tie_relight_class.empty()) {
        add_tie_relight(load, family, id, p);
    }

    // What the shrub is lit again from (its own placements only).
    if (family.layer == Layer::Shrubs && !load.shrub_relight_class.empty()) {
        add_shrub_relight(load, family, id, p);
    }

    // The draw distance exceptions go by a tie's class (GameProfile::game_distance_ties).
    if (family.layer == Layer::Ties) {
        load.out.tie_classes.push_back(id);
    }

    load.out.instances[static_cast<std::size_t>(family.layer)].push_back(instance);
    add_draw_data(load, family, id, p);

    return true;
}

// Places the instances of each family, from the mod's list when it has one. False, with the
// error set, when a placement has no 4 x 4 matrix.
bool place_instances(LevelLoad& load) {
    const std::array<PlacedFamily, 3> families{{
        {"ties", Layer::Ties, load.ties, load.edits["ties"].is_array()},
        {"shrubs", Layer::Shrubs, load.shrubs, load.edits["shrubs"].is_array()},
        {"mobys", Layer::Mobys, load.mobys, load.edits["mobys"].is_array()},
    }};

    // Each family, from the mod's list when it has one.
    for (const PlacedFamily& family : families) {
        const json::Value& list =
            family.from_mod ? load.edits[family.key] : load.placements[family.key];

        // A list from the mod's placements is logged.
        if (family.from_mod) {
            log::info("{} {} from {}", list.items().size(), family.key, load.edited.string());
        }

        // Each placement becomes one instance of its class's model.
        for (const json::Value& p : list.items()) {
            // A placement without a matrix fails the load.
            if (!place(load, family, p)) {
                return false;
            }
        }
    }

    return true;
}

// Reads the bake surfaces of probe-emission.json: explicit bake radiance overrides keyed by the
// base texture's relative path, kept outside generated GLBs so an artistic intensity can be tuned.
// False, with the error set, when a mesh lies outside the level's folder or cannot be read.
bool read_bake_surfaces(LevelLoad& load) {
    // Each surface's mesh.
    for (const auto& surface : load.emission_edits["surfaces"].items()) {
        const fs::path mesh = fs::path(surface["mesh"].string()).lexically_normal();

        // A surface mesh has to lie inside the level's folder.
        if (mesh.empty() || mesh.has_root_path() || *mesh.begin() == "..") {
            load.error = "bake emission surface mesh must be level-relative";
            return false;
        }

        const auto model =
            load_model(override_of(load.dir / mesh, load.out, nullptr), load.out, load.error);

        // A surface mesh that cannot be read fails the load.
        if (!model) {
            return false;
        }

        Instance instance;

        instance.model = *model;
        load.out.bake_surfaces.push_back(instance);
    }

    return true;
}

// The path within the level or mod folder of `material`'s texture, which names its edit in
// probe-emission.json. image_paths use resolved source paths; mods retain the same logical name.
std::string material_texture_path(const LevelLoad& load, const Material& material) {
    const LevelData& out = load.out;

    auto image_path =
        fs::absolute(fs::path(out.image_paths.at(static_cast<std::size_t>(material.image))))
            .lexically_normal();
    const auto mod_relative =
        out.overrides.empty() ? fs::path{} : image_path.lexically_relative(out.overrides);
    const auto root = !mod_relative.empty() && *mod_relative.begin() != ".."
                          ? out.overrides
                          : fs::absolute(load.dir).lexically_normal();

    return image_path.lexically_relative(root).generic_string();
}

// Applies the intensities of emission edit `edit` to `material`: the runtime intensity, which
// scales the texture's colour and supplies the default bake radiance, the bake's own, and whether
// the colour texture glows. False, with the error set, when one is not valid.
bool apply_emission_intensities(LevelLoad& load, Material& material, const json::Value& edit) {
    // Reject the retired ambiguous key rather than silently losing an authored light.
    if (!edit["intensity"].is_null()) {
        load.error = "rename emission intensity to runtime_intensity in probe-emission.json";
        return false;
    }

    // Runtime intensity scales the texture's colour and supplies the default bake radiance.
    if (!edit["runtime_intensity"].is_null()) {
        const float runtime_intensity = static_cast<float>(edit["runtime_intensity"].number(-1));

        // Invalid intensities cannot define emission in either runtime or the bake.
        if (!std::isfinite(runtime_intensity) || runtime_intensity < 0) {
            load.error = "invalid runtime_intensity in probe-emission.json";
            return false;
        }

        material.emission.fill(runtime_intensity);
        material.emission_image = edit["use_base_texture"].boolean(true) ? material.image : -1;
    }

    // A bake override controls transport independently of the visible material's glow.
    if (!edit["bake_intensity"].is_null()) {
        const float intensity = static_cast<float>(edit["bake_intensity"].number(-1));

        // Reject invalid overrides instead of producing negative or non-finite radiance.
        if (!std::isfinite(intensity) || intensity < 0) {
            load.error = "invalid bake_intensity in probe-emission.json";
            return false;
        }

        material.bake_intensity = intensity;
        material.emission_image = edit["use_base_texture"].boolean(true) ? material.image : -1;
    }

    // use_base_texture by itself picks whether the colour texture glows.
    if (!edit["use_base_texture"].is_null()) {
        material.emission_image = edit["use_base_texture"].boolean() ? material.image : -1;
    }

    return true;
}

// Applies emission edit `edit`'s own emission texture, when it gives one, to `material`. False,
// with the error set, when it lies outside the level's folder or cannot be read.
bool apply_emission_texture(LevelLoad& load, Material& material, const json::Value& edit) {
    // Without a texture of its own the material keeps its emission image.
    if (edit["texture"].is_null()) {
        return true;
    }

    const fs::path texture = fs::path(edit["texture"].string()).lexically_normal();

    // A path outside the level's folder fails the load.
    if (texture.empty() || texture.has_root_path() || *texture.begin() == "..") {
        load.error = "emission texture must be level-relative";
        return false;
    }

    material.emission_image = image_index(load.dir / texture, load.out);

    // A texture that cannot be read fails the load.
    if (material.emission_image < 0) {
        load.error = "missing emission texture in probe-emission.json";
        return false;
    }

    return true;
}

// Applies emission edit `edit`'s shading to `material`: the contrast, the vertex colour, whether
// the bake averages the emission, and the diffuse scale. False, with the error set, when one is
// not valid.
bool apply_emission_shading(LevelLoad& load, Material& material, const json::Value& edit) {
    material.emission_contrast =
        edit["contrast"].is_null() ? 1.f : static_cast<float>(edit["contrast"].number(-1));

    // The contrast has to lie from 1 to 4.
    if (!std::isfinite(material.emission_contrast) || material.emission_contrast < 1
        || material.emission_contrast > 4) {
        load.error = "emission contrast must be between one and four";
        return false;
    }

    material.emission_vertex_colour =
        edit["vertex_colour"].boolean(material.emission_vertex_colour);
    const auto& average = edit["average_for_bake"];

    // average_for_bake, when given, is a boolean; anything else fails the load.
    if (!average.is_null() && average.type() != json::Value::Type::Bool) {
        load.error = "average_for_bake requires a boolean in probe-emission.json";
        return false;
    }

    // A boolean given sets whether the bake averages the emission.
    if (!average.is_null()) {
        material.average_emission_for_bake = average.boolean();
    }

    material.diffuse_scale =
        static_cast<float>(edit["diffuse_scale"].number(material.diffuse_scale));

    // The diffuse scale has to lie from 0 to 1.
    if (!std::isfinite(material.diffuse_scale) || material.diffuse_scale < 0
        || material.diffuse_scale > 1) {
        load.error = "diffuse_scale must be between zero and one";
        return false;
    }

    return true;
}

// Gives each textured material its emission edit from probe-emission.json, by its texture's path
// within the level or mod folder. False, with the error set, when an edit is not valid.
bool apply_emission_edits(LevelLoad& load) {
    // Each material with a texture.
    for (auto& material : load.out.materials) {
        // A material without a texture has no path.
        if (material.image < 0) {
            continue;
        }

        const auto& edit = load.emission_edits[material_texture_path(load, material)];

        // A preserve_authored_lighting flag by itself is ignored: it must not turn an ordinary
        // surface into an emitter.
        const bool legacy_only =
            edit.members().size() == 1 && !edit["preserve_authored_lighting"].is_null();

        // Only textures probe-emission.json names are changed; a file that sets only that flag
        // leaves the material as it is.
        if (!edit.is_object() || legacy_only) {
            continue;
        }

        // An edit that is not valid fails the load.
        if (!apply_emission_intensities(load, material, edit)
            || !apply_emission_texture(load, material, edit)
            || !apply_emission_shading(load, material, edit)) {
            return false;
        }
    }

    return true;
}

// Grows `out`'s bounds by the eight corners of `instance`'s model's box, placed; a model with
// nothing to draw has no box.
void grow_by_instance(LevelData& out, const Instance& instance) {
    const Model& m = out.models[instance.model];

    // A model with nothing to draw has no box.
    if (m.primitives.empty()) {
        return;
    }

    // Grow the bounds by the eight corners of the model's box, placed.
    for (int corner = 0; corner < 8; ++corner) {
        const Vec3 p{
            (corner & 1) != 0 ? m.max[0] : m.min[0],
            (corner & 2) != 0 ? m.max[1] : m.min[1],
            (corner & 4) != 0 ? m.max[2] : m.min[2]
        };
        grow(out.bounds_min, out.bounds_max, renderer::transform_point(instance.matrix, p));
    }
}

// Sets the bounds of everything but the sky, in game axes; zero when nothing is placed.
void level_bounds(LevelData& out) {
    constexpr float kHuge = 3.0e38f;

    out.bounds_min = {kHuge, kHuge, kHuge};
    out.bounds_max = {-kHuge, -kHuge, -kHuge};

    // Every layer from the terrain on adds its instances' boxes.
    for (std::size_t layer = static_cast<std::size_t>(Layer::Terrain); layer < kLayerCount;
         ++layer) {
        // Each instance of the layer.
        for (const Instance& instance : out.instances[layer]) {
            grow_by_instance(out, instance);
        }
    }

    // Nothing placed leaves the bounds at zero.
    if (out.bounds_min[0] > out.bounds_max[0]) {
        out.bounds_min = out.bounds_max = Vec3{};
    }
}

// Reads a texture the game swaps in place (manifest entry `entry`, its pictures under `pictures`)
// into `swapped`: the image its faces use and every one it can be, which the window binds in its
// place (LevelScene::set_variants).
void read_swapped_texture(
    LevelLoad& load, const std::string& entry, const std::string& pictures, SwappedTexture& swapped
) {
    const json::Value& swap = load.manifest[entry];

    // Only a level whose classes wear the texture has the entry.
    if (!swap.is_object() || !swap["texture"].is_string()) {
        return;
    }

    LevelData& out = load.out;
    const auto& images = out.image_paths;

    const std::string used = override_of(load.dir / swap["texture"].string(), out, nullptr)
                                 .lexically_normal()
                                 .generic_string();

    // Only a texture some face uses can be swapped.
    if (std::find(images.begin(), images.end(), used) == images.end()) {
        return;
    }

    swapped.image = image_index(load.dir / swap["texture"].string(), out);

    // Each picture, by the game's number; -1 for an entry that is not a file name.
    for (const json::Value& picture : swap[pictures].items()) {
        swapped.images.push_back(
            picture.is_string() ? image_index(load.dir / picture.string(), out) : -1
        );
    }
}

// Reads the moby classes' other palettes (Up Your Arsenal, manifest "moby_palettes"; extractor/
// moby_class.py, class_palettes): the game uploads one of a class's palettes over its textures'
// CLUTs for a moby that picks it (+0x7E), as the multiplayer troopers pick their team's. Each
// listed class's model is copied with that palette's images in place of its own, sharing its
// geometry and keeping its name (so the material rules and light catalogues still find it), for
// LevelData::palette_models.
void read_moby_palettes(LevelLoad& load) {
    LevelData& out = load.out;

    // One entry per class and palette.
    for (const json::Value& entry : load.manifest["moby_palettes"].items()) {
        const double palette = entry["palette"].number(-1);

        // Palette 0 is the class's own textures; a malformed number has no copy.
        if (!(palette >= 1 && palette < 16)) {
            continue;
        }

        // The images to swap: each texture's, read as the models' materials read it, for its
        // picture with this palette.
        std::map<int, int> swaps;

        for (const auto& [from, to] : entry["textures"].members()) {
            const int own = to.is_string() ? image_index(load.dir / from, out) : -1;
            const int other = own >= 0 ? image_index(load.dir / to.string(), out) : -1;

            // A texture no face uses, or a palette's picture that cannot be read, is left alone.
            if (own >= 0 && other >= 0) {
                swaps[own] = other;
            }
        }

        // Nothing to swap: the copy would be the class's own model.
        if (swaps.empty()) {
            continue;
        }

        // The class and its bangles, each the class's own model or a mod's in its place.
        for (const json::Value& item : entry["classes"].items()) {
            if (!loaded_class(load, item)) {
                continue;
            }

            const ClassModel cls = load.mobys.at(static_cast<int>(item.number(-1)));
            const auto key = std::make_pair(cls.model, static_cast<int>(palette));

            // The stand-in box has no textures; a model copied before is shared.
            if (cls.box || cls.model >= out.models.size() || out.palette_models.contains(key)) {
                continue;
            }

            Model copy = out.models[cls.model];
            bool swapped = false;

            // Each draw whose material wears a swapped image takes an equal material with the
            // palette's image.
            for (Primitive& primitive : copy.primitives) {
                Material material = out.materials[static_cast<std::size_t>(primitive.material)];
                const auto swap = swaps.find(material.image);

                if (swap == swaps.end()) {
                    continue;
                }

                material.image = swap->second;
                int found = find_material(out, material);

                if (found < 0) {
                    out.materials.push_back(material);
                    found = static_cast<int>(out.materials.size() - 1);
                }

                primitive.material = found;
                swapped = true;
            }

            // A model none of whose draws wears the textures (a mod's mesh) keeps its own.
            if (swapped) {
                out.models.push_back(std::move(copy));
                out.palette_models[key] = static_cast<std::uint32_t>(out.models.size() - 1);
            }
        }
    }
}

// Reads the level's sky, terrain, classes, placements and their edits, in that order. False, with
// the error set, at the first that cannot be read.
bool read_level_parts(LevelLoad& load) {
    read_light_sets(load.manifest, load.out);

    // The sky, the terrain, then the classes: the manifest's, the mods', the imported ones.
    if (!read_sky(load) || !read_terrain(load) || !read_classes(load) || !read_mod_classes(load)) {
        return false;
    }

    import_classes(load);

    // Every moby class's model and whether it is the box, for live mobys.
    for (const auto& [id, cls] : load.mobys) {
        load.out.moby_classes[id] = {cls.model, cls.box};
    }

    // Their models in their other palettes.
    read_moby_palettes(load);

    // The emission edits, the placements, the mod's spinning scenery, the instances, then the bake
    // surfaces and the materials' emission.
    return read_emission_edits(load) && read_placements(load) && read_animated(load)
           && place_instances(load) && read_bake_surfaces(load) && apply_emission_edits(load);
}

// Older exports can add authored sprites without replacing the original baked-scene assets.
void load_optional_shrub_billboards(LevelData& level) {
    const auto& shrubs = level.instances[static_cast<std::size_t>(Layer::Shrubs)];
    if (level.overridden_models || !level.mod_roots.empty()
        || level.shrub_billboards.size() != shrubs.size()) {
        return;
    }
    json::Value data;
    std::string error;
    if (!json::parse_file((level.dir / "shrub-lods.lod").string(), data, error)
        || data["version"].number() != 1) {
        return;
    }
    std::map<std::uint32_t, int> loaded;
    for (std::size_t i = 0; i < shrubs.size(); ++i) {
        const auto model = shrubs[i].model;
        if (level.shrub_billboards[i] >= 0 || model >= level.models.size()) {
            continue;
        }
        auto [entry, inserted] = loaded.try_emplace(model, -1);
        if (inserted) {
            const auto name = level.models[model].name;
            const auto& record = data["models"][name];
            if (name.starts_with("shrub_") && name.ends_with(".glb")
                && record["billboard_hash"].is_string()
                && lod_source_matches(level.dir / "shrubs" / name, record["hash"].string())) {
                const auto asset = "billboard_" + name.substr(6, name.size() - 10) + ".lod";
                const auto mesh = level.dir / "shrubs" / asset;
                if (lod_source_matches(mesh, record["billboard_hash"].string())
                    && lod_source_matches(
                        level.dir / "textures" / asset, record["texture_hash"].string()
                    )) {
                    if (const auto billboard = load_model(mesh, level, error)) {
                        entry->second = static_cast<int>(*billboard);
                    }
                }
            }
        }
        level.shrub_billboards[i] = entry->second;
    }
    const auto count =
        std::ranges::count_if(loaded, [](const auto& entry) { return entry.second >= 0; });
    if (count) {
        log::info("shrub LODs: {} authored billboard meshes", count);
    }
}

// Finishes the level once its parts are read: the bounds, the swapped textures, the logs, the PVS
// grid dropped after edits, then the caller's geometry (`prepare_geometry`, when given), the chrome
// and the material overrides, and the pack's HUD and effect pictures.
void finish_level(LevelLoad& load, void (*prepare_geometry)(LevelData&)) {
    LevelData& out = load.out;

    level_bounds(out);
    read_swapped_texture(load, "ship_paints", "paints", out.swapped_textures[kShipPaintSwap]);
    read_swapped_texture(load, "clank_skins", "skins", out.swapped_textures[kClankSkinSwap]);

    // Log how much a mod replaced, when it replaced anything.
    if (out.overridden_models > 0 || out.overridden_images > 0) {
        log::info(
            "level {}: {} meshes and {} textures from {}",
            out.level,
            out.overridden_models,
            out.overridden_images,
            out.overrides.string()
        );
    }

    // Authored visibility is not valid after arbitrary geometry/placement edits.
    if (out.overridden_models || load.edits["ties"].is_array() || load.edits["mobys"].is_array()
        || !out.spins.empty()) {
        out.pvs.grid.clear();
    }

    log::info(
        "level {}: baked PVS {} ({} bytes)",
        out.level,
        out.pvs.grid.empty() ? "unavailable" : "loaded",
        out.pvs.grid.size()
    );

    // The caller's runtime geometry goes in before the material overrides resolve.
    if (prepare_geometry) {
        prepare_geometry(out);
    }

    prepare_chrome_geometry(out);
    prepare_material_overrides(out);
    // The packs' HUD and effect pictures, read now behind the loading screen, not while playing.
    renderer::texture_pack::preload();
    renderer::pcsx2_pack::preload();
}

}  // namespace

bool load_level(
    const fs::path& dir, LevelData& out, std::string& error, const LevelLoadOptions& options
) {
    const profiling::Zone trace("Load level assets");

    // The pack's pictures read ahead for this level and not used are freed, whatever the outcome.
    const DropPictures drop_pictures;

    read_pack_pictures_ahead(dir);
    start_level(out, dir, options.edited, options.mod_roots);
    out.original_texture_cache = options.original_texture_cache;
    LevelLoad load(dir, options.edited, out, error);

    // A level without a readable manifest fails to load.
    if (!json::parse_file((dir / "manifest.json").string(), load.manifest, error)) {
        return false;
    }

    out.game = load.manifest["game"].string();
    out.atmosphere = read_atmosphere(override_of(dir / "atmosphere.json", out, nullptr));
    read_lighting(dir, out);

    // Only the manifest formats this build reads are loaded; any other is an error that says why.
    if (!format_read(static_cast<int>(load.manifest["format"].number(-1)), dir, error)) {
        return false;
    }

    out.level = static_cast<int>(load.manifest["level"].number(-1));
    read_gravity_centre(dir, out);
    read_environment_transitions(dir, out, load.manifest["version"].string());
    if (options.exclude_destructible_scenery && !read_destructible_scenery(load)) {
        return false;
    }

    read_pvs(load);

    // A part that cannot be read fails the load.
    if (!read_level_parts(load)) {
        return false;
    }

    if (options.render_lods) {
        load_optional_shrub_billboards(out);
    }
    finish_level(load, options.prepare_geometry);
    if (options.render_lods) {
        load_moby_lods(out);
    }

    return true;
}

}  // namespace openrac::scene
