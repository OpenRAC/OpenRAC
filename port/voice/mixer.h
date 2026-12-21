// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

// Worker-side playout. No guest pointers or settings lookups reach an audio device.
#pragma once

#include "jitter.h"
#include "spatial.h"

namespace openrac::voice {

struct Scene {
    std::uint32_t revision = 0;
    std::uint32_t local = 0;
    int team = -1;
    bool teams = false;
    Listener listener{};
    std::array<Source, 24> sources{};
    float gain = 1;
    const Source* find(std::uint32_t session) const;
};

class Mixer {
public:
    bool accept(const Scene& scene, Bytes message, std::int64_t now);
    void render(const Scene& scene, std::int64_t now, Stereo& output);
    std::array<std::uint32_t, 4> speaking(std::int64_t now) const;

private:
    struct Speaker {
        std::uint32_t session = 0, revision = 0;
        std::int64_t last = 0;
        Jitter jitter;
        Decoder decoder;
        Spatial spatial;
        Decoded decoded{};
        int offset = 0, count = 0;
        float previous = 0;
        Source source{};
        bool private_team = false;
        int fade = 0;
        void release();
        void mix(const Scene& scene, std::int64_t now, Stereo& out);
    };

    std::array<Speaker, 4> speakers_{};
};

}  // namespace openrac::voice
