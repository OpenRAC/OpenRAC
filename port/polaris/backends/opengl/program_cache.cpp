// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reads and writes the program files (program_cache.h). A file holds the number of the program's
// format, the driver's name, the source and then the driver's bytes. The name and the source are
// compared as a whole, so a file can never stand for another program.

#include "polaris/backends/opengl/program_cache.h"

#include <chrono>
#include <cstddef>
#include <cstring>
#include <format>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "common/cache_file.h"
#include "common/log.h"

namespace openrac::renderer::gpu::opengl {
namespace {

// The files' magic. Its last letter is the format of what follows.
constexpr CacheMagic kMagic{'O', 'R', 'G', 'L', 'P', 'R', 'G', '1'};

// How long a file is kept. A program still in use is then built once more.
constexpr std::chrono::days kKept{60};

// Removes the files in `folder` that are too old.
void remove_old(const std::filesystem::path& folder) {
    const auto oldest = std::filesystem::file_time_type::clock::now() - kKept;
    std::error_code ignored;

    // A folder that is not there yet has no files.
    for (const auto& file : std::filesystem::directory_iterator(folder, ignored)) {
        // One that cannot be read counts as new.
        if (const auto written = file.last_write_time(ignored); !ignored && written < oldest) {
            std::filesystem::remove(file.path(), ignored);
        }
    }
}

}  // namespace

ProgramCache::ProgramCache(std::filesystem::path folder, std::string driver)
    : m_folder(std::move(folder)),
      m_driver(std::move(driver)) {
    remove_old(m_folder);
}

std::filesystem::path ProgramCache::file_of(const std::string& source) const {
    return m_folder / std::format("{:016x}.bin", std::hash<std::string>{}(m_driver + source));
}

bool ProgramCache::load(const Calls& calls, GLuint program, const std::string& source) const {
    // The programs are built each time.
    if (m_folder.empty()) {
        return false;
    }

    const CacheFile file = read_cache_file(file_of(source), kMagic);
    const std::string expected = m_driver + source;
    const std::string_view held(file.data.data(), file.data.size());
    GLenum format = 0;

    // It is not there, or stands for another program.
    if (held.size() < sizeof(format) || !held.substr(sizeof(format)).starts_with(expected)) {
        return false;
    }

    const std::string_view bytes = held.substr(sizeof(format) + expected.size());
    GLint taken = GL_FALSE;

    std::memcpy(&format, held.data(), sizeof(format));
    calls.ProgramBinary(program, format, bytes.data(), static_cast<GLsizei>(bytes.size()));
    // A driver may be renewed without a new name. It then refuses the bytes, which is no error.
    calls.GetProgramiv(program, GL_LINK_STATUS, &taken);

    return taken != GL_FALSE;
}

void ProgramCache::save(const Calls& calls, GLuint program, const std::string& source) const {
    GLint size = 0;

    // Some drivers give no bytes at all.
    if (!m_folder.empty()) {
        calls.GetProgramiv(program, GL_PROGRAM_BINARY_LENGTH, &size);
    }

    // There is nothing to keep.
    if (size == 0) {
        return;
    }

    std::vector<char> bytes(static_cast<std::size_t>(size));
    GLenum format = 0;

    calls.GetProgramBinary(program, size, &size, &format, bytes.data());
    const auto number = std::as_bytes(std::span(&format, 1));

    const auto* const start = reinterpret_cast<const char*>(number.data());
    std::string data(start, number.size());
    std::string error;

    data.append(m_driver).append(source).append(bytes.data(), static_cast<std::size_t>(size));

    // The next run builds it again.
    if (!write_cache_file(file_of(source), kMagic, data, error)) {
        log::warn("program cache: {}", error);
    }
}

}  // namespace openrac::renderer::gpu::opengl
