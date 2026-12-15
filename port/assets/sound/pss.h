// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-formats/src/pss.rs and
// docs/formats/pss.md: ISC License, Copyright (c) 2026 ReRAC contributors.
//
// PSS movies: an MPEG-2 program stream (ISO/IEC 13818-1, a public standard)
// whose audio is SPU ADPCM in private stream 1. This splits one into its
// video elementary stream (decoded by openrac_media) and its audio channels.
//
//   pack header   00 00 01 BA, MPEG-2 form: 14 bytes + (byte 13 & 7) stuffing
//   system header 00 00 01 BB (first pack)
//   video PES     00 00 01 E0: MPEG-2 PES header (PTS / DTS), then video
//   audio PES     00 00 01 BD: PES header, the 4-byte sub-stream header
//                 FF A1 00 cc (cc = the audio channel), then audio bytes
//   padding       00 00 01 BE
//   end code      00 00 01 B9, then zero padding to the sector end
//
// Each audio channel's bytes, concatenated in file order, start with a
// 0x28-byte header ("SShd": type 0x10 = SPU ADPCM, rate, channels,
// interleave; "SSbd": body size), then blocks of `interleave` bytes per
// channel in turn (L, R, L, R...), each channel one continuous ADPCM stream.
//
// The container is the console's movie format. What ReRAC checked is RAC1
// (NTSC-U): 84 files, channels 0 only or 0, 2, 3, 4, 5 (English, French,
// German, Spanish, Italian: the game passes its language as the channel),
// stereo, interleave 0x20, 48 kHz (44.1 kHz in four files). The later games'
// movies are not surveyed yet.

#pragma once

#include <cstddef>
#include <map>
#include <optional>
#include <vector>

#include "assets/bytes.h"

namespace openrac::assets {

// The stream ids of the start codes 00 00 01 xx (documented: ISO/IEC 13818-1).
inline constexpr u8 kPssPack = 0xba;
inline constexpr u8 kPssSystemHeader = 0xbb;
inline constexpr u8 kPssPrivate1 = 0xbd;
inline constexpr u8 kPssPadding = 0xbe;
inline constexpr u8 kPssEnd = 0xb9;
inline constexpr u8 kPssVideo = 0xe0;  // the first video stream; RAC1's movies use only this one

// The size of the SShd / SSbd header at the start of an audio channel (documented: ReRAC's
// pss.md).
inline constexpr std::size_t kPssAudioHeaderSize = 0x28;
inline constexpr u32 kPssAudioAdpcm = 0x10;  // SShd type of SPU ADPCM

// What a packet carries.
enum class PssStreamKind : u8 {
    Video,  // MPEG video stream 0xE0 + n
    Audio,  // private stream 1 with the FF A1 00 cc header: audio channel cc
    Other,  // padding, the system header, anything else
};

// One PES packet.
struct PssPacket {
    std::size_t offset = 0;                     // of its start code in the file
    PssStreamKind kind = PssStreamKind::Other;  // what it carries
    u8 id = 0;                                  // the stream id; for audio, the channel
    std::optional<u64> pts;                     // 90 kHz time stamps (33 bits)
    std::optional<u64> dts;                     // 90 kHz, as `pts`
    ByteView payload;  // after the PES header (and the sub-stream header for audio)
};

// The packets of a program stream in file order. It views bytes it does not own, which must
// outlive it, and so do the packets' payloads.
class PssDemuxer {
public:
    // Starts at the first byte of `data`.
    explicit PssDemuxer(ByteView data) : m_data(data) {}

    // The next packet, or none after the end code or at the end of the data.
    // Throws AssetError on a malformed stream.
    std::optional<PssPacket> next();

    // Returns the byte offset the next packet is looked for at.
    [[nodiscard]] std::size_t position() const { return m_pos; }

    // Returns the pack headers passed so far.
    [[nodiscard]] std::size_t packs() const { return m_packs; }

    // Returns whether the end code has been read.
    [[nodiscard]] bool ended() const { return m_ended; }

private:
    ByteView m_data;          // The stream.
    std::size_t m_pos = 0;    // Where the next packet is looked for.
    std::size_t m_packs = 0;  // Pack headers passed.
    bool m_ended = false;     // The end code was read.
};

// A whole movie split by stream.
struct PssStreams {
    std::vector<u8> video;                // the 0xE0 payloads in file order
    std::map<u8, std::vector<u8>> audio;  // channel -> header + interleaved body
    std::optional<u64> first_video_pts;   // of the first video packet with one
    std::size_t packs = 0;                // pack headers
    std::size_t video_packets = 0;        // video PES packets
    std::size_t audio_packets = 0;        // audio PES packets
    std::size_t other_packets = 0;        // every other packet
    bool ended = false;                   // the end code was found
    std::size_t trailing = 0;             // bytes after the end code (sector padding)
};

// Splits the movie `data` by stream. Throws AssetError on a malformed stream.
PssStreams demux_pss(ByteView data);

// The SShd / SSbd header at the start of an audio channel.
struct PssAudioHeader {
    u32 type = 0;        // 0x10: SPU ADPCM
    u32 rate = 0;        // Hz
    u32 channels = 0;    // 1 or 2
    u32 interleave = 0;  // bytes per channel block
    s32 loop_start = 0;  // as stored
    s32 loop_end = 0;    // as stored
    u32 body_size = 0;   // SSbd
};

// Throws AssetError unless the header is SPU ADPCM in 1 or 2 channels with a
// frame-aligned interleave.
PssAudioHeader parse_pss_audio_header(ByteView bytes);

// One audio channel of a movie (PssStreams::audio[c]).
// It views bytes it does not own, which must outlive it.
struct PssAudio {
    PssAudioHeader header;  // the channel's header
    ByteView body;          // clipped to the SSbd size

    // Reads the header and the body from a channel's bytes; throws as parse_pss_audio_header.
    static PssAudio parse(ByteView bytes);

    [[nodiscard]] std::size_t blocks() const;   // whole blocks per channel
    [[nodiscard]] std::size_t samples() const;  // per channel
    [[nodiscard]] double seconds() const;       // at the header's rate

    // Both channels (a mono stream duplicated) decoded with the rounded SPU
    // ADPCM decoder, each channel one stream from zero history, at the
    // header's rate, interleaved left, right. A trailing partial block is
    // dropped, and the padding frames after a channel's end frame are silent.
    [[nodiscard]] std::vector<s16> decode() const;
};

}  // namespace openrac::assets
