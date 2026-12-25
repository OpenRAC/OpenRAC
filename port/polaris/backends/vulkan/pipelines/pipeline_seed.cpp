// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The pipeline seed's bytes (pipeline_seed.h), from the file CMake turns into pipeline_seed.inc.

#include "polaris/backends/vulkan/pipelines/pipeline_seed.h"

namespace openrac::vk {
namespace {

// The seed file's bytes, written by CMake (cmake/Window.cmake); empty with no seed in the tree.
constexpr char kSeed[] = {
#include "pipeline_seed.inc"
};

// A test's seed, when one is set.
std::span<const char> g_test_seed;

}  // namespace

std::span<const char> pipeline_seed() {
    // A test's seed first.
    if (!g_test_seed.empty()) {
        return g_test_seed;
    }

    // The array holds one terminating zero past the file, which is not the seed's.
    return {kSeed, sizeof kSeed - 1};
}

void set_test_pipeline_seed(std::span<const char> bytes) {
    g_test_seed = bytes;
}

}  // namespace openrac::vk
