// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Pin files under the same data home as launcher/core/src/saves.rs. A first pin is written to a
// file of its own and renamed into place, so a reader never sees one half written (the launcher
// and the game, or two games, connecting for the first time at once).

#include "openrac/pins.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <system_error>

#include "program/options.h"

namespace {

// Returned even on a full disk. A private login requires a durable pin.
constexpr const char* kStorageError = "Cannot read or save the server certificate in tls-pins.";

// Reads exactly the SHA-256 line. A truncated or damaged file also blocks login.
[[nodiscard]] const char* compare_pin(const std::filesystem::path& file, const std::string& line) {
    std::ifstream input(file, std::ios::binary);
    std::string saved(line.size(), '\0');

    // An unreadable file must never look like a first visit.
    if (!input.read(saved.data(), static_cast<std::streamsize>(saved.size()))) {
        return kStorageError;
    }

    // A previously pinned endpoint stays pinned until the player verifies a rotation.
    if (saved != line || input.peek() != std::char_traits<char>::eof()) {
        return "Server certificate changed. Verify the new fingerprint with the operator.";
    }

    return nullptr;
}

// A name no other attempt uses at the same time, in this process or another.
[[nodiscard]] std::string unique_suffix() {
    static std::atomic<unsigned> counter{0};
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::to_string(now) + "-" + std::to_string(std::random_device{}()) + "-"
           + std::to_string(counter++);
}

// Writes LINE to FILE whole. Closing flushes the stream and can expose a delayed write error.
[[nodiscard]] bool write_whole(const std::filesystem::path& file, const std::string& line) {
#ifdef _WIN32
    auto* output = _wfopen(file.c_str(), L"wbx");
#else
    auto* output = std::fopen(file.c_str(), "wbx");
#endif
    if (!output) {
        return false;
    }
    const auto written = std::fwrite(line.data(), 1, line.size(), output);
    return std::fclose(output) == 0 && written == line.size();
}

}  // namespace

extern "C" const char* openrac_check_pin(
    const char* endpoint_hash, const char* leaf_hash, int self_signed
) {
    try {
        const auto dir = openrac::program::data_home() / "tls-pins";
        const auto file = dir / (std::string(endpoint_hash) + ".sha256");
        const auto line = std::string(leaf_hash) + "\n";

        // The game and launcher always consult the same first observation.
        if (std::filesystem::exists(file)) {
            return compare_pin(file, line);
        }

        // Publicly trusted certificates can renew without player intervention.
        if (!self_signed) {
            return nullptr;
        }

        std::filesystem::create_directories(dir);
        const auto temp = dir / (file.filename().string() + "." + unique_suffix() + ".tmp");
        std::error_code ignored;

        if (!write_whole(temp, line)) {
            std::filesystem::remove(temp, ignored);
            return kStorageError;
        }

        // Another attempt may have pinned the endpoint since the lookup: its pin stands.
        if (std::filesystem::exists(file)) {
            std::filesystem::remove(temp, ignored);
            return compare_pin(file, line);
        }

        std::error_code renamed;
        std::filesystem::rename(temp, file, renamed);
        std::filesystem::remove(temp, ignored);

        // When two first attempts rename at once, the last is the pin; one that saw another
        // certificate fails as a changed one. Windows refuses to replace a file being read.
        if (renamed && !std::filesystem::exists(file)) {
            return kStorageError;
        }

        return compare_pin(file, line);
    } catch (...) {
        return kStorageError;
    }
}
