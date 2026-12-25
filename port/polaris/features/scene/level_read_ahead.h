// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reads a level's pictures and models on other threads while load_level goes through them in
// order. The load gets the same data in the same order; it only waits less.

#pragma once

#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/joining_thread.h"
#include "polaris/assets/textures/texture.h"

struct cgltf_data;

namespace openrac::scene {

// Frees a parsed glTF file with cgltf_free.
struct GltfFree {
    void operator()(cgltf_data* data) const;
};

// A parsed glTF file.
using GltfPtr = std::unique_ptr<cgltf_data, GltfFree>;

// Decodes the PNG at `path` as RGBA; null when it cannot be read, with the reason in `error`.
std::optional<renderer::Rgba8Image> read_picture(const std::string& path, std::string& error);

// A level's models and the pictures they name, being read ahead by worker threads. One thread
// takes them.
class LevelReadAhead {
public:
    // Gives the path the load reads for a level file, a mod's in its place when a mod has it.
    // The workers call it at the same time.
    using Resolve = std::function<std::string(const std::string& path)>;

    // Starts to read the glTF files `models`, in the order the load asks for them, and the pictures
    // they name, as `resolve` gives them.
    LevelReadAhead(std::vector<std::string> models, Resolve resolve);
    // Stops the workers after the file each is reading, and frees what nobody took.
    ~LevelReadAhead();

    LevelReadAhead(const LevelReadAhead&) = delete;
    LevelReadAhead& operator=(const LevelReadAhead&) = delete;

    // Returns the picture at `path` and forgets it, after waiting for a worker that is reading it.
    // Null when no worker has read it: the caller reads the file itself.
    std::optional<renderer::Rgba8Image> take_picture(const std::string& path);

    // Returns the glTF file at `path`, as take_picture() does a picture.
    GltfPtr take_gltf(const std::string& path);

private:
    // How far a file is.
    enum class State {
        Reading,  // A worker reads it.
        Ready,    // It is read, or could not be.
        Taken,    // The load has it, or reads it itself.
    };

    // One file; a file nobody started on has no entry.
    struct File {
        State state = State::Reading;                 // How far it is.
        std::optional<renderer::Rgba8Image> picture;  // A read picture,
        GltfPtr gltf;                                 // or a read model.
        std::size_t bytes = 0;                        // The memory it holds until it is taken.
    };

    // One worker: reads the models in turn, each with its pictures, until none is left.
    void read_models();
    // Reads the file at `path`, unless somebody has started on it, with `lock` let go meanwhile.
    // Returns the pictures a model names.
    std::vector<std::string> read_file(const std::string& path, std::unique_lock<std::mutex>& lock);
    // Marks the file at `path` as taken and returns what was read of it; an empty file when no
    // worker has read it.
    File take(const std::string& path);

    std::vector<std::string> m_models;              // The models to read, in order.
    Resolve m_resolve;                              // The path a picture is read from.
    std::unordered_map<std::string, File> m_files;  // The files started on, by path.
    std::mutex m_mutex;                             // Guards what follows but m_workers.
    std::condition_variable m_changed;              // A file became ready or was taken.
    std::size_t m_next = 0;                         // The next model no worker has.
    std::size_t m_held = 0;                         // The bytes being read, or read and not taken.
    bool m_stop = false;                            // The load is over.
    std::vector<JoiningThread> m_workers;           // Joined first, before what they use goes.
};

}  // namespace openrac::scene
