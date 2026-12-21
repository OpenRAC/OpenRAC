// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

// A bounded reorder queue. Keep the successor queued when asking it to repair a missing packet.
#include "jitter.h"

#include <algorithm>

namespace openrac::voice {

void Jitter::late() {
    delay_ = std::min(200, delay_ + 20);
    stable_ = 0;
}

bool Jitter::add(std::uint32_t sequence, Bytes packet, std::int64_t now) {
    const int duration = Decoder::duration(packet);
    if (!duration) {
        return false;
    }
    const int delta = static_cast<std::int32_t>(sequence - expected_);
    // At 200 ms the next datagram can arrive on the very tick that the oldest one
    // becomes due. Reserve one slot for that overlap instead of restarting playout.
    const bool restart = !initialized_ || now - arrival_ > 400 || delta >= 6;
    if (restart) {
        frames_ = {};
        queued_ = 0;
        expected_ = sequence;
        duration_ = duration;
        initialized_ = true;
        playing_ = false;
        active_delay_ = delay_;
        hold_ = 0;
        start_ = now + active_delay_;
        missing_ = 0;
    } else if (delta < 0 && (playing_ || delta <= -5)) {
        late();
        if (playing_) {
            hold_ = std::max(0, delay_ - active_delay_);
        }
        return false;
    }
    if (queued_ > kRate / 5) {
        return false;
    }
    Frame* free = nullptr;
    for (auto& frame : frames_) {
        if (frame.bytes && frame.sequence == sequence) {
            return false;
        }
        if (!frame.bytes) {
            free = &frame;
        }
    }
    if (!free) {
        return false;
    }
    if (!restart && delta < 0) {
        expected_ = sequence;
    }
    free->sequence = sequence;
    free->frames = duration;
    free->bytes = packet.size();
    std::copy(packet.begin(), packet.end(), free->data.begin());
    queued_ += duration;
    arrival_ = now;
    return true;
}

int Jitter::pull(std::int64_t now, Decoder& decoder, Decoded& output) {
    recovery_ = Recovery::None;
    if (!initialized_ || now < start_) {
        return 0;
    }
    if (!playing_) {
        decoder.reset();
        playing_ = true;
    }
    // When a packet actually missed its deadline, grow this turn's buffer in
    // 10 ms steps, using PLC instead of inserting silence or repeating a packet.
    // Shorter targets take effect at the next pause without cutting live speech.
    if (hold_ && !empty() && queued_ < kRate / 5) {
        active_delay_ += 10;
        hold_ -= 10;
        recovery_ = Recovery::Conceal;
        return decoder.decode({}, output, kBlock, false);
    }
    const Frame* successor = nullptr;
    for (auto& frame : frames_) {
        if (!frame.bytes) {
            continue;
        }
        if (frame.sequence == expected_) {
            duration_ = frame.frames;
            const int frames = decoder.decode(frame.view(), output, duration_, false);
            frame.bytes = 0;
            queued_ -= duration_;
            ++expected_;
            missing_ = 0;
            if (++stable_ == 50) {
                delay_ = std::max(40, delay_ - 10);
                stable_ = 0;
            }
            return frames;
        }
        if (frame.sequence == expected_ + 1) {
            successor = &frame;
        }
    }
    // Allow one concealed frame at the end of a turn, then return to buffering.
    if (empty() && missing_ > 0) {
        initialized_ = false;
        return 0;
    }
    ++missing_;
    ++expected_;
    if (!empty()) {
        late();
    }
    if (successor && successor->frames == duration_
        && opus_packet_has_lbrr(successor->data.data(), static_cast<int>(successor->bytes)) == 1) {
        recovery_ = Recovery::Fec;
        return decoder.decode(successor->view(), output, duration_, true);
    }
    recovery_ = Recovery::Conceal;
    return decoder.decode({}, output, duration_, false);
}
}  // namespace openrac::voice
