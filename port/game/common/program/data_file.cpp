// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The games' small text files, in the data home beside tls-pins.

#include "openrac/data_file.h"

#include <filesystem>
#include <fstream>
#include <limits>
#include <string_view>
#include <system_error>

#include "common/staged_file.h"
#include "program/options.h"

extern "C" int openrac_data_file_read(const char* name, char* out, size_t size) {
    if (size == 0) {
        return -1;
    }

    out[0] = '\0';

    try {
        const auto file = openrac::program::data_home() / name;
        std::error_code error;

        if (!std::filesystem::exists(file, error)) {
            return error ? -1 : 0;
        }

        std::ifstream input(file, std::ios::binary);

        input.read(out, static_cast<std::streamsize>(size));
        const auto length = static_cast<std::size_t>(input.gcount());

        // A file that fills the buffer leaves no room for its end.
        if (input.bad() || !input.eof() || length >= size
            || length > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
            out[0] = '\0';
            return -1;
        }

        out[length] = '\0';

        return static_cast<int>(length);
    } catch (...) {
        out[0] = '\0';
        return -1;
    }
}

extern "C" int openrac_data_file_write(const char* name, const char* text) {
    try {
        auto staged = openrac::StagedFile::create(openrac::program::data_home() / name);

        if (!staged) {
            return 0;
        }

        const std::string_view bytes(text);
        std::ofstream output(staged->path(), std::ios::binary | std::ios::trunc);

        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        output.close();

        return !output.fail() && staged->publish() ? 1 : 0;
    } catch (...) {
        return 0;
    }
}
