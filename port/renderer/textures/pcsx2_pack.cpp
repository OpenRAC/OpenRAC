// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "renderer/textures/pcsx2_pack.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cctype>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <format>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

#define XXH_INLINE_ALL
#include <xxhash.h>

#include "common/joining_thread.h"
#include "common/log.h"
#include "common/system_info.h"

namespace openrac::renderer::pcsx2_pack {
namespace {

namespace fs = std::filesystem;
std::unordered_map<std::string, fs::path> files;
LoadPng read_png = nullptr;

struct Crop {
    int left, top, right, bottom;
    std::uint64_t hash;
    fs::path file;
};

std::unordered_map<std::string, std::vector<Crop>> crops;
std::unordered_set<std::uint32_t> crop_formats;

// Pack names and diagnostics use UTF-8 without passing through the Windows ANSI code page.
std::string path_text(const fs::path& path) {
    const auto utf8 = path.u8string();
    return {utf8.begin(), utf8.end()};
}

std::string lowercase(std::string value) {
    for (char& c : value) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return value;
}

std::string key(std::uint64_t texture, std::uint64_t palette, std::uint32_t bits) {
    return std::format("{:x}-{:x}-{:08x}", texture, palette, bits);
}

template <class Integer>
bool hex(std::string_view part, Integer& value) {
    const auto end = part.data() + part.size();
    const auto result = std::from_chars(part.data(), end, value, 16);
    return result.ec == std::errc{} && result.ptr == end;
}

std::uint32_t texture_bits(const gs::Tex0& tex0) {
    return tex0.psm | (tex0.tw << 6) | (tex0.th << 10);
}

std::optional<std::string> parse_key(std::string_view name, const fs::path& path) {
    const auto first = name.find('-');
    const auto last = name.rfind('-');
    if (first == std::string_view::npos || first == last || name.size() - last != 9) {
        return {};
    }
    std::uint64_t texture = 0, palette = 0;
    std::uint32_t bits = 0;
    const auto region = name.find("-r", first + 1);
    const auto palette_end = region == std::string_view::npos ? last : region;
    if (!hex(name.substr(0, first), texture)
        || !hex(name.substr(first + 1, palette_end - first - 1), palette)
        || !hex(name.substr(last + 1), bits)) {
        return {};
    }
    // Older packs recorded TCC in bit 14. Modern PCSX2 ignores it.
    bits &= ~0x4000u;
    if (region == std::string_view::npos) {
        return key(texture, palette, bits);
    }
    // Legacy names store min/max (exclusive), X in the low word and Y in the high word.
    std::uint64_t area = 0;
    if (region == last || !hex(name.substr(region + 2, last - region - 2), area) || !area) {
        return {};
    }
    const auto side = [area](int shift) {
        return static_cast<int>((area >> shift) & 0xffff);
    };
    Crop crop{side(0), side(32), side(16), side(48), texture, path};
    const auto tw = (bits >> 6) & 15u;
    const auto th = (bits >> 10) & 15u;
    if (tw > 10 || th > 10 || (bits & 63u) != gs::kPsmt8) {
        return {};
    }
    if (crop.left == 0 && crop.right == 0) {
        crop.right = 1 << tw;
    }
    if (crop.top == 0 && crop.bottom == 0) {
        crop.bottom = 1 << th;
    }
    if (crop.right > crop.left && crop.bottom > crop.top && crop.right <= kMaxTextureSide
        && crop.bottom <= kMaxTextureSide) {
        crops[key(0, palette, bits)].push_back(std::move(crop));
        crop_formats.insert(bits);
    }
    return {};
}

std::uint64_t texture_hash(std::span<const std::uint8_t> raster, const gs::Tex0& tex0) {
    const int width = tex0.width();
    const int height = tex0.height();
    // PSMT8 hashes 16x16 GS blocks in raster block order. Sub-block textures and
    // high-byte textures hash their expanded indices without unrelated VRAM bytes.
    if (tex0.psm != gs::kPsmt8 || width < 16 || height < 16) {
        return XXH3_64bits(raster.data(), raster.size());
    }
    static const auto order = [] {
        std::array<std::size_t, 256> result{};
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                result[swizzle::nibble_address(gs::kPsmt8, x, y, 0, 2) / 2] =
                    static_cast<std::size_t>(y * 16 + x);
            }
        }
        return result;
    }();
    XXH3_state_t state;
    XXH3_64bits_reset(&state);
    std::array<std::uint8_t, 256> block{};
    for (int y = 0; y < height; y += 16) {
        for (int x = 0; x < width; x += 16) {
            for (std::size_t i = 0; i < block.size(); ++i) {
                const auto offset = order[i];
                block[i] = raster
                    [static_cast<std::size_t>(y + static_cast<int>(offset / 16))
                         * static_cast<std::size_t>(width)
                     + static_cast<std::size_t>(x) + offset % 16];
            }
            XXH3_64bits_update(&state, block.data(), block.size());
        }
    }
    return XXH3_64bits_digest(&state);
}

// Whether the GPU takes BC1 to BC3 blocks (take_blocks).
std::atomic<bool> blocks_taken{false};

// Doubles the alpha of `picture`, clamped at 255 (AlphaScale::Full): the pack's pictures keep the
// GS scale, where 0x80 is opaque.
void double_alpha(Rgba8Image& picture) {
    for (std::size_t a = 3; a < picture.pixels.size(); a += 4) {
        picture.pixels[a] = static_cast<std::uint8_t>(std::min(255, picture.pixels[a] * 2));
    }
}

// Whether a DDS without mip levels was seen since configure(), for one log line.
std::atomic<bool> told_one_level{false};

// A DDS kept as its blocks, when its alpha fits them at `alpha`, with or without mip levels: a
// texture the game uploads or a 2D image draws one level anyway. A level texture that needs a
// chain gets texels instead (find_indexed8).
std::optional<Picture> dds_blocks(const fs::path& path, AlphaScale alpha) {
    auto blocks = read_dds_blocks(path);
    if (!blocks) {
        return std::nullopt;
    }
    // Packs made without mip levels cost a decode for every level texture: the log says so once.
    if (blocks->levels.size() == 1 && !told_one_level.exchange(true, std::memory_order_relaxed)) {
        log::info(
            "PCSX2 texture pack: DDS files without mip levels; level textures are decoded to RGBA8"
        );
    }
    if (alpha != AlphaScale::Full || double_block_alpha(*blocks)) {
        return Picture{nullptr, std::make_shared<const CompressedImage>(std::move(*blocks))};
    }
    auto image = decode_blocks(*blocks);
    // The blocks were left as the file has them: the decoded texels take the doubled alpha.
    if (alpha == AlphaScale::Full) {
        double_alpha(image);
    }
    return Picture{std::make_shared<const Rgba8Image>(std::move(image)), nullptr};
}

// Pictures read from storage since configure(), for a capture (cache_stats).
std::atomic<std::uint64_t> pictures_read{0};

// The picture in `path` at `alpha`: blocks (dds_blocks) when the GPU takes them, else RGBA8.
Picture load(const fs::path& path, AlphaScale alpha) {
    pictures_read.fetch_add(1, std::memory_order_relaxed);
    const bool dds = lowercase(path_text(path.extension())) == ".dds";
    if (dds && blocks_taken.load(std::memory_order_relaxed)) {
        if (auto picture = dds_blocks(path, alpha)) {
            return *picture;
        }
    }
    auto image = dds ? load_dds(path) : read_png ? read_png(path) : std::nullopt;
    if (!image || image->pixels.empty()) {
        return {};
    }
    if (alpha == AlphaScale::Full) {
        double_alpha(*image);
    }
    return {std::make_shared<const Rgba8Image>(std::move(*image)), nullptr};
}

// The bytes a picture holds in the cache: its texels and its blocks.
std::size_t picture_bytes(const Picture& picture) {
    return (picture.image != nullptr ? picture.image->pixels.size() : 0)
           + (picture.blocks != nullptr ? picture.blocks->bytes() : 0);
}

// Pictures already read, so that one is not read twice. Blocks take a quarter to an eighth of the
// texels' bytes, so many more pictures fit when the GPU takes them. The limit follows the
// device's memory (cache_limit_for): the floor, and what is kept for the system and the game.
#if defined(__ANDROID__)
constexpr std::uint64_t kCacheBytes = std::uint64_t{256} << 20;
constexpr std::uint64_t kKeptForTheRest = std::uint64_t{3} << 30;
#else
constexpr std::uint64_t kCacheBytes = std::uint64_t{512} << 20;
constexpr std::uint64_t kKeptForTheRest = std::uint64_t{4} << 30;
#endif

// The cache's limit, as ARMSX2 sets it on Android: the device's memory less what the system and
// the rest of the game need, at most half of it, at least the floor. A small share (a sixteenth)
// let big packs be read from storage again and again. Precaching fills the same limit.
std::size_t cache_limit_for() {
    const std::uint64_t memory = system_info::memory_bytes();
    const std::uint64_t left = memory > kKeptForTheRest ? memory - kKeptForTheRest : 0;
    return static_cast<std::size_t>(std::max(std::min(left, memory / 2), kCacheBytes));
}

// Whether the cache dropped a picture for room since configure(), for one log line. Under
// cache_lock.
bool told_full = false;

struct CachedPicture {
    Picture picture;
    std::size_t bytes = 0;
    std::uint64_t used = 0;
    bool held = false;  // found with Hold::UntilReleased: not dropped for room until release_held()
};

std::mutex cache_lock;
std::unordered_map<std::string, CachedPicture> cached_pictures;
std::size_t cached_bytes = 0;
std::uint64_t cached_uses = 0;
std::size_t cache_limit = static_cast<std::size_t>(kCacheBytes);
// Bumped by configure(): a picture read for an older pack is not kept.
std::uint64_t pack_generation = 0;
std::atomic<bool> async_loading{true};
std::atomic<bool> precaching{false};

std::string cache_key(const fs::path& path, AlphaScale alpha) {
    return path_text(path) + (alpha == AlphaScale::Full ? "\x1f" : "\x1e");
}

// Drops the least recently used pictures not held until `bytes` more fit the limit, or only held
// ones are left. Called with cache_lock held.
void make_room(std::size_t bytes) {
    while (cached_bytes + bytes > cache_limit) {
        auto oldest = cached_pictures.end();
        for (auto it = cached_pictures.begin(); it != cached_pictures.end(); ++it) {
            if (!it->second.held
                && (oldest == cached_pictures.end() || it->second.used < oldest->second.used)) {
                oldest = it;
            }
        }
        // Every picture left is held by a level that is loading: the cache goes past its limit
        // until release_held(), as the level keeps them all anyway.
        if (oldest == cached_pictures.end()) {
            return;
        }
        if (!told_full) {
            told_full = true;
            log::warn(
                "PCSX2 texture pack: the cache is full at {} MB and reads pictures again; a DDS "
                "(BC) pack takes 4 to 8 times less memory",
                cache_limit >> 20
            );
        }
        cached_bytes -= oldest->second.bytes;
        cached_pictures.erase(oldest);
    }
}

// Read from the cache or load and cache the picture; `hold` keeps it there until release_held().
Picture read_cached(const fs::path& path, AlphaScale alpha, Hold hold = Hold::No) {
    const std::string key = cache_key(path, alpha);
    const bool held = hold == Hold::UntilReleased;
    std::uint64_t generation = 0;
    {
        const std::lock_guard guard(cache_lock);
        if (const auto found = cached_pictures.find(key); found != cached_pictures.end()) {
            found->second.used = ++cached_uses;
            found->second.held = found->second.held || held;
            return found->second.picture;
        }
        generation = pack_generation;
    }
    auto picture = load(path, alpha);
    if (!picture) {
        return {};
    }
    const std::size_t bytes = picture_bytes(picture);
    const std::lock_guard guard(cache_lock);
    // Too big for the cache, or read for a pack (or block support) that has changed since.
    if ((bytes > cache_limit && !held) || generation != pack_generation) {
        return picture;
    }
    make_room(bytes);
    const auto [found, added] =
        cached_pictures.try_emplace(key, CachedPicture{picture, bytes, ++cached_uses, held});
    if (added) {
        cached_bytes += bytes;
    }
    return found->second.picture;
}

Picture cached_only(const std::string& key) {
    const std::lock_guard guard(cache_lock);
    if (const auto found = cached_pictures.find(key); found != cached_pictures.end()) {
        found->second.used = ++cached_uses;
        return found->second.picture;
    }
    return {};
}

// The RGBA8 texels of a picture from `path` at `alpha`, for the callers that change texels on the
// CPU (replace()). Blocks are decoded once, and the cache keeps the texels in their place: such a
// texture is drawn from texels, so holding both would only cost memory.
std::shared_ptr<const Rgba8Image> texels(
    const fs::path& path, AlphaScale alpha, const Picture& picture
) {
    if (picture.image != nullptr || picture.blocks == nullptr) {
        return picture.image;
    }
    auto image = std::make_shared<const Rgba8Image>(decode_blocks(*picture.blocks));
    const std::lock_guard guard(cache_lock);
    const auto found = cached_pictures.find(cache_key(path, alpha));
    // Kept only in place of the same blocks: the cache may have dropped or replaced them meanwhile.
    if (found == cached_pictures.end() || found->second.picture.blocks != picture.blocks) {
        return image;
    }
    cached_bytes -= found->second.bytes;
    found->second.picture = {image, nullptr};
    found->second.bytes = image->pixels.size();
    cached_bytes += found->second.bytes;
    return image;
}

// Reads pictures on its own thread: the ones the game asked for first, then (when precaching) the
// whole pack, smallest files first, until the cache is full.
class Loader {
public:
    ~Loader() { stop(); }

    // The picture is not read yet: it is queued, and `pending` says the caller should ask again
    // once ready_version() changes.
    Picture get(const fs::path& path, AlphaScale alpha, bool& pending) {
        const std::string key = cache_key(path, alpha);
        if (auto found = cached_only(key)) {
            return found;
        }
        {
            const std::lock_guard guard(m_lock);
            if (m_failed.contains(key)) {
                return {};
            }
            if (m_wanted.insert(key).second) {
                m_urgent.push_back({path, alpha, key});
            }
            start();
        }
        m_wake.notify_one();
        pending = true;
        return {};
    }

    void precache(std::vector<fs::path> list) {
        {
            const std::lock_guard guard(m_lock);
            m_ahead = std::move(list);
            m_next = 0;
            start();
        }
        m_wake.notify_one();
    }

    // Forgets what is queued and failed: a new pack.
    void reset() {
        const std::lock_guard guard(m_lock);
        m_urgent.clear();
        m_wanted.clear();
        m_failed.clear();
        m_ahead.clear();
        m_next = 0;
    }

    // Ends the threads, each of which finishes the picture it reads first.
    void stop() {
        {
            const std::lock_guard guard(m_lock);
            m_stop = true;
        }
        m_wake.notify_all();
        for (JoiningThread& thread : m_threads) {
            thread.join();
        }
    }

    std::uint64_t version() const { return m_version.load(std::memory_order_relaxed); }

    // The pictures waiting to be read for a texture.
    std::size_t queued() {
        const std::lock_guard guard(m_lock);
        return m_urgent.size();
    }

private:
    struct Job {
        fs::path path;
        AlphaScale alpha;
        std::string key;
    };

    void start() {
        // Several readers: a picture waits less behind a big one, and storage reads overlap.
        if (!m_started) {
            m_started = true;
            for (unsigned n = 0; n < kReaders; ++n) {
                m_threads.emplace_back([this] { run(); });
            }
        }
    }

    void run() {
        for (;;) {
            Job job;
            bool urgent = false;
            {
                std::unique_lock guard(m_lock);
                m_wake.wait(guard, [&] {
                    return m_stop || !m_urgent.empty() || (precaching && m_next < m_ahead.size());
                });
                if (m_stop) {
                    return;
                }
                if (!m_urgent.empty()) {
                    job = std::move(m_urgent.front());
                    m_urgent.pop_front();
                    urgent = true;
                } else {
                    job = {m_ahead[m_next++], AlphaScale::Gs, {}};
                    job.key = cache_key(job.path, job.alpha);
                }
            }
            if (!urgent && !room_left()) {
                const std::lock_guard guard(m_lock);
                m_next = m_ahead.size();
                continue;
            }
            const bool ok = static_cast<bool>(cached_only(job.key))
                            || static_cast<bool>(read_cached(job.path, job.alpha));
            const std::lock_guard guard(m_lock);
            if (!ok) {
                m_failed.insert(job.key);
            }
            // A picture a texture waits for: its conversion is made again. Once the queue is
            // empty, or at most every 50 ms, so that a burst of pictures does not have every
            // waiting texture made again for each one.
            const auto now = std::chrono::steady_clock::now();
            m_dirty = m_wanted.erase(job.key) != 0 || m_dirty;
            if (m_dirty
                && (m_urgent.empty() || now - m_last_bump >= std::chrono::milliseconds(50))) {
                m_version.fetch_add(1, std::memory_order_relaxed);
                m_last_bump = now;
                m_dirty = false;
            }
        }
    }

    static bool room_left() {
        const std::lock_guard guard(cache_lock);
        return cached_bytes + (std::size_t{16} << 20) <= cache_limit;
    }

    std::mutex m_lock;
    std::condition_variable m_wake;
    std::deque<Job> m_urgent;
    std::set<std::string> m_wanted;
    std::set<std::string> m_failed;
    std::vector<fs::path> m_ahead;
    std::size_t m_next = 0;
    std::atomic<std::uint64_t> m_version{0};
    bool m_dirty = false;
    std::chrono::steady_clock::time_point m_last_bump{};
    // Threads reading pictures: storage and decoding overlap, without crowding the game's cores.
    static constexpr unsigned kReaders = 3;
    bool m_started = false;
    bool m_stop = false;
    std::vector<JoiningThread> m_threads;
};

Loader loader;

// A picture for a texture: read now, or (with `pending`, when loading in the background is on)
// queued, and empty until it is ready.
Picture picture_for(const fs::path& path, AlphaScale alpha, bool* pending, Hold hold = Hold::No) {
    if (pending != nullptr && async_loading) {
        return loader.get(path, alpha, *pending);
    }
    return read_cached(path, alpha, hold);
}

const std::vector<Crop>* crops_for(const gs::Tex0& tex0, std::span<const std::uint32_t> palette) {
    if (tex0.psm != gs::kPsmt8 || palette.size() != 256) {
        return nullptr;
    }
    const auto found =
        crops.find(key(0, XXH3_64bits(palette.data(), palette.size_bytes()), texture_bits(tex0)));
    return found != crops.end() ? &found->second : nullptr;
}

// Atlases already composed, by what they were made from: a texture the game uploads again (or
// that was let go while unused and comes back) is not composed again. A few at most: each can
// be tens of MB.
constexpr std::size_t kAtlasesKept = 4;

struct ComposedAtlas {
    std::uint64_t key = 0;
    std::shared_ptr<const Rgba8Image> image;
    std::uint64_t used = 0;
};

std::mutex atlas_lock;
std::vector<ComposedAtlas> composed_atlases;
std::uint64_t atlas_uses = 0;
std::uint64_t atlas_generation = 0;

std::shared_ptr<const Rgba8Image> composed_atlas(std::uint64_t key) {
    const std::lock_guard guard(atlas_lock);
    for (auto& atlas : composed_atlases) {
        if (atlas.key == key) {
            atlas.used = ++atlas_uses;
            return atlas.image;
        }
    }
    return nullptr;
}

void keep_atlas(
    std::uint64_t key, std::uint64_t generation, std::shared_ptr<const Rgba8Image> image
) {
    const std::lock_guard guard(atlas_lock);
    if (generation != atlas_generation) {
        return;
    }
    if (composed_atlases.size() >= kAtlasesKept) {
        composed_atlases.erase(
            std::ranges::min_element(composed_atlases, {}, &ComposedAtlas::used)
        );
    }
    composed_atlases.push_back({key, std::move(image), ++atlas_uses});
}

void forget_atlases() {
    const std::lock_guard guard(atlas_lock);
    composed_atlases.clear();
    ++atlas_generation;
}

// Copies `picture` scaled (nearest) into `atlas`'s `width` x `height` texels at `x`, `y`. The
// source column of each texel is worked out once for the whole rectangle.
void blit_scaled(
    Rgba8Image& atlas, int x, int y, int width, int height, const Rgba8Image& picture
) {
    std::vector<int> columns(static_cast<std::size_t>(width));
    for (int i = 0; i < width; ++i) {
        columns[i] = static_cast<int>(std::int64_t{i} * picture.width / width);
    }
    for (int row = 0; row < height; ++row) {
        const int from = static_cast<int>(std::int64_t{row} * picture.height / height);
        const std::uint8_t* in =
            picture.pixels.data() + static_cast<std::size_t>(from) * picture.width * 4;
        std::uint8_t* out =
            atlas.pixels.data()
            + (static_cast<std::size_t>(y + row) * atlas.width + static_cast<std::size_t>(x)) * 4;
        for (int i = 0; i < width; ++i) {
            std::memcpy(
                out + static_cast<std::size_t>(i) * 4,
                in + static_cast<std::size_t>(columns[i]) * 4,
                4
            );
        }
    }
}

// The launcher reads these log lines to tell the player why a pack changes nothing.
std::atomic<bool> told_first_use{false};

void note_use() {
    if (!told_first_use.exchange(true, std::memory_order_relaxed)) {
        log::info("PCSX2 texture pack: first texture replaced");
    }
}

}  // namespace

void configure(const fs::path& replacements, LoadPng load_png) {
    read_png = load_png;
    loader.reset();
    {
        // Clear the cache before clearing the files and crops, so that any cached pictures are not kept around after the pack is cleared.
        const std::lock_guard guard(cache_lock);
        cached_pictures.clear();
        cached_bytes = 0;
        ++pack_generation;
        cache_limit = cache_limit_for();
        told_full = false;
    }
    forget_atlases();
    told_one_level = false;
    pictures_read = 0;
    files.clear();
    crops.clear();
    crop_formats.clear();
    told_first_use = false;
    if (replacements.empty()) {
        return;
    }
    std::error_code error;
    if (!fs::is_directory(replacements, error)) {
        log::warn("PCSX2 texture pack {}: the folder cannot be read", path_text(replacements));
        return;
    }
    for (fs::recursive_directory_iterator
             it(replacements, fs::directory_options::skip_permission_denied, error),
         end;
         it != end;
         it.increment(error)) {
        const auto& path = it->path();
        const auto ext = lowercase(path_text(path.extension()));
        if ((ext != ".dds" && ext != ".png") || !it->is_regular_file(error)) {
            continue;
        }
        if (auto name = parse_key(path_text(path.stem()), path)) {
            auto [found, inserted] = files.try_emplace(*name, path);
            if (!inserted && path < found->second) {
                found->second = path;
            }
        }
    }
    if (precaching && async_loading && !files.empty()) {
        // Smallest files first: most pictures fit the cache that way.
        std::vector<std::pair<std::uintmax_t, fs::path>> sized;
        sized.reserve(files.size());
        for (const auto& [name, file] : files) {
            std::error_code ignored;
            sized.emplace_back(fs::file_size(file, ignored), file);
        }
        std::ranges::sort(sized);
        std::vector<fs::path> list;
        list.reserve(sized.size());
        for (auto& [size, file] : sized) {
            list.push_back(std::move(file));
        }
        loader.precache(std::move(list));
    }
    std::size_t crop_count = 0;
    for (auto& [group, entries] : crops) {
        // Shared one-texel margins belong to the next cell, where that cell starts.
        std::ranges::sort(entries, {}, [](const Crop& crop) {
            return std::tie(crop.top, crop.left, crop.file);
        });
        crop_count += entries.size();
    }
    if (!files.empty() || crop_count) {
        log::info(
            "PCSX2 texture pack {}: {} indexed replacements, {} cropped",
            path_text(replacements),
            files.size(),
            crop_count
        );
    } else {
        log::warn("PCSX2 texture pack {}: no pictures it can use", path_text(replacements));
    }
}

void set_loading(bool in_background, bool precache) {
    async_loading = in_background;
    precaching = precache;
}

void take_blocks(bool s3tc) {
    // The same as before: what the cache holds is still the right kind.
    if (blocks_taken.exchange(s3tc, std::memory_order_relaxed) == s3tc) {
        return;
    }

    // Pictures read for the other kind are read again; one being read now is not kept (generation).
    const std::lock_guard guard(cache_lock);
    cached_pictures.clear();
    cached_bytes = 0;
    ++pack_generation;
}

std::uint64_t ready_version() {
    return loader.version();
}

CacheStats cache_stats() {
    CacheStats stats;
    stats.queued = loader.queued();
    stats.read = pictures_read.load(std::memory_order_relaxed);
    const std::lock_guard guard(cache_lock);
    stats.bytes = cached_bytes;
    stats.limit = cache_limit;
    stats.pictures = cached_pictures.size();
    return stats;
}

bool enabled() {
    return !files.empty() || !crops.empty();
}

namespace {

// Where the pack's picture of an indexed texture is: its file, or nothing when the pack has none.
const fs::path* file_for(
    const gs::Tex0& tex0,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette
) {
    // PCSX2 names only 8-bit indexed textures up to 1024 texels a side (2^10), whole.
    if (files.empty() || tex0.tw > 10 || tex0.th > 10
        || (tex0.psm != gs::kPsmt8 && tex0.psm != gs::kPsmt8h) || palette.size() != 256
        || raster.size() != static_cast<std::size_t>(tex0.width() * tex0.height())) {
        return nullptr;
    }
    const auto bits = texture_bits(tex0);
    const auto found = files.find(
        key(texture_hash(raster, tex0), XXH3_64bits(palette.data(), palette.size_bytes()), bits)
    );
    // A texture the pack has no picture of stays the game's.
    if (found == files.end()) {
        return nullptr;
    }
    return &found->second;
}

// The pack's picture of an indexed texture in `file`, shared with the cache; empty when its file
// is unreadable, or (with `pending`) it is still being read.
Picture find(const fs::path& file, AlphaScale alpha, bool* pending, Hold hold = Hold::No) {
    // Get the replacement picture from the cache or load it from disk and cache it.
    auto replacement = picture_for(file, alpha, pending, hold);
    // Missing or invalid files leave the original texture intact.
    if (replacement) {
        note_use();
    }
    return replacement;
}

}  // namespace

std::optional<gs::Tex0> indexed8_tex0(int width, int height, bool high) {
    const auto across = static_cast<unsigned>(width);
    const auto down = static_cast<unsigned>(height);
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

Picture find_drawn(
    const gs::Tex0& tex0,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    AlphaScale alpha,
    bool* pending
) {
    const fs::path* file = file_for(tex0, raster, palette);
    return file != nullptr ? find(*file, alpha, pending) : Picture{};
}

bool take(
    Rgba8Image& image, const Picture& picture, std::shared_ptr<const CompressedImage>& drawn
) {
    // Blocks are drawn as they are; the image keeps the game's texels.
    if (picture.blocks != nullptr) {
        drawn = picture.blocks;
        return true;
    }
    if (picture.image != nullptr) {
        image = *picture.image;
        return true;
    }
    return false;
}

bool replace(
    Rgba8Image& image,
    const gs::Tex0& tex0,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    AlphaScale alpha,
    bool* pending
) {
    const fs::path* file = file_for(tex0, raster, palette);
    const auto replacement =
        file != nullptr ? texels(*file, alpha, find(*file, alpha, pending)) : nullptr;
    // Without a picture the image stays as it is.
    if (!replacement) {
        return false;
    }
    image = *replacement;
    return true;
}

bool may_have_crops(const gs::Tex0& tex0) {
    return crop_formats.contains(texture_bits(tex0));
}

std::array<int, 2> crop_extent(const gs::Tex0& tex0, std::span<const std::uint32_t> palette) {
    const auto* entries = crops_for(tex0, palette);
    if (!entries) {
        return {};
    }
    std::array extent{tex0.width(), tex0.height()};
    for (const auto& crop : *entries) {
        extent[0] = std::max(extent[0], crop.right);
        extent[1] = std::max(extent[1], crop.bottom);
    }
    return extent;
}

bool replace_crops(
    Rgba8Image& image,
    const gs::Tex0& tex0,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    std::array<int, 2> extent,
    bool* pending
) {
    const auto* entries = crops_for(tex0, palette);
    const auto [width, height] = extent;
    if (!entries || width < tex0.width() || height < tex0.height()
        || raster.size() != static_cast<std::size_t>(width) * height || image.pixels.empty()) {
        return false;
    }
    // What the atlas is made of: the texels it covers, their colours and the picture under the
    // crops (the original or a whole-texture replacement).
    XXH3_state_t state;
    XXH3_64bits_reset(&state);
    const std::array<std::int32_t, 6> sizes{
        width, height, tex0.width(), tex0.height(), image.width, image.height
    };
    XXH3_64bits_update(&state, sizes.data(), sizeof(sizes));
    XXH3_64bits_update(&state, raster.data(), raster.size());
    XXH3_64bits_update(&state, palette.data(), palette.size_bytes());
    XXH3_64bits_update(&state, image.pixels.data(), image.pixels.size());
    const std::uint64_t atlas_key = XXH3_64bits_digest(&state);
    if (auto found = composed_atlas(atlas_key)) {
        image = *found;
        note_use();
        return true;
    }
    std::uint64_t generation = 0;
    {
        const std::lock_guard guard(atlas_lock);
        generation = atlas_generation;
    }

    // The crops whose texels match, with their pictures. While any of them is still being read in
    // the background the original is drawn: the atlas is composed once, when all are ready, not
    // again for each picture as it arrives.
    struct Match {
        const Crop* crop;
        std::shared_ptr<const Rgba8Image> picture;
    };

    std::vector<Match> matches;
    bool waiting = false;
    for (const auto& crop : *entries) {
        if (crop.right > width || crop.bottom > height) {
            continue;
        }
        const int w = crop.right - crop.left;
        // PCSX2 hashes a region's expanded indices row by row, even for swizzled textures.
        XXH3_state_t hash;
        XXH3_64bits_reset(&hash);
        for (int y = crop.top; y < crop.bottom; ++y) {
            XXH3_64bits_update(&hash, raster.data() + y * width + crop.left, w);
        }
        if (XXH3_64bits_digest(&hash) != crop.hash) {
            continue;
        }
        bool later = false;
        auto picture = texels(
            crop.file,
            AlphaScale::Gs,
            picture_for(crop.file, AlphaScale::Gs, pending != nullptr ? &later : nullptr)
        );
        waiting = waiting || later;
        if (picture) {
            matches.push_back({&crop, std::move(picture)});
        }
    }
    if (waiting) {
        *pending = true;
        return false;
    }
    Rgba8Image atlas;
    int scale_x = 0, scale_y = 0;
    for (const auto& [crop, picture] : matches) {
        const int w = crop->right - crop->left;
        const int h = crop->bottom - crop->top;
        if (atlas.pixels.empty()) {
            scale_x = std::max({1, (picture->width + w - 1) / w, image.width / tex0.width()});
            scale_y = std::max({1, (picture->height + h - 1) / h, image.height / tex0.height()});
            if (scale_x > 8192 / width || scale_y > 8192 / height
                || std::size_t{16} * 1024 * 1024
                       < static_cast<std::size_t>(width * scale_x) * height * scale_y) {
                continue;
            }
            atlas = Rgba8Image(width * scale_x, height * scale_y);
            // Under the crops: the texture's own picture over its extent, the palette's colours
            // past it.
            blit_scaled(atlas, 0, 0, tex0.width() * scale_x, tex0.height() * scale_y, image);
            for (int y = 0; y < atlas.height; ++y) {
                const int sy = y / scale_y;
                const int from = sy < tex0.height() ? tex0.width() * scale_x : 0;
                for (int x = from; x < atlas.width; ++x) {
                    atlas.set_texel(x, y, palette[raster[sy * width + x / scale_x]]);
                }
            }
        }
        blit_scaled(
            atlas, crop->left * scale_x, crop->top * scale_y, w * scale_x, h * scale_y, *picture
        );
        log::verbose("PCSX2 cropped texture: {}", path_text(crop->file.filename()));
    }
    if (atlas.pixels.empty()) {
        return false;
    }
    auto shared = std::make_shared<const Rgba8Image>(std::move(atlas));
    image = *shared;
    keep_atlas(atlas_key, generation, std::move(shared));
    note_use();
    return true;
}

bool replace_indexed8(
    Rgba8Image& image,
    std::span<const std::uint8_t> indices,
    std::span<const std::uint32_t> palette,
    AlphaScale alpha,
    bool high,
    bool* pending
) {
    const auto tex0 = indexed8_tex0(image.width, image.height, high);
    return tex0 && replace(image, *tex0, indices, palette, alpha, pending);
}

Picture find_indexed8(
    int width,
    int height,
    std::span<const std::uint8_t> indices,
    std::span<const std::uint32_t> palette,
    AlphaScale alpha,
    Hold hold
) {
    const auto tex0 = indexed8_tex0(width, height, false);
    const fs::path* file = tex0 ? file_for(*tex0, indices, palette) : nullptr;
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
    const std::lock_guard guard(cache_lock);
    for (auto& [key, cached] : cached_pictures) {
        cached.held = false;
    }
    make_room(0);
}

}  // namespace openrac::renderer::pcsx2_pack
