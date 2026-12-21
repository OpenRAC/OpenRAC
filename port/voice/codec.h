// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

// The worker owns one mono encoder and at most four mono decoders, all at the mixer's rate.
#pragma once
#include <array>
#include <cstdint>
#include <opus.h>
#include <span>

#include "datagram.h"

namespace openrac::voice {

constexpr int kRate = 48'000;
constexpr int kBlock = kRate / 100;
constexpr int kNormal = kBlock * 4;
constexpr int kSaver = kBlock * 6;
constexpr int kMaximum = kBlock * 12;
constexpr int kOpusBytes = 350;
using Encoded = std::array<std::uint8_t, kOpusBytes>;
using Decoded = std::array<float, kMaximum>;

class Encoder {
public:
    Encoder();
    ~Encoder();
    Encoder(const Encoder&) = delete;
    Encoder& operator=(const Encoder&) = delete;
    void reset();
    Bytes encode(std::span<const float> samples, Encoded& output);

private:
    OpusEncoder* encoder_ = nullptr;
    int size_ = 0;
};

class Decoder {
public:
    Decoder();
    ~Decoder();
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;
    void reset();
    // Empty packet requests concealment. With FEC, recover the missing frame from its successor.
    int decode(Bytes bytes, Decoded& output, int frames, bool fec);
    static int duration(Bytes bytes);

private:
    OpusDecoder* decoder_ = nullptr;
};

}  // namespace openrac::voice
