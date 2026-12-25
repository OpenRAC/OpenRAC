// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The interface texture runs' code (interface_run.h): the noting while the game plays, each blob
// kept by its key and hash rather than its bytes, and rebuild(), which converts a noted texture
// again from bytes read off the player's disc.

#include "polaris/assets/textures/interface_run.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>

#include "polaris/assets/textures/texture_pack.h"
#include "polaris/assets/textures/texture_pool.h"

namespace openrac::renderer::interface_run {

namespace {

struct State {
    std::mutex lock;
    std::map<std::uint64_t, Recipe> recipes;
    std::map<std::uint64_t, BlobKey> blobs;
    std::atomic<bool> recording{false};  // start() was called: an interface run
};

State& state() {
    static State s;

    return s;
}

std::uint64_t field(std::uint64_t value, int at) {
    return value << at;
}

// Notes the blob `bytes` (its key, not its bytes); returns its hash.
std::uint64_t keep(State& s, std::span<const std::uint8_t> bytes) {
    const std::uint64_t hash = blob_hash(bytes);

    // Each blob is kept once, however many recipes name it.
    if (!s.blobs.contains(hash)) {
        s.blobs.emplace(hash, blob_key(bytes));
    }

    return hash;
}

Upload shape_of(const ImageUpload& upload, std::uint64_t blob) {
    return Upload{
        upload.dbp, upload.dbw, upload.dpsm, upload.x, upload.y, upload.width, upload.height, blob
    };
}

}  // namespace

std::string_view category_id(Category category) {
    // The ids are the names run files use for each category.
    switch (category) {
        case Category::Font:
            return "font";
        case Category::Interface:
            return "interface";
        case Category::Effects:
            return "effects";
    }

    return "interface";
}

std::optional<Category> parse_category(std::string_view id) {
    // Look the id up among the categories that exist.
    for (const Category category : kCategories) {
        // The first category with this id is the one.
        if (category_id(category) == id) {
            return category;
        }
    }

    return std::nullopt;
}

std::uint64_t encode(const gs::Tex0& t) {
    return field(t.tbp0 & 0x3fff, 0) | field(t.tbw & 0x3f, 14) | field(t.psm & 0x3f, 20)
           | field(t.tw & 0xf, 26) | field(t.th & 0xf, 30) | field(t.tcc ? 1 : 0, 34)
           | field(static_cast<std::uint64_t>(t.tfx) & 3, 35) | field(t.cbp & 0x3fff, 37)
           | field(t.cpsm & 0xf, 51) | field(t.csm ? 1 : 0, 55) | field(t.csa & 0x1f, 56)
           | field(t.cld & 7, 61);
}

std::uint64_t encode(const gs::Texa& t) {
    return field(t.ta0, 0) | field(t.aem ? 1 : 0, 15) | field(t.ta1, 32);
}

BlobKey blob_key(std::span<const std::uint8_t> bytes) {
    BlobKey key;

    key.size = bytes.size();

    // A blob shorter than one window has no anchor or probes; its size alone describes it.
    if (bytes.size() < 8) {
        return key;
    }

    // The first window with the most different bytes: a run of one byte would match everywhere.
    int best = 0;
    const std::size_t last = std::min<std::size_t>(bytes.size() - 8, 4096);

    // Try each window in the first 4 KB and keep the most varied one.
    for (std::size_t at = 0; at <= last; ++at) {
        std::array<std::uint8_t, 8> window{};

        std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(at), 8, window.begin());
        std::sort(window.begin(), window.end());
        const int distinct =
            static_cast<int>(std::unique(window.begin(), window.end()) - window.begin());

        // A window with more different bytes is a better anchor.
        if (distinct > best) {
            best = distinct;
            key.anchor_at = at;

            // Eight different bytes is the most a window can have, so no later one can beat it.
            if (distinct == 8) {
                break;
            }
        }
    }

    std::memcpy(&key.anchor, bytes.data() + key.anchor_at, sizeof key.anchor);

    // Read the probe windows spread over the whole blob.
    for (std::size_t n = 0; n < BlobKey::kProbes; ++n) {
        std::memcpy(&key.probes[n], bytes.data() + probe_at(bytes.size(), n), sizeof key.probes[n]);
    }

    return key;
}

std::uint64_t blob_hash(std::span<const std::uint8_t> bytes) {
    // The size first, so that two blobs of which one starts the other differ.
    const std::uint64_t size = bytes.size();

    return hash_bytes(bytes.data(), bytes.size()) ^ (size * 0x9E3779B97F4A7C15ull);
}

void start() {
    state();  // made before any atexit handler is registered, so it outlives them
    state().recording = true;
}

bool recording() {
    return state().recording.load(std::memory_order_relaxed);
}

std::uint64_t note_pool(
    const Rgba8Image& image,
    const gs::Tex0& tex0,
    const gs::Texa& texa,
    std::span<const PoolUpload> uploads,
    const ImageUpload* clut
) {
    // Nothing is noted outside a recording run, nor for a conversion that made no picture.
    if (!recording() || image.pixels.empty()) {
        return 0;
    }

    const std::uint64_t name = texture_pack::image_hash(image);
    State& s = state();
    const std::lock_guard guard(s.lock);

    // A texture already noted keeps its first recipe.
    if (s.recipes.contains(name)) {
        return name;
    }

    Recipe recipe;

    recipe.name = name;
    recipe.category = Category::Interface;
    recipe.kind = Kind::Pool;
    recipe.tex0 = encode(tex0);
    recipe.tbp = tex0.tbp0 > 0x3fff ? tex0.tbp0 : 0;
    recipe.texa = encode(texa);

    // The CLUT first: the texture and anything it reaches over come after it, so that where they
    // overlap they are what the conversion read, as in the game.
    if (clut != nullptr) {
        recipe.uploads.push_back(shape_of(*clut, keep(s, clut->data)));
    }

    std::vector<PoolUpload> ordered(uploads.begin(), uploads.end());

    std::stable_sort(ordered.begin(), ordered.end(), [](const PoolUpload& a, const PoolUpload& b) {
        return a.sequence < b.sequence;
    });

    // Note the texture's uploads in the order the game sent them.
    for (const PoolUpload& u : ordered) {
        // An entry with no upload has no bytes to note.
        if (u.upload == nullptr) {
            continue;
        }

        const Upload shape = shape_of(*u.upload, keep(s, u.upload->data));

        const bool again =
            std::any_of(recipe.uploads.begin(), recipe.uploads.end(), [&](const Upload& had) {
                return had.dbp == shape.dbp && had.blob == shape.blob && had.x == shape.x
                       && had.y == shape.y;
            });

        // The same bytes sent to the same place twice are noted once.
        if (!again) {
            recipe.uploads.push_back(shape);
        }
    }

    s.recipes.emplace(name, std::move(recipe));

    return name;
}

// NOLINTNEXTLINE(readability-function-size): public API with six inputs, kept for its callers
void note_indexed8(
    const Rgba8Image& image,
    std::span<const std::uint8_t> indices,
    std::span<const std::uint8_t> palette,
    int width,
    int height,
    const gs::Texa& texa,
    Category category
) {
    // Nothing is noted outside a recording run, nor for a conversion that made no picture.
    if (!recording() || image.pixels.empty()) {
        return;
    }

    const std::uint64_t name = texture_pack::image_hash(image);
    State& s = state();
    const std::lock_guard guard(s.lock);

    // A texture already noted keeps its first recipe.
    if (s.recipes.contains(name)) {
        return;
    }

    Recipe recipe;

    recipe.name = name;
    recipe.category = category;
    recipe.kind = Kind::Indexed8;
    recipe.texa = encode(texa);
    recipe.indices = keep(
        s,
        indices.subspan(
            0, std::min<std::size_t>(indices.size(), static_cast<std::size_t>(width) * height)
        )
    );
    recipe.palette = keep(s, palette);
    recipe.width = width;
    recipe.height = height;
    s.recipes.emplace(name, std::move(recipe));
}

void mark_font(std::uint64_t name) {
    // Nothing is marked outside a recording run, nor for a texture that has no name.
    if (!recording() || name == 0) {
        return;
    }

    State& s = state();
    const std::lock_guard guard(s.lock);

    // Only a texture already noted as the interface's becomes a font (a pool texture, or a 2D
    // layer's image); an effect keeps its category.
    if (auto found = s.recipes.find(name);
        found != s.recipes.end()
        && (found->second.kind == Kind::Pool || found->second.category == Category::Interface)) {
        found->second.category = Category::Font;
    }
}

Noted take() {
    State& s = state();
    const std::lock_guard guard(s.lock);
    Noted out;

    out.recipes = std::move(s.recipes);
    out.blobs = std::move(s.blobs);
    s.recipes.clear();
    s.blobs.clear();

    return out;
}

namespace {

// An 8-bit texture rebuilt from its indices and palette alone, without a pool.
std::optional<Rgba8Image> rebuild_indexed8(
    const Recipe& recipe, const BlobSource& blobs, const gs::Texa& texa
) {
    const std::vector<std::uint8_t>* indices = blobs(recipe.indices);
    const std::vector<std::uint8_t>* palette = blobs(recipe.palette);

    // Missing blobs, a size out of range or too few bytes for the size make no picture.
    if (indices == nullptr || palette == nullptr || recipe.width <= 0 || recipe.height <= 0
        || recipe.width > kMaxTextureSide || recipe.height > kMaxTextureSide
        || indices->size()
               < static_cast<std::size_t>(recipe.width) * static_cast<std::size_t>(recipe.height)
        || palette->size() < 1024) {
        return std::nullopt;
    }

    // As world.cpp converts them: the CLUT in CSM1, in the chip's alpha units.
    const std::vector<std::uint32_t> colours = clut_csm1(*palette, 0x00, 16, 256, texa);

    Rgba8Image image = convert_t8(*indices, recipe.width, recipe.height, colours, AlphaScale::Gs);

    // A conversion that made no picture has nothing to give back.
    if (image.pixels.empty()) {
        return std::nullopt;
    }

    return image;
}

// The 2D layer's texture rebuilt: the same uploads into a pool of its own, and the same draw.
std::optional<Rgba8Image> rebuild_from_uploads(
    const Recipe& recipe, const BlobSource& blobs, const gs::Texa& texa
) {
    TexturePool pool;

    pool.set_noting(false);

    // Replay every upload into the pool, as the game sent them.
    for (const Upload& u : recipe.uploads) {
        const std::vector<std::uint8_t>* bytes = blobs(u.blob);

        // A blob the disc did not give back leaves the texture incomplete, so nothing is rebuilt.
        if (bytes == nullptr) {
            return std::nullopt;
        }

        pool.upload(ImageUpload{u.dbp, u.dbw, u.dpsm, u.x, u.y, u.width, u.height, *bytes});
    }

    gs::Tex0 tex0 = gs::Tex0::decode(recipe.tex0);

    // A base the 14-bit TEX0 field cannot hold was kept on its own, and replaces the field here.
    if (recipe.tbp != 0) {
        tex0.tbp0 = recipe.tbp;
    }

    const TextureHandle h = pool.resolve(tex0, texa);

    // A texture the pool could not resolve, or resolved to its placeholder, is not a rebuild.
    if (h == 0 || h == pool.placeholder()) {
        return std::nullopt;
    }

    return pool.image(h);
}

}  // namespace

std::optional<Rgba8Image> rebuild(const Recipe& recipe, const BlobSource& blobs) {
    const gs::Texa texa = gs::Texa::decode(recipe.texa);

    // An 8-bit texture is rebuilt from its indices and palette alone; the rest through a pool.
    if (recipe.kind == Kind::Indexed8) {
        return rebuild_indexed8(recipe, blobs, texa);
    }

    return rebuild_from_uploads(recipe, blobs, texa);
}

}  // namespace openrac::renderer::interface_run
