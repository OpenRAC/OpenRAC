// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Slow results kept between runs (openrac/kept_data.h): one file each in the cache folder's
// `kept`, replaced in one step because several copies of the game may read it.

#include "openrac/kept_data.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "common/c_boundary.h"
#include "common/cache_folder.h"
#include "common/staged_file.h"

namespace {

// Returns the file of `name`, or an empty path for a name that could leave the folder.
std::filesystem::path file_of(std::string_view name) {
    const auto plain = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
               || c == '-' || c == '_';
    };

    // Nothing else belongs in a file's name on every system.
    if (name.empty() || !std::ranges::all_of(name, plain)) {
        return {};
    }

    return openrac::cache_folder() / "kept" / (std::string(name) + ".bin");
}

}  // namespace

extern "C" size_t openrac_kept_data_read(const char* name, void* out, size_t most) {
    return openrac::c_boundary::call("openrac_kept_data_read", size_t{0}, [&]() -> size_t {
        std::ifstream file(file_of(name), std::ios::binary | std::ios::ate);

        // Nothing is kept yet.
        if (!file) {
            return 0;
        }

        const std::streamoff size = file.tellg();

        // Data of another version of the caller's.
        if (size <= 0 || static_cast<size_t>(size) > most) {
            return 0;
        }

        file.seekg(0);
        file.read(static_cast<char*>(out), size);

        return file ? static_cast<size_t>(size) : 0;
    });
}

extern "C" int openrac_kept_data_write(const char* name, const void* data, size_t size) {
    return openrac::c_boundary::call("openrac_kept_data_write", 0, [&] {
        const std::filesystem::path path = file_of(name);

        // A name that is none of a file.
        if (path.empty()) {
            return 0;
        }

        auto staged = openrac::StagedFile::create(path);

        // A full or read-only disk: the data is worked out again next time.
        if (!staged) {
            return 0;
        }

        std::ofstream file(staged->path(), std::ios::binary);
        file.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
        file.close();

        return file && staged->publish() ? 1 : 0;
    });
}
