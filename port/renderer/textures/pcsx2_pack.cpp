// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The PCSX2 texture pack's code (pcsx2_pack.h): reading the pack's names as PCSX2 writes them
// (GSTextureReplacements.cpp), hashing a texture the same way to find its picture, reading DDS (PNG
// through the caller's loader), and the cache, sized from the device's memory, with its reader
// threads.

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
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

#define XXH_INLINE_ALL  // NOLINT(readability-identifier-naming): xxHash's own switch
#include <xxhash.h>

#include "common/joining_thread.h"
#include "common/log.h"
#include "common/system_info.h"

namespace openrac::renderer::pcsx2_pack {
namespace {

namespace fs = std::filesystem;

struct Crop {
    int left;
    int top;
    int right;
    int bottom;
    std::uint64_t hash;
    fs::path file;
};

struct CachedPicture {
    Picture picture;
    std::size_t bytes = 0;
    std::uint64_t used = 0;
    bool held = false;  // found with Hold::UntilReleased: not dropped for room until release_held()
};

struct ComposedAtlas {
    std::uint64_t key = 0;
    std::shared_ptr<const Rgba8Image> image;
    std::uint64_t used = 0;
};

// Pictures already read, so that one is not read twice. Blocks take a quarter to an eighth of the
// texels' bytes, so many more pictures fit when the GPU takes them. The limit follows the
// device's memory (cache_limit_for): the floor, what is kept for the system and the game, and the
// largest share (one part in kCacheShare). A phone's GPU has no memory of its own and Android
// closes a game that takes too much, so its share is smaller.
#if defined(__ANDROID__)
constexpr std::uint64_t kCacheBytes = std::uint64_t{256} << 20;
constexpr std::uint64_t kKeptForTheRest = std::uint64_t{3} << 30;
constexpr std::uint64_t kCacheShare = 4;
#else
constexpr std::uint64_t kCacheBytes = std::uint64_t{512} << 20;
constexpr std::uint64_t kKeptForTheRest = std::uint64_t{4} << 30;
constexpr std::uint64_t kCacheShare = 2;
#endif

// The available memory the cache leaves alone (limit_now): it shrinks when less is left, as a
// level's textures on the GPU take it.
constexpr std::uint64_t kKeptAvailable = std::uint64_t{2} << 30;

// The most the play list's pictures may take when they are read ahead (preload): those past it
// are read when they show. A long play list cannot fill the memory before a level does. The same
// as a texture pack's (texture_pack.h, kMaxKeptPictureBytes).
#if defined(__ANDROID__)
constexpr std::size_t kPlayListBytes = std::size_t{512} << 20;
#else
constexpr std::size_t kPlayListBytes = std::size_t{1024} << 20;
#endif

// The pictures read, by cache_key(); the readers' threads and the render thread share it.
struct Cache {
    std::mutex lock;
    std::unordered_map<std::string, CachedPicture> pictures;
    std::size_t bytes = 0;
    std::uint64_t uses = 0;
    std::size_t limit = static_cast<std::size_t>(kCacheBytes);
    // Bumped by configure(): a picture read for an older pack is not kept.
    std::uint64_t pack_generation = 0;
    // Whether the cache dropped a picture for room since configure(), for one log line.
    bool told_full = false;
};

// Atlases already composed, by what they were made from (composed_atlas).
struct Atlases {
    std::mutex lock;
    std::vector<ComposedAtlas> composed;
    std::uint64_t uses = 0;
    std::uint64_t generation = 0;
};

// The picture in the cache for `key`, marked used; empty when it is not there.
Picture cached_only(const std::string& key);
// The picture of `path` at `alpha`, from the cache or read and cached.
Picture read_cached(const fs::path& path, AlphaScale alpha, Hold hold = Hold::No);
// The cache's key of a picture.
std::string cache_key(const fs::path& path, AlphaScale alpha);
// Whether the cache has room left for precaching.
bool room_left();
// The bytes a picture holds in the cache: its texels and its blocks.
std::size_t picture_bytes(const Picture& picture);

// A picture read ahead (preload): its file and the alpha scale it is read at.
struct Ahead {
    fs::path path;        // The picture's file.
    AlphaScale alpha;     // The scale a texture asks for it at, which is part of its cache key.
    bool played = false;  // From the play list, which kPlayListBytes bounds.
};

// Reads pictures on its own threads: the ones the game asked for first, then those read ahead
// (preload), in the order given, until the cache is full.
class Loader {
public:
    Loader() = default;

    // Ends the readers, each after the picture it reads.
    ~Loader() { stop(); }

    Loader(const Loader&) = delete;
    Loader& operator=(const Loader&) = delete;

    // The picture is not read yet: it is queued, and `pending` says the caller should ask again
    // once ready_version() changes.
    Picture get(const fs::path& path, AlphaScale alpha, bool& pending) {
        const std::string key = cache_key(path, alpha);

        // A picture already cached needs no read.
        if (auto found = cached_only(key)) {
            return found;
        }

        {
            const std::lock_guard guard(m_lock);

            // A picture that failed once is not read again.
            if (m_failed.contains(key)) {
                return {};
            }

            // Queue a picture once, however many textures ask for it.
            if (m_wanted.insert(key).second) {
                m_urgent.push_back({path, alpha, key});
            }

            start();
        }
        m_wake.notify_one();
        pending = true;

        return {};
    }

    // Reads `list` ahead, after the pictures the game asks for, in place of any list before.
    void precache(std::vector<Ahead> list) {
        {
            const std::lock_guard guard(m_lock);
            m_ahead = std::move(list);
            m_next = 0;
            m_played_bytes = 0;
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

        // Wait for each reader to finish its picture.
        for (JoiningThread& thread : m_threads) {
            thread.join();
        }
    }

    [[nodiscard]] std::uint64_t version() const {
        return m_version.load(std::memory_order_relaxed);
    }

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
        bool urgent = false;  // a texture waits for it
        bool played = false;  // read ahead from the play list (Ahead::played)
    };

    void start() {
        // Several readers: a picture waits less behind a big one, and storage reads overlap.
        if (!m_started) {
            m_started = true;

            // The readers start on the first request, not before.
            for (unsigned n = 0; n < kReaders; ++n) {
                m_threads.emplace_back([this] { run(); });
            }
        }
    }

    // The next job, the pictures the game waits for before the precache list; nothing once stop()
    // is called.
    std::optional<Job> take_job() {
        std::unique_lock guard(m_lock);

        m_wake.wait(guard, [&] { return m_stop || !m_urgent.empty() || m_next < m_ahead.size(); });

        // stop() ends the reader here, after the picture it was reading.
        if (m_stop) {
            return std::nullopt;
        }

        // The pictures the game waits for come before the precache list.
        if (!m_urgent.empty()) {
            Job job = std::move(m_urgent.front());

            m_urgent.pop_front();
            job.urgent = true;
            return job;
        }

        const Ahead& ahead = m_ahead[m_next++];
        Job job{ahead.path, ahead.alpha, cache_key(ahead.path, ahead.alpha), false, ahead.played};

        return job;
    }

    // Notes the job done: a picture that failed is not asked for again, and the version moves on
    // for one a texture waited for.
    void finish_job(const Job& job, bool ok) {
        const std::lock_guard guard(m_lock);

        // A picture that could not be read is remembered so it is not asked for again.
        if (!ok) {
            m_failed.insert(job.key);
        }

        // A picture a texture waits for: its conversion is made again. Once the queue is
        // empty, or at most every 50 ms, so that a burst of pictures does not have every
        // waiting texture made again for each one.
        const auto now = std::chrono::steady_clock::now();

        m_dirty = m_wanted.erase(job.key) != 0 || m_dirty;

        // Bump the version when a waited-for picture arrived, at most every 50 ms during a
        // burst.
        if (m_dirty && (m_urgent.empty() || now - m_last_bump >= std::chrono::milliseconds(50))) {
            m_version.fetch_add(1, std::memory_order_relaxed);
            m_last_bump = now;
            m_dirty = false;
        }
    }

    void run() {
        // Each reader takes one job per pass, and returns once stop() is called.
        for (;;) {
            const std::optional<Job> job = take_job();

            // stop() was called.
            if (!job) {
                return;
            }

            // Precaching stops once the cache is nearly full; the rest of its list is dropped.
            if (!job->urgent && !room_left()) {
                const std::lock_guard guard(m_lock);

                m_next = m_ahead.size();
                continue;
            }

            // The play list's pictures past their share are left to be read when they show.
            if (job->played && played_bytes() >= kPlayListBytes) {
                continue;
            }

            finish_job(*job, read_job(*job));
        }
    }

    // Reads `job`'s picture, unless it is cached already; false when it cannot be read.
    bool read_job(const Job& job) {
        // A picture cached already is not read again.
        if (cached_only(job.key)) {
            return true;
        }

        const Picture picture = read_cached(job.path, job.alpha);

        // A play list picture counts to the list's share.
        if (job.played && picture) {
            const std::lock_guard guard(m_lock);

            m_played_bytes += picture_bytes(picture);
        }

        return static_cast<bool>(picture);
    }

    // The bytes of play list pictures read since the list was given.
    std::size_t played_bytes() {
        const std::lock_guard guard(m_lock);

        return m_played_bytes;
    }

    std::mutex m_lock;
    std::condition_variable m_wake;
    std::deque<Job> m_urgent;
    std::set<std::string> m_wanted;
    std::set<std::string> m_failed;
    std::vector<Ahead> m_ahead;
    std::size_t m_next = 0;
    // The bytes of the play list's pictures read ahead since precache() (kPlayListBytes).
    std::size_t m_played_bytes = 0;
    std::atomic<std::uint64_t> m_version{0};
    bool m_dirty = false;
    std::chrono::steady_clock::time_point m_last_bump{};
    // Threads reading pictures: storage and decoding overlap, without crowding the game's cores.
    static constexpr unsigned kReaders = 3;
    bool m_started = false;
    bool m_stop = false;
    std::vector<JoiningThread> m_threads;
};

// The pack: its names, read by configure() on the game's thread, its cache, its atlases and its
// readers. The loader is last, so that its threads stop before the rest goes.
struct State {
    std::unordered_map<std::string, fs::path> files;
    LoadPng read_png = nullptr;
    std::unordered_map<std::string, std::vector<Crop>> crops;
    std::unordered_set<std::uint32_t> crop_formats;
    // The region sizes the pack names, with their format bits: a draw hashes its region only when
    // the pack may hold a picture of that size.
    std::set<std::tuple<std::uint32_t, int, int>> region_sizes;
    // Whether the GPU takes BC1 to BC3 blocks (take_blocks).
    std::atomic<bool> blocks_taken{false};
    // Whether a DDS without mip levels was seen since configure(), for one log line.
    std::atomic<bool> told_one_level{false};
    // Pictures read from storage since configure(), for a capture (cache_stats).
    std::atomic<std::uint64_t> pictures_read{0};
    std::atomic<bool> async_loading{true};
    std::atomic<bool> precaching{false};
    // The launcher reads this log line to tell the player why a pack changes nothing.
    std::atomic<bool> told_first_use{false};
    // The pack's folder (configure), which the play list names its pictures under.
    fs::path root;
    // The play list (set_play_list): its file, and its pictures as their lines (play_line).
    // Guarded by `play_lock`: lookups note pictures on the render thread, preload() reads them on
    // any thread.
    std::mutex play_lock;
    fs::path play_list;
    std::set<std::string> play_pictures;
    Cache cache;
    Atlases atlases;
    Loader loader;
};

State& state() {
    static State s;

    return s;
}

// Pack names and diagnostics use UTF-8 without passing through the Windows ANSI code page.
std::string path_text(const fs::path& path) {
    const auto utf8 = path.u8string();

    return {utf8.begin(), utf8.end()};
}

std::string lowercase(std::string value) {
    // Lower each character on its own; file names are compared without case.
    for (char& c : value) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }

    return value;
}

std::string key(std::uint64_t texture, std::uint64_t palette, std::uint32_t bits) {
    return std::format("{:x}-{:x}-{:08x}", texture, palette, bits);
}

// The key of a part of a texture that PCSX2 names by its size (`-r64x32`). A size of 0 is a side
// the draw's CLAMP leaves whole.
std::string region_key(
    std::uint64_t texture, std::uint64_t palette, std::array<int, 2> size, std::uint32_t bits
) {
    return std::format("{:x}-{:x}-r{}x{}-{:08x}", texture, palette, size[0], size[1], bits);
}

template <class Integer>
bool hex(std::string_view part, Integer& value) {
    const auto end = part.data() + part.size();
    // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): from_chars is given the end
    const auto result = std::from_chars(part.data(), end, value, 16);

    return result.ec == std::errc{} && result.ptr == end;
}

// Where a PCSX2 name keeps TEXA (documented: PCSX2's GSTextureReplacements.cpp, TextureName).
constexpr int kTa0Shift = 15;
constexpr int kAemShift = 23;
constexpr int kTa1Shift = 24;

// Whether a format takes alpha from TEXA, which PCSX2 then puts in the name: 24 and 16-bit colour.
bool takes_texa(std::uint8_t psm) {
    return psm == gs::kPsmct24 || psm == gs::kPsmct16 || psm == gs::kPsmct16s;
}

std::uint32_t texture_bits(const gs::Tex0& tex0, const gs::Texa& texa = {}) {
    std::uint32_t bits = tex0.psm | (tex0.tw << 6) | (tex0.th << 10);

    // TEXA changes the colours of these formats, so the same texels make another picture.
    if (takes_texa(tex0.psm)) {
        bits |= (std::uint32_t{texa.ta0} << kTa0Shift) | (std::uint32_t{texa.aem} << kAemShift)
                | (std::uint32_t{texa.ta1} << kTa1Shift);
    }

    return bits;
}

// The formats PCSX2 names that the port hashes the same way: colour and indexed textures.
bool named_format(std::uint8_t psm) {
    // The formats a game texture comes in; PCSX2 hashes depth formats too, which no game samples.
    switch (psm) {
        case gs::kPsmct32:
        case gs::kPsmct24:
        case gs::kPsmct16:
        case gs::kPsmct16s:
        case gs::kPsmt8:
        case gs::kPsmt8h:
        case gs::kPsmt4:
        case gs::kPsmt4hl:
        case gs::kPsmt4hh:
            return true;
        default:  // depth formats, which the games do not sample
            return false;
    }
}

// Old names carry the region's corners: X's min and max (exclusive) in the low word, Y's in the
// high word, 16 bits each (documented: PCSX2's SourceRegion).
constexpr int kMinXShift = 0;
constexpr int kMaxXShift = 16;
constexpr int kMinYShift = 32;
constexpr int kMaxYShift = 48;

// One side of an old name's corners.
int corner(std::uint64_t area, int shift) {
    return static_cast<int>((area >> shift) & 0xffff);
}

// Adds an old region name of an 8-bit texture as a crop, which the pool composes into an atlas
// even past TW and TH (replace_crops).
void add_crop(
    std::uint64_t area,
    std::uint64_t texture,
    std::uint64_t palette,
    std::uint32_t bits,
    const fs::path& path
) {
    State& s = state();

    Crop crop{
        corner(area, kMinXShift),
        corner(area, kMinYShift),
        corner(area, kMaxXShift),
        corner(area, kMaxYShift),
        texture,
        path
    };
    const auto tw = (bits >> 6) & 15u;
    const auto th = (bits >> 10) & 15u;

    // A side the region leaves whole is the texture's.
    if (crop.left == 0 && crop.right == 0) {
        crop.right = 1 << tw;
    }

    // The same for the rows.
    if (crop.top == 0 && crop.bottom == 0) {
        crop.bottom = 1 << th;
    }

    // A crop that is empty, or past the GS's largest texture, is no picture a draw can use.
    if (crop.right > crop.left && crop.bottom > crop.top && crop.right <= kMaxTextureSide
        && crop.bottom <= kMaxTextureSide) {
        s.crops[key(0, palette, bits)].push_back(std::move(crop));
        s.crop_formats.insert(bits);
    }
}

// A `64x32` region part: its width and height.
std::optional<std::array<int, 2>> region_size(std::string_view part) {
    const auto x = part.find('x');
    std::array<int, 2> size{};

    // Both sides are whole decimal numbers, as PCSX2 writes them.
    if (x == std::string_view::npos
        // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): from_chars is given the end
        || std::from_chars(part.data(), part.data() + x, size[0]).ptr != part.data() + x
        || std::from_chars(part.data() + x + 1, part.data() + part.size(), size[1]).ptr
               != part.data() + part.size()) {
        return std::nullopt;
    }

    return size;
}

// A name's dash-separated parts: two to four of them.
struct NameParts {
    std::array<std::string_view, 4> parts{};
    std::size_t count = 0;
};

// The parts of a name split on its dashes; nothing when it has more than four (a `-mip1` level,
// say, is another kind of file).
std::optional<NameParts> split_name(std::string_view name) {
    NameParts split;

    // Each pass takes the text up to the next dash, or to the end of the name.
    for (std::size_t from = 0; from <= name.size();) {
        const auto dash = std::min(name.find('-', from), name.size());

        // A fifth part makes another kind of file (a `-mip1` level, say).
        if (split.count == split.parts.size()) {
            return std::nullopt;
        }

        split.parts[split.count++] = name.substr(from, dash - from);
        from = dash + 1;
    }

    return split;
}

// The key of a name with region part `region` (after its `r`): by the region's size, which PCSX2
// writes now, or by the corners of older versions. An old 8-bit name is a crop (kept in `crops`),
// and gives no key; nor does a region part that is neither.
std::optional<std::string> region_name_key(
    std::string_view region,
    std::uint64_t texture,
    std::uint64_t palette,
    std::uint32_t bits,
    const fs::path& path
) {
    std::array<int, 2> size{};
    std::uint64_t area = 0;

    // Size names are what PCSX2 writes now; corner names come from older versions.
    if (const auto found = region_size(region)) {
        size = *found;
    } else if (hex(region, area) && area != 0) {
        // An old 8-bit name is a crop, which the pool composes past TW and TH too.
        if ((bits & 63u) == gs::kPsmt8) {
            add_crop(area, texture, palette, bits, path);
            return std::nullopt;
        }

        // PCSX2 reads any other old name by its region's size alone, so this does too.
        size =
            {corner(area, kMaxXShift) - corner(area, kMinXShift),
             corner(area, kMaxYShift) - corner(area, kMinYShift)};
    } else {
        return std::nullopt;
    }

    state().region_sizes.emplace(bits, size[0], size[1]);

    return region_key(texture, palette, size, bits);
}

// The key of a pack file's name, or nothing for a name no texture is looked up by: a crop (kept
// in `crops` instead) or another file. PCSX2's forms (GSTextureReplacements.cpp):
// `tex-bits`, `tex-pal-bits`, with `-rWxH-` (a region's size) or `-r<corners>-` (old) before bits.
std::optional<std::string> parse_key(std::string_view name, const fs::path& path) {
    const auto split = split_name(name);

    // More parts than a texture's name has.
    if (!split) {
        return std::nullopt;
    }

    const auto& [parts, count] = *split;
    std::uint64_t texture = 0;
    std::uint64_t palette = 0;
    std::uint32_t bits = 0;
    const std::string_view last = parts[count - 1];

    // The last part is the format bits, eight hex digits; the first is the texture's hash.
    if (count < 2 || last.size() != 8 || !hex(last, bits) || !hex(parts[0], texture)) {
        return std::nullopt;
    }

    // Older packs recorded TCC in bit 14. Modern PCSX2 ignores it.
    bits &= ~0x4000u;

    // The region is the part before the bits that starts with `r`; a palette hash never does.
    const bool has_region = count >= 3 && parts[count - 2].starts_with('r');
    const std::size_t palette_parts = count - 2 - (has_region ? 1 : 0);

    // At most one palette hash, between the texture's hash and the region.
    if (palette_parts > 1 || (palette_parts == 1 && !hex(parts[1], palette))) {
        return std::nullopt;
    }

    // A whole texture's name.
    if (!has_region) {
        return key(texture, palette, bits);
    }

    return region_name_key(parts[count - 2].substr(1), texture, palette, bits, path);
}

// A GS block's size in texels, for the formats PCSX2 hashes block by block (documented: PCSX2's
// GSLocalMemory.cpp, psm_t::bs).
constexpr std::array<int, 2> kBlock32{8, 8};
constexpr std::array<int, 2> kBlock8{16, 16};
constexpr std::array<int, 2> kBlock4{32, 16};

// A GS block is 256 bytes.
constexpr std::size_t kBlockBytes = 256;

// Where each texel of a block lies in the block's memory, for a format of `bits` per texel and
// `block` size: entry `unit` is the texel (y * width + x) stored there. `width_units` is a page's
// width in 64-texel units, which the swizzle needs to find block 0.
std::vector<std::uint16_t> block_order(
    std::uint8_t psm, std::array<int, 2> block, int bits, std::uint32_t width_units
) {
    std::vector<std::uint16_t> order(kBlockBytes * 8 / static_cast<std::size_t>(bits));
    const int nibbles = bits / 4;

    // Every texel of block 0, found where the swizzle puts it in memory.
    for (int y = 0; y < block[1]; ++y) {
        // Across the block's row.
        for (int x = 0; x < block[0]; ++x) {
            const auto unit = swizzle::nibble_address(psm, x, y, 0, width_units) / nibbles;

            order[unit] = static_cast<std::uint16_t>(y * block[0] + x);
        }
    }

    return order;
}

// The 4-bit index of texel `n` of a raster that packs two a byte, the first in the low nibble.
std::uint8_t nibble(std::span<const std::uint8_t> raster, std::size_t n) {
    const std::uint8_t pair = raster[n / 2];

    return static_cast<std::uint8_t>((n & 1) != 0 ? pair >> 4 : pair & 0x0F);
}

// 16-bit colour fields: five bits each for red, green and blue, then the alpha bit (documented).
constexpr std::uint32_t kField5 = 0x1F;
constexpr int kGreenShift = 5;
constexpr int kBlueShift = 10;
constexpr std::uint32_t kAlphaBit16 = 0x8000;

// A colour texel as PCSX2 expands it before it hashes it (GSBlock.h, Expand24to32 and
// Expand16to32): RGBA8 with TEXA's alpha. `n` counts texels in raster order.
std::array<std::uint8_t, 4> expanded_colour(
    std::span<const std::uint8_t> raster, std::uint8_t psm, const gs::Texa& texa, std::size_t n
) {
    // 32-bit texels are hashed as they are.
    if (psm == gs::kPsmct32) {
        return {raster[n * 4], raster[n * 4 + 1], raster[n * 4 + 2], raster[n * 4 + 3]};
    }

    // 24-bit texels take TA0, or no alpha when AEM is set and the texel is black.
    if (psm == gs::kPsmct24) {
        const std::array<std::uint8_t, 4> rgb{
            raster[n * 3], raster[n * 3 + 1], raster[n * 3 + 2], 0
        };
        const bool black = rgb[0] == 0 && rgb[1] == 0 && rgb[2] == 0;

        return {rgb[0], rgb[1], rgb[2], texa.aem && black ? std::uint8_t{0} : texa.ta0};
    }

    // 16-bit texels widen each field to its top bits; the alpha bit picks TA1 or TA0, and AEM
    // clears it for a texel that is all zero.
    const std::uint32_t c = raster[n * 2] | (std::uint32_t{raster[n * 2 + 1]} << 8);

    const auto field = [c](int shift) {
        return static_cast<std::uint8_t>(((c >> shift) & kField5) << 3);
    };
    const std::uint8_t alpha = (c & kAlphaBit16) != 0 ? texa.ta1 : texa.ta0;

    return {
        field(0),
        field(kGreenShift),
        field(kBlueShift),
        texa.aem && c == 0 ? std::uint8_t{0} : alpha
    };
}

// How a format's texels lie in a GS block as PCSX2 hashes it.
struct BlockLayout {
    std::array<int, 2> block;                 // the block's size in texels
    const std::vector<std::uint16_t>* order;  // block_order() of the format
    std::size_t bytes_per_unit;               // a texel's bytes, a whole one at least
    int bits;                                 // a texel's bits
};

// The block layout of 32-bit colour, 8 or 4-bit indices (`psm`); any other format is 32-bit's.
BlockLayout block_layout(std::uint8_t psm) {
    static const auto order32 = block_order(gs::kPsmct32, kBlock32, 32, 1);
    static const auto order8 = block_order(gs::kPsmt8, kBlock8, 8, 2);
    static const auto order4 = block_order(gs::kPsmt4, kBlock4, 4, 2);

    // 4-bit indices pack two texels a byte.
    if (psm == gs::kPsmt4) {
        return {kBlock4, &order4, 1, 4};
    }

    // 8-bit indices, a byte a texel.
    if (psm == gs::kPsmt8) {
        return {kBlock8, &order8, 1, 8};
    }

    return {kBlock32, &order32, 4, 32};
}

// The memory of the block at `at` (its first texel) of `raster`, `width` texels wide, in `bytes`.
void fill_block(
    std::span<std::uint8_t> bytes,
    std::span<const std::uint8_t> raster,
    const BlockLayout& layout,
    int width,
    std::array<int, 2> at
) {
    const std::vector<std::uint16_t>& order = *layout.order;

    std::fill(bytes.begin(), bytes.end(), std::uint8_t{0});

    // Each unit of the block's memory takes its texel's bits.
    for (std::size_t unit = 0; unit < order.size(); ++unit) {
        const int x = at[0] + order[unit] % layout.block[0];
        const int y = at[1] + order[unit] / layout.block[0];

        const auto n = static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
                       + static_cast<std::size_t>(x);

        // 4-bit units fill a byte two at a time, the even one in the low nibble.
        if (layout.bits == 4) {
            bytes[unit / 2] |= static_cast<std::uint8_t>(nibble(raster, n) << ((unit & 1) * 4));
        } else {
            std::memcpy(
                bytes.data() + unit * layout.bytes_per_unit,
                raster.data() + n * layout.bytes_per_unit,
                layout.bytes_per_unit
            );
        }
    }
}

// PCSX2's hash of the texels a whole-block texture covers: its GS blocks in raster block order,
// each 256 bytes as memory holds them (GSTextureCache.cpp, HashTextureLevel). `rows` may pass
// the region's bottom to the next whole block, as PCSX2 reads it.
std::optional<std::uint64_t> block_hash(
    std::span<const std::uint8_t> raster, std::uint8_t psm, int width, int columns, int rows
) {
    const BlockLayout layout = block_layout(psm);

    const std::size_t height =
        raster.size() * 8 / static_cast<std::size_t>(layout.bits) / static_cast<std::size_t>(width);

    // The region's last block row may pass the texels read: then nothing hashes as PCSX2's.
    if (static_cast<std::size_t>(rows) > height) {
        return std::nullopt;
    }

    XXH3_state_t state;

    XXH3_64bits_reset(&state);
    std::array<std::uint8_t, kBlockBytes> bytes{};

    // Blocks in raster order, a row of blocks at a time, as PCSX2 walks them.
    for (int by = 0; by < rows; by += layout.block[1]) {
        // Across the row of blocks.
        for (int bx = 0; bx < columns; bx += layout.block[0]) {
            fill_block(bytes, raster, layout, width, {bx, by});
            XXH3_64bits_update(&state, bytes.data(), bytes.size());
        }
    }

    return XXH3_64bits_digest(&state);
}

// The size of a GS block of `psm` in texels, for the formats PCSX2 can hash block by block, else
// nothing: their blocks hold other bits than the texture's (GSTextureCache.cpp, psm_t::fmsk).
std::optional<std::array<int, 2>> whole_block(std::uint8_t psm) {
    // Only formats whose block bytes are all texture bits are hashed block by block.
    switch (psm) {
        case gs::kPsmct32:
            return kBlock32;
        case gs::kPsmt8:
            return kBlock8;
        case gs::kPsmt4:
            return kBlock4;
        default:  // 24 and 16-bit colours and the high-bit indices are expanded first
            return std::nullopt;
    }
}

// PCSX2's hash of the texels of `tex0` in `region` (GSTextureCache.cpp, HashTextureLevel): whole
// GS blocks where it reads them so, else the texels row by row, indices as bytes and colours as
// RGBA8. `raster` is the texture's, rows of tex0.width() texels. Nothing when it lacks a texel.
std::optional<std::uint64_t> texture_hash(
    std::span<const std::uint8_t> raster,
    const gs::Tex0& tex0,
    const gs::Texa& texa,
    const Region& region
) {
    const int width = tex0.width();
    const int left = region.has_x ? region.left : 0;
    const int top = region.has_y ? region.top : 0;
    const int right = region.has_x ? region.right : width;
    const int bottom = region.has_y ? region.bottom : tex0.height();
    const int columns = right - left;
    const int rows = bottom - top;
    const auto block = whole_block(tex0.psm);

    // PCSX2 hashes whole blocks unless the texture is smaller than one, or a region moves it.
    if (block && columns >= (*block)[0] && rows >= (*block)[1] && !region.has_x && top == 0) {
        const int block_rows = (rows + (*block)[1] - 1) / (*block)[1] * (*block)[1];

        return block_hash(raster, tex0.psm, width, columns, block_rows);
    }

    const int bits = raster_bits(tex0.psm);
    const std::size_t texels = raster.size() * 8 / static_cast<std::size_t>(bits);

    // A raster that lacks a texel of the rectangle cannot give PCSX2's hash.
    if (right > width
        || static_cast<std::size_t>(bottom) * static_cast<std::size_t>(width) > texels) {
        return std::nullopt;
    }

    const bool indexed = palette_entries(tex0.psm) != 0;
    std::vector<std::uint8_t> row;
    XXH3_state_t state;

    // A row holds four bytes a texel at most (RGBA8).
    row.reserve(static_cast<std::size_t>(columns) * 4);
    XXH3_64bits_reset(&state);

    // Row by row, as PCSX2 hashes the texels it expanded.
    for (int y = top; y < bottom; ++y) {
        row.clear();

        // Each texel of the row, as one index byte or four colour bytes.
        for (int x = left; x < right; ++x) {
            const auto n = static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
                           + static_cast<std::size_t>(x);

            // Indices are one byte each, colours four (expanded_colour).
            if (indexed) {
                row.push_back(bits == 4 ? nibble(raster, n) : raster[n]);
            } else {
                const auto colour = expanded_colour(raster, tex0.psm, texa, n);

                row.insert(row.end(), colour.begin(), colour.end());
            }
        }

        XXH3_64bits_update(&state, row.data(), row.size());
    }

    return XXH3_64bits_digest(&state);
}

// Doubles the alpha of `picture`, clamped at 255 (AlphaScale::Full): the pack's pictures keep the
// GS scale, where 0x80 is opaque.
void double_alpha(Rgba8Image& picture) {
    // The alpha byte is the fourth of each texel.
    for (std::size_t a = 3; a < picture.pixels.size(); a += 4) {
        picture.pixels[a] = static_cast<std::uint8_t>(std::min(255, picture.pixels[a] * 2));
    }
}

// A DDS kept as its blocks, when its alpha fits them at `alpha`, with or without mip levels: a
// texture the game uploads or a 2D image draws one level anyway. A level texture that needs a
// chain gets texels instead (find_indexed8).
std::optional<Picture> dds_blocks(const fs::path& path, AlphaScale alpha) {
    auto blocks = read_dds_blocks(path);

    // A file that cannot be read as DDS blocks gives nothing, and the caller decodes it another
    // way.
    if (!blocks) {
        return std::nullopt;
    }

    // Packs made without mip levels cost a decode for every level texture: the log says so once.
    if (blocks->levels.size() == 1
        && !state().told_one_level.exchange(true, std::memory_order_relaxed)) {
        log::info(
            "PCSX2 texture pack: DDS files without mip levels; level textures are decoded to RGBA8"
        );
    }

    // At GS scale the blocks are kept as they are; at full scale only when their alpha could be
    // doubled.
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

// The picture in `path` at `alpha`: blocks (dds_blocks) when the GPU takes them, else RGBA8.
Picture load(const fs::path& path, AlphaScale alpha) {
    State& s = state();

    s.pictures_read.fetch_add(1, std::memory_order_relaxed);
    const bool dds = lowercase(path_text(path.extension())) == ".dds";

    // With blocks wanted, a DDS is kept as its blocks when it can be.
    if (dds && s.blocks_taken.load(std::memory_order_relaxed)) {
        // Blocks that do not fit fall through to the RGBA8 read below.
        if (auto picture = dds_blocks(path, alpha)) {
            return *picture;
        }
    }

    std::optional<Rgba8Image> image;

    // A DDS is read here; a PNG by the caller's loader, when it gave one.
    if (dds) {
        image = load_dds(path);
    } else if (s.read_png != nullptr) {
        image = s.read_png(path);
    }

    // A file that could not be read, or has no texels, gives an empty picture.
    if (!image || image->pixels.empty()) {
        return {};
    }

    // The file's alpha is GS scale (0x80 opaque); a full-scale caller wants it doubled.
    if (alpha == AlphaScale::Full) {
        double_alpha(*image);
    }

    return {std::make_shared<const Rgba8Image>(std::move(*image)), nullptr};
}

std::size_t picture_bytes(const Picture& picture) {
    return (picture.image != nullptr ? picture.image->pixels.size() : 0)
           + (picture.blocks != nullptr ? picture.blocks->bytes() : 0);
}

// The cache's largest limit: the device's memory less what the system and the rest of the game
// need, at most its share (kCacheShare), at least the floor. A small share (a sixteenth) let big
// packs be read from storage again and again. Precaching fills the same limit.
std::size_t cache_limit_for() {
    const std::uint64_t memory = system_info::memory_bytes();
    const std::uint64_t left = memory > kKeptForTheRest ? memory - kKeptForTheRest : 0;

    return static_cast<std::size_t>(std::max(std::min(left, memory / kCacheShare), kCacheBytes));
}

std::string cache_key(const fs::path& path, AlphaScale alpha) {
    return path_text(path) + (alpha == AlphaScale::Full ? "\x1f" : "\x1e");
}

// The most the cache may hold now: its limit, or less when the system has little memory left, but
// never under the floor. Called with the cache's lock held.
std::size_t limit_now(const Cache& cache) {
    const std::uint64_t available = system_info::available_memory_bytes();

    // A system that does not say leaves the limit as it is.
    if (available == 0) {
        return cache.limit;
    }

    return memory_limit(cache.bytes, cache.limit, available);
}

// Drops the least recently used pictures not held until `bytes` more fit the limit, or only held
// ones are left. Called with the cache's lock held.
void make_room(Cache& cache, std::size_t bytes) {
    const std::size_t limit = limit_now(cache);

    // Drop one picture per pass until the new one fits.
    while (cache.bytes + bytes > limit) {
        auto oldest = cache.pictures.end();

        // Find the least recently used picture that no loading level holds.
        for (auto it = cache.pictures.begin(); it != cache.pictures.end(); ++it) {
            // A held picture is skipped; of the rest, the one used longest ago wins.
            if (!it->second.held
                && (oldest == cache.pictures.end() || it->second.used < oldest->second.used)) {
                oldest = it;
            }
        }

        // Every picture left is held by a level that is loading: the cache goes past its limit
        // until release_held(), as the level keeps them all anyway.
        if (oldest == cache.pictures.end()) {
            return;
        }

        // The warning is logged once per pack.
        if (!cache.told_full) {
            cache.told_full = true;
            log::warn(
                "PCSX2 texture pack: the cache is full at {} MB and reads pictures again; a DDS "
                "(BC) pack takes 4 to 8 times less memory",
                limit >> 20
            );
        }

        cache.bytes -= oldest->second.bytes;
        cache.pictures.erase(oldest);
    }
}

// Read from the cache or load and cache the picture; `hold` keeps it there until release_held().
Picture read_cached(const fs::path& path, AlphaScale alpha, Hold hold) {
    Cache& cache = state().cache;
    const std::string key = cache_key(path, alpha);
    const bool held = hold == Hold::UntilReleased;
    std::uint64_t generation = 0;

    {
        const std::lock_guard guard(cache.lock);

        // A cached picture is marked used now, and held when this caller holds it.
        if (const auto found = cache.pictures.find(key); found != cache.pictures.end()) {
            found->second.used = ++cache.uses;
            found->second.held = found->second.held || held;
            return found->second.picture;
        }

        generation = cache.pack_generation;
    }
    auto picture = load(path, alpha);

    // A file that cannot be read is not cached.
    if (!picture) {
        return {};
    }

    const std::size_t bytes = picture_bytes(picture);
    const std::lock_guard guard(cache.lock);

    // Too big for the cache, or read for a pack (or block support) that has changed since.
    if ((bytes > cache.limit && !held) || generation != cache.pack_generation) {
        return picture;
    }

    make_room(cache, bytes);
    const auto [found, added] =
        cache.pictures.try_emplace(key, CachedPicture{picture, bytes, ++cache.uses, held});

    // Only a new entry adds to the total; another reader may have cached the same picture first.
    if (added) {
        cache.bytes += bytes;
    }

    return found->second.picture;
}

Picture cached_only(const std::string& key) {
    Cache& cache = state().cache;
    const std::lock_guard guard(cache.lock);

    // A cached picture is marked used now.
    if (const auto found = cache.pictures.find(key); found != cache.pictures.end()) {
        found->second.used = ++cache.uses;
        return found->second.picture;
    }

    return {};
}

bool room_left() {
    Cache& cache = state().cache;
    const std::lock_guard guard(cache.lock);

    return cache.bytes + (std::size_t{16} << 20) <= limit_now(cache);
}

// The RGBA8 texels of a picture from `path` at `alpha`, for the callers that change texels on the
// CPU (replace()). Blocks are decoded once, and the cache keeps the texels in their place: such a
// texture is drawn from texels, so holding both would only cost memory.
std::shared_ptr<const Rgba8Image> texels(
    const fs::path& path, AlphaScale alpha, const Picture& picture
) {
    // Texels the picture already has, or no blocks to decode, are given back as they are.
    if (picture.image != nullptr || picture.blocks == nullptr) {
        return picture.image;
    }

    auto image = std::make_shared<const Rgba8Image>(decode_blocks(*picture.blocks));
    Cache& cache = state().cache;
    const std::lock_guard guard(cache.lock);
    const auto found = cache.pictures.find(cache_key(path, alpha));

    // Kept only in place of the same blocks: the cache may have dropped or replaced them meanwhile.
    if (found == cache.pictures.end() || found->second.picture.blocks != picture.blocks) {
        return image;
    }

    cache.bytes -= found->second.bytes;
    found->second.picture = {image, nullptr};
    found->second.bytes = image->pixels.size();
    cache.bytes += found->second.bytes;

    return image;
}

// A picture for a texture: read now, or (with `pending`, when loading in the background is on)
// queued, and empty until it is ready.
Picture picture_for(const fs::path& path, AlphaScale alpha, bool* pending, Hold hold = Hold::No) {
    State& s = state();

    // A caller that can wait gets the picture from the background readers when they are on.
    if (pending != nullptr && s.async_loading) {
        return s.loader.get(path, alpha, *pending);
    }

    return read_cached(path, alpha, hold);
}

const std::vector<Crop>* crops_for(const gs::Tex0& tex0, std::span<const std::uint32_t> palette) {
    // Cropped replacements exist only for 8-bit indexed textures with a full 256-colour palette.
    if (tex0.psm != gs::kPsmt8 || palette.size() != 256) {
        return nullptr;
    }

    const auto& crops = state().crops;

    const auto found =
        crops.find(key(0, XXH3_64bits(palette.data(), palette.size_bytes()), texture_bits(tex0)));

    return found != crops.end() ? &found->second : nullptr;
}

// Atlases already composed, by what they were made from: a texture the game uploads again (or
// that was let go while unused and comes back) is not composed again. A few at most: each can
// be tens of MB.
constexpr std::size_t kAtlasesKept = 4;

// An atlas's largest side, and the most texels it may hold (64 MB of RGBA8).
constexpr int kMaxAtlasSide = 8192;
constexpr std::size_t kMaxAtlasTexels = std::size_t{16} * 1024 * 1024;

std::shared_ptr<const Rgba8Image> composed_atlas(std::uint64_t key) {
    Atlases& atlases = state().atlases;
    const std::lock_guard guard(atlases.lock);

    // Look for an atlas composed earlier from the same inputs.
    for (auto& atlas : atlases.composed) {
        // A match is marked used now, so the oldest atlas is the one dropped.
        if (atlas.key == key) {
            atlas.used = ++atlases.uses;
            return atlas.image;
        }
    }

    return nullptr;
}

// The atlases' generation now: an atlas composed for it is kept only while the pack stays.
std::uint64_t atlas_generation() {
    Atlases& atlases = state().atlases;
    const std::lock_guard guard(atlases.lock);

    return atlases.generation;
}

void keep_atlas(
    std::uint64_t key, std::uint64_t generation, std::shared_ptr<const Rgba8Image> image
) {
    Atlases& atlases = state().atlases;
    const std::lock_guard guard(atlases.lock);

    // An atlas composed for a pack that has changed since is not kept.
    if (generation != atlases.generation) {
        return;
    }

    // Make room by dropping the least recently used atlas.
    if (atlases.composed.size() >= kAtlasesKept) {
        atlases.composed.erase(
            std::ranges::min_element(atlases.composed, {}, &ComposedAtlas::used)
        );
    }

    atlases.composed.push_back({key, std::move(image), ++atlases.uses});
}

void forget_atlases() {
    Atlases& atlases = state().atlases;
    const std::lock_guard guard(atlases.lock);

    atlases.composed.clear();
    ++atlases.generation;
}

// A rectangle of an atlas: its first texel and its size.
struct Place {
    int x;
    int y;
    int width;
    int height;
};

// Copies `picture` scaled (nearest) into `place` of `atlas`. The source column of each texel is
// worked out once for the whole rectangle.
void blit_scaled(Rgba8Image& atlas, Place place, const Rgba8Image& picture) {
    std::vector<int> columns(static_cast<std::size_t>(place.width));

    // Work out the source column of each destination column once.
    for (int i = 0; i < place.width; ++i) {
        columns[static_cast<std::size_t>(i)] =
            static_cast<int>(std::int64_t{i} * picture.width / place.width);
    }

    // Copy each destination row from its nearest source row.
    for (int row = 0; row < place.height; ++row) {
        const int from = static_cast<int>(std::int64_t{row} * picture.height / place.height);

        const std::uint8_t* in =
            picture.pixels.data()
            + static_cast<std::size_t>(from) * static_cast<std::size_t>(picture.width) * 4;
        std::uint8_t* out =
            atlas.pixels.data()
            + (static_cast<std::size_t>(place.y + row) * static_cast<std::size_t>(atlas.width)
               + static_cast<std::size_t>(place.x))
                  * 4;

        // Copy each texel from its source column.
        for (int i = 0; i < place.width; ++i) {
            std::memcpy(
                out + static_cast<std::size_t>(i) * 4,
                in + static_cast<std::size_t>(columns[static_cast<std::size_t>(i)]) * 4,
                4
            );
        }
    }
}

void note_use() {
    // Log the first replacement once per pack.
    if (!state().told_first_use.exchange(true, std::memory_order_relaxed)) {
        log::info("PCSX2 texture pack: first texture replaced");
    }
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

// Notes the picture in `file` at `alpha`, met while playing, in the play list: once, and only
// while a play list is kept (set_play_list).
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

namespace {

// Where the pack's picture of a texture (or of `region` of it) is: its file, or nothing when the
// pack has none.
const fs::path* file_for(
    const gs::Tex0& tex0,
    const gs::Texa& texa,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    const Region& region = {}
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

// find() for a texture met while playing, not a level's own: its picture goes into the play list,
// so that the next runs read it ahead (preload).
Picture find_played(const fs::path& file, AlphaScale alpha, bool* pending) {
    learn_play_picture(file, alpha);

    return find(file, alpha, pending);
}

}  // namespace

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

bool may_have_crops(const gs::Tex0& tex0) {
    return state().crop_formats.contains(texture_bits(tex0));
}

std::array<int, 2> crop_extent(const gs::Tex0& tex0, std::span<const std::uint32_t> palette) {
    const auto* entries = crops_for(tex0, palette);

    // No crops for this texture leaves its extent as it is.
    if (!entries) {
        return {};
    }

    std::array extent{tex0.width(), tex0.height()};

    // The extent grows to hold every crop.
    for (const auto& crop : *entries) {
        extent[0] = std::max(extent[0], crop.right);
        extent[1] = std::max(extent[1], crop.bottom);
    }

    return extent;
}

namespace {

// What a crop atlas is made of: the texture, its indices over the crops' extent and its colours.
struct CropSource {
    const gs::Tex0& tex0;
    std::span<const std::uint8_t> raster;  // extent[0] x extent[1] indices
    std::span<const std::uint32_t> palette;
    std::array<int, 2> extent;
};

// A crop whose indices match, with its picture.
struct CropMatch {
    const Crop* crop;
    std::shared_ptr<const Rgba8Image> picture;
};

// The key of the atlas of `source`'s crops over `image`: the texels it covers, their colours and
// the picture under the crops (the original or a whole-texture replacement).
std::uint64_t crop_atlas_key(const CropSource& source, const Rgba8Image& image) {
    XXH3_state_t state;

    XXH3_64bits_reset(&state);
    const std::array<std::int32_t, 6> sizes{
        source.extent[0],
        source.extent[1],
        source.tex0.width(),
        source.tex0.height(),
        image.width,
        image.height
    };
    XXH3_64bits_update(&state, sizes.data(), sizeof(sizes));
    XXH3_64bits_update(&state, source.raster.data(), source.raster.size());
    XXH3_64bits_update(&state, source.palette.data(), source.palette.size_bytes());
    XXH3_64bits_update(&state, image.pixels.data(), image.pixels.size());

    return XXH3_64bits_digest(&state);
}

// Whether the indices under `crop` (of a raster `width` wide) are the crop's. PCSX2 hashes a
// region's expanded indices row by row, even for swizzled textures.
bool crop_matches(const Crop& crop, std::span<const std::uint8_t> raster, int width) {
    XXH3_state_t hash;

    XXH3_64bits_reset(&hash);

    // Hash the crop's rows of indices.
    for (int y = crop.top; y < crop.bottom; ++y) {
        XXH3_64bits_update(
            &hash,
            raster.data() + static_cast<std::ptrdiff_t>(y) * width + crop.left,
            static_cast<std::size_t>(crop.right - crop.left)
        );
    }

    return XXH3_64bits_digest(&hash) == crop.hash;
}

// The crops of `entries` whose texels match, with their pictures, into `matches`. True while any
// of them is still being read in the background (only with `pending`).
bool match_crops(
    const std::vector<Crop>& entries,
    const CropSource& source,
    bool* pending,
    std::vector<CropMatch>& matches
) {
    bool waiting = false;

    // Match each crop against the texture's indices.
    for (const auto& crop : entries) {
        // A crop past the texture's extent, or whose indices differ (another texture's), cannot
        // match.
        if (crop.right > source.extent[0] || crop.bottom > source.extent[1]
            || !crop_matches(crop, source.raster, source.extent[0])) {
            continue;
        }

        bool later = false;

        learn_play_picture(crop.file, AlphaScale::Gs);
        auto picture = texels(
            crop.file,
            AlphaScale::Gs,
            picture_for(crop.file, AlphaScale::Gs, pending != nullptr ? &later : nullptr)
        );
        waiting = waiting || later;

        // Only a picture that was read is used.
        if (picture) {
            matches.push_back({&crop, std::move(picture)});
        }
    }

    return waiting;
}

// Fills the atlas past the texture's own picture (`scale` atlas texels a texel) from the palette
// and the indices.
void fill_past_picture(Rgba8Image& atlas, const CropSource& source, std::array<int, 2> scale) {
    const auto [scale_x, scale_y] = scale;

    // Each row of the atlas.
    for (int y = 0; y < atlas.height; ++y) {
        const int sy = y / scale_y;
        const int from = sy < source.tex0.height() ? source.tex0.width() * scale_x : 0;

        // Inside the texture's rows only the part right of its picture is filled; below it,
        // the whole row.
        for (int x = from; x < atlas.width; ++x) {
            atlas.set_texel(
                x,
                y,
                source.palette
                    [source.raster[static_cast<std::size_t>(sy) * source.extent[0] + x / scale_x]]
            );
        }
    }
}

// The atlas of the matched crops' pictures over `image` and the palette's colours past it, at the
// scale the first match that fits sets; empty when none fits.
Rgba8Image compose_crops(
    const std::vector<CropMatch>& matches, const Rgba8Image& image, const CropSource& source
) {
    const auto [width, height] = source.extent;
    Rgba8Image atlas;
    int scale_x = 0;
    int scale_y = 0;

    // Draw each matched picture into the atlas over its crop.
    for (const auto& [crop, picture] : matches) {
        const int w = crop->right - crop->left;
        const int h = crop->bottom - crop->top;

        // The first match sets the atlas's scale, large enough for its picture and the image.
        if (atlas.pixels.empty()) {
            scale_x =
                std::max({1, (picture->width + w - 1) / w, image.width / source.tex0.width()});
            scale_y =
                std::max({1, (picture->height + h - 1) / h, image.height / source.tex0.height()});

            // A scale that would make the atlas too large skips this match; the next may set a
            // smaller one.
            if (scale_x > kMaxAtlasSide / width || scale_y > kMaxAtlasSide / height
                || kMaxAtlasTexels < static_cast<std::size_t>(width * scale_x) * height * scale_y) {
                continue;
            }

            atlas = Rgba8Image(width * scale_x, height * scale_y);
            // Under the crops: the texture's own picture over its extent, the palette's colours
            // past it.
            blit_scaled(
                atlas, {0, 0, source.tex0.width() * scale_x, source.tex0.height() * scale_y}, image
            );
            fill_past_picture(atlas, source, {scale_x, scale_y});
        }

        blit_scaled(
            atlas, {crop->left * scale_x, crop->top * scale_y, w * scale_x, h * scale_y}, *picture
        );
        log::verbose("PCSX2 cropped texture: {}", path_text(crop->file.filename()));
    }

    return atlas;
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): public API with six inputs, kept for its callers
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

    // No crops, an extent smaller than the texture, a raster of the wrong size or no picture:
    // nothing is replaced.
    if (!entries || width < tex0.width() || height < tex0.height()
        || raster.size() != static_cast<std::size_t>(width) * height || image.pixels.empty()) {
        return false;
    }

    const CropSource source{tex0, raster, palette, extent};
    const std::uint64_t atlas_key = crop_atlas_key(source, image);

    // An atlas composed earlier from the same inputs is used as it is.
    if (auto found = composed_atlas(atlas_key)) {
        image = *found;
        note_use();
        return true;
    }

    const std::uint64_t generation = atlas_generation();
    // The crops whose texels match, with their pictures. While any of them is still being read in
    // the background the original is drawn: the atlas is composed once, when all are ready, not
    // again for each picture as it arrives.
    std::vector<CropMatch> matches;

    // Some picture is still being read: the original is drawn and the caller asks again.
    if (match_crops(*entries, source, pending, matches)) {
        *pending = true;
        return false;
    }

    Rgba8Image atlas = compose_crops(matches, image, source);

    // No crop could be drawn, so nothing is replaced.
    if (atlas.pixels.empty()) {
        return false;
    }

    auto shared = std::make_shared<const Rgba8Image>(std::move(atlas));

    image = *shared;
    keep_atlas(atlas_key, generation, std::move(shared));
    note_use();

    return true;
}

Region source_region(const gs::Tex0& tex0, const gs::Clamp& clamp) {
    Region region;
    const auto columns = static_cast<std::uint32_t>(tex0.width());
    const auto rows = static_cast<std::uint32_t>(tex0.height());

    // REGION_CLAMP samples MINU to MAXU, a part when it is narrower than the texture or lies past
    // it. REGION_REPEAT keeps the bits of MAXU under the mask MINU. (documented: PCSX2's
    // SourceRegion::Create.)
    if (clamp.wms == gs::Wrap::RegionClamp && clamp.maxu >= clamp.minu) {
        const std::uint32_t width = clamp.maxu - clamp.minu + 1;

        // Only a part: narrower than the texture, or past its edge.
        if (width < columns || clamp.maxu >= columns) {
            region.has_x = true;
            region.left = static_cast<int>(clamp.minu);
            region.right = static_cast<int>(clamp.maxu + 1);
        }
    } else if (clamp.wms == gs::Wrap::RegionRepeat && clamp.minu != 0) {
        const std::uint32_t width = ((clamp.minu | clamp.maxu) - clamp.maxu) + 1;

        // Only a part: the masked width is narrower, or the fixed bits move it.
        if (width < columns || (clamp.maxu != 0 && width <= columns)) {
            region.has_x = true;
            region.left = static_cast<int>(clamp.maxu);
            region.right = static_cast<int>((clamp.minu | clamp.maxu) + 1);
        }
    }

    // The rows, as the columns.
    if (clamp.wmt == gs::Wrap::RegionClamp && clamp.maxv >= clamp.minv) {
        const std::uint32_t height = clamp.maxv - clamp.minv + 1;

        // Only a part, as for the columns.
        if (height < rows || clamp.maxv >= rows) {
            region.has_y = true;
            region.top = static_cast<int>(clamp.minv);
            region.bottom = static_cast<int>(clamp.maxv + 1);
        }
    } else if (clamp.wmt == gs::Wrap::RegionRepeat && clamp.minv != 0) {
        const std::uint32_t height = ((clamp.minv | clamp.maxv) - clamp.maxv) + 1;

        // Only a part, as for the columns.
        if (height < rows || (clamp.maxv != 0 && height <= rows)) {
            region.has_y = true;
            region.top = static_cast<int>(clamp.maxv);
            region.bottom = static_cast<int>((clamp.minv | clamp.maxv) + 1);
        }
    }

    return region;
}

bool may_have_region(const gs::Tex0& tex0, const gs::Texa& texa, const Region& region) {
    const auto size = region.size();

    return region && state().region_sizes.contains({texture_bits(tex0, texa), size[0], size[1]});
}

namespace {

// The key of the atlas of the picture in `file` over `image` at `region`'s place.
std::uint64_t region_atlas_key(
    const fs::path& file, const std::array<std::int32_t, 4>& corners, const Rgba8Image& image
) {
    XXH3_state_t state;

    XXH3_64bits_reset(&state);
    const std::string name = path_text(file);

    const std::array<std::int32_t, 6> place{
        corners[0], corners[1], corners[2], corners[3], image.width, image.height
    };

    XXH3_64bits_update(&state, name.data(), name.size());
    XXH3_64bits_update(&state, place.data(), sizeof(place));
    XXH3_64bits_update(&state, image.pixels.data(), image.pixels.size());

    return XXH3_64bits_digest(&state);
}

// The texture `tex0` as `image` shows it, at the picture's scale (or the image's, when it is
// larger), with `picture` over the corners (left, top, right, bottom); empty when the atlas would
// be too big. The same limits as a crop atlas.
Rgba8Image region_atlas(
    const gs::Tex0& tex0,
    const Rgba8Image& image,
    const Rgba8Image& picture,
    const std::array<std::int32_t, 4>& corners
) {
    const auto [left, top, right, bottom] = corners;
    const int width = right - left;
    const int height = bottom - top;

    const int scale_x =
        std::max({1, (picture.width + width - 1) / width, image.width / tex0.width()});
    const int scale_y =
        std::max({1, (picture.height + height - 1) / height, image.height / tex0.height()});

    // Too big an atlas: the region keeps the game's texels.
    if (scale_x > kMaxAtlasSide / tex0.width() || scale_y > kMaxAtlasSide / tex0.height()
        || kMaxAtlasTexels < static_cast<std::size_t>(tex0.width() * scale_x)
                                 * static_cast<std::size_t>(tex0.height() * scale_y)) {
        return {};
    }

    Rgba8Image atlas(tex0.width() * scale_x, tex0.height() * scale_y);

    blit_scaled(atlas, {0, 0, atlas.width, atlas.height}, image);
    blit_scaled(atlas, {left * scale_x, top * scale_y, width * scale_x, height * scale_y}, picture);

    return atlas;
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): public API with seven inputs, kept for its callers
bool replace_region(
    Rgba8Image& image,
    const gs::Tex0& tex0,
    const gs::Texa& texa,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    const Region& region,
    bool* pending
) {
    const std::array<std::int32_t, 4> corners{
        region.has_x ? region.left : 0,
        region.has_y ? region.top : 0,
        region.has_x ? region.right : tex0.width(),
        region.has_y ? region.bottom : tex0.height()
    };

    // A region past the texture's TW or TH reads other memory: such names are not looked up.
    if (!may_have_region(tex0, texa, region) || image.pixels.empty() || corners[2] > tex0.width()
        || corners[3] > tex0.height()) {
        return false;
    }

    const fs::path* file = file_for(tex0, texa, raster, palette, region);

    const auto picture =
        file != nullptr ? texels(*file, AlphaScale::Gs, find_played(*file, AlphaScale::Gs, pending))
                        : nullptr;

    // The pack has no picture of this region, or it is still being read.
    if (!picture) {
        return false;
    }

    // The atlas of the same picture over the same texture is kept: the pool converts a texture
    // again after it goes unused for a while.
    const std::uint64_t atlas_key = region_atlas_key(*file, corners, image);

    // Composed before from the same picture and texture.
    if (auto found = composed_atlas(atlas_key)) {
        image = *found;
        return true;
    }

    const std::uint64_t generation = atlas_generation();
    Rgba8Image atlas = region_atlas(tex0, image, *picture, corners);

    // Too big an atlas: the region keeps the game's texels.
    if (atlas.pixels.empty()) {
        return false;
    }

    auto shared = std::make_shared<const Rgba8Image>(std::move(atlas));

    image = *shared;
    keep_atlas(atlas_key, generation, std::move(shared));
    log::verbose("PCSX2 region texture: {}", path_text(file->filename()));

    return true;
}

// NOLINTNEXTLINE(readability-function-size): public API with six inputs, kept for its callers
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
