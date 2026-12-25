// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The ways that programs were drawn, kept in a file between runs. A driver finishes a program only
// when it is first drawn in a new way: into another format, with another blend or from other
// vertices. The backend draws each way once while a level loads (rehearsal.cpp), so the game does
// not stop for it later.

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "common/joining_thread.h"
#include "polaris/gpu/blend.h"
#include "polaris/gpu/buffer.h"
#include "polaris/gpu/format.h"
#include "polaris/gpu/topology.h"

namespace openrac::renderer::gpu::opengl {

// The formats of a framebuffer's pictures.
struct TargetKind {
    std::uint8_t colour = 0;  // Its kind_of(); 0 without the picture.
    std::uint8_t depth = 0;   // The same.
    std::uint8_t samples = 1;

    bool operator==(const TargetKind&) const = default;
};

// Returns the number that stands for `format` in a TargetKind.
[[nodiscard]] constexpr std::uint8_t kind_of(Format format) {
    return static_cast<std::uint8_t>(static_cast<std::uint8_t>(format) + 1);
}

// The kind_of() each vertex input of the shader; 0 for one that is off.
using InputKinds = std::array<std::uint8_t, 16>;

// Added to the kind of an input that changes from instance to instance.
inline constexpr std::uint8_t kPerInstance = 0x80;

// Returns the number that stands for an input of `format` in InputKinds.
[[nodiscard]] constexpr std::uint8_t kind_of(VertexFormat format, bool per_instance) {
    return static_cast<std::uint8_t>(
        static_cast<std::uint8_t>(format) + 1 + (per_instance ? kPerInstance : 0)
    );
}

// What a driver may build a program anew for. It goes into the file as it is, so it has no gaps.
struct DrawKind {
    TargetKind target;
    Blend blend;
    std::uint8_t channels = kAllChannels;
    Topology topology = Topology::Triangles;
    InputKinds inputs{};

    bool operator==(const DrawKind&) const = default;
};

// One way that a program was drawn.
struct DrawnWay {
    std::uint64_t program = 0;             // ProgramInfo::key.
    std::array<std::int32_t, 48> modes{};  // ProgramInfo::modes; 0 past its end.
    DrawKind kind;
    std::uint8_t age = 0;       // How many runs ago it was last drawn.
    std::uint8_t prepared = 0;  // Whether this run has drawn it.
    std::array<std::uint8_t, 4> unused{};

    // Returns whether both are the same draw. When it was drawn does not matter.
    [[nodiscard]] bool same(const DrawnWay& other) const {
        return program == other.program && kind == other.kind && modes == other.modes;
    }
};

// The ways that one driver drew programs, in this run and the last ones.
class DrawnBefore {
public:
    // Keeps nothing.
    DrawnBefore() = default;

    // Reads those in `folder` that the driver called `driver` drew.
    DrawnBefore(const std::filesystem::path& folder, std::string driver);

    // Whether anything is kept.
    [[nodiscard]] bool enabled() const { return !m_file.empty(); }

    // Keeps `way`, which was drawn just now. A new one is saved within half a minute, so that a
    // game which is closed by force keeps most of them.
    void note(const DrawnWay& way);

    // All of them.
    [[nodiscard]] std::vector<DrawnWay>& ways() { return m_ways; }

    // Writes the file on a thread of its own, if anything is new.
    void save();

private:
    std::filesystem::path m_file;  // Empty when nothing is kept.
    std::string m_driver;          // Another driver's ways are of no use.
    std::vector<DrawnWay> m_ways;
    bool m_changed = false;  // Whether the file lacks some.
    std::chrono::steady_clock::time_point m_saved{};
    JoiningThread m_writer;
};

}  // namespace openrac::renderer::gpu::opengl
