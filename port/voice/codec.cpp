// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "codec.h"

namespace openrac::voice {

Encoder::Encoder() {
    int error = 0;
    encoder_ = opus_encoder_create(kRate, 1, OPUS_APPLICATION_VOIP, &error);
    if (encoder_) {
        opus_encoder_ctl(encoder_, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
        opus_encoder_ctl(encoder_, OPUS_SET_DTX(1));
        opus_encoder_ctl(encoder_, OPUS_SET_INBAND_FEC(1));
        opus_encoder_ctl(encoder_, OPUS_SET_PACKET_LOSS_PERC(12));
#ifdef __ANDROID__
        opus_encoder_ctl(encoder_, OPUS_SET_COMPLEXITY(3));
#else
        opus_encoder_ctl(encoder_, OPUS_SET_COMPLEXITY(6));
#endif
    }
}

Encoder::~Encoder() {
    if (encoder_) {
        opus_encoder_destroy(encoder_);
    }
}

void Encoder::reset() {
    if (encoder_) {
        opus_encoder_ctl(encoder_, OPUS_RESET_STATE);
    }
}

Bytes Encoder::encode(std::span<const float> samples, Encoded& output) {
    if (!encoder_ || (samples.size() != kNormal && samples.size() != kSaver)) {
        return {};
    }
    const auto size = static_cast<int>(samples.size());
    if (size_ != size) {
        size_ = size;
        opus_encoder_ctl(encoder_, OPUS_SET_BITRATE(size == kSaver ? 12'000 : 24'000));
    }
    const int written =
        opus_encode_float(encoder_, samples.data(), size, output.data(), kOpusBytes);
    // Opus emits tiny comfort-noise packets during discontinuous transmission.
    return written > 2 ? Bytes(output).first(static_cast<std::size_t>(written)) : Bytes{};
}

Decoder::Decoder() {
    int error = 0;
    decoder_ = opus_decoder_create(kRate, 1, &error);
}

Decoder::~Decoder() {
    if (decoder_) {
        opus_decoder_destroy(decoder_);
    }
}

void Decoder::reset() {
    if (decoder_) {
        opus_decoder_ctl(decoder_, OPUS_RESET_STATE);
    }
}

int Decoder::duration(Bytes bytes) {
    if (bytes.empty() || bytes.size() > kOpusBytes) {
        return 0;
    }
    const int n = opus_packet_get_nb_samples(bytes.data(), static_cast<int>(bytes.size()), kRate);
    return (n == kNormal || n == kSaver) ? n : 0;
}

int Decoder::decode(Bytes bytes, Decoded& output, int frames, bool fec) {
    if (!decoder_ || frames <= 0 || frames > kMaximum || (!bytes.empty() && !duration(bytes))) {
        return 0;
    }
    const auto result = opus_decode_float(
        decoder_,
        bytes.empty() ? nullptr : bytes.data(),
        static_cast<int>(bytes.size()),
        output.data(),
        frames,
        fec ? 1 : 0
    );
    return result > 0 ? result : 0;
}

}  // namespace openrac::voice
