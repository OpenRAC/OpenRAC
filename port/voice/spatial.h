// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

// Coordinates come from the frame rendered for the local listener, including spectator views.
#pragma once

#include <miniaudio.h>

#include "codec.h"

namespace openrac::voice {

using Vector = std::array<float, 3>;
using Mono = std::array<float, kBlock>;
using Stereo = std::array<float, kBlock * 2>;

struct Listener {
    Vector eye{}, left{};
    bool spatial = false, mono = false;
};

struct Source {
    std::uint32_t session = 0;
    int slot = -1;
    int team = -1;
    float volume = 1;
    Vector position{};
    bool located = false;
};

class Spatial {
public:
    Spatial();
    ~Spatial();
    Spatial(const Spatial&) = delete;
    Spatial& operator=(const Spatial&) = delete;
    void render(const Listener& listener, const Source& source, const Mono& input, Stereo& out);

private:
    ma_spatializer_listener listener_{};
    ma_spatializer spatializer_{};
    bool ready_ = false;
    bool listener_ready_ = false;
};
}  // namespace openrac::voice
