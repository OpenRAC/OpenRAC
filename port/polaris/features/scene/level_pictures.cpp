// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The pictures of a level's materials: read from its files or the player's texture packs, ahead of
// the level where they can be, and the materials made of them.

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cgltf.h>
#include <cmath>
#include <cstring>
#include <fstream>
#include <stb_image.h>
#include <stdexcept>
#include <thread>
#include <vector>

#include "common/joining_thread.h"
#include "common/json.h"
#include "common/log.h"
#include "materials/catalog.h"
#include "polaris/assets/textures/original_texture_cache.h"
#include "polaris/assets/textures/pcsx2_pack.h"
#include "polaris/assets/textures/texture_pack.h"
#include "polaris/features/scene/level.h"
#include "polaris/features/scene/level_load.h"
#include "polaris/features/scene/level_read_ahead.h"
#include "polaris/features/scene/material_overrides.h"

namespace openrac::scene {

namespace fs = std::filesystem;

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

namespace {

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
    if (png.row_bytes == 0 || offset + size > png.row_bytes + 65'536) {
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
    std::string error;
    const auto image = read_picture(path.string(), error);

    // A texture that cannot be read has no pack name.
    if (!image) {
        return {};
    }

    return {renderer::texture_pack::image_hash(*image), image->width, image->height};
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

// Looks `files` up in the packs on several threads: in the own pack when `own`, returning their
// names there (a hash of 0 for one it does not name), and in the PCSX2 pack when `pcsx2`, holding
// its pictures in the pack's cache.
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

}  // namespace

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

namespace {

// Reads the texture at `key` into `image` as RGBA, or takes it when it was read ahead; false,
// logged, when it cannot be read.
bool read_texels(const std::string& key, const LevelData& level, renderer::Rgba8Image& image) {
    std::optional<renderer::Rgba8Image> read;

    // Another thread may have read it already.
    if (level.read_ahead) {
        read = level.read_ahead->take_picture(key);
    }

    // Else it is read now.
    if (!read) {
        std::string error;

        read = read_picture(key, error);

        // A missing texture is logged.
        if (!read) {
            log::warn("texture {}: {}", key, error);
            return false;
        }
    }

    image = std::move(*read);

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

}  // namespace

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
    const bool read = read_texels(key, level, image);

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

namespace {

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

}  // namespace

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

void grow(Vec3& low, Vec3& high, const Vec3& p) {
    // Each axis on its own.
    for (int i = 0; i < 3; ++i) {
        low[i] = std::min(low[i], p[i]);
        high[i] = std::max(high[i], p[i]);
    }
}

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

}  // namespace openrac::scene
