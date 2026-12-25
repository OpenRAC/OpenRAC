// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Linked programs kept in files between runs, one file each. A driver may take half a second to
// build a program, which would hold the first frame of a level.

#pragma once

#include <filesystem>
#include <string>

#include "polaris/backends/opengl/calls.h"

namespace openrac::renderer::gpu::opengl {

// The files of one driver's programs. A program that is not found, or that the driver no longer
// takes, is built again.
class ProgramCache {
public:
    // Keeps no files.
    ProgramCache() = default;

    // Keeps them in `folder`, for the driver called `driver`. Files that are 60 days old go.
    ProgramCache(std::filesystem::path folder, std::string driver);

    // Makes `program` from the file of `source`, the text of all its stages. Returns whether the
    // driver took it.
    [[nodiscard]] bool load(const Calls& calls, GLuint program, const std::string& source) const;

    // Writes the file of `source` from the linked `program`.
    void save(const Calls& calls, GLuint program, const std::string& source) const;

private:
    // Returns where the program of `source` is kept.
    [[nodiscard]] std::filesystem::path file_of(const std::string& source) const;

    std::filesystem::path m_folder;  // Empty when no files are kept.
    std::string m_driver;            // Another driver's programs are of no use.
};

}  // namespace openrac::renderer::gpu::opengl
