// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

// The game publishes plain values. Device and codec work is independent of the UDP reader.
#pragma once
#include <optional>

#include "common/joining_thread.h"
#include "device.h"
#include "mixer.h"
#include "transport.h"

namespace openrac::voice {

struct Settings {
    Scene scene{};
    int input = 0, output = 0;
    float microphone = 1, threshold = .025F;
    bool push = false, held = false, mute = false, test = false, saver = false;
    bool blocked = false;
    bool tone = false;  // A generated tone in place of the microphone (OPENRAC_VOICE_TONE).
    std::int64_t tick = 0;
};

struct Status {
    bool connected = false, blocked = false, input = false, denied = false;
    bool separate_failed = false, secondary = false;
    int notice = 0;
    float meter = 0;
    std::array<std::uint32_t, 4> speaking{};
    std::array<float, 4> levels{};  // Paired with speaking in this snapshot.
    bool sending = false;
    unsigned sent = 0, received = 0, dropped = 0;
};

// A released button stops transmission immediately. Keep the device warm for the next press.
class Capture {
public:
    bool wanted(const Settings& settings, std::int64_t now, Permission permission);
    Bytes process(const Settings& settings, Mono& input, std::int64_t now, float& meter);
    void reset();

private:
    Encoder encoder_;
    Encoded encoded_{};
    std::array<float, kSaver> samples_{};
    std::size_t used_ = 0;
    std::int64_t last_press_ = -1, hang_ = 0;
    std::uint32_t revision_ = 0;
    bool saver_ = false;
};

class Session {
public:
    Session() = default;
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    bool setup(const openrac_peer& peer, Bytes offer, std::uint32_t session);

    bool ready() const { return transport_.voice(); }

    unsigned network(std::uint64_t& received, std::uint64_t& expected) {
        return transport_.network(received, expected);
    }

    bool send_state(Bytes body) { return transport_.send(Kind::State, body); }

    std::size_t receive_state(Buffer output, unsigned& drops) {
        return transport_.state(output, drops);
    }

    void reserve() { lease_.emplace(); }

    void tick(Settings settings, bool enabled);
    void close();
    void mix(std::span<float> output, float gain);

    Status status() { return active_ ? status_.copy() : Status{}; }

    DeviceList list() { return devices_.copy(); }

private:
    struct Worker;
    void run();
    void stop();
    std::optional<CaptureLease> lease_;
    Transport transport_;
    Snapshots<Settings> settings_;
    Snapshots<Status> status_;
    Snapshots<DeviceList> devices_;
    Samples<kBlock * 8> game_;
    std::atomic<bool> active_{false};
    std::atomic<unsigned> flush_{0};
    unsigned observed_ = 0;
    std::uint32_t frame_ = 0;
    JoiningThread thread_;
};

}  // namespace openrac::voice
