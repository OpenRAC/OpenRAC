// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The PCSX2 texture pack's code (pcsx2_pack.h): the pack configured, a texture's picture found by its
// name (pcsx2_names.cpp), and the cache, sized from the device's memory, with its reader threads.

#include "polaris/assets/textures/pcsx2_pack.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <fstream>
#include <limits>
#include <mutex>
#include <tuple>

#include "common/log.h"
#include "common/system_info.h"
#include "polaris/assets/textures/pcsx2_pack_internal.h"

#define XXH_INLINE_ALL  // NOLINT(readability-identifier-naming): xxHash's own switch
#include <xxhash.h>

namespace openrac::renderer::pcsx2_pack {

namespace {

namespace fs = std::filesystem;

// The available memory the cache leaves alone (limit_now): it shrinks when less is left, as a
// level's textures on the GPU take it.
constexpr std::uint64_t kKeptAvailable = std::uint64_t{2} << 30;

// The cache's largest limit: the device's memory less what the system and the rest of the game
// need, at most its share (kCacheShare), at least the floor. A small share (a sixteenth) let big
// packs be read from storage again and again. Precaching fills the same limit.
std::size_t cache_limit_for() {
    const std::uint64_t memory = system_info::memory_bytes();
    const std::uint64_t left = memory > kKeptForTheRest ? memory - kKeptForTheRest : 0;

    return static_cast<std::size_t>(std::max(std::min(left, memory / kCacheShare), kCacheBytes));
}

// Forgets the last pack: its cache (before its names, so that no picture of it is kept), its
// atlases, its names and the counts and notes of its log lines.
void forget_pack(State& s) {
    s.loader.reset();
    {
        // Clear the cache before clearing the files and crops, so that any cached pictures are not
        // kept around after the pack is cleared.
        const std::lock_guard guard(s.cache.lock);
        s.cache.pictures.clear();
        s.cache.bytes = 0;
        ++s.cache.pack_generation;
        s.cache.limit = cache_limit_for();
        s.cache.told_full = false;
    }
    forget_atlases();
    s.told_one_level = false;
    s.pictures_read = 0;
    s.files.clear();
    s.crops.clear();
    s.crop_formats.clear();
    s.region_sizes.clear();
    s.told_first_use = false;
}

// Reads the names of the pictures under `replacements` into the pack's files and crops.
void read_names(State& s, const fs::path& replacements) {
    std::error_code error;

    // Walk the whole folder tree, skipping what cannot be read.
    for (fs::recursive_directory_iterator
             it(replacements, fs::directory_options::skip_permission_denied, error),
         end;
         it != end;
         it.increment(error)) {
        const auto& path = it->path();
        const auto ext = lowercase(path_text(path.extension()));

        // Only regular .dds and .png files can be replacements.
        if ((ext != ".dds" && ext != ".png") || !it->is_regular_file(error)) {
            continue;
        }

        // A name that parses as a PCSX2 key is a replacement; other files are ignored.
        if (auto name = parse_key(path_text(path.stem()), path)) {
            auto [found, inserted] = s.files.try_emplace(*name, path);

            // Two files for the same key: the first by path wins, so the choice does not depend on
            // the walk.
            if (!inserted && path < found->second) {
                found->second = path;
            }
        }
    }
}

// `ahead` in the order the readers take it: smallest files first, so that most pictures fit the
// cache. A file whose size cannot be read sorts last.
std::vector<Ahead> smallest_first(std::vector<Ahead> ahead) {
    std::vector<std::pair<std::uintmax_t, std::size_t>> sized;

    sized.reserve(ahead.size());

    // Pair each picture's file size with its place in `ahead`.
    for (std::size_t n = 0; n < ahead.size(); ++n) {
        std::error_code error;
        const std::uintmax_t size = fs::file_size(ahead[n].path, error);

        sized.emplace_back(error ? std::numeric_limits<std::uintmax_t>::max() : size, n);
    }

    std::ranges::sort(sized);
    std::vector<Ahead> list;

    list.reserve(ahead.size());

    // Keep the pictures in that order.
    for (const auto& [size, n] : sized) {
        list.push_back(std::move(ahead[n]));
    }

    return list;
}

// The play list's line of the picture in `file` at `alpha`: the scale's letter (f: full, g: the
// GS's), a space, and the file's path under the pack's folder, with forward slashes.
std::string play_line(const State& s, const fs::path& file, AlphaScale alpha) {
    const auto relative = file.lexically_relative(s.root).generic_u8string();

    return std::string(alpha == AlphaScale::Full ? "f " : "g ")
           + std::string(relative.begin(), relative.end());
}

// The picture a play list's `line` names (play_line), or nothing for a line that names none.
std::optional<Ahead> play_picture(const State& s, std::string_view line) {
    constexpr std::size_t kPathAt = 2;  // after the scale's letter and the space

    // A line is a scale's letter, a space and a path.
    if (line.size() <= kPathAt || (line[0] != 'f' && line[0] != 'g') || line[1] != ' ') {
        return std::nullopt;
    }

    const std::u8string path(line.begin() + kPathAt, line.end());

    // The folder walk's separators (read_names), so the cache key matches the drawn picture's.
    return Ahead{
        s.root / fs::path(path).make_preferred(), line[0] == 'f' ? AlphaScale::Full : AlphaScale::Gs
    };
}

}  // namespace

void learn_play_picture(const fs::path& file, AlphaScale alpha) {
    State& s = state();
    const std::lock_guard guard(s.play_lock);

    // Without a play list nothing is learnt.
    if (s.play_list.empty()) {
        return;
    }

    std::string line = play_line(s, file, alpha);

    // A picture already listed is not written again.
    if (!s.play_pictures.insert(line).second) {
        return;
    }

    std::error_code error;

    fs::create_directories(s.play_list.parent_path(), error);
    std::ofstream(s.play_list, std::ios::app) << line << '\n';
}

namespace {

// The play list's pictures that the pack has now, to read ahead.
std::vector<Ahead> play_list_ahead(State& s) {
    std::vector<Ahead> ahead;
    const std::lock_guard guard(s.play_lock);

    // Each listed picture whose file is still in the pack's folder.
    for (const std::string& line : s.play_pictures) {
        auto picture = play_picture(s, line);
        std::error_code error;

        // A picture of another pack, or one taken out of this one, is skipped.
        if (!picture || !fs::is_regular_file(picture->path, error)) {
            continue;
        }

        picture->played = true;
        ahead.push_back(std::move(*picture));
    }

    return ahead;
}

// The whole pack, read at the scale the 2D layer's textures ask for (precache).
std::vector<Ahead> whole_pack_ahead(const State& s) {
    std::vector<Ahead> ahead;

    ahead.reserve(s.files.size());

    // Every picture of the pack, once per name it has.
    for (const auto& [name, file] : s.files) {
        ahead.push_back({file, AlphaScale::Gs});
    }

    return ahead;
}

// Orders each group's crops and returns how many there are.
std::size_t order_crops(State& s) {
    std::size_t count = 0;

    // Order each group's crops and count them.
    for (auto& [group, entries] : s.crops) {
        // Shared one-texel margins belong to the next cell, where that cell starts.
        std::ranges::sort(entries, {}, [](const Crop& crop) {
            return std::tie(crop.top, crop.left, crop.file);
        });
        count += entries.size();
    }

    return count;
}

}  // namespace

std::size_t memory_limit(std::size_t held, std::size_t limit, std::uint64_t available) {
    // What it holds counts as available: dropping it gives that memory back.
    const std::uint64_t whole = held + available;
    const std::uint64_t left = whole > kKeptAvailable ? whole - kKeptAvailable : 0;

    return static_cast<std::size_t>(
        std::clamp(left, std::min<std::uint64_t>(kCacheBytes, limit), std::uint64_t{limit})
    );
}

void configure(const fs::path& replacements, LoadPng load_png) {
    State& s = state();

    s.read_png = load_png;
    forget_pack(s);

    // No folder configured means no pack.
    if (replacements.empty()) {
        return;
    }

    std::error_code error;

    // A folder that cannot be read leaves the pack empty, with a warning.
    if (!fs::is_directory(replacements, error)) {
        log::warn("PCSX2 texture pack {}: the folder cannot be read", path_text(replacements));
        return;
    }

    s.root = replacements;
    read_names(s, replacements);
    // What is read ahead: the play list's pictures, and the whole pack when asked.
    preload();
    const std::size_t crop_count = order_crops(s);

    // Log the pack's size only when it has anything in it.
    if (!s.files.empty() || crop_count) {
        log::info(
            "PCSX2 texture pack {}: {} indexed replacements, {} cropped",
            path_text(replacements),
            s.files.size(),
            crop_count
        );
    } else {
        log::warn("PCSX2 texture pack {}: no pictures it can use", path_text(replacements));
    }
}

void set_loading(bool in_background, bool precache) {
    State& s = state();

    s.async_loading = in_background;
    s.precaching = precache;
}

void take_blocks(bool s3tc) {
    State& s = state();

    // The same as before: what the cache holds is still the right kind.
    if (s.blocks_taken.exchange(s3tc, std::memory_order_relaxed) == s3tc) {
        return;
    }

    // Pictures read for the other kind are read again; one being read now is not kept (generation).
    {
        const std::lock_guard guard(s.cache.lock);

        s.cache.pictures.clear();
        s.cache.bytes = 0;
        ++s.cache.pack_generation;
    }

    // What was read ahead is read again, as the right kind.
    preload();
}

std::uint64_t ready_version() {
    return state().loader.version();
}

void set_play_list(const fs::path& file) {
    State& s = state();
    const std::lock_guard guard(s.play_lock);

    s.play_list = file;
    s.play_pictures.clear();
    std::ifstream in(file);

    // One picture a line; a line that names none is skipped (play_picture).
    for (std::string line; std::getline(in, line);) {
        // Only lines in play_line's form are kept.
        if (play_picture(s, line)) {
            s.play_pictures.insert(std::move(line));
        }
    }
}

void preload() {
    State& s = state();

    // Without a pack there is nothing to read.
    if (s.files.empty()) {
        return;
    }

    std::vector<Ahead> ahead = smallest_first(play_list_ahead(s));

    // With precache asked for (and reading in the background), the whole pack comes after them.
    if (s.precaching && s.async_loading) {
        std::vector<Ahead> rest = smallest_first(whole_pack_ahead(s));

        ahead.insert(
            ahead.end(), std::make_move_iterator(rest.begin()), std::make_move_iterator(rest.end())
        );
    }

    // Nothing listed: the readers are not started for it.
    if (ahead.empty()) {
        return;
    }

    s.loader.precache(std::move(ahead));
}

CacheStats cache_stats() {
    State& s = state();
    CacheStats stats;

    stats.queued = s.loader.queued();
    stats.read = s.pictures_read.load(std::memory_order_relaxed);
    const std::lock_guard guard(s.cache.lock);

    stats.bytes = s.cache.bytes;
    stats.limit = s.cache.limit;
    stats.pictures = s.cache.pictures.size();

    return stats;
}

bool enabled() {
    const State& s = state();

    return !s.files.empty() || !s.crops.empty();
}

const fs::path* file_for(
    const gs::Tex0& tex0,
    const gs::Texa& texa,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    const Region& region
) {
    const auto& files = state().files;

    // PCSX2 names textures up to 1024 texels a side (2^10). An indexed one takes its palette's
    // hash, a colour one none.
    if (files.empty() || tex0.tw > 10 || tex0.th > 10 || !named_format(tex0.psm)
        || palette.size() != static_cast<std::size_t>(palette_entries(tex0.psm))
        || raster.size() != image_bytes(tex0.psm, tex0.width(), tex0.height())) {
        return nullptr;
    }

    const auto hash = texture_hash(raster, tex0, texa, region);

    // The raster lacks a texel the hash needs.
    if (!hash) {
        return nullptr;
    }

    const auto bits = texture_bits(tex0, texa);

    const std::uint64_t palette_hash =
        palette.empty() ? 0 : XXH3_64bits(palette.data(), palette.size_bytes());
    // A region's picture is named by the region's size as well.
    const auto found = files.find(
        region ? region_key(*hash, palette_hash, region.size(), bits)
               : key(*hash, palette_hash, bits)
    );

    // A texture the pack has no picture of stays the game's.
    if (found == files.end()) {
        return nullptr;
    }

    return &found->second;
}

Picture find_played(const fs::path& file, AlphaScale alpha, bool* pending) {
    learn_play_picture(file, alpha);

    return find(file, alpha, pending);
}

std::optional<gs::Tex0> indexed8_tex0(int width, int height, bool high) {
    const auto across = static_cast<unsigned>(width);
    const auto down = static_cast<unsigned>(height);

    // PCSX2 names textures only up to the largest side and in powers of two.
    if (!enabled() || across > kMaxTextureSide || down > kMaxTextureSide
        || !std::has_single_bit(across) || !std::has_single_bit(down)) {
        return std::nullopt;
    }

    gs::Tex0 tex0{};

    tex0.psm = high ? gs::kPsmt8h : gs::kPsmt8;
    tex0.tw = static_cast<std::uint32_t>(std::countr_zero(across));
    tex0.th = static_cast<std::uint32_t>(std::countr_zero(down));

    return tex0;
}

// NOLINTNEXTLINE(readability-function-size): public API with six inputs, kept for its callers
Picture find_drawn(
    const gs::Tex0& tex0,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    AlphaScale alpha,
    bool* pending,
    const gs::Texa& texa
) {
    const fs::path* file = file_for(tex0, texa, raster, palette);

    return file != nullptr ? find_played(*file, alpha, pending) : Picture{};
}

// NOLINTNEXTLINE(readability-function-size): public API with six inputs, kept for its callers
bool replace(
    Rgba8Image& image,
    const gs::Tex0& tex0,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    AlphaScale alpha,
    bool* pending
) {
    // Only indexed textures come here (crops and level images), whose names take no TEXA.
    const fs::path* file = file_for(tex0, {}, raster, palette);

    const auto replacement =
        file != nullptr ? texels(*file, alpha, find_played(*file, alpha, pending)) : nullptr;

    // Without a picture the image stays as it is.
    if (!replacement) {
        return false;
    }

    image = *replacement;

    return true;
}

// NOLINTNEXTLINE(readability-function-size): public API with six inputs, kept for its callers
Picture find_indexed8(
    int width,
    int height,
    std::span<const std::uint8_t> indices,
    std::span<const std::uint32_t> palette,
    AlphaScale alpha,
    Hold hold
) {
    const auto tex0 = indexed8_tex0(width, height, false);
    const fs::path* file = tex0 ? file_for(*tex0, {}, indices, palette) : nullptr;

    // No file in the pack names this texture.
    if (file == nullptr) {
        return {};
    }

    auto picture = find(*file, alpha, nullptr, hold);

    // A level texture has a mip chain, which the GPU cannot make from blocks: one level alone is
    // decoded here, on the load's reading threads, not on the render thread.
    if (picture.blocks != nullptr && picture.blocks->levels.size() == 1
        && (picture.blocks->width > 1 || picture.blocks->height > 1)) {
        return {texels(*file, alpha, picture), nullptr};
    }

    return picture;
}

void release_held() {
    Cache& cache = state().cache;
    const std::lock_guard guard(cache.lock);

    // Release every picture the loading level held.
    for (auto& [key, cached] : cache.pictures) {
        cached.held = false;
    }

    make_room(cache, 0);
}

void trim() {
    Cache& cache = state().cache;
    const std::lock_guard guard(cache.lock);

    make_room(cache, 0);
}

void log_memory() {
    // Without a pack there is no cache to tell of.
    if (!enabled()) {
        return;
    }

    constexpr unsigned kMegabyteShift = 20;

    log::info(
        "PCSX2 texture pack: {} MB cached, {} MB of memory available",
        cache_stats().bytes >> kMegabyteShift,
        system_info::available_memory_bytes() >> kMegabyteShift
    );
}

}  // namespace openrac::renderer::pcsx2_pack
