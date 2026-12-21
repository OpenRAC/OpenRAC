// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "mixer.h"

#include <algorithm>
#include <cmath>

namespace openrac::voice {

const Source* Scene::find(std::uint32_t session) const {
    if (!revision || !local || !session || session == local) {
        return nullptr;
    }
    for (const auto& source : sources) {
        if (source.session == session && source.volume > 0
            && (!teams || (team >= 0 && team == source.team))) {
            return &source;
        }
    }
    return nullptr;
}

void Mixer::Speaker::release() {
    session = 0;
    jitter = {};
    fade = count = offset = 0;
    previous = 0;
    decoder.reset();
}

bool Mixer::accept(const Scene& scene, Bytes message, std::int64_t now) {
    if (message.size() <= 12 || message.size() > 362
        || read32(message.subspan(4)) != scene.revision) {
        return false;
    }
    const auto session = read32(message);
    const auto* source = scene.find(session);
    const auto opus = message.subspan(12);
    if (!source || !Decoder::duration(opus)) {
        return false;
    }
    Speaker* target = nullptr;
    for (auto& speaker : speakers_) {
        if (speaker.session == session && speaker.revision == scene.revision) {
            target = &speaker;
            break;
        }
        if (!target
            && (!speaker.session || now - speaker.last >= 400
                || speaker.revision != scene.revision)) {
            target = &speaker;
        }
    }
    if (!target) {
        return false;
    }
    if (target->session != session || target->revision != scene.revision) {
        target->release();
        target->session = session;
        target->revision = scene.revision;
        target->private_team = scene.teams;
    }
    if (!target->jitter.add(read32(message.subspan(8)), opus, now)) {
        return false;
    }
    target->source = *source;
    target->last = now;
    return true;
}

void Mixer::Speaker::mix(const Scene& scene, std::int64_t now, Stereo& out) {
    if (!session) {
        return;
    }
    const auto* current = scene.find(session);
    // Never play across audience boundaries. A departed source can finish only a 20 ms
    // ramp from the already decoded tail. Mute and a team switch cut immediately.
    if (current && revision != scene.revision) {
        release();
        return;
    }
    if (!current) {
        if (private_team || scene.teams || !scene.local || !scene.revision
            || scene.revision == revision) {
            release();
            return;
        }
        if (!fade) {
            fade = 2 * kBlock;
        }
    } else {
        source = *current;
    }
    if (!fade && offset >= count) {
        count = jitter.pull(now, decoder, decoded);
        offset = 0;
        if (!count) {
            // Keep this speaker's learned delay across pauses. An idle slot is
            // available to another speaker after 400 ms.
            return;
        }
    }
    Mono mono{};
    for (auto& sample : mono) {
        if (offset < count) {
            previous = decoded[static_cast<std::size_t>(offset++)];
        } else {
            previous = 0;
        }
        sample = std::isfinite(previous) ? std::clamp(previous, -1.F, 1.F) : 0;
        if (fade) {
            sample *= static_cast<float>(fade) / (2 * kBlock);
            --fade;
        }
    }
    Stereo stereo{};
    spatial.render(scene.listener, source, mono, stereo);
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] += std::clamp(stereo[i] * source.volume, -.65F, .65F);
    }
    if (!current && !fade) {
        release();
    }
}

void Mixer::render(const Scene& scene, std::int64_t now, Stereo& output) {
    output.fill(0);
    for (auto& speaker : speakers_) {
        speaker.mix(scene, now, output);
    }
    for (float& sample : output) {
        sample = std::clamp(sample, -.8F, .8F) * scene.gain;
    }
}

std::array<std::uint32_t, 4> Mixer::speaking(std::int64_t now) const {
    std::array<std::uint32_t, 4> result{};
    for (std::size_t i = 0; i < result.size(); ++i) {
        const auto& speaker = speakers_[i];
        if (now - speaker.last < 250) {
            result[i] = speaker.session;
        }
    }
    return result;
}

}  // namespace openrac::voice
