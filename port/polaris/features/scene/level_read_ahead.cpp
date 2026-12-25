// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// level_read_ahead.h's workers.

#include "polaris/features/scene/level_read_ahead.h"

#include <algorithm>
#include <cgltf.h>
#include <filesystem>
#include <span>
#include <stb_image.h>
#include <system_error>
#include <thread>
#include <utility>

#include "polaris/features/scene/gltf_file.h"

namespace openrac::scene {
namespace {

namespace fs = std::filesystem;

// The workers start no file while they hold this much, what they are still decoding included, so a
// load needs little more memory.
constexpr std::size_t kMostHeldBytes = std::size_t{8} << 20;

// A parsed glTF file takes about this many times its JSON text.
constexpr std::size_t kParsedJson = 6;

// The threads that read a level, the loading one among them.
constexpr unsigned kMostThreads = 8;

// The most memory reading the file at `path` takes, from its header or its size.
std::size_t reading_bytes(const std::string& path) {
    int w = 0;
    int h = 0;
    int channels = 0;

    // A picture is held twice for a moment: as the decoder gives it, and as an Rgba8Image.
    if (stbi_info(path.c_str(), &w, &h, &channels) != 0) {
        return std::size_t{2} * 4 * static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    }

    std::error_code missing;
    const std::uintmax_t size = fs::file_size(path, missing);

    return missing ? 0 : static_cast<std::size_t>(size);
}

}  // namespace

void GltfFree::operator()(cgltf_data* data) const {
    cgltf_free(data);
}

std::optional<renderer::Rgba8Image> read_picture(const std::string& path, std::string& error) {
    int w = 0;
    int h = 0;
    int channels = 0;
    unsigned char* pixels = stbi_load(path.c_str(), &w, &h, &channels, 4);

    // The caller says what a missing picture means.
    if (pixels == nullptr) {
        error = stbi_failure_reason();
        return std::nullopt;
    }

    renderer::Rgba8Image image(w, h);

    std::copy(pixels, pixels + static_cast<std::ptrdiff_t>(w) * h * 4, image.pixels.begin());
    stbi_image_free(pixels);

    return image;
}

LevelReadAhead::LevelReadAhead(std::vector<std::string> models, Resolve resolve)
    : m_models(std::move(models)),
      m_resolve(std::move(resolve)) {
    // The loading thread does its own part, so it counts as one.
    const unsigned threads = std::clamp(std::thread::hardware_concurrency(), 1u, kMostThreads);

    for (unsigned n = 1; n < threads; ++n) {
        m_workers.emplace_back([this] { read_models(); });
    }
}

LevelReadAhead::~LevelReadAhead() {
    {
        const std::scoped_lock lock(m_mutex);
        m_stop = true;
    }
    m_changed.notify_all();
    m_workers.clear();
}

void LevelReadAhead::read_models() {
    std::unique_lock lock(m_mutex);

    // Until the load is over or no model is left.
    while (!m_stop && m_next != m_models.size()) {
        // The pictures go with their model, which is when the load asks for them.
        for (const std::string& picture : read_file(m_models[m_next++], lock)) {
            read_file(picture, lock);
        }
    }
}

std::vector<std::string> LevelReadAhead::read_file(
    const std::string& path, std::unique_lock<std::mutex>& lock
) {
    std::vector<std::string> pictures;

    // The load or another worker has it.
    if (m_files.contains(path)) {
        return pictures;
    }

    lock.unlock();

    const std::size_t reading = reading_bytes(path);

    lock.lock();
    // The predicate runs under the lock, each time a file is read or taken. A file too big for the
    // limit is read alone.
    m_changed.wait(lock, [this, reading] {
        return m_stop || m_held == 0 || m_held + reading <= kMostHeldBytes;
    });

    // The load is over.
    if (m_stop) {
        return pictures;
    }

    const auto [entry, started] = m_files.try_emplace(path);

    // Somebody took it meanwhile.
    if (!started) {
        return pictures;
    }

    File& file = entry->second;  // Entries stay where they are, and only this thread uses it now.
    std::string error;           // The load reads a file that fails again, and says why.

    m_held += reading;
    lock.unlock();

    // A picture, or else a model.
    if (path.ends_with(".png")) {
        file.picture = read_picture(path, error);
        file.bytes = file.picture ? file.picture->pixels.size() : 0;
    } else {
        file.gltf.reset(open_gltf(path, error));
    }

    // A model's pictures, named from its folder as read_material does.
    if (const cgltf_data* gltf = file.gltf.get()) {
        file.bytes = gltf->bin_size + kParsedJson * gltf->json_size;

        for (const cgltf_image& image : std::span(gltf->images, gltf->images_count)) {
            // A picture inside the file has no path.
            if (image.uri != nullptr) {
                pictures.push_back(
                    m_resolve((fs::path(path).parent_path() / image.uri).generic_string())
                );
            }
        }
    }

    lock.lock();
    file.state = State::Ready;
    m_held += file.bytes;
    m_held -= reading;
    m_changed.notify_all();

    return pictures;
}

LevelReadAhead::File LevelReadAhead::take(const std::string& path) {
    std::unique_lock lock(m_mutex);

    const auto [entry, unread] = m_files.try_emplace(path);
    File& file = entry->second;

    // A file no worker has started on is the caller's from now on.
    if (unread) {
        file.state = State::Taken;
        return {};
    }

    // The predicate runs under the lock, each time a file is ready.
    m_changed.wait(lock, [&file] { return file.state != State::Reading; });
    m_held -= file.bytes;

    File taken = std::exchange(file, File{});

    file.state = State::Taken;
    lock.unlock();
    m_changed.notify_all();

    return taken;
}

std::optional<renderer::Rgba8Image> LevelReadAhead::take_picture(const std::string& path) {
    return take(path).picture;
}

GltfPtr LevelReadAhead::take_gltf(const std::string& path) {
    return take(path).gltf;
}

}  // namespace openrac::scene
