// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reads and writes the file of drawn ways (drawn_before.h): the driver's name, then the ways.

#include "polaris/backends/opengl/drawn_before.h"

#include <algorithm>
#include <cstring>
#include <string_view>
#include <type_traits>
#include <utility>

#include "common/cache_file.h"
#include "common/log.h"

namespace openrac::renderer::gpu::opengl {
namespace {

// The file's magic. Its last letter is the format of what follows.
constexpr CacheMagic kMagic{'O', 'R', 'G', 'L', 'D', 'R', 'W', '1'};

// A way that this many runs did not draw is let go.
constexpr std::uint8_t kOldest = 8;

// The most that are kept. A long game draws in a few hundred ways.
constexpr std::size_t kMost = 4096;

constexpr std::chrono::seconds kBetweenSaves{30};

static_assert(std::has_unique_object_representations_v<DrawnWay>, "it is written as it is");

}  // namespace

DrawnBefore::DrawnBefore(const std::filesystem::path& folder, std::string driver)
    : m_file(folder / "drawn.bin"),
      m_driver(std::move(driver)),
      m_saved(std::chrono::steady_clock::now()) {
    const CacheFile file = read_cache_file(m_file, kMagic);
    const std::string_view held(file.data.data(), file.data.size());

    // There is none, or it is another driver's.
    if (!held.starts_with(m_driver) || (held.size() - m_driver.size()) % sizeof(DrawnWay) != 0) {
        return;
    }

    const std::string_view bytes = held.substr(m_driver.size());

    m_ways.resize(bytes.size() / sizeof(DrawnWay));
    std::memcpy(m_ways.data(), bytes.data(), bytes.size());

    // Each is one run older now.
    for (DrawnWay& way : m_ways) {
        ++way.age;
        way.prepared = 0;
    }

    std::erase_if(m_ways, [](const DrawnWay& way) { return way.age > kOldest; });
}

void DrawnBefore::note(const DrawnWay& way) {
    const auto held =
        std::ranges::find_if(m_ways, [&way](const DrawnWay& other) { return other.same(way); });

    // An earlier run drew it too.
    if (held != m_ways.end()) {
        m_changed |= held->age != 0;
        held->age = 0;
        held->prepared = 1;
    } else if (m_ways.size() < kMost) {
        m_ways.push_back(way);
        m_ways.back().prepared = 1;
        m_changed = true;
    }

    // Some time after the last one.
    if (std::chrono::steady_clock::now() - m_saved > kBetweenSaves) {
        save();
    }
}

void DrawnBefore::save() {
    // The file has them all.
    if (!m_changed) {
        return;
    }

    std::string data = m_driver;

    data.append(reinterpret_cast<const char*>(m_ways.data()), m_ways.size() * sizeof(DrawnWay));
    m_changed = false;
    m_saved = std::chrono::steady_clock::now();
    m_writer = JoiningThread([file = m_file, data = std::move(data)] {
        std::string error;

        // The next run then knows of fewer.
        if (!write_cache_file(file, kMagic, data, error)) {
            log::warn("draws of earlier runs: {}", error);
        }
    });
}

}  // namespace openrac::renderer::gpu::opengl
