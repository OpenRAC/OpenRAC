// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The WAD reader of wad.h, packet by packet as rac1's func_0020C468 reads them (seen in game code).
// Bad input gives nothing back rather than an exception, where extractor/formats.py raises.

#include "common/wad.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace openrac::wad {

namespace {

// Returns the little-endian 32-bit word at `at` in `data`; the caller has checked that its four
// bytes are there.
std::uint32_t read_u32(std::span<const std::uint8_t> data, std::size_t at) {
    return static_cast<std::uint32_t>(data[at]) | static_cast<std::uint32_t>(data[at + 1]) << 8
           | static_cast<std::uint32_t>(data[at + 2]) << 16
           | static_cast<std::uint32_t>(data[at + 3]) << 24;
}

// The state of one decompress(): the stream, the read position and the bytes out so far, on the
// caller's thread.
struct Decoder {
    // Makes a decoder over `data`, a stream `end` bytes long, whose output stops at `limit`.
    Decoder(std::span<const std::uint8_t> data, std::size_t limit, std::size_t end)
        : data(data),
          limit(limit),
          end(end) {}

    // The stream being read, header included; the caller's, alive for the read.
    std::span<const std::uint8_t> data;
    // The most bytes the output may hold.
    std::size_t limit;
    // The stream's end, from its header.
    std::size_t end;
    // The next byte of the stream to read.
    std::size_t pos = kHeaderBytes;
    // The bytes decompressed so far.
    std::vector<std::uint8_t> out;
    // Set when a packet ran past the stream's end or past `limit`.
    bool bad = false;
    // The game traps on a literal run that follows literals.
    bool needs_match = false;

    // A match packet decoded: what to copy, or a block skip.
    struct Match {
        // How far back in the output the copy starts.
        std::size_t distance = 0;
        // How many bytes the copy makes.
        std::size_t count = 0;
        // The packet was a skip to the next block, not a match.
        bool skip = false;
    };

    // Reads the next byte of the stream. Past the stream's end it marks the stream bad and gives 0.
    std::uint32_t byte() {
        // The packets ran past the stream's end; the caller sees `bad` and gives up.
        if (pos >= end) {
            bad = true;
            return 0;
        }

        return data[pos++];
    }

    // Copies the next `count` bytes of the stream to the output. A run past the stream's end or
    // past `limit` marks the stream bad instead.
    void literal(std::size_t count) {
        // A run after an error, or one the stream or the limit has no room for, stops the read.
        if (bad || pos + count > end || out.size() + count > limit) {
            bad = true;
            return;
        }

        out.insert(
            out.end(),
            data.begin() + static_cast<std::ptrdiff_t>(pos),
            data.begin() + static_cast<std::ptrdiff_t>(pos + count)
        );
        pos += count;
    }

    // Decodes a far match (tag 0x10 to 0x1f): the count in the tag's low three bits, or the next
    // byte plus 7, and the distance in bit 3 of the tag and two bytes, 16 KiB on.
    Match far_match(std::uint32_t tag) {
        Match match;

        match.count = (tag & 7) != 0 ? tag & 7 : byte() + 7;
        const std::uint32_t lo = byte();
        const std::uint32_t hi = byte();

        match.distance = (tag & 8) * 2048 + (lo >> 2) + hi * 64;

        // A distance of 0 is no match: with a count of 1 a no-op, otherwise a block skip
        // (seen in game code: func_0020C468).
        if (match.distance != 0) {
            match.distance += 0x4000;
            match.count += 2;
        } else if (match.count == 1) {
            // A no-op packet: nothing is copied, only its trailing literals are read.
            match.count = 0;
        } else {
            // Skip to the next 0x2000-byte block, which the game refills by DMA.
            match.skip = true;
        }

        return match;
    }

    // Decodes the match packet that `tag` opens. The three match forms are told apart by the
    // tag's top bits (seen in game code: func_0020C468).
    Match match(std::uint32_t tag) {
        Match match;

        // A short match: the count in the tag's top three bits, the distance in three tag bits
        // and one more byte.
        if (tag >= 0x40) {
            match.distance = 1 + ((tag >> 2) & 7) + byte() * 8;
            match.count = (tag >> 5) + 1;
            return match;
        }

        // A match within 16 KiB: the count in the tag's low five bits, or the next byte plus 31
        // when they are 0, then two bytes of distance.
        if (tag >= 0x20) {
            match.count = ((tag & 31) != 0 ? tag & 31 : byte() + 31) + 2;
            const std::uint32_t lo = byte();
            const std::uint32_t hi = byte();

            match.distance = 1 + (lo >> 2) + hi * 64;
            return match;
        }

        return far_match(tag);
    }

    // Copies `count` bytes from `distance` back in the output, which may overlap the bytes it
    // makes (a repeat). The caller has checked both against the output and the limit.
    void copy(std::size_t distance, std::size_t count) {
        const std::size_t from = out.size() - distance;

        out.resize(out.size() + count);
        std::uint8_t* const to = out.data() + from + distance;
        const std::uint8_t* const source = out.data() + from;

        // A match that does not overlap its own output is one copy.
        if (distance >= count) {
            std::memcpy(to, source, count);
            return;
        }

        // A repeat: the bytes go out `distance` at a time, each from the ones before it.
        for (std::size_t done = 0; done < count; done += distance) {
            std::memcpy(to + done, source + done, std::min(distance, count - done));
        }
    }

    // Reads the match packet that `tag` opens and its trailing literals. Returns false when the
    // stream is not valid.
    bool match_packet(std::uint32_t tag) {
        const Match found = match(tag);

        // A block skip moves to the next 0x2000-byte block, which the game refills by DMA.
        if (found.skip) {
            pos = kHeaderBytes + (pos - kHeaderBytes + 0x1fff) / 0x2000 * 0x2000;
            needs_match = false;

            // A skip past the stream's end means the stream is cut short.
            return pos <= end;
        }

        // A match after an error, one reaching back before the first byte out, or one past the
        // limit makes the stream invalid.
        if (bad || found.distance > out.size() || out.size() + found.count > limit) {
            return false;
        }

        copy(found.distance, found.count);

        // The low two bits of the match's second-to-last byte give up to three literals after it
        // (seen in game code: func_0020C468).
        const std::size_t trailing = data[pos - 2] & 3;

        literal(trailing);
        needs_match = trailing != 0;

        return true;
    }

    // Reads packets until the stream ends, goes bad, or `enough` bytes are out. Returns false
    // when the stream is one the game would trap on or is cut short.
    bool run(std::size_t enough) {
        // A first byte above 0x11 opens the stream with a literal run of that many bytes less 0x11
        // (seen in game code: func_0020C468).
        if (pos < end && data[pos] > 0x11) {
            literal(byte() - 0x11);
        }

        needs_match = !out.empty();

        // One packet a pass, until the stream ends, goes bad, or `enough` bytes are out.
        while (pos < end && !bad && out.size() < enough) {
            const std::uint32_t tag = byte();

            // A tag of 0x10 or more opens a match packet.
            if (tag >= 0x10) {
                // A match the game could not copy, or a skip past the end, ends the read.
                if (!match_packet(tag)) {
                    return false;
                }

                continue;
            }

            // A tag below 0x10 starts a literal run: the tag plus 3 bytes, or, for tag 0, the next
            // byte plus 18 (seen in game code: func_0020C468). Two literal runs in a row make the
            // game trap, so such a stream is not valid.
            if (needs_match) {
                return false;
            }

            literal(tag != 0 ? tag + 3 : byte() + 18);
            needs_match = true;
        }

        return true;
    }
};

}  // namespace

std::optional<std::size_t> stream_size(std::span<const std::uint8_t> data) {
    // A stream opens with the magic "WAD" in a header of kHeaderBytes (seen in game code:
    // func_0020C468).
    if (data.size() < kHeaderBytes || data[0] != 'W' || data[1] != 'A' || data[2] != 'D') {
        return std::nullopt;
    }

    // The stream's size, header included, follows the magic at +3 (seen in game code:
    // func_0020C468).
    const std::size_t size = read_u32(data, 3);

    // A size smaller than the header cannot be a stream's.
    if (size < kHeaderBytes) {
        return std::nullopt;
    }

    return size;
}

bool looks_like_stream(std::span<const std::uint8_t> data) {
    const auto size = stream_size(data);

    return size && *size <= data.size();
}

std::optional<std::vector<std::uint8_t>> decompress(
    std::span<const std::uint8_t> data, std::size_t limit, std::size_t enough
) {
    const auto size = stream_size(data);

    // A missing header, or a stream longer than the bytes given, cannot be read through.
    if (!size || *size > data.size()) {
        return std::nullopt;
    }

    Decoder decoder(data, limit, *size);

    // Most streams grow to two or three times their size: fewer moves of a large stream.
    decoder.out.reserve(std::min({limit, enough, decoder.end * 3}));

    // A stream the game would trap on, or one cut short, gives nothing back.
    if (!decoder.run(enough)) {
        return std::nullopt;
    }

    // A read that went past the stream or the limit gives nothing back, not a part.
    if (decoder.bad) {
        return std::nullopt;
    }

    return std::move(decoder.out);
}

}  // namespace openrac::wad
