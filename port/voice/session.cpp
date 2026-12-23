// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "session.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <numbers>
#include <thread>

namespace openrac::voice {
namespace {
std::int64_t milliseconds() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()
    )
        .count();
}

// The next block of the test tone: 440 Hz, a quarter of full scale. `phase`: where the last ended.
Mono tone_block(float& phase) {
    constexpr float kTurn = 2.0F * std::numbers::pi_v<float>;
    Mono block{};

    for (auto& value : block) {
        value = 0.25F * std::sin(phase);
        phase = std::fmod(phase + kTurn * 440.0F / kRate, kTurn);
    }

    return block;
}
}  // namespace

bool Capture::wanted(const Settings& settings, std::int64_t now, Permission permission) {
    if (settings.mute || settings.blocked || permission != Permission::Allowed) {
        last_press_ = -1;
        return false;
    }
    if (!settings.push || settings.test) {
        return true;
    }
    if (settings.held) {
        last_press_ = now;
    }
    return last_press_ >= 0 && now - last_press_ < 30'000;
}

void Capture::reset() {
    used_ = 0;
    hang_ = 0;
    encoder_.reset();
}

Bytes Capture::process(const Settings& settings, Mono& input, std::int64_t now, float& meter) {
    float sum = 0;
    for (auto& value : input) {
        value = std::isfinite(value) ? std::clamp(value * settings.microphone, -1.F, 1.F) : 0;
        sum += value * value;
    }
    meter = std::sqrt(sum / kBlock);
    if (saver_ != settings.saver || revision_ != settings.scene.revision) {
        reset();
        saver_ = settings.saver;
        revision_ = settings.scene.revision;
    }
    if (meter >= settings.threshold) {
        hang_ = now + 180;
    }
    if (settings.mute || settings.test || settings.blocked || !settings.scene.local || !revision_
        || (settings.push ? !settings.held : hang_ <= now)) {
        used_ = 0;
        return {};
    }
    std::copy(input.begin(), input.end(), samples_.data() + used_);
    used_ += input.size();
    const std::size_t count = saver_ ? kSaver : kNormal;
    if (used_ < count) {
        return {};
    }
    used_ = 0;
    return encoder_.encode(std::span(samples_).first(count), encoded_);
}

// The audio worker starts only on request. No callbacks acquire locks.
struct Session::Worker {
    Session& owner;
    Devices devices;
    Capture capture;
    Mixer mixer;
    Status status{};
    Packet plain{};
    std::int64_t began = milliseconds(), notice_until = 0;
    std::int64_t retry_input = 0, retry_output = 0, next_scan = 0, sending_until = 0;
    std::int64_t next_permission = 0;
    int input = -1, output = 0;
    std::uint32_t revision = 0;
    Permission permission = Permission::Pending;
    bool testing = false, transmitting = false;
    float tone_phase = 0;
    std::int64_t tone_until = 0;  // The time the test tone has been made up to.

    explicit Worker(Session& session) : owner(session) {}

    void network(const Scene& scene, std::int64_t now) {
        status.connected = owner.transport_.connected();
        for (int count = 0; count < 32; ++count) {
            Kind kind{};
            const auto size = owner.transport_.speech(plain, kind, status.dropped);
            if (!size) {
                break;
            }
            if (kind == Kind::Voice && status.connected
                && mixer.accept(scene, Bytes(plain).first(size), now)) {
                ++status.received;
            } else if (kind == Kind::Status && size == 1) {
                status.notice = plain[0];
                notice_until = now + 800;
            } else {
                ++status.dropped;
            }
        }
        if (now >= notice_until) {
            status.notice = 0;
        }
        status.blocked = !status.connected && now - began >= 6000;
    }

    void select_devices(const Settings& settings, std::int64_t now) {
        const bool changed = devices.changed();
        if (output != settings.output) {
            owner.flush_.fetch_add(1);
        }
        if (changed || now >= next_scan) {
            owner.devices_.publish(devices.scan());
            next_scan = now + 5000;
        }
        if (changed || settings.output != output
            || (status.separate_failed && now >= retry_output)) {
            devices.close(false);
            output = settings.output;
            status.separate_failed = output && !devices.open(false, output);
            retry_output = now + 3000;
        }
        // The test tone needs no microphone: no lease, no permission, no device.
        const bool owned = settings.tone || owner.lease_->owned();
        status.secondary = !owned;
        const bool request = !settings.mute && !settings.blocked && owned
                             && (settings.test || !settings.push || settings.held);
        if (now >= next_permission) {
            permission = settings.tone ? Permission::Allowed : microphone_permission(request);
            next_permission = now + 40;
        }
        status.denied = permission == Permission::Denied;
        const bool want = owned && capture.wanted(settings, now, permission);
        if (changed || input != settings.input || (!want && status.input)) {
            devices.close(true);
            capture.reset();
            input = settings.input;
            status.input = false;
            retry_input = 0;
            status.meter = 0;
        }
        if (want && !status.input && now >= retry_input) {
            status.input = settings.tone || devices.open(true, input);
            retry_input = now + 3000;
        }
        if (want && !status.input) {
            status.denied = true;
        }
    }

    void audio(Settings settings, std::int64_t now) {
        if (now - settings.tick > 250) {
            settings.held = false;
            settings.mute = settings.mute || settings.test;
            settings.scene.listener.spatial = false;
        }
        network(settings.scene, now);
        // Older servers can only reject a voice frame with a short mute notice.
        settings.mute = settings.mute || status.notice == 2;
        settings.blocked =
            !settings.test
            && (!status.connected || !settings.scene.local || !settings.scene.revision);
        select_devices(settings, now);
        // Input callbacks can have queued samples from before a press, a local mic test,
        // or another audience. Neither those samples nor Opus redundancy may cross over.
        const bool talk = status.input && !settings.test && !settings.mute && !settings.blocked
                          && (!settings.push || settings.held);
        if (revision != settings.scene.revision || testing != settings.test) {
            owner.flush_.fetch_add(1);
            devices.flush_playback();
        }
        if (revision != settings.scene.revision || testing != settings.test
            || transmitting != talk) {
            revision = settings.scene.revision;
            testing = settings.test;
            transmitting = talk;
            devices.capture.discard();
            capture.reset();
            sending_until = 0;
        }
        if (settings.tone && status.input) {
            // As a microphone would: every sample since the last turn, however late this one is.
            for (tone_until = std::max(tone_until, now - 40); tone_until < now; tone_until += 10) {
                devices.capture.push(tone_block(tone_phase));
            }
        }
        if (devices.capture.available() > 8 * kBlock) {
            devices.capture.discard();
            capture.reset();
            ++status.dropped;
        }
        Mono monitor{};
        while (devices.capture.available() >= kBlock) {
            devices.capture.pop(monitor);
            const Bytes encoded = capture.process(settings, monitor, now, status.meter);
            if (!encoded.empty()) {
                std::array<std::uint8_t, 8 + kOpusBytes> body{};
                write32(body, revision);
                write32(Buffer(body).subspan(4), ++owner.frame_);
                std::copy(encoded.begin(), encoded.end(), body.begin() + 8);
                if (owner.transport_.send(Kind::Voice, Bytes(body).first(encoded.size() + 8))) {
                    ++status.sent;
                    sending_until = now + 180;
                } else {
                    ++status.dropped;
                }
            }
        }
        status.sending =
            now < sending_until && !settings.blocked && !settings.mute && !settings.test;
        Stereo block{};
        mixer.render(settings.scene, now, block);
        if (settings.test && status.input) {
            for (std::size_t i = 0; i < block.size(); ++i) {
                block[i] = std::clamp(monitor[i / 2], -.5F, .5F) * settings.scene.gain;
            }
        }
        status.speaking = mixer.speaking(now);
        status.levels = mixer.levels();
        if (!settings.output) {
            owner.game_.push(block);
        } else if (!status.separate_failed) {
            devices.playback.push(block);
        }
        owner.status_.publish(status);
    }
};

Session::~Session() {
    close();
}

bool Session::setup(const openrac_peer& peer, Bytes offer, std::uint32_t session) {
    return transport_.setup(peer, offer, session);
}

void Session::tick(Settings settings, bool enabled) {
    if (!enabled || !ready() || !lease_) {
        stop();
        return;
    }
    settings.tick = milliseconds();
    settings_.publish(settings);
    if (!active_.exchange(true)) {
        transport_.listen(true);
        thread_ = JoiningThread([this] { run(); });
    }
}

void Session::run() {
    auto worker = std::make_unique<Worker>(*this);
    auto next = std::chrono::steady_clock::now();
    while (active_.load()) {
        worker->audio(settings_.copy(), milliseconds());
        next += std::chrono::milliseconds(10);
        // Each turn plays 10 ms. A few late turns on a busy computer are made up for at once, so
        // the voices do not break up; after a longer stop they go on from now.
        next = std::max(next, std::chrono::steady_clock::now() - std::chrono::milliseconds(40));
        std::this_thread::sleep_until(next);
    }
}

void Session::stop() {
    if (active_.exchange(false)) {
        thread_.join();
        transport_.listen(false);
        flush_.fetch_add(1);
        status_.publish({});
    }
}

void Session::close() {
    stop();
    transport_.close();
}

// The only consumer of this queue is SDL's output thread. A flush cannot race the producer's
// buffer ownership, even when voice is toggled off and immediately back on.
void Session::mix(std::span<float> output, float gain) {
    const auto epoch = flush_.load();
    if (!active_ || epoch != observed_) {
        observed_ = epoch;
        game_.discard();
        return;
    }
    game_.pop(output, true, gain);
}
}  // namespace openrac::voice
