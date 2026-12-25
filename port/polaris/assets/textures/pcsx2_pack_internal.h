// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the files of PCSX2 packs share: the pack's state and its names (pcsx2_pack.cpp).

#pragma once

#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

#include "common/joining_thread.h"
#include "polaris/assets/textures/pcsx2_pack.h"

namespace openrac::renderer::pcsx2_pack {

namespace fs = std::filesystem;

// Pack names and diagnostics use UTF-8 without passing through the Windows ANSI code page.
std::string path_text(const fs::path& path);

std::string lowercase(std::string value);

std::string key(std::uint64_t texture, std::uint64_t palette, std::uint32_t bits);

// The key of a part of a texture that PCSX2 names by its size (`-r64x32`). A size of 0 is a side
// the draw's CLAMP leaves whole.
std::string region_key(
    std::uint64_t texture, std::uint64_t palette, std::array<int, 2> size, std::uint32_t bits
);

std::uint32_t texture_bits(const gs::Tex0& tex0, const gs::Texa& texa = {});

// The formats PCSX2 names that the port hashes the same way: colour and indexed textures.
bool named_format(std::uint8_t psm);

// The key of a pack file's name, or nothing for a name no texture is looked up by: a crop (kept
// in `crops` instead) or another file. PCSX2's forms (GSTextureReplacements.cpp):
// `tex-bits`, `tex-pal-bits`, with `-rWxH-` (a region's size) or `-r<corners>-` (old) before bits.
std::optional<std::string> parse_key(std::string_view name, const fs::path& path);

// PCSX2's hash of the texels of `tex0` in `region` (GSTextureCache.cpp, HashTextureLevel): whole
// GS blocks where it reads them so, else the texels row by row, indices as bytes and colours as
// RGBA8. `raster` is the texture's, rows of tex0.width() texels. Nothing when it lacks a texel.
std::optional<std::uint64_t> texture_hash(
    std::span<const std::uint8_t> raster,
    const gs::Tex0& tex0,
    const gs::Texa& texa,
    const Region& region
);

// The picture in `path` at `alpha`: blocks (dds_blocks) when the GPU takes them, else RGBA8.
Picture load(const fs::path& path, AlphaScale alpha);

// The bytes a picture holds in the cache: its texels and its blocks.
std::size_t picture_bytes(const Picture& picture);

// The cache's key of a picture.
std::string cache_key(const fs::path& path, AlphaScale alpha);

// The picture of `path` at `alpha`, from the cache or read and cached.
Picture read_cached(const fs::path& path, AlphaScale alpha, Hold hold = Hold::No);

// The picture in the cache for `key`, marked used; empty when it is not there.
Picture cached_only(const std::string& key);

// Whether the cache has room left for precaching.
bool room_left();

// The RGBA8 texels of a picture from `path` at `alpha`, for the callers that change texels on the
// CPU (replace()). Blocks are decoded once, and the cache keeps the texels in their place: such a
// texture is drawn from texels, so holding both would only cost memory.
std::shared_ptr<const Rgba8Image> texels(
    const fs::path& path, AlphaScale alpha, const Picture& picture
);

// A picture for a texture: read now, or (with `pending`, when loading in the background is on)
// queued, and empty until it is ready.
Picture picture_for(const fs::path& path, AlphaScale alpha, bool* pending, Hold hold = Hold::No);

void forget_atlases();

void note_use();

// Notes the picture in `file` at `alpha`, met while playing, in the play list: once, and only
// while a play list is kept (set_play_list).
void learn_play_picture(const fs::path& file, AlphaScale alpha);

// Where the pack's picture of a texture (or of `region` of it) is: its file, or nothing when the
// pack has none.
const fs::path* file_for(
    const gs::Tex0& tex0,
    const gs::Texa& texa,
    std::span<const std::uint8_t> raster,
    std::span<const std::uint32_t> palette,
    const Region& region = {}
);

// The pack's picture of an indexed texture in `file`, shared with the cache; empty when its file
// is unreadable, or (with `pending`) it is still being read.
Picture find(const fs::path& file, AlphaScale alpha, bool* pending, Hold hold = Hold::No);

// find() for a texture met while playing, not a level's own: its picture goes into the play list,
// so that the next runs read it ahead (preload).
Picture find_played(const fs::path& file, AlphaScale alpha, bool* pending);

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
inline constexpr std::uint64_t kCacheBytes = std::uint64_t{256} << 20;
inline constexpr std::uint64_t kKeptForTheRest = std::uint64_t{3} << 30;
inline constexpr std::uint64_t kCacheShare = 4;
#else
inline constexpr std::uint64_t kCacheBytes = std::uint64_t{512} << 20;
inline constexpr std::uint64_t kKeptForTheRest = std::uint64_t{4} << 30;
inline constexpr std::uint64_t kCacheShare = 2;
#endif

// The most the play list's pictures may take when they are read ahead (preload): those past it
// are read when they show. A long play list cannot fill the memory before a level does. The same
// as a texture pack's (texture_pack.h, kMaxKeptPictureBytes).
#if defined(__ANDROID__)
inline constexpr std::size_t kPlayListBytes = std::size_t{512} << 20;
#else
inline constexpr std::size_t kPlayListBytes = std::size_t{1024} << 20;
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

State& state();

// Drops the least recently used pictures not held until `bytes` more fit the limit, or only held
// ones are left. Called with the cache's lock held.
void make_room(Cache& cache, std::size_t bytes);

}  // namespace openrac::renderer::pcsx2_pack
