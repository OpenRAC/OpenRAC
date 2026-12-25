// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

// No game, network or physical microphone is needed. Exercise actual Opus and miniaudio.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <numeric>
#include <string>
#include <thread>

#include "tests/check.h"
#include "voice/session.h"

namespace {
using namespace openrac::voice;

void wire() {
    std::array<std::uint8_t, 81> setup{};
    setup[0] = 1;
    setup[4] = 3;
    setup[8] = 7;
    setup[12] = 9;
    setup[16] = 5;
    std::iota(setup.begin() + 17, setup.end(), 0);
    Datagram sender, receiver;
    CHECK(!sender.setup(Bytes(setup).first(80), 7));
    CHECK(!sender.setup(setup, 8));
    CHECK(sender.setup(setup, 7));
    CHECK(!sender.setup(setup, 7));
    std::swap_ranges(setup.begin() + 17, setup.begin() + 49, setup.begin() + 49);
    CHECK(receiver.setup(setup, 7));
    Packet packet{}, plain{}, second{};
    Message decoded;
    const std::array<std::uint8_t, 11> payload{0, 0, 0, 1, 0, 0, 0, 7, 1, 2, 3};
    const auto bytes = sender.seal(Kind::Voice, payload, packet);
    // Independent JDK ChaCha20-Poly1305 fixture with client key bytes 0 through 31.
    constexpr char digits[] = "0123456789abcdef";
    std::string text;
    for (auto byte : bytes) {
        text += digits[byte >> 4];
        text += digits[byte & 15];
    }
    CHECK(
        text
        == "d5524143010100000007000000050000000000000001e10ae50effd4770338cda0886a31b20b32753ad628c"
           "29c804fbae7"
    );
    CHECK(!sender.open(bytes, plain, decoded));
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        packet[i] ^= 1;
        CHECK(!receiver.open(bytes, plain, decoded));
        packet[i] ^= 1;
        CHECK(!receiver.open(bytes.first(i), plain, decoded));
    }
    SequenceTotals totals;
    CHECK(receiver.open(sender.seal(Kind::Voice, payload, second), plain, decoded));
    totals.record(decoded);
    CHECK(totals.received == 1 && totals.expected == 2);
    CHECK(receiver.open(bytes, plain, decoded));
    totals.record(decoded);
    CHECK(totals.received == 2 && totals.expected == 2);
    CHECK(decoded.sequence == 1 && std::ranges::equal(decoded.body, payload));
    CHECK(!receiver.open(bytes, plain, decoded));
    CHECK(receiver.open(sender.seal(Kind::State, payload, second), plain, decoded));
    CHECK(decoded.sequence == 1 && decoded.kind == Kind::State);
    totals.record(decoded);
    CHECK(totals.received == 3 && totals.expected == 3);
    CHECK(!receiver.open(Bytes(packet), plain, decoded));
    Packet maximum{};
    const auto fits = sender.seal(Kind::State, Bytes(maximum).first(1200 - kOverhead), second);
    CHECK(fits.size() == 1200 && receiver.open(fits, plain, decoded));
    CHECK(sender.seal(Kind::State, Bytes(maximum).first(1201 - kOverhead), second).empty());
    receiver.clear();
    setup[49] ^= 2;
    CHECK(receiver.setup(setup, 7));
    CHECK(!receiver.open(bytes, plain, decoded));
}

// One-way loss, a delayed echo, a lost bind and independently blocked state.
void movement_path() {
    StatePath path;
    path.bind(1, 1000);
    auto probe = path.probe(1000);
    CHECK(!path.healthy(1000));
    CHECK(!path.acknowledge(2, 1100));
    write32(Buffer(probe).subspan(4), 0x12345678);
    CHECK(path.reply(probe, 1100));
    CHECK(!path.healthy(1100));
    CHECK(path.acknowledge(1, 1120));
    CHECK(!path.acknowledge(1, 1500));
    CHECK(path.healthy(1500));
    CHECK(read32(Bytes(path.probe(1500)).subspan(4)) == 0x12345678);
    CHECK(!path.reply(probe, 1520));
    const auto late = path.probe(2000);
    CHECK(!path.reply(late, 3000));
    CHECK(path.healthy(2999));
    path.bind(2, 3000);
    CHECK(path.acknowledge(2, 3050) && !path.healthy(3050));
    const auto recovery = path.probe(3500);
    CHECK(path.reply(recovery, 3550) && path.healthy(3550));
    CHECK(!path.reply(recovery, 3560));
    CHECK(!path.due(3999) && path.due(4000));
    CHECK(path.reply(path.probe(8500), 8600));
    CHECK(path.healthy(8999) && !path.healthy(9000));
    path.bind(3, 9000);
    CHECK(!path.acknowledge(3, 11'000));
    CHECK(!path.healthy(11'000));

    // Lost probes and binds: a bundle still tries the path for a while, as long as the server is heard.
    StatePath lossy;
    lossy.bind(1, 1000);
    CHECK(lossy.acknowledge(1, 1050) && !lossy.worked(1100));
    CHECK(lossy.reply(lossy.probe(1100), 1200));
    lossy.heard(6900);
    CHECK(!lossy.healthy(8000) && lossy.worked(8000) && !lossy.worked(8900));
    lossy.heard(8850);
    CHECK(lossy.worked(10'800) && !lossy.worked(11'100));
    lossy.heard(20'000);
    CHECK(!lossy.bound(20'000));

    // A round trip of 900 ms, longer than the time between two probes, still keeps the path.
    StatePath slow;
    slow.bind(1, 10'000);
    CHECK(slow.acknowledge(1, 10'900));
    std::int64_t sent = 11'000, answer = 0;
    auto question = slow.probe(sent);
    for (std::int64_t now = sent; now < 16'000; now += 4) {
        if (now == sent + 900 && slow.reply(question, now)) {
            answer = answer ? answer : now;
        }
        if (slow.due(now)) {
            sent = now;
            question = slow.probe(now);
        }
        if (answer) {
            CHECK(slow.healthy(now));
        }
    }
    CHECK(answer && answer < 14'000);

    // On a fast link a lost probe is asked again after 500 ms, as before.
    StatePath fast;
    CHECK(fast.reply(fast.probe(1000), 1100));
    fast.probe(1500);
    CHECK(!fast.due(1999) && fast.due(2000));

    // The service keeps only a bounded, recent tail while a map is loading.
    auto inbox = std::make_unique<Inbox<256>>();
    Packet payload{};
    for (unsigned i = 0; i < 300; ++i) {
        write32(payload, i);
        inbox->push({Kind::State, Bytes(payload).first(32), i}, i);
    }
    Kind kind{};
    CHECK(inbox->take_drops() == 44 && !inbox->take_drops());
    CHECK(inbox->pop(payload, kind, 300, 500) == 32 && kind == Kind::State);
    CHECK(read32(payload) == 44);
    CHECK(!inbox->pop(payload, kind, 800, 500) && inbox->take_drops() == 255);
}

Mono tone() {
    Mono pcm{};
    for (std::size_t i = 0; i < pcm.size(); ++i) {
        pcm[i] = .4F * std::sin(static_cast<float>(i) * .04F);
    }
    return pcm;
}

void capture() {
    Devices device(true);
    const auto names = device.scan();
    CHECK(names.inputs[0].key && names.outputs[0].key);
    CHECK(!device.open(false, 0));
    CHECK(device.open(false, names.outputs[0].key));
    CHECK(device.open(true, 0));
    for (int n = 0; n < 100 && !device.capture.available(); ++n) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(device.capture.available() > 0);
    device.close(true);
    device.close(false);
    CHECK(device.capture.available() == 0);
    Capture gate;
    Settings settings;
    settings.push = true;
    settings.scene.local = 1;
    settings.scene.revision = 5;
    CHECK(!gate.wanted(settings, 0, Permission::Allowed));
    settings.held = true;
    CHECK(!gate.wanted(settings, 1, Permission::Pending));
    CHECK(!gate.wanted(settings, 1, Permission::Denied));
    CHECK(gate.wanted(settings, 1, Permission::Allowed));
    settings.held = false;
    CHECK(gate.wanted(settings, 30'000, Permission::Allowed));
    CHECK(!gate.wanted(settings, 30'001, Permission::Allowed));
    settings.held = true;
    CHECK(!gate.wanted(settings, 30'002, Permission::Paused));
    float level = 0;
    Mono input{};
    for (bool saver : {false, true}) {
        settings.saver = saver;
        const int blocks = saver ? 6 : 4;
        for (int i = 1; i <= blocks; ++i) {
            CHECK(device.capture.push(tone()));
            CHECK(device.capture.pop(input) == kBlock);
            const auto packet = gate.process(settings, input, i * 10, level);
            CHECK(level > .2F);
            CHECK(i != blocks ? packet.empty() : Decoder::duration(packet) == blocks * kBlock);
        }
    }
    settings.push = false;
    input.fill(0);
    for (int i = 1; i <= 10; ++i) {
        CHECK(gate.process(settings, input, 500 + i * 10, level).empty());
    }
    for (int i = 0; i < 8; ++i) {
        settings.test = true;
        input = tone();
        CHECK(gate.process(settings, input, 700 + i * 10, level).empty());
    }
    // A mute closes capture even during a local test and rejects queued speech.
    settings.mute = true;
    CHECK(!gate.wanted(settings, 800, Permission::Allowed));
    settings.test = false;
    for (int i = 0; i < kSaver / kBlock; ++i) {
        input = tone();
        CHECK(gate.process(settings, input, 810 + i * 10, level).empty());
    }
    Session session;
    session.tick(settings, false);
    CHECK(!session.ready() && !session.status().input);
}

void jitter() {
    Encoder encoder;
    Decoder decoder;
    Encoded data{};
    Decoded result{};
    std::array<float, kNormal> pcm{};
    for (int i = 0; i < 4; ++i) {
        std::ranges::copy(tone(), pcm.begin() + i * kBlock);
    }
    Jitter queue;
    const auto frame = encoder.encode(pcm, data);
    CHECK(Decoder::duration(frame) == kNormal);
    CHECK(queue.add(2, frame, 0));
    CHECK(queue.add(1, frame, 20));
    CHECK(!queue.add(1, frame, 25));
    Encoded successor{};
    Bytes protected_frame;
    for (int n = 0; n < 16; ++n) {
        protected_frame = encoder.encode(pcm, successor);
        if (!protected_frame.empty()
            && opus_packet_has_lbrr(
                   protected_frame.data(), static_cast<int>(protected_frame.size())
               ) == 1) {
            break;
        }
    }
    CHECK(queue.add(4, protected_frame, 60));
    CHECK(queue.pull(79, decoder, result) == 0);
    CHECK(queue.pull(80, decoder, result) == kNormal);
    CHECK(queue.pull(120, decoder, result) == kNormal);
    CHECK(queue.pull(160, decoder, result) == kNormal);
    CHECK(queue.recovery() == Jitter::Recovery::Fec);
    CHECK(queue.delay() > 80);
    CHECK(queue.pull(200, decoder, result) == kNormal);
    CHECK(queue.recovery() == Jitter::Recovery::None);
    CHECK(queue.pull(240, decoder, result) == kNormal);
    CHECK(queue.recovery() == Jitter::Recovery::Conceal);
    CHECK(queue.pull(280, decoder, result) == 0);
    CHECK(decoder.decode(frame, result, kMaximum + 1, false) == 0);
    CHECK(Decoder::duration(Packet{}) == 0);
    CHECK(Decoder::duration({}) == 0);
    Jitter delayed;
    CHECK(delayed.add(1, frame, 0));
    CHECK(delayed.pull(80, decoder, result) == kNormal);
    CHECK(delayed.pull(120, decoder, result) == kNormal);
    CHECK(!delayed.add(2, frame, 121));
    CHECK(delayed.add(3, frame, 141));
    CHECK(delayed.pull(160, decoder, result) == kBlock);
    CHECK(delayed.pull(170, decoder, result) == kBlock);
    CHECK(delayed.pull(180, decoder, result) == kNormal);
    CHECK(delayed.recovery() == Jitter::Recovery::None && delayed.delay() == 100);
    Jitter full;
    for (unsigned i = 0; i < 5; ++i) {
        CHECK(full.add(i, frame, 0));
    }
    for (int i = 0; i < 5; ++i) {
        CHECK(full.pull(80 + i * 40, decoder, result) == kNormal);
    }
    for (int i = 0; i < 20; ++i) {
        CHECK(!full.add(1, frame, 260));
    }
    CHECK(full.delay() == 200);
    // A sixth 40 ms packet only fits after one frame plays.
    for (unsigned i = 0; i < 5; ++i) {
        CHECK(full.add(20 + i, frame, 800 + i * 40));
    }
    CHECK(!full.add(25, frame, 1000));
    CHECK(full.pull(999, decoder, result) == 0);
    CHECK(full.pull(1000, decoder, result) == kNormal);
    CHECK(full.recovery() == Jitter::Recovery::None);
    CHECK(full.add(25, frame, 1000));
    CHECK(full.pull(1040, decoder, result) == kNormal);
    CHECK(full.add(26, frame, 1040));
}

void mix() {
    Mixer mixer;
    Scene scene{};
    scene.local = 8;
    scene.revision = 11;
    scene.gain = .5F;
    Encoder encoder;
    Encoded compressed{};
    std::array<float, kNormal> pcm{};
    for (int i = 0; i < 4; ++i) {
        std::ranges::copy(tone(), pcm.begin() + i * kBlock);
    }
    const Bytes packet = encoder.encode(pcm, compressed);
    Packet message{};
    write32(Buffer(message).subspan(4), 11);
    std::ranges::copy(packet, message.begin() + 12);
    const Bytes body = Bytes(message).first(12 + packet.size());
    for (unsigned id = 1; id <= 5; ++id) {
        scene.sources[id - 1].session = id;
        write32(message, id);
        CHECK(mixer.accept(scene, body, 10) == (id <= 4));
    }
    Stereo block{};
    mixer.render(scene, 90, block);
    mixer.render(scene, 100, block);
    const auto peak = std::ranges::max(block);
    CHECK(peak > .01F && peak <= .4F);
    CHECK(mixer.speaking(100)[3] == 4);
    for (const float level : mixer.levels()) {
        CHECK(level > 0 && level <= 1);
    }
    CHECK(mixer.accept(scene, body, 420));
    // A new occupant cannot inherit the previous speaker's peak.
    CHECK(mixer.levels()[0] == 0);
    scene.teams = true;
    scene.team = 1;
    scene.sources[4].team = 0;
    CHECK(!mixer.accept(scene, body, 421));
    ++scene.revision;
    mixer.render(scene, 430, block);
    CHECK(std::ranges::max(block) == 0);
    CHECK(!mixer.accept(scene, body, 440));
    scene.sources[4].team = 1;
    scene.sources[4].volume = 0;
    write32(Buffer(message).subspan(4), 12);
    CHECK(!mixer.accept(scene, body, 460));
    scene.teams = false;
    scene.sources[4].volume = 1;
    CHECK(mixer.accept(scene, body, 500));
    mixer.render(scene, 580, block);
    scene.sources[4].session = 0;
    ++scene.revision;
    mixer.render(scene, 590, block);
    const auto first = std::ranges::max(block);
    mixer.render(scene, 600, block);
    CHECK(first > std::ranges::max(block));
    mixer.render(scene, 610, block);
    CHECK(std::ranges::max(block) == 0);
}

// A team departure fades for two blocks. A listener change or a silent peer cuts immediately.
void test_team_departure() {
    Encoder encoder;
    Encoded compressed{};
    std::array<float, kNormal> pcm{};
    for (int i = 0; i < kNormal; i += kBlock) {
        std::ranges::copy(tone(), pcm.begin() + i);
    }
    const Bytes packet = encoder.encode(pcm, compressed);
    Packet message{};
    write32(message, 3);
    write32(Buffer(message).subspan(4), 1);
    std::ranges::copy(packet, message.begin() + 12);
    const auto render = [&](bool leave, bool change_team, bool mute) {
        Mixer mixer;
        Scene scene{};
        scene.local = scene.revision = 1;
        scene.teams = true;
        scene.team = scene.sources[0].team = 0;
        scene.sources[0].session = 3;
        CHECK(mixer.accept(scene, Bytes(message).first(12 + packet.size()), 0));
        Stereo block{};
        mixer.render(scene, 80, block);
        ++scene.revision;
        scene.sources[0].session = leave ? 0 : 3;
        scene.sources[0].team = mute ? 0 : 1;
        scene.sources[0].volume = mute ? 0.F : 1.F;
        scene.team = change_team ? 1 : 0;
        mixer.render(scene, 90, block);
        const float first = std::ranges::max(block);
        mixer.render(scene, 100, block);
        const float second = std::ranges::max(block);
        mixer.render(scene, 110, block);
        CHECK(std::ranges::max(block) == 0);
        CHECK((leave && !change_team) ? first > second && second > 0 : first == 0 && second == 0);
    };
    render(true, false, false);
    render(true, true, false);
    render(false, false, false);
    render(false, false, true);
}

// Count the Opus allocations as well as all four jitter queues, device rings and UDP inboxes.
void test_voice_budget() {
    constexpr std::size_t kBuffers = sizeof(Session) + sizeof(Devices) + sizeof(Mixer)
                                     + sizeof(Capture) + sizeof(Status) + sizeof(Settings)
                                     + 2 * sizeof(Packet) + 2 * sizeof(Mono) + 2 * sizeof(Stereo);
    const auto encoder = static_cast<std::size_t>(opus_encoder_get_size(1));
    const auto decoder = static_cast<std::size_t>(opus_decoder_get_size(1));
    CHECK(kBuffers + encoder + 4 * decoder < 1'000'000);
}

// The second desktop game can listen but cannot acquire the first game's microphone.
void test_two_instances() {
#if !defined(__ANDROID__) && !defined(__ENVIRONMENT_IPHONE_OS_VERSION_MIN_REQUIRED__)
    const CaptureLease first;
    const CaptureLease second;
    CHECK(!second.owned());
#endif
}

void spectator() {
    Spatial spatial;
    Source source;
    source.located = true;
    source.position = {2, 0, 0};
    Listener listener;
    listener.spatial = true;
    listener.left = {1, 0, 0};
    Stereo output{};
    Mono input{};
    input.fill(.5F);
    const auto render = [&] {
        for (int i = 0; i < 3; ++i) {
            spatial.render(listener, source, input, output);
        }
    };
    render();
    CHECK(output[0] > output[1]);
    const float near = output[0];
    listener.eye[0] = 100;
    render();
    CHECK(output[0] < output[1] && output[1] < near);
    listener.mono = true;
    render();
    CHECK(output[0] == output[1]);
    listener.spatial = false;
    render();
    CHECK(output[0] == .5F && output[1] == .5F);
}

}  // namespace

int main() {
    wire();
    movement_path();
    capture();
    jitter();
    mix();
    test_team_departure();
    test_voice_budget();
    test_two_instances();
    spectator();
    return openrac::test::result();
}
