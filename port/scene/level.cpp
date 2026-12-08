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

#include "common/joining_thread.h"
#include "common/json.h"
#include "common/log.h"
#include "common/profiler.h"
#include "materials/catalog.h"
#include "renderer/settings/atmosphere_settings.h"
#include "renderer/settings/shadow_settings.h"
#include "renderer/textures/pcsx2_pack.h"
#include "renderer/textures/texture_pack.h"
#include "scene/joint_name.h"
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

    // A texture pack's picture replaces the texels; else a PCSX2 pack may draw one in their place.
    if (renderer::texture_pack::replace(image, {.level = level.level}, &replaced)) {
        identity = materials::texture_identity(original.width, original.height, original.pixels);
    } else if (read) {
        // Only a texture that was read can have a PCSX2 picture.
        picture = pcsx2_picture(key);
    }

    level.image_identities.resize(level.images.size());
    level.image_identities.push_back(std::move(identity));
    level.image_animations.resize(level.images.size());
    level.image_animations.push_back(std::move(replaced.animation));
    level.image_blocks.resize(level.images.size());
    level.image_blocks.push_back(std::move(replaced.blocks));
    // Translucency is the drawn picture's, as when the picture replaced the texels.
    const bool translucent = drawn_translucent(picture, image);

    level.image_pictures.resize(level.images.size());
    level.image_pictures.push_back(std::move(picture));
    level.images.push_back(std::move(image));
    level.translucent_images.push_back(translucent);

    return read ? static_cast<int>(level.images.size() - 1) : -1;
}

// Reads glTF material `source` into `m`: its name, alpha mode, emission and colour, and its
// textures from beside `base` into `level`'s images. Returns the export's extras "opaque".
bool read_material(
    const cgltf_material& source, const fs::path& base, LevelData& level, Material& m
) {
    bool opaque = false;

    m.name = source.name ? source.name : "";
    m.cutout = source.alpha_mode == cgltf_alpha_mode_mask;
    m.metal = source.name != nullptr && std::strncmp(source.name, "metal_", 6) == 0;
    m.blend = source.alpha_mode == cgltf_alpha_mode_blend;

    // The export's extras are JSON; only "opaque" is read.
    if (source.extras.data != nullptr) {
        json::Value extras;
        std::string ignored;

        opaque = json::parse(source.extras.data, extras, ignored) && extras["opaque"].boolean();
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
            && o.clamp_s == m.clamp_s && o.clamp_t == m.clamp_t && o.colour == m.colour
            && o.emission == m.emission && o.emission_image == m.emission_image
            && o.authored_emission == m.authored_emission && o.name == m.name
            && o.source_slot == m.source_slot) {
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

std::optional<std::uint32_t> load_model(
    const fs::path& path, LevelData& level, std::string& error
) {
    const cgltf_options options{};
    cgltf_data* data = nullptr;
    const std::string name = path.string();

    // A file that does not parse fails the load.
    if (cgltf_parse_file(&options, name.c_str(), &data) != cgltf_result_success) {
        error = std::format("cannot read glTF {}", name);
        return std::nullopt;
    }

    // Buffers that cannot be read fail the load.
    if (cgltf_load_buffers(&options, data, name.c_str()) != cgltf_result_success) {
        cgltf_free(data);
        error = std::format("cannot read the buffers of {}", name);
        return std::nullopt;
    }

    // Accessors past their buffers, joints with no matrix: read nothing of a broken file.
    if (cgltf_validate(data) != cgltf_result_success) {
        cgltf_free(data);
        error = std::format("{} is not valid glTF", name);
        return std::nullopt;
    }

    const fs::path base = path.parent_path();
    Model model;

    model.name = path.filename().string();
    constexpr float kHuge = 3.0e38f;

    model.min = {kHuge, kHuge, kHuge};
    model.max = {-kHuge, -kHuge, -kHuge};

    // Every node with a mesh adds its primitives to the model.
    for (cgltf_size n = 0; n < data->nodes_count; ++n) {
        const cgltf_node& node = data->nodes[n];

        // Nodes without a mesh (joints, empties) add nothing.
        if (node.mesh == nullptr) {
            continue;
        }

        // A skinned mesh is stored in its bind pose: its vertices as stored, with their skin.
        Mat4 world = renderer::identity();

        // An unskinned mesh is placed by its node's world transform.
        if (node.skin == nullptr) {
            cgltf_node_transform_world(&node, world.data());
        }

        // The skin's joints as the game numbers them (the exporter names them joint_NNN).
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

        // Each triangle primitive of the mesh becomes one Primitive of the model.
        for (cgltf_size p = 0; p < node.mesh->primitives_count; ++p) {
            const cgltf_primitive& prim = node.mesh->primitives[p];

            // Only triangle lists are drawn.
            if (prim.type != cgltf_primitive_type_triangles) {
                continue;
            }

            const cgltf_accessor* positions = attribute(prim, cgltf_attribute_type_position);

            // A primitive without positions has no vertices to draw.
            if (positions == nullptr) {
                continue;
            }

            const cgltf_accessor* normals = attribute(prim, cgltf_attribute_type_normal);
            const cgltf_accessor* uvs = attribute(prim, cgltf_attribute_type_texcoord);
            const cgltf_accessor* colours = attribute(prim, cgltf_attribute_type_color);
            const cgltf_accessor* light_slots = nullptr;

            // The tie light slots are the export's own attribute, found by name.
            for (cgltf_size a = 0; a < prim.attributes_count; ++a) {
                // The export calls it _LIGHT_SLOT.
                if (prim.attributes[a].name != nullptr
                    && std::strcmp(prim.attributes[a].name, "_LIGHT_SLOT") == 0) {
                    light_slots = prim.attributes[a].data;
                }
            }

            const cgltf_accessor* joints =
                skin_joints.empty() ? nullptr : attribute(prim, cgltf_attribute_type_joints);
            const cgltf_accessor* weights =
                skin_joints.empty() ? nullptr : attribute(prim, cgltf_attribute_type_weights);
            const auto base_vertex = static_cast<std::uint32_t>(level.vertices.size());

            // Copy each vertex into the level's array, placed in model space.
            for (cgltf_size i = 0; i < positions->count; ++i) {
                Vertex v{};
                Vec3 position{};

                cgltf_accessor_read_float(positions, i, position.data(), 3);
                position = renderer::transform_point(world, position);
                std::copy(position.begin(), position.end(), v.position);
                grow(model.min, model.max, position);
                Vec3 normal{0.0f, 0.0f, 1.0f};

                // A vertex without a normal faces +z; a normal is turned by the node's rotation
                // only.
                if (normals != nullptr) {
                    cgltf_accessor_read_float(normals, i, normal.data(), 3);
                    Mat4 rotation = world;

                    rotation[12] = rotation[13] = rotation[14] = 0.0f;
                    normal = renderer::normalize(renderer::transform_point(rotation, normal));
                }

                std::copy(normal.begin(), normal.end(), v.normal);

                // Texture coordinates, when the primitive has them.
                if (uvs != nullptr) {
                    cgltf_accessor_read_float(uvs, i, v.uv, 2);
                }

                v.colour[0] = v.colour[1] = v.colour[2] = v.colour[3] = 1.0f;

                // A vertex colour, RGB or RGBA; white when the primitive has none.
                if (colours != nullptr) {
                    cgltf_accessor_read_float(
                        colours, i, v.colour, colours->type == cgltf_type_vec3 ? 3 : 4
                    );
                }

                v.light_slot = -1.0f;

                // A tie vertex's light slot; -1 when the primitive has none.
                if (light_slots != nullptr) {
                    cgltf_accessor_read_float(light_slots, i, &v.light_slot, 1);
                }

                // A skinned vertex takes its joints and weights.
                if (joints != nullptr && weights != nullptr) {
                    cgltf_uint js[4] = {0, 0, 0, 0};

                    cgltf_accessor_read_uint(joints, i, js, 4);
                    cgltf_accessor_read_float(weights, i, v.weights, 4);

                    // Map each of the four skin joints to the game's joint number.
                    for (int k = 0; k < 4; ++k) {
                        v.joints[k] = js[k] < skin_joints.size() ? skin_joints[js[k]] : 0;

                        // A skin index past the skin's joints has no weight; a weighted one raises
                        // the joint count.
                        if (js[k] >= skin_joints.size()) {
                            v.weights[k] = 0.0f;
                        } else if (v.weights[k] > 0.0f) {
                            model.joints = std::max(model.joints, v.joints[k] + 1);
                        }
                    }
                }

                level.vertices.push_back(v);
            }

            Primitive out;

            out.first_index = static_cast<std::uint32_t>(level.indices.size());

            // Indexed primitives keep their indices, moved past the vertices already in the level.
            if (prim.indices != nullptr) {
                // One index per index of the primitive.
                for (cgltf_size i = 0; i < prim.indices->count; ++i) {
                    level.indices.push_back(
                        base_vertex
                        + static_cast<std::uint32_t>(cgltf_accessor_read_index(prim.indices, i))
                    );
                }
            } else {
                // An unindexed primitive draws its vertices in order.
                // One index per vertex.
                for (cgltf_size i = 0; i < positions->count; ++i) {
                    level.indices.push_back(base_vertex + static_cast<std::uint32_t>(i));
                }
            }

            out.index_count = static_cast<std::uint32_t>(level.indices.size()) - out.first_index;

            // material_index throws on an emission texture the baker cannot sample; that fails the
            // load.
            try {
                out.material = material_index(prim, *data, base, level);
            } catch (const std::runtime_error& failure) {
                error = std::format("{}: {}", name, failure.what());
                cgltf_free(data);
                return std::nullopt;
            }

            // A sky node is named Sky_N, N its shell number.
            if (node.name != nullptr && std::strncmp(node.name, "Sky_", 4) == 0) {
                out.shell = std::atoi(node.name + 4);
            }

            // A terrain node names its fragment and, for a streamed level, its chunk.
            if (node.name != nullptr && std::strncmp(node.name, "Terrain_", 8) == 0) {
                // Terrain_MMM, or Terrain_cN_MMM for a streamed chunk's (OpenRAC Editor's openrac/tools/godot.py
                // chunk_terrain).
                const char* at = node.name + 8;
                long chunk = 0;

                // A 'c' marks a chunk number before the fragment's.
                if (*at == 'c') {
                    // NOLINTNEXTLINE(misc-const-correctness): strtol takes a char**
                    char* after = nullptr;

                    chunk = std::strtol(at + 1, &after, 10);
                    at = after != at + 1 && *after == '_' ? after + 1 : node.name;
                }

                // NOLINTNEXTLINE(misc-const-correctness): strtol takes a char**
                char* end = nullptr;
                const long fragment = std::strtol(at, &end, 10);

                // Only a whole, sane fragment number, and a chunk under 16, are kept.
                if (at != node.name && end != at && *end == 0 && fragment >= 0 && fragment < 1000000
                    && chunk >= 0 && chunk < 16) {
                    out.terrain_fragment = static_cast<int>(fragment);
                    out.terrain_chunk = static_cast<int>(chunk);
                }
            }

            model.primitives.push_back(out);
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

    const cgltf_animation* animation = nullptr;

    // Find the animation named `clip`; the last of that name wins.
    for (cgltf_size i = 0; i < raw->animations_count; ++i) {
        // This animation has the clip's name.
        if (raw->animations[i].name && std::strcmp(raw->animations[i].name, clip) == 0) {
            animation = &raw->animations[i];
        }
    }

    // A file without the clip leaves the model's pose as it was.
    if (!animation) {
        return false;
    }

    float duration = 0;

    // The clip lasts as long as its longest sampler.
    for (cgltf_size i = 0; i < animation->samplers_count; ++i) {
        const auto& sampler = animation->samplers[i];

        // Each sampler needs as many keys as times; cubic splines are not read.
        if (!sampler.input || !sampler.output || sampler.input->count == 0
            || sampler.output->count != sampler.input->count
            || sampler.interpolation == cgltf_interpolation_type_cubic_spline) {
            return false;
        }

        float last = 0;

        // The last key's time has to be a real number.
        if (!cgltf_accessor_read_float(sampler.input, sampler.input->count - 1, &last, 1)
            || !std::isfinite(last)) {
            return false;
        }

        duration = std::max(duration, last);
    }

    // Retail weapon display sequences can be a single authored pose at time zero.
    if (duration < 0 || duration > 30) {
        return false;
    }

    const auto& skin = raw->skins[0];
    std::vector<std::vector<Mat4>> poses;
    const int frames = std::max(1, int(std::ceil(duration * 60)));

    // Sample the clip at each 60 Hz frame.
    for (int frame = 0; frame < frames; ++frame) {
        const float time = float(frame) / 60;

        // Each channel sets one property of one node at this frame's time.
        for (cgltf_size i = 0; i < animation->channels_count; ++i) {
            const auto& channel = animation->channels[i];
            auto* node = channel.target_node;

            // A channel without a node or a sampler is malformed.
            if (!node || !channel.sampler) {
                return false;
            }

            const auto& sampler = *channel.sampler;
            cgltf_size a = 0;
            float ta = 0;
            float tb = 0;

            cgltf_accessor_read_float(sampler.input, 0, &ta, 1);

            // Find the last key at or before `time`; the loop stops at the first later key or the
            // end.
            while (a + 1 < sampler.input->count) {
                cgltf_accessor_read_float(sampler.input, a + 1, &tb, 1);

                // The next key is past `time`, so `a` is the key before it.
                if (tb > time) {
                    break;
                }

                ta = tb;
                ++a;
            }

            const auto b = std::min(a + 1, sampler.input->count - 1);

            cgltf_accessor_read_float(sampler.input, b, &tb, 1);
            const bool rotation = channel.target_path == cgltf_animation_path_type_rotation;
            const int count = rotation ? 4 : 3;
            float from[4]{};
            float to[4]{};
            float value[4]{};

            // Read the values of the keys on either side of `time`.
            if (!cgltf_accessor_read_float(sampler.output, a, from, count)
                || !cgltf_accessor_read_float(sampler.output, b, to, count)) {
                return false;
            }

            const float weight = sampler.interpolation == cgltf_interpolation_type_step || tb <= ta
                                     ? 0
                                     : std::clamp((time - ta) / (tb - ta), 0.0f, 1.0f);
            float dot = 0;

            // The dot product of the two keys, to tell which way round a rotation goes.
            for (int j = 0; j < count; ++j) {
                dot += from[j] * to[j];
            }

            float norm = 0;

            // Blend the two keys, flipping the second rotation so it goes the short way round.
            for (int j = 0; j < count; ++j) {
                value[j] = from[j] * (1 - weight) + to[j] * weight * (rotation && dot < 0 ? -1 : 1);
                norm += value[j] * value[j];
            }

            node->has_matrix = false;

            // A rotation is normalised; a translation or a scale is used as it is.
            if (rotation) {
                // Two opposite keys blended to nothing have no rotation.
                if (norm <= 0) {
                    return false;
                }

                // Store the unit quaternion.
                for (int j = 0; j < 4; ++j) {
                    node->rotation[j] = value[j] / std::sqrt(norm);
                }

                node->has_rotation = true;
            } else if (channel.target_path == cgltf_animation_path_type_translation) {
                // A translation channel.
                std::copy_n(value, 3, node->translation);
                node->has_translation = true;
            } else if (channel.target_path == cgltf_animation_path_type_scale) {
                // A scale channel.
                std::copy_n(value, 3, node->scale);
                node->has_scale = true;
            } else {
                // Weight channels are not read.
                return false;
            }
        }

        std::vector<Mat4> pose(model.bones.size(), renderer::identity());

        // Each skin joint's skinning matrix is its world matrix times its inverse bind.
        for (cgltf_size j = 0; j < skin.joints_count; ++j) {
            const auto number = std::size_t(skin_joint(skin.joints[j], int(j)));

            // A missing joint or one past the bones fails the clip.
            if (!skin.joints[j] || number >= pose.size()) {
                return false;
            }

            Mat4 world{};
            Mat4 inverse = renderer::identity();

            cgltf_node_transform_world(skin.joints[j], world.data());

            // An inverse bind that cannot be read fails the clip; without one it is identity.
            if (skin.inverse_bind_matrices
                && !cgltf_accessor_read_float(skin.inverse_bind_matrices, j, inverse.data(), 16)) {
                return false;
            }

            pose[number] = renderer::multiply(world, inverse);
        }

        poses.push_back(std::move(pose));
    }

    // With the level's geometry, take the bounds of the posed vertices.
    if (geometry) {
        std::vector<std::uint32_t> vertices;

        // Gather the vertices the model's primitives use.
        for (const auto& primitive : model.primitives) {
            // Each index of the primitive.
            for (std::uint32_t i = 0; i < primitive.index_count; ++i) {
                vertices.push_back(geometry->indices[primitive.first_index + i]);
            }
        }

        std::sort(vertices.begin(), vertices.end());
        vertices.erase(std::unique(vertices.begin(), vertices.end()), vertices.end());
        Vec3 low{3.0e38f, 3.0e38f, 3.0e38f};
        Vec3 high{-3.0e38f, -3.0e38f, -3.0e38f};

        // Pose every used vertex in every frame and grow the bounds.
        for (const auto& pose : poses) {
            // Each vertex the model uses.
            for (const auto index : vertices) {
                const auto& vertex = geometry->vertices[index];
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

                grow(low, high, weight > 0 ? skinned : position);
            }
        }

        // A model with no vertices keeps its bind-pose bounds.
        if (!vertices.empty()) {
            model.preview_min = low;
            model.preview_max = high;
            model.preview_bounds = true;
        }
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

bool load_level(
    const fs::path& dir,
    LevelData& out,
    std::string& error,
    const fs::path& edited,
    const std::vector<fs::path>& mod_roots,
    void (*prepare_geometry)(LevelData&)
) {
    const profiling::Zone trace("Load level assets");

    // The pack's pictures read ahead for this level and not used are freed, whatever the outcome.
    const DropPictures drop_pictures;

    read_pack_pictures_ahead(dir);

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

    json::Value manifest;

    // A level without a readable manifest fails to load.
    if (!json::parse_file((dir / "manifest.json").string(), manifest, error)) {
        return false;
    }

    out.game = manifest["game"].string();
    out.atmosphere = read_atmosphere(override_of(dir / "atmosphere.json", out, nullptr));
    const auto lighting_path = override_of(dir / "directional-lighting.json", out, nullptr);
    std::error_code lighting_error;

    // directional-lighting.json, when the level or a mod has one, sets the two lights' defaults.
    if (fs::is_regular_file(lighting_path, lighting_error)) {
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
            out.fill_light = lighting["fill_light"].boolean();
            constexpr std::array kNames{"main", "fill"};

            // The main light, then the fill light.
            for (unsigned i = 0; i < kNames.size(); ++i) {
                // A light that reads keeps its settings; a bad one is logged and keeps the
                // defaults.
                if (auto light = read_directional_light(lighting[kNames[i]])) {
                    out.directional_lights[i] = *light;
                } else {
                    log::warn("{}: invalid {} light defaults", lighting_path.string(), kNames[i]);
                }
            }
        }
    }

    const int format = static_cast<int>(manifest["format"].number(-1));

    // Only the manifest formats this build reads are loaded; any other is an error that says why.
    if (format < kManifestFormat || format > kManifestFormatNewest) {
        // Newer levels than the game: the game is the old part, and reading the levels again
        // would not help.
        error = format > kManifestFormatNewest
                    ? std::format(
                          "{}: manifest format {}, newer than this game "
                          "reads ({}): build the game again",
                          dir.string(),
                          format,
                          kManifestFormatNewest
                      )
                    : std::format(
                          "{}: manifest format {} (this viewer reads {})",
                          dir.string(),
                          format,
                          kManifestFormatNewest
                      );
        return false;
    }

    out.level = static_cast<int>(manifest["level"].number(-1));
    // Optional extension: older exports remain readable and draw conservatively.
    json::Value pvs;
    std::string pvs_error;

    // A rac1 level's PVS grid is read only when pvs.json matches this export's game, version and
    // level.
    if (manifest["game"].string() == "rac1"
        && json::parse_file((dir / "pvs.json").string(), pvs, pvs_error)
        && pvs["format"].number() == 1 && pvs["game"].string() == "rac1"
        && pvs["version"].string() == manifest["version"].string()
        && pvs["level"].number(-1) == out.level && pvs["grid"].string() == "pvs.bin") {
        std::ifstream file(dir / "pvs.bin", std::ios::binary | std::ios::ate);
        const auto size = file.tellg();

        // A grid file that is empty, unreadable or past 64 MiB is left out.
        if (file && size > 0 && size <= std::streamoff{64} * 1024 * 1024) {
            out.pvs.grid.resize(static_cast<std::size_t>(size));
            file.seekg(0);

            // A short read leaves the level without a grid, so everything draws.
            if (!file.read(reinterpret_cast<char*>(out.pvs.grid.data()), size)) {
                out.pvs.grid.clear();
            }
        }
    }

    // Loads the model a manifest entry names (or a mod's in its place); empty, with `error` set,
    // when it cannot be read.
    auto model_at = [&](const json::Value& file) -> std::optional<std::uint32_t> {
        // An entry that is not a file name names no model.
        if (!file.is_string()) {
            return std::nullopt;
        }

        return load_model(
            override_of(dir / file.string(), out, &out.overridden_models), out, error
        );
    };

    // The light sets: per set four vectors (two colours, two directions) of four numbers.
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

    const json::Value& sky = manifest["sky"];

    // The sky: its panorama, its background colour and its shells' mesh.
    if (sky.is_object()) {
        // The editor's sky panorama, when the export has one.
        if (sky["panorama"].is_string()) {
            const auto path =
                override_of(dir / sky["panorama"].string(), out, &out.overridden_images);
            int width = 0;
            int height = 0;
            int channels = 0;

            // A panorama that cannot be read is logged and counted as missing.
            if (auto* pixels = stbi_load(path.string().c_str(), &width, &height, &channels, 4)) {
                out.sky_panorama = renderer::Rgba8Image(width, height);
                std::copy_n(
                    pixels, out.sky_panorama.pixels.size(), out.sky_panorama.pixels.begin()
                );
                stbi_image_free(pixels);
            } else {
                ++out.missing_images;
                log::warn("sky panorama {}: {}", path.string(), stbi_failure_reason());
            }
        }

        // The background colour, from RGB bytes.
        for (std::size_t i = 0; i < 3; ++i) {
            out.background[i] = static_cast<float>(sky["background"][i].number()) / 255.0f;
        }

        // The sky shells' mesh, when the level has one.
        if (sky["mesh"].is_string()) {
            auto model = model_at(sky["mesh"]);

            // A sky mesh that cannot be read fails the load.
            if (!model) {
                return false;
            }

            out.instances[static_cast<std::size_t>(Layer::Sky)].push_back(
                {*model, renderer::identity(), {1, 1, 1, 1}}
            );
        }
    }

    // The terrain is one model, with one primitive per fragment.
    if (manifest["terrain"].is_string()) {
        auto model = model_at(manifest["terrain"]);

        // A terrain that cannot be read fails the load.
        if (!model) {
            return false;
        }

        // Each terrain fragment takes its visibility word from pvs.json; others stay always
        // visible.
        for (auto& primitive : out.models[*model].primitives) {
            // Only primitives with a fragment number have a word.
            if (primitive.terrain_fragment >= 0) {
                primitive.occlusion = static_cast<std::uint16_t>(
                    pvs["terrain"][static_cast<std::size_t>(primitive.terrain_fragment)].number(
                        Pvs::kAlways
                    )
                );
            }
        }

        out.instances[static_cast<std::size_t>(Layer::Terrain)].push_back(
            {*model, renderer::identity(), {1, 1, 1, 1}}
        );
    }

    // Classes: one model each.
    struct ClassModel {
        std::uint32_t model;
        float scale;
        bool box;
    };

    std::map<int, ClassModel> ties;
    // The tie classes' relighting data (format 16), by class: their entry in tie_relight_classes;
    // the shrub classes' normals (format 17): their entry in shrub_relight_classes.
    std::map<int, int> tie_relight_class;
    std::map<int, int> shrub_relight_class;
    std::map<int, ClassModel> shrubs;
    std::map<int, ClassModel> mobys;
    // The shrub classes' billboard fade distances ("billboard_fade", -1 none), when every class
    // has one; and the game's caps, known for Ratchet & Clank's (renderer/world/draw_data.h).
    std::map<int, int> billboard_fades;
    // The shrub classes' billboard sprites (a "billboard" with a "mesh"), by class.
    std::map<int, std::uint32_t> billboard_models;
    bool fades_known = true;
    const bool known_caps = manifest["game"].string() == "rac1";
    const bool vertex_tie_colours = manifest["tie_vertex_colours"].boolean(false);
    std::optional<std::uint32_t> box;
    const json::Value& classes = manifest["classes"];

    const std::pair<const char*, std::map<int, ClassModel>*> families[] =
        {{"tie", &ties}, {"shrub", &shrubs}, {"moby", &mobys}};

    // Load every tie, shrub and moby class the manifest lists.
    for (const auto& [family, table] : families) {
        // Each class of the family, by its class number.
        for (const auto& [key, cls] : classes[family].members()) {
            const int id = std::atoi(key.c_str());
            const auto scale = static_cast<float>(cls["scale"].number(1.0));

            // A shrub class records its billboard's fade distance and loads the billboard's mesh.
            if (table == &shrubs) {
                fades_known = fades_known && cls["billboard_fade"].is_number();
                billboard_fades[id] = static_cast<int>(cls["billboard_fade"].number(-1));

                // A shrub class with a billboard sprite has its own mesh for it.
                if (cls["billboard"]["mesh"].is_string()) {
                    auto model = model_at(cls["billboard"]["mesh"]);

                    // A billboard mesh that cannot be read fails the load.
                    if (!model) {
                        return false;
                    }

                    billboard_models[id] = *model;
                }
            }

            // A shrub class's 24 relighting normals, four numbers each (format 17).
            if (table == &shrubs && cls["relight"]["normals"].items().size() == 96) {
                std::array<std::array<std::int16_t, 4>, 24> normals{};
                const auto& n = cls["relight"]["normals"].items();

                // Unpack the 96 numbers into 24 normals.
                for (std::size_t j = 0; j < 96; ++j) {
                    normals[j / 4][j % 4] = static_cast<std::int16_t>(n[j].number(0));
                }

                shrub_relight_class[id] = static_cast<int>(out.shrub_relight_classes.size());
                out.shrub_relight_classes.push_back(normals);
            }

            // A tie class's relighting data, for Going Commando's ties the game moves.
            if (table == &ties && cls["relight"].is_object()) {
                const json::Value& r = cls["relight"];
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
                tie_relight_class[id] = static_cast<int>(out.tie_relight_classes.size());
                out.tie_relight_classes.push_back(std::move(relight));
            }

            // A class with a mesh loads it; one without is drawn as the stand-in box.
            if (cls["mesh"].is_string()) {
                auto model = model_at(cls["mesh"]);

                // A class mesh that cannot be read fails the load.
                if (!model) {
                    return false;
                }

                (*table)[id] = {*model, scale, false};
            } else {
                // Every class without a mesh shares one box model, added the first time.
                // The first class without a mesh adds the box.
                if (!box) {
                    box = add_box_model(out);
                }

                (*table)[id] = {*box, 1.0f, true};
            }
        }
    }

    // A mod's classes.json (its assets' level_NN, MODS.md section 3) adds classes, or replaces the
    // level's of the same id, in the manifest's "classes" form; its meshes are read from the mod's
    // folder by the same path. The last mod in the list first, so the first wins.
    for (auto root = out.mod_roots.rbegin(); root != out.mod_roots.rend(); ++root) {
        std::error_code ignored;
        const fs::path file = *root / "classes.json";

        // A mod without classes.json adds no classes.
        if (!fs::is_regular_file(file, ignored)) {
            continue;
        }

        json::Value added;

        // A mod's classes.json that does not parse fails the load.
        if (!json::parse_file(file.string(), added, error)) {
            error = std::format("{}: {}", file.string(), error);
            return false;
        }

        // The mod's ties, shrubs and mobys, as in the manifest.
        for (const auto& [family, table] : families) {
            // Each class of the family, by its class number.
            for (const auto& [key, cls] : added[family].members()) {
                // A mod's class has to have a mesh.
                if (!cls["mesh"].is_string()) {
                    error = std::format("{}: {} class {} has no mesh", file.string(), family, key);
                    return false;
                }

                auto model = model_at(cls["mesh"]);

                // A mod's class mesh that cannot be read fails the load.
                if (!model) {
                    return false;
                }

                (*table)[std::atoi(key.c_str())] =
                    {*model, static_cast<float>(cls["scale"].number(1.0)), false};

                // A shrub class records its billboard's fade distance.
                if (table == &shrubs) {
                    billboard_fades[std::atoi(key.c_str())] =
                        static_cast<int>(cls["billboard_fade"].number(-1));
                    fades_known = fades_known && cls["billboard_fade"].is_number();
                }
            }
        }
    }

    // Moby classes the level imports from other levels (the editor's classes.tsv beside the
    // edited placements, "class<TAB>level" lines; rac1/host/foreign_class.c runs them): each
    // class's model as its own level's manifest has it.
    if (!out.overrides.empty()) {
        std::ifstream imported(out.overrides / "classes.tsv");
        std::string line;

        // One line per imported class.
        while (std::getline(imported, line)) {
            int id = -1;
            int from = -1;

            // Skip comments, malformed lines and classes the level already has.
            if (line.empty() || line[0] == '#'
                || std::sscanf(line.c_str(), "%d\t%d", &id, &from) != 2 || id < 0 || from < 0
                || mobys.contains(id)) {
                continue;
            }

            const fs::path other = dir.parent_path() / std::format("level_{:02}", from);

            // A class from this same level is not imported.
            if (other.filename() == dir.filename()) {
                continue;  // its own level's: the runtime leaves it out too (foreign_class.c)
            }

            json::Value other_manifest;
            std::string other_error;

            // A level whose manifest cannot be read is logged and skipped.
            if (!json::parse_file(
                    (other / "manifest.json").string(), other_manifest, other_error
                )) {
                log::warn("imported moby class {}: {}", id, other_error);
                continue;
            }

            const json::Value& cls = other_manifest["classes"]["moby"][std::to_string(id)];

            // A class the other level has no mesh for adds no model.
            if (!cls["mesh"].is_string()) {
                // A class with no data (a controller or trigger) has no model, and says so by its
                // empty blob; any other is worth a warning.
                std::error_code e;
                const auto blob = out.overrides / "classes" / std::format("{}.bin", id);

                // A class whose blob is not empty should have had a model.
                if (fs::file_size(blob, e) != 0 || e) {
                    log::warn("imported moby class {}: level {} has no model of it", id, from);
                }

                continue;
            }

            std::string model_error;
            auto model = load_model(other / cls["mesh"].string(), out, model_error);

            // A mesh that cannot be read is logged and skipped.
            if (!model) {
                log::warn("imported moby class {}: {}", id, model_error);
                continue;
            }

            mobys[id] = {*model, static_cast<float>(cls["scale"].number(1.0)), false};
        }
    }

    // Every moby class's model and whether it is the box, for live mobys.
    for (const auto& [id, cls] : mobys) {
        out.moby_classes[id] = {cls.model, cls.box};
    }

    json::Value emission_edits;
    const auto emission_file = override_of(dir / "probe-emission.json", out, nullptr);

    // probe-emission.json is optional; one that does not parse fails the load.
    if (fs::exists(emission_file)
        && !json::parse_file(emission_file.string(), emission_edits, error)) {
        return false;
    }

    std::vector<int> emission_statics;
    const auto& static_classes = emission_edits["static_mobys"];

    // Source profiles may opt reviewed scenery into the bake, but cannot invent missing classes.
    if (!static_classes.is_null() && !static_classes.is_array()) {
        error = "static_mobys must be an array of loaded class IDs";
        return false;
    }

    // Only reviewed classes present in this export can opt their scenery into transport.
    for (const auto& item : static_classes.items()) {
        const double number = item.number(-1);

        // Reject malformed IDs before converting to the instance class type.
        if (!item.is_number() || !std::isfinite(number) || number < 0
            || number > std::numeric_limits<int>::max() || std::floor(number) != number
            || !mobys.contains(static_cast<int>(number))) {
            error = "invalid loaded class ID in static_mobys";
            return false;
        }

        emission_statics.push_back(static_cast<int>(number));
    }

    const std::string placements_file =
        manifest["placements"].is_string() ? manifest["placements"].string() : "placements.json";
    json::Value placements;

    // A level without readable placements fails to load.
    if (!json::parse_file((dir / placements_file).string(), placements, error)) {
        return false;
    }

    // A mod's placements: the lists it has stand for the level's own.
    json::Value edits;

    // A mod's placements file that does not parse fails the load.
    if (!edited.empty() && fs::exists(edited) && !json::parse_file(edited.string(), edits, error)) {
        return false;
    }

    // Creator-authored spinning scenery lives in the mod folder. The retail manifests and
    // placements do not know about this optional, mod-only stream.
    if (!out.overrides.empty()) {
        const fs::path animation_file = out.overrides / "animated.json";
        std::error_code file_error;

        // animated.json is optional.
        if (fs::is_regular_file(animation_file, file_error)) {
            json::Value animation;

            // An animated.json that does not parse fails the load.
            if (!json::parse_file(animation_file.string(), animation, error)) {
                return false;
            }

            // Only format 1 with an objects array is read.
            if (animation["format"].number(-1) != 1 || !animation["objects"].is_array()) {
                error = "animated.json must use format 1 and contain an objects array";
                return false;
            }

            // The animated layer's instance count has to fit the renderer's int.
            if (animation["objects"].items().size()
                > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
                error = "animated.json exceeds the renderer's signed instance-count limit";
                return false;
            }

            std::map<std::string, std::uint32_t> model_cache;
            const fs::path mod_root = fs::canonical(out.overrides, file_error);

            // The mod folder has to resolve, so the models can be checked to lie inside it.
            if (file_error) {
                error = "cannot resolve the mod folder for animated.json";
                return false;
            }

            // Each object is one animated instance and its spin.
            for (const json::Value& object : animation["objects"].items()) {
                // An entry that is not an object fails the load.
                if (!object.is_object()) {
                    error = "animated.json objects must be objects";
                    return false;
                }

                const std::string& model_uri = object["model"].string();
                const fs::path relative(model_uri);

                // A model path has to be relative and stay inside the mod folder.
                if (model_uri.empty() || relative.is_absolute() || relative.has_root_name()
                    || std::any_of(relative.begin(), relative.end(), [](const fs::path& part) {
                           return part == "..";
                       })) {
                    error = "animated object model must be a relative path inside the mod folder";
                    return false;
                }

                const fs::path model_path = fs::canonical(mod_root / relative, file_error);

                // The model has to be a file that exists.
                if (file_error || !fs::is_regular_file(model_path, file_error)) {
                    error = std::format("animated object model {} is missing", model_uri);
                    return false;
                }

                const fs::path contained = model_path.lexically_relative(mod_root);

                // After links are followed, the model still has to lie inside the mod folder.
                if (contained.empty() || contained.is_absolute()
                    || std::any_of(contained.begin(), contained.end(), [](const fs::path& part) {
                           return part == "..";
                       })) {
                    error = "animated object model resolves outside the mod folder";
                    return false;
                }

                std::uint32_t model_index = 0;
                const std::string cache_key = model_path.string();

                // Objects that name the same file share one model.
                if (const auto found = model_cache.find(cache_key); found != model_cache.end()) {
                    model_index = found->second;
                } else {
                    // A model not loaded yet is loaded and cached.
                    const auto loaded = load_model(model_path, out, error);

                    // A model that cannot be read fails the load.
                    if (!loaded) {
                        return false;
                    }

                    model_index = *loaded;
                    model_cache.emplace(cache_key, model_index);
                }

                const json::Value& matrix = object["matrix"];

                // The placement is 16 numbers.
                if (!matrix.is_array() || matrix.items().size() != 16) {
                    error = "animated object matrix must contain 16 numbers";
                    return false;
                }

                Instance instance;

                instance.model = model_index;

                // Each matrix number has to be finite and within a million.
                for (std::size_t i = 0; i < instance.matrix.size(); ++i) {
                    const json::Value& value = matrix[i];
                    const double number = value.number(std::numeric_limits<double>::quiet_NaN());

                    // A value that is not a sane number fails the load.
                    if (!value.is_number() || !std::isfinite(number) || std::abs(number) > 1.0e6) {
                        error = "animated object matrix contains an invalid value";
                        return false;
                    }

                    instance.matrix[i] = static_cast<float>(number);
                }

                const json::Value& axis = object["spin_axis"];

                // The spin needs an axis of three numbers and a speed.
                if (!axis.is_array() || axis.items().size() != 3
                    || !object["spin_speed"].is_number()) {
                    error = "animated object needs a three-number spin_axis and spin_speed";
                    return false;
                }

                Vec3 spin_axis{};

                // Each axis component has to be a finite number.
                for (std::size_t i = 0; i < spin_axis.size(); ++i) {
                    spin_axis[i] = static_cast<float>(
                        axis[i].number(std::numeric_limits<double>::quiet_NaN())
                    );

                    // A component that is not a finite number fails the load.
                    if (!std::isfinite(spin_axis[i])) {
                        error = "animated object spin_axis contains an invalid value";
                        return false;
                    }
                }

                const float axis_length = renderer::dot(spin_axis, spin_axis);

                // An axis of about zero length has no direction.
                if (!std::isfinite(axis_length) || axis_length < 1.0e-8f) {
                    error = "animated object spin_axis must have non-zero length";
                    return false;
                }

                spin_axis = renderer::normalize(spin_axis);
                Vec3 move_axis{};
                const json::Value& move_axis_json = object["move_axis"];

                // move_axis is optional; when given it is three numbers.
                if (!move_axis_json.is_null()
                    && (!move_axis_json.is_array() || move_axis_json.items().size() != 3)) {
                    error = "animated object move_axis must contain three numbers";
                    return false;
                }

                // Each move axis component has to be a finite number; no move axis is zero.
                for (std::size_t i = 0; i < move_axis.size(); ++i) {
                    move_axis[i] =
                        move_axis_json.is_array()
                            ? static_cast<float>(
                                  move_axis_json[i].number(std::numeric_limits<double>::quiet_NaN())
                              )
                            : 0.0f;

                    // A component that is not a finite number fails the load.
                    if (!std::isfinite(move_axis[i])) {
                        error = "animated object move_axis contains an invalid value";
                        return false;
                    }
                }

                const float move_axis_length = renderer::dot(move_axis, move_axis);

                // The move axis's length has to be finite.
                if (!std::isfinite(move_axis_length)) {
                    error = "animated object move_axis contains an invalid value";
                    return false;
                }

                const double move_distance = object["move_distance"].number(0.0);
                const double move_speed = object["move_speed"].number(1.0);
                const double move_phase = object["move_phase"].number(0.0);

                // The move's distance, speed and phase have to be in range, and a distance needs an
                // axis.
                if (!std::isfinite(move_distance) || std::abs(move_distance) > 1000000.0
                    || !std::isfinite(move_speed) || std::abs(move_speed) > 100.0
                    || !std::isfinite(move_phase) || std::abs(move_phase) > 1000000.0
                    || (move_axis_length < 1.0e-8f && move_distance != 0.0)) {
                    error = "animated object movement values are outside their supported range";
                    return false;
                }

                // A move axis of real length is made a unit vector.
                if (move_axis_length >= 1.0e-8f) {
                    move_axis = renderer::normalize(move_axis);
                }

                const double speed = object["spin_speed"].number();
                const double phase = object["phase"].number(0.0);

                // The spin's speed and phase have to be in range.
                if (!std::isfinite(speed) || std::abs(speed) > 100.0 || !std::isfinite(phase)
                    || std::abs(phase) > 1000000.0) {
                    error = "animated object spin_speed or phase is outside its supported range";
                    return false;
                }

                auto& instances = out.instances[static_cast<std::size_t>(Layer::Animated)];

                out.spins.push_back(
                    {instances.size(),
                     spin_axis,
                     static_cast<float>(speed),
                     static_cast<float>(phase),
                     move_axis,
                     static_cast<float>(move_distance),
                     static_cast<float>(move_speed),
                     static_cast<float>(move_phase)}
                );
                instances.push_back(instance);
            }
        }
    }

    const std::tuple<const char*, Layer, std::map<int, ClassModel>*> groups[] =
        {{"ties", Layer::Ties, &ties},
         {"shrubs", Layer::Shrubs, &shrubs},
         {"mobys", Layer::Mobys, &mobys}};

    // Place the instances of each family, from the mod's list when it has one.
    for (const auto& [key, layer, table] : groups) {
        const json::Value& list = edits[key].is_array() ? edits[key] : placements[key];

        // A list from the mod's placements is logged.
        if (edits[key].is_array()) {
            log::info("{} {} from {}", list.items().size(), key, edited.string());
        }

        // Each placement becomes one instance of its class's model.
        for (const json::Value& p : list.items()) {
            const int id = static_cast<int>(p["class"].number(-1));
            auto cls = table->find(id);

            // A placement's class has to be one the level has.
            if (cls == table->end()) {
                // A placement of a class the level does not have; the editor
                // refuses those, so a hand-edited file.
                log::warn("{} placement {} has unknown class {}", key, p["index"].number(-1), id);
                continue;
            }

            Instance instance;

            instance.model = cls->second.model;

            // A tie of the level's own placements takes its visibility word from pvs.json, by its
            // occlusion index and, where pvs.json lists one, by its placement index.
            if (layer == Layer::Ties && !edits[key].is_array()
                && p["occlusion_index"].is_number()) {
                const auto occlusion_key =
                    std::to_string(static_cast<int>(p["occlusion_index"].number(-1)));
                instance.occlusion =
                    static_cast<std::uint16_t>(pvs["ties"][occlusion_key].number(Pvs::kAlways));
                const auto placement_index = p["index"].number(-1);

                // A per-placement word, when pvs.json has one, comes before the occlusion index's.
                if (placement_index >= 0
                    && placement_index < static_cast<double>(pvs["tie_words"].items().size())) {
                    instance.occlusion = static_cast<std::uint16_t>(
                        pvs["tie_words"][static_cast<std::size_t>(placement_index)].number(
                            Pvs::kAlways
                        )
                    );
                }
            } else if (layer == Layer::Mobys && !edits[key].is_array()
                       && p["fields"]["occlusion"].number(1) == 0
                       && p["fields"]["spawn_id"].is_number() && !cls->second.box) {
                // A moby of the level's own placements whose occlusion field is 0 takes its word
                // by its spawn id.
                const auto occlusion_key =
                    std::to_string(static_cast<int>(p["fields"]["spawn_id"].number(-1)));
                instance.occlusion =
                    static_cast<std::uint16_t>(pvs["mobys"][occlusion_key].number(Pvs::kAlways));
            }

            instance.stand_in = cls->second.box;

            // Mobys pick whether the bake treats them as static scenery.
            if (layer == Layer::Mobys) {
                // Reviewed initial-state scenery. Both classes can break; no
                // characters, crates, traffic, rotating signs or platforms.
                // Classes and level numbers are the same on the PAL and NTSC-U discs.
                const bool metropolis_scenery = manifest["game"].string() == "rac1"
                                                && out.level == 3 && (id == 817 || id == 1827);
                const bool orxon_lamp =
                    manifest["game"].string() == "rac1" && out.level == 10 && id == 1855;
                const auto& selection =
                    manifest["classes"]["moby"][std::to_string(id)]["bake_static"];
                const bool emission_static =
                    std::find(emission_statics.begin(), emission_statics.end(), id)
                    != emission_statics.end();
                instance.bake_static = p["bake_static"].boolean(
                    selection.boolean(metropolis_scenery || orxon_lamp || emission_static)
                );
            }

            // A placement without a 4 x 4 matrix fails the load.
            if (!read_matrix(p["matrix"], instance.matrix)) {
                error = std::format(
                    "{}: {} placement {} has no 4 x 4 matrix",
                    placements_file,
                    key,
                    p["index"].number(-1)
                );
                return false;
            }

            // A class with a scale is drawn scaled.
            if (cls->second.scale != 1.0f) {
                instance.matrix =
                    renderer::multiply(instance.matrix, renderer::scale(cls->second.scale));
            }

            // A stand-in box takes its class's colour.
            if (cls->second.box) {
                instance.tint = class_colour(id);
            }

            const std::size_t lit = p["colours"].items().size();
            // Going Commando's ties carry one colour per vertex of their class (the manifest's
            // tie_vertex_colours); Ratchet & Clank's one per light slot, 64.
            const bool tie_lit = vertex_tie_colours ? lit > 0 : lit == 64;

            // A lit tie or a lit shrub (24 colours) keeps its colours in light_colours.
            if ((layer == Layer::Ties && tie_lit) || (layer == Layer::Shrubs && lit == 24)) {
                instance.lights = static_cast<int>(out.light_colours.size());

                // Each colour of the placement, as RGBA bytes.
                for (const json::Value& c : p["colours"].items()) {
                    out.light_colours.push_back(static_cast<std::uint32_t>(c.number(0)));
                }
            }

            // What the tie is lit again from when the game moves it (its own placements only).
            if (layer == Layer::Ties && !tie_relight_class.empty()) {
                TieRelight relight;
                const auto relit = tie_relight_class.find(id);
                const auto& slots = p["slots"].items();

                // Only a level's own tie of a relit class with slots has relighting data; others
                // keep an empty entry.
                if (relit != tie_relight_class.end() && !slots.empty() && !edits[key].is_array()) {
                    relight.cls = relit->second;
                    relight.first = static_cast<std::uint32_t>(out.tie_slots.size());
                    relight.count = static_cast<std::uint16_t>(slots.size());
                    relight.light_set = static_cast<std::uint8_t>(
                        static_cast<int>(p["directional_lights"].number(0)) & 0xF
                    );

                    // The tie's slots before lighting.
                    for (const json::Value& c : slots) {
                        out.tie_slots.push_back(static_cast<std::uint32_t>(c.number(0)));
                    }
                }

                out.tie_relight.push_back(relight);
            }

            // What the shrub is lit again from (its own placements only).
            if (layer == Layer::Shrubs && !shrub_relight_class.empty()) {
                LevelData::ShrubRelight relight;
                const auto relit = shrub_relight_class.find(id);

                // Only a level's own shrub of a relit class with a base colour has relighting data.
                if (relit != shrub_relight_class.end() && !edits[key].is_array()
                    && p["colour"].items().size() == 3) {
                    relight.cls = relit->second;

                    // The base colour's three channels.
                    for (std::size_t c = 0; c < 3; ++c) {
                        relight.colour[c] =
                            static_cast<std::int32_t>(p["colour"].items()[c].number(0));
                    }

                    relight.select = static_cast<std::int32_t>(p["directional_lights"].number(0));
                }

                out.shrub_relight.push_back(relight);
            }

            out.instances[static_cast<std::size_t>(layer)].push_back(instance);

            // In the game's order only when they are the level's own shrubs.
            if (layer == Layer::Shrubs && !edits[key].is_array()) {
                const auto billboard = billboard_models.find(id);

                out.shrub_billboards.push_back(
                    billboard != billboard_models.end() ? static_cast<int>(billboard->second) : -1
                );
            }

            // Draw distances are kept when the game's caps are known and every shrub class has its
            // fade.
            if (known_caps && (layer == Layer::Ties || (layer == Layer::Shrubs && fades_known))) {
                out.draw_distances[static_cast<std::size_t>(layer)].push_back(
                    game_draw_distance(layer, p["draw_distance"], billboard_fades[id])
                );
            }
        }
    }

    // Explicit bake radiance overrides keyed by the base texture's relative path.
    // This is kept outside generated GLBs so an artistic intensity can be tuned.
    for (const auto& surface : emission_edits["surfaces"].items()) {
        const fs::path mesh = fs::path(surface["mesh"].string()).lexically_normal();

        // A surface mesh has to lie inside the level's folder.
        if (mesh.empty() || mesh.has_root_path() || *mesh.begin() == "..") {
            error = "bake emission surface mesh must be level-relative";
            return false;
        }

        const auto model = load_model(override_of(dir / mesh, out, nullptr), out, error);

        // A surface mesh that cannot be read fails the load.
        if (!model) {
            return false;
        }

        Instance instance;

        instance.model = *model;
        out.bake_surfaces.push_back(instance);
    }

    // Give each textured material its identity: the texture's path within the level or mod folder.
    for (auto& material : out.materials) {
        // A material without a texture has no path.
        if (material.image < 0) {
            continue;
        }

        // image_paths use resolved source paths; mods retain the same logical name.
        auto image_path =
            fs::absolute(fs::path(out.image_paths.at(static_cast<std::size_t>(material.image))))
                .lexically_normal();
        const auto mod_relative =
            out.overrides.empty() ? fs::path{} : image_path.lexically_relative(out.overrides);
        const auto root = !mod_relative.empty() && *mod_relative.begin() != ".."
                              ? out.overrides
                              : fs::absolute(dir).lexically_normal();
        const auto relative = image_path.lexically_relative(root).generic_string();
        const auto& edit = emission_edits[relative];

        // Only textures probe-emission.json names are changed.
        if (!edit.is_object()) {
            continue;
        }

        // A preserve_authored_lighting flag by itself is ignored: it must not turn an ordinary
        // surface into an emitter.
        const bool legacy_only =
            edit.members().size() == 1 && !edit["preserve_authored_lighting"].is_null();

        // A file that sets only that flag leaves the material as it is.
        if (legacy_only) {
            continue;
        }

        // Reject the retired ambiguous key rather than silently losing an authored light.
        if (!edit["intensity"].is_null()) {
            error = "rename emission intensity to runtime_intensity in probe-emission.json";
            return false;
        }

        // Runtime intensity scales the texture's colour and supplies the default bake radiance.
        if (!edit["runtime_intensity"].is_null()) {
            const float runtime_intensity =
                static_cast<float>(edit["runtime_intensity"].number(-1));

            // Invalid intensities cannot define emission in either runtime or the bake.
            if (!std::isfinite(runtime_intensity) || runtime_intensity < 0) {
                error = "invalid runtime_intensity in probe-emission.json";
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
                error = "invalid bake_intensity in probe-emission.json";
                return false;
            }

            material.bake_intensity = intensity;
            material.emission_image = edit["use_base_texture"].boolean(true) ? material.image : -1;
        }

        // use_base_texture by itself picks whether the colour texture glows.
        if (!edit["use_base_texture"].is_null()) {
            material.emission_image = edit["use_base_texture"].boolean() ? material.image : -1;
        }

        // An emission texture of its own, when given, has to lie inside the level's folder and be
        // read.
        if (!edit["texture"].is_null()) {
            const fs::path texture = fs::path(edit["texture"].string()).lexically_normal();

            // A path outside the level's folder fails the load.
            if (texture.empty() || texture.has_root_path() || *texture.begin() == "..") {
                error = "emission texture must be level-relative";
                return false;
            }

            material.emission_image = image_index(dir / texture, out);

            // A texture that cannot be read fails the load.
            if (material.emission_image < 0) {
                error = "missing emission texture in probe-emission.json";
                return false;
            }
        }

        material.emission_contrast =
            edit["contrast"].is_null() ? 1.f : static_cast<float>(edit["contrast"].number(-1));

        // The contrast has to lie from 1 to 4.
        if (!std::isfinite(material.emission_contrast) || material.emission_contrast < 1
            || material.emission_contrast > 4) {
            error = "emission contrast must be between one and four";
            return false;
        }

        material.emission_vertex_colour =
            edit["vertex_colour"].boolean(material.emission_vertex_colour);

        // average_for_bake, when given, is a boolean.
        if (const auto& average = edit["average_for_bake"]; !average.is_null()) {
            // Anything but a boolean fails the load.
            if (average.type() != json::Value::Type::Bool) {
                error = "average_for_bake requires a boolean in probe-emission.json";
                return false;
            }

            material.average_emission_for_bake = average.boolean();
        }

        material.diffuse_scale =
            static_cast<float>(edit["diffuse_scale"].number(material.diffuse_scale));

        // The diffuse scale has to lie from 0 to 1.
        if (!std::isfinite(material.diffuse_scale) || material.diffuse_scale < 0
            || material.diffuse_scale > 1) {
            error = "diffuse_scale must be between zero and one";
            return false;
        }
    }

    // Bounds of everything but the sky, in game axes.
    constexpr float kHuge = 3.0e38f;

    out.bounds_min = {kHuge, kHuge, kHuge};
    out.bounds_max = {-kHuge, -kHuge, -kHuge};

    // Every layer from the terrain on adds its instances' boxes.
    for (std::size_t layer = static_cast<std::size_t>(Layer::Terrain); layer < kLayerCount;
         ++layer) {
        // Each instance of the layer.
        for (const Instance& instance : out.instances[layer]) {
            const Model& m = out.models[instance.model];

            // A model with nothing to draw has no box.
            if (m.primitives.empty()) {
                continue;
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
    }

    // Nothing placed leaves the bounds at zero.
    if (out.bounds_min[0] > out.bounds_max[0]) {
        out.bounds_min = out.bounds_max = Vec3{};
    }

    // A texture the game swaps in place (Going Commando's ship paint jobs): the image its faces
    // use and every one it can be, which the window binds in its place (LevelScene::set_variant).
    const json::Value& paints = manifest["ship_paints"];

    // A level with ship paints reads the image the faces use and each paint.
    if (paints.is_object() && paints["texture"].is_string()) {
        const auto& images = out.image_paths;

        const std::string used = override_of(dir / paints["texture"].string(), out, nullptr)
                                     .lexically_normal()
                                     .generic_string();

        // Only a texture some face uses can be swapped.
        if (std::find(images.begin(), images.end(), used) != images.end()) {
            out.variant_image = image_index(dir / paints["texture"].string(), out);

            // Each paint, by the game's number; -1 for an entry that is not a file name.
            for (const json::Value& paint : paints["paints"].items()) {
                out.variant_images.push_back(
                    paint.is_string() ? image_index(dir / paint.string(), out) : -1
                );
            }
        }
    }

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
    if (out.overridden_models || edits["ties"].is_array() || edits["mobys"].is_array()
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
    // The pack's HUD and effect pictures, read now behind the loading screen, not while playing.
    renderer::texture_pack::preload();

    return true;
}

}  // namespace openrac::scene
