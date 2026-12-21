// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

// Packet time is in milliseconds, independent of the game's frame rate and simulation speed.
#pragma once
#include "codec.h"

namespace openrac::voice {

class Jitter {
public:
    enum class Recovery {
        None,
        Fec,
        Conceal
    };
    bool add(std::uint32_t sequence, Bytes packet, std::int64_t now);
    int pull(std::int64_t now, Decoder& decoder, Decoded& output);

    int delay() const { return delay_; }

    Recovery recovery() const { return recovery_; }

    bool empty() const { return queued_ == 0; }

private:
    struct Frame {
        std::uint32_t sequence = 0;
        Encoded data{};
        std::size_t bytes = 0;
        int frames = 0;

        Bytes view() const { return Bytes(data).first(bytes); }
    };

    std::array<Frame, 6> frames_{};
    std::uint32_t expected_ = 0;
    std::int64_t start_ = 0;
    std::int64_t arrival_ = 0;
    int queued_ = 0;
    int duration_ = kNormal;
    int delay_ = 80;
    int active_delay_ = 80;
    int hold_ = 0;
    int stable_ = 0;
    int missing_ = 0;
    bool playing_ = false;
    bool initialized_ = false;
    Recovery recovery_ = Recovery::None;
    void late();
};

}  // namespace openrac::voice
