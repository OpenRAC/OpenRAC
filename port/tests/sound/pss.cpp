// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-formats/src/pss.rs (its
// tests): ISC License, Copyright (c) 2026 ReRAC contributors.
//
// The PSS demuxer on a synthetic program stream (packs, a system header,
// video split over packets with a PTS, two audio channels interleaved with
// it, padding, the end code and sector padding), and the audio
// de-interleaving against the ADPCM decoder. The test_ functions pin today's behaviour for the
// conventions refactor (characterisation tests). The expected values are the
// stream the test builds, read back; the PSS layout is the ReRAC crate's.

#include "assets/sound/pss.h"

#include <optional>
#include <vector>

#include "assets/sound/adpcm.h"
#include "tests/check.h"

using namespace openrac::assets;

namespace {

// Appends an MPEG-2 pack header.
void pack(std::vector<u8>& out) {
    // An MPEG-2 pack header with one stuffing byte.
    const u8 header[] = {0, 0, 1, kPssPack, 0x44, 0, 4, 0, 4, 1, 0x01, 0x89, 0xc3, 0xf9, 0xff};

    out.insert(out.end(), std::begin(header), std::end(header));
}

// Appends a PES packet of stream `id` carrying `payload`, with a 33-bit PTS when `pts` is set
// (documented: ISO/IEC 13818-1).
void pes(std::vector<u8>& out, u8 id, std::optional<u64> pts, const std::vector<u8>& payload) {
    std::vector<u8> data;
    u8 flags = 0;

    // The PTS flag (0x80), and the PTS in five bytes with its marker bits.
    if (pts) {
        const u64 t = *pts;

        flags = 0x80;
        data = {
            static_cast<u8>(0x21 | ((t >> 29) & 0xe)),
            static_cast<u8>(t >> 22),
            static_cast<u8>((t >> 14) | 1),
            static_cast<u8>(t >> 7),
            static_cast<u8>((t << 1) | 1),
        };
    }

    data.insert(data.end(), {0xff, 0xff, 0xff});  // stuffing inside the header
    const std::size_t length = 3 + data.size() + payload.size();

    out.insert(out.end(), {0, 0, 1, id, static_cast<u8>(length >> 8), static_cast<u8>(length)});
    out.insert(out.end(), {0x81, flags, static_cast<u8>(data.size())});
    out.insert(out.end(), data.begin(), data.end());
    out.insert(out.end(), payload.begin(), payload.end());
}

// Returns an audio stream's header: "SShd" with its 0x18 bytes of ADPCM format, rate, channels,
// interleave and no loop, then "SSbd" and the body's size.
std::vector<u8> audio_header(u32 rate, u32 channels, u32 interleave, u32 body) {
    ByteWriter h;

    h.put_bytes(std::span<const u8>(reinterpret_cast<const u8*>("SShd"), 4));

    // The SShd words in order: its size, then the fields.
    for (const u32 w : {0x18u, kPssAudioAdpcm, rate, channels, interleave, ~0u, ~0u}) {
        h.put<u32>(w);
    }

    h.put_bytes(std::span<const u8>(reinterpret_cast<const u8*>("SSbd"), 4));
    h.put<u32>(body);

    return h.bytes();
}

// Returns `b` appended to `a`.
std::vector<u8> concat(std::vector<u8> a, const std::vector<u8>& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

// Returns bytes `from` to `to` of `v`.
std::vector<u8> slice(const std::vector<u8>& v, std::size_t from, std::size_t to) {
    return {v.begin() + static_cast<long>(from), v.begin() + static_cast<long>(to)};
}

// Returns `bytes` behind the private stream 1 head of audio `channel`.
std::vector<u8> substream(u8 channel, const std::vector<u8>& bytes) {
    return concat({0xff, 0xa1, 0x00, channel}, bytes);
}

// Returns whether `f` throws an AssetError.
template <typename F>
bool throws(F f) {
    // Only an AssetError counts; anything else fails the test by escaping.
    try {
        f();
    } catch (const AssetError&) {
        return true;
    }

    return false;
}

// Checks that the demuxer gives back the video and both audio channels whole, with the first PTS,
// the counts and the end, and refuses a broken start code and a cut packet.
void demux_synthetic_stream() {
    std::vector<u8> video(700);

    // Bytes that differ, so a lost or moved one shows.
    for (std::size_t i = 0; i < video.size(); ++i) {
        video[i] = static_cast<u8>(i * 7);
    }

    const auto a0 = concat(audio_header(48000, 2, 0x20, 64), std::vector<u8>(64, 0x11));
    const auto a2 = concat(audio_header(48000, 2, 0x20, 64), std::vector<u8>(64, 0x22));
    std::vector<u8> f;

    pack(f);
    pes(f, kPssSystemHeader, std::nullopt, {0x80, 1, 2, 3});
    pes(f, kPssVideo, 0x1'2345'6789ull, slice(video, 0, 300));
    pes(f, kPssPrivate1, 900, substream(0, slice(a0, 0, 50)));
    pes(f, kPssPrivate1, 900, substream(2, slice(a2, 0, 70)));
    pack(f);
    pes(f, kPssVideo, std::nullopt, slice(video, 300, video.size()));
    pes(f, kPssPrivate1, std::nullopt, substream(0, slice(a0, 50, a0.size())));
    pes(f, kPssPrivate1, std::nullopt, substream(2, slice(a2, 70, a2.size())));
    pes(f, kPssPadding, std::nullopt, std::vector<u8>(20, 0xff));
    f.insert(f.end(), {0, 0, 1, kPssEnd});
    f.resize(f.size() + 12, 0);

    const PssStreams d = demux_pss(ByteView(f));

    CHECK(d.video == video);
    CHECK(d.audio.size() == 2 && d.audio.count(0) == 1 && d.audio.count(2) == 1);
    CHECK(d.audio.at(0) == a0);
    CHECK(d.audio.at(2) == a2);
    CHECK(d.first_video_pts == 0x1'2345'6789ull);
    CHECK(d.packs == 2 && d.video_packets == 2 && d.audio_packets == 4 && d.other_packets == 2);
    CHECK(d.ended);
    CHECK(d.trailing == 12);

    const PssAudio a = PssAudio::parse(ByteView(d.audio.at(0)));

    CHECK(a.header.rate == 48000 && a.header.channels == 2 && a.header.interleave == 0x20);
    CHECK(a.header.body_size == 64 && a.header.loop_start == -1);
    CHECK(a.blocks() == 1 && a.samples() == 56);

    // A broken start code and a truncated packet are errors.
    std::vector<u8> bad = f;

    bad[15] = 7;
    CHECK(throws([&] { demux_pss(ByteView(bad)); }));
    CHECK(throws([&] { demux_pss(ByteView(f.data(), 40)); }));
}

// Returns a 16-byte ADPCM frame whose sample bytes follow from `seed`.
std::vector<u8> test_frame(u8 seed) {
    std::vector<u8> v = {0x14, 0};  // shift 4, filter 1: the history matters

    // The frame's 14 bytes of samples.
    for (u8 k = 0; k < 14; ++k) {
        v.push_back(static_cast<u8>(seed * 17 + k * 29));
    }

    return v;
}

// Returns the six frames of each side as a stream lays them out: three blocks of 0x20 bytes, two
// frames each, left then right.
std::vector<u8> interleave(
    const std::vector<std::vector<u8>>& left, const std::vector<std::vector<u8>>& right
) {
    std::vector<u8> body;

    // Three blocks of 0x20 bytes, two frames each, left then right.
    for (std::size_t b = 0; b < 3; ++b) {
        // Left, then right.
        for (const auto* side : {&left, &right}) {
            body.insert(body.end(), (*side)[2 * b].begin(), (*side)[2 * b].end());
            body.insert(body.end(), (*side)[2 * b + 1].begin(), (*side)[2 * b + 1].end());
        }
    }

    return body;
}

// Returns `frames` back to back, for the reference decode.
std::vector<u8> join(const std::vector<std::vector<u8>>& frames) {
    std::vector<u8> all;

    // Each frame in order.
    for (const std::vector<u8>& f : frames) {
        all.insert(all.end(), f.begin(), f.end());
    }

    return all;
}

// Blocks of `interleave` bytes alternate L, R; each channel decodes as one
// stream (the history carried across its blocks), exactly as its frames
// decoded back to back.
void audio_deinterleave_and_decode() {
    std::vector<std::vector<u8>> left;
    std::vector<std::vector<u8>> right;

    // Six frames a side, each different.
    for (u8 k = 0; k < 6; ++k) {
        left.push_back(test_frame(k));
        right.push_back(test_frame(static_cast<u8>(100 + k)));
    }

    const std::vector<u8> body = interleave(left, right);
    const std::vector<u8> all_left = join(left);
    const std::vector<u8> all_right = join(right);

    const auto bytes = concat(audio_header(48000, 2, 0x20, static_cast<u32>(body.size())), body);
    const PssAudio a = PssAudio::parse(ByteView(bytes));
    const std::vector<s16> pcm = a.decode();
    const std::vector<s16> ref_l = decode_adpcm(ByteView(all_left));
    const std::vector<s16> ref_r = decode_adpcm(ByteView(all_right));

    CHECK(pcm.size() == std::size_t{2} * 6 * kAdpcmFrameSamples);
    bool same = ref_l.size() == 6 * kAdpcmFrameSamples;

    // The output interleaves the two sides sample by sample.
    for (std::size_t i = 0; same && i < ref_l.size(); ++i) {
        same = pcm[2 * i] == ref_l[i] && pcm[2 * i + 1] == ref_r[i];
    }

    CHECK(same);
    CHECK(throws([&] { parse_pss_audio_header(ByteView(bytes.data(), 0x20)); }));

    // A mono stream is duplicated on both sides.
    const auto mono = concat(audio_header(44100, 1, 0x10, 32), slice(all_left, 0, 32));
    const std::vector<s16> m = PssAudio::parse(ByteView(mono)).decode();

    CHECK(m.size() == std::size_t{2} * 56);
    CHECK(
        m[0] == m[1] && m[std::size_t{2} * 30] == ref_l[30]
        && m[std::size_t{2} * 30 + 1] == ref_l[30]
    );
}

// The padding frame after a channel's end frame decodes to silence, as the sound processor stops
// the voice at the end frame.
void test_frames_after_the_end_frame_are_silent() {
    std::vector<std::vector<u8>> left;
    std::vector<std::vector<u8>> right;

    // Six frames a side; the fifth carries the end flag and the sixth is loud padding.
    for (u8 k = 0; k < 6; ++k) {
        left.push_back(test_frame(k));
        right.push_back(test_frame(static_cast<u8>(100 + k)));
    }

    left[4][1] = kAdpcmFlagEnd;
    right[4][1] = kAdpcmFlagEnd;
    left[5][1] = kAdpcmFlagEnd | kAdpcmFlagRepeat | kAdpcmFlagLoopStart;
    right[5][1] = kAdpcmFlagEnd | kAdpcmFlagRepeat | kAdpcmFlagLoopStart;

    const std::vector<u8> body = interleave(left, right);
    const auto bytes = concat(audio_header(48000, 2, 0x20, static_cast<u32>(body.size())), body);
    const std::vector<s16> pcm = PssAudio::parse(ByteView(bytes)).decode();
    const std::vector<s16> ref_l = decode_adpcm(ByteView(join(left)));
    const std::size_t end = 5 * kAdpcmFrameSamples;

    // The end frame itself still plays.
    CHECK(pcm.size() == std::size_t{2} * 6 * kAdpcmFrameSamples);
    CHECK(pcm[2 * (end - 1)] == ref_l[end - 1]);
    bool silent = true;

    // Every sample of the padding frame, on both sides, is silent.
    for (std::size_t i = 2 * end; i < pcm.size(); ++i) {
        silent = silent && pcm[i] == 0;
    }

    CHECK(silent);
}

// Characterisation tests: they pin today's behaviour of the demuxer's packet reader for the
// conventions refactor.

// A packet with start code `id` and `body` after its length field.
std::vector<u8> packet(u8 id, const std::vector<u8>& body) {
    std::vector<u8> out =
        {0, 0, 1, id, static_cast<u8>(body.size() >> 8), static_cast<u8>(body.size())};

    out.insert(out.end(), body.begin(), body.end());

    return out;
}

// Whether reading the first packet of `stream` throws.
bool first_throws(const std::vector<u8>& stream) {
    return throws([&] {
        PssDemuxer d{ByteView(stream)};

        d.next();
    });
}

// A pack header cut short or of MPEG-1 is refused.
void test_a_bad_pack_header_throws() {
    CHECK(first_throws({0, 0, 1, kPssPack, 0x44, 0, 4, 0, 4, 1}));
    CHECK(first_throws({0, 0, 1, kPssPack, 0x21, 0, 4, 0, 4, 1, 0x01, 0x89, 0xc3, 0xf8}));
}

// A start code below the system header's, a broken start code prefix, or a packet header cut
// short, is refused.
void test_a_bad_start_code_or_short_header_throws() {
    CHECK(first_throws({0, 0, 1, 0xb3, 0, 0}));
    CHECK(first_throws({0, 1, 1, kPssVideo, 0, 0}));
    CHECK(first_throws({0, 0, 2, kPssVideo, 0, 0}));
    CHECK(first_throws({0, 0, 1, kPssVideo, 0}));
}

// A stream that is not PES, such as private stream 2, gives its body as it is.
void test_a_non_pes_packet_keeps_its_body() {
    const std::vector<u8> s = packet(0xbf, {0x12, 0x34});
    PssDemuxer d{ByteView(s)};
    const auto p = d.next();

    CHECK(p && p->kind == PssStreamKind::Other && p->id == 0xbf);
    CHECK(p && p->payload.size() == 2 && p->payload.u8_at(1) == 0x34);
    CHECK(!d.next() && !d.ended());
}

// A PES packet that is too short, has no '10' marker, or a header longer than itself is refused.
void test_a_bad_pes_header_throws() {
    CHECK(first_throws(packet(kPssVideo, {0x81, 0})));
    CHECK(first_throws(packet(kPssVideo, {0x41, 0, 0})));
    CHECK(first_throws(packet(kPssVideo, {0x81, 0, 4, 0})));
}

// A PTS needs 5 header bytes, a DTS 10; an MPEG audio stream is neither audio nor video.
void test_time_stamps_need_room_in_the_header() {
    const std::vector<u8> s = concat(
        packet(0xc0, {0x81, 0x80, 4, 0x21, 0, 1, 0, 0xaa}),
        packet(kPssVideo, {0x81, 0xc0, 10, 0x31, 0, 1, 0, 3, 0x11, 0, 1, 0, 5, 0xbb})
    );
    PssDemuxer d{ByteView(s)};
    const auto audio = d.next();
    const auto video = d.next();

    CHECK(audio && audio->kind == PssStreamKind::Other && !audio->pts && !audio->dts);
    CHECK(audio && audio->payload.size() == 1 && audio->payload.u8_at(0) == 0xaa);
    CHECK(video && video->kind == PssStreamKind::Video && video->pts == 1u && video->dts == 2u);
}

// Private stream 1 without the audio sub-stream header is refused.
void test_private_stream_1_needs_its_audio_header() {
    CHECK(first_throws(packet(kPssPrivate1, {0x81, 0, 0, 0xff, 0xa1, 0})));
    CHECK(first_throws(packet(kPssPrivate1, {0x81, 0, 0, 0xff, 0xa2, 0, 1})));
}

// After the end code the demuxer gives nothing more, even with packets left.
void test_nothing_is_read_past_the_end_code() {
    const std::vector<u8> s = concat({0, 0, 1, kPssEnd}, packet(0xbf, {1}));
    PssDemuxer d{ByteView(s)};

    CHECK(!d.next() && d.ended() && d.position() == 4);
    CHECK(!d.next() && d.position() == 4);
}

}  // namespace

// Runs each check and reports the failures to CTest.
// NOLINTNEXTLINE(bugprone-exception-escape): a throw fails the test through std::terminate.
int main() {
    demux_synthetic_stream();
    audio_deinterleave_and_decode();
    test_frames_after_the_end_frame_are_silent();
    test_a_bad_pack_header_throws();
    test_a_bad_start_code_or_short_header_throws();
    test_a_non_pes_packet_keeps_its_body();
    test_a_bad_pes_header_throws();
    test_time_stamps_need_room_in_the_header();
    test_private_stream_1_needs_its_audio_header();
    test_nothing_is_read_past_the_end_code();

    return openrac::test::result();
}
