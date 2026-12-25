// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the files of texture packs share (texture_pack.cpp).

#pragma once

#include <atomic>
#include <mutex>
#include <set>
#include <unordered_map>

#include "common/joining_thread.h"
#include "polaris/assets/textures/texture_pack.h"

namespace openrac::renderer::texture_pack {

namespace fs = std::filesystem;

struct State {
    std::mutex lock;  // levels load on another thread than the 2D layer converts on
    Io io;
    // The pack's still pictures by hash, the one to use first at the front (still_rank).
    std::unordered_map<std::uint64_t, std::vector<fs::path>> files;
    // The pack's animations by hash: a folder of frames or a GIF, and those read so far.
    std::unordered_map<std::uint64_t, fs::path> animated;
    std::unordered_map<std::uint64_t, std::shared_ptr<const Animation>> animations;
    std::size_t animation_bytes = 0;

    // Still pictures already read, by hash (kMaxKeptPictureBytes); `used` orders them by last use.
    struct Kept {
        std::shared_ptr<const Picture> picture;
        std::size_t bytes = 0;
        std::uint64_t used = 0;
        BlockFormat blocks = BlockFormat::None;  // the block format a KTX2 was read for
    };

    std::unordered_map<std::uint64_t, Kept> kept;
    std::size_t kept_bytes = 0;
    std::uint64_t uses = 0;
    std::uint64_t kept_version = 0;  // one more each picture kept
    // Pictures a texture waits for, read before the rest (Origin::later).
    std::vector<TextureId> urgent;
    // A loading level's pictures, read ahead together (read_level_pictures()).
    std::unordered_map<std::uint64_t, Picture> level_ahead;
    // Pictures met while playing, and the file that keeps them for the next run (set_play_list()).
    std::set<std::uint64_t> play_pictures;
    bool play_list_known = false;  // the file listed some when it was read
    fs::path play_list;
    // Pictures met as a level's texture: not read ahead (preload()).
    std::set<std::uint64_t> level_pictures;
    fs::path pack;
    // One more each configure(), so that a read ahead of an old pack is dropped.
    unsigned generation = 0;
    fs::path dump;
    LevelNamer level_name = nullptr;
    std::unordered_map<std::uint64_t, fs::path> dumped;  // where each dumped texture lies, by hash
    std::set<std::uint64_t> written;  // the dumped textures this run wrote (undump())
    std::set<std::uint64_t> grouped;  // first hashes of the cycles written under Animated/
    // The GPU's block format (set_block_format()), read without the lock.
    std::atomic<BlockFormat> block_format{BlockFormat::None};
    // Whether the pack's pictures are shown (set_shown()), and one more each change.
    std::atomic<bool> shown{true};
    std::atomic<std::uint64_t> shown_version{0};
    // preload()'s thread, last so that it stops before the rest goes; `reading` while it works.
    bool reading = false;
    bool read_again = false;
    std::atomic<bool> stop_reading{false};
    JoiningThread reader;

    State() = default;

    ~State() { stop_reading = true; }

    State(const State&) = delete;
    State& operator=(const State&) = delete;
    State(State&&) = delete;
    State& operator=(State&&) = delete;
};

inline State& state() {
    static State s;

    return s;
}

// Writes or moves the texture's dump file; the lock is held.
void dump(State& s, std::uint64_t hash, const Rgba8Image& image, const Origin& origin);

}  // namespace openrac::renderer::texture_pack
