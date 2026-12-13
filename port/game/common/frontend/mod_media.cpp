// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// mod_media.h: the mods' sound files decoded. A WAV is read here (its RIFF chunks: "fmt " and
// "data"); an Ogg Vorbis through stb_vorbis, which the port already fetches with stb_image
// (viewer/third_party.c compiles it). Both become 16-bit samples for the sound engine.

#include "mod_media.h"

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "openrac/sound_engine.h"

// stb_vorbis's declarations only: its code is compiled in viewer/third_party.c.
// NOLINTNEXTLINE(readability-identifier-naming): stb_vorbis's own switch, spelled as it reads it
#define STB_VORBIS_HEADER_ONLY
// NOLINTNEXTLINE(bugprone-suspicious-include): stb_vorbis ships as one .c file, read as a header
#include <stb_vorbis.c>

namespace openrac::frontend {

namespace {

// The little-endian number of `bytes` bytes (at most 4) at `p`.
std::uint32_t le(const std::uint8_t* p, int bytes) {
    std::uint32_t v = 0;

    // From the last byte, the most significant, down to the first.
    for (int i = bytes - 1; i >= 0; --i) {
        v = v << 8 | p[i];
    }

    return v;
}

// The format chunk's fields that decide how the samples are read.
struct WavFormat {
    std::uint32_t format = 0;  // The format tag: 1 PCM, 3 float (the extensible form's inner tag).
    std::uint32_t bits = 0;    // Bits a sample.
    int channels = 0;          // Channels a frame.
    std::uint32_t rate = 0;    // Frames a second.
};

// Reads a format chunk of `size` bytes at `chunk` (its id first) into `format`.
void read_format(const std::uint8_t* chunk, std::size_t size, WavFormat& format) {
    format.format = le(chunk + 8, 2);
    format.channels = static_cast<int>(le(chunk + 10, 2));
    format.rate = le(chunk + 12, 4);
    format.bits = le(chunk + 22, 2);

    // The extensible form keeps the real format tag at 24 of its body.
    if (format.format == 0xFFFE && size >= 26) {
        format.format = le(chunk + 32, 2);
    }
}

// Returns `v` held to -1..1; a NaN stays as it is.
float held_to_full_scale(float v) {
    // Past full scale upward.
    if (v > 1.0f) {
        return 1.0f;
    }

    // Past full scale downward.
    if (v < -1.0f) {
        return -1.0f;
    }

    return v;
}

// Returns one sample of `width` bytes at `s` as a float of -1 to 1 (or past it, for float data).
float sample_value(const std::uint8_t* s, bool flt, std::uint32_t bits, std::size_t width) {
    float v = 0.0f;

    // Float samples are read as they are; 8-bit ones are unsigned about 128.
    if (flt) {
        std::memcpy(&v, s, 4);
    } else if (bits == 8) {
        v = (static_cast<float>(s[0]) - 128.0f) / 128.0f;
    } else {
        // Signed samples shifted to the top of 32 bits, then scaled by 2^31 to -1..1.
        const auto raw = static_cast<std::int32_t>(le(s, static_cast<int>(width)) << (32 - bits));

        v = static_cast<float>(raw) / 2147483648.0f;
    }

    return v;
}

// Decodes a data chunk of `size` bytes at `chunk` (its id first) into `out`, in `format`. False for
// a format, channel count or rate this does not read, or no samples.
bool read_samples(
    const std::uint8_t* chunk,
    std::size_t size,
    const WavFormat& format,
    std::vector<std::int16_t>& out
) {
    // The samples, in the format the format chunk before them gave.
    const std::uint32_t bits = format.bits;
    const int channels = format.channels;
    const std::uint32_t rate = format.rate;
    const bool pcm = format.format == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32);
    const bool flt = format.format == 3 && bits == 32;

    // A format, channel count or rate this does not read.
    if ((!pcm && !flt) || channels < 1 || channels > 2 || rate == 0) {
        return false;
    }

    const std::size_t width = bits / 8;
    const std::size_t count = size / width;

    out.resize(count);

    // Each sample, `width` bytes, to a float of -1 to 1 and then to 16 bits.
    for (std::size_t i = 0; i < count; ++i) {
        // Held to -1..1, then scaled to 16 bits.
        const float v = held_to_full_scale(sample_value(chunk + 8 + i * width, flt, bits, width));

        out[i] = static_cast<std::int16_t>(v * 32767.0f);
    }

    return !out.empty();
}

// A WAV file's samples as 16-bit: its format chunk's PCM (1) or float (3) or the extensible form
// (0xFFFE) of either, 1 or 2 channels.
bool decode_wav(
    const std::vector<std::uint8_t>& b,
    std::vector<std::int16_t>& out,
    int& channels,
    std::uint32_t& rate
) {
    // A RIFF header: "RIFF", the size, "WAVE" (12 bytes; documented: the RIFF WAVE format).
    if (b.size() < 12 || std::memcmp(b.data(), "RIFF", 4) != 0
        || std::memcmp(b.data() + 8, "WAVE", 4) != 0) {
        return false;
    }

    WavFormat format;

    format.rate = rate;
    channels = 0;

    // Each chunk is an id and a size (8 bytes) and its body; it ends at the data chunk or the end.
    for (std::size_t at = 12; at + 8 <= b.size();) {
        const std::uint8_t* chunk = b.data() + at;
        const std::size_t size = le(chunk + 4, 4);
        const std::size_t body = at + 8;

        // A chunk that says it runs past the file's end: not a file this reads.
        if (size > b.size() - body) {
            return false;
        }

        // The format chunk: the format tag at 0, channels at 2, rate at 4, bits at 14 of its body.
        if (std::memcmp(chunk, "fmt ", 4) == 0 && size >= 16) {
            read_format(chunk, size, format);
            channels = format.channels;
            rate = format.rate;
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            // The data chunk ends the walk, whether its samples read or not.
            return read_samples(chunk, size, format, out);
        }

        // A chunk of odd size is followed by a pad byte (documented: the RIFF format).
        at = body + size + (size & 1);
    }

    return false;
}

}  // namespace

int mod_sound_load(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};

    // A file that cannot be read whole has no sound.
    if (!in.good() && !in.eof()) {
        return -1;
    }

    std::vector<std::int16_t> samples;
    int channels = 0;
    std::uint32_t rate = 0;

    // An .ogg goes through stb_vorbis; anything else is read as a WAV.
    if (file.extension() == ".ogg") {
        short* decoded = nullptr;
        int r = 0;

        const int frames = stb_vorbis_decode_memory(
            bytes.data(), static_cast<int>(bytes.size()), &channels, &r, &decoded
        );
        // stb_vorbis's buffer, malloc'd: given back as it goes.
        const std::unique_ptr<short, decltype(&std::free)> owned(decoded, &std::free);

        // Nothing decoded, or a channel count the engine does not mix.
        if (frames <= 0 || decoded == nullptr || channels < 1 || channels > 2) {
            return -1;
        }

        samples.assign(decoded, decoded + static_cast<std::size_t>(frames) * channels);
        rate = static_cast<std::uint32_t>(r);
    } else if (!decode_wav(bytes, samples, channels, rate)) {
        return -1;
    }

    return openrac_sound_mod_add(
        samples.data(), samples.size() / static_cast<std::size_t>(channels), channels, rate
    );
}

std::uint32_t mod_sound_play(int sound, float volume, float pitch, bool loop) {
    // The C contract's loop flag is an int.
    return openrac_sound_mod_play(sound, volume, pitch, loop ? 1 : 0);
}

int mod_sound_set(std::uint32_t voice, float volume, float pitch) {
    return openrac_sound_mod_set(voice, volume, pitch);
}

void mod_sound_stop(std::uint32_t voice) {
    openrac_sound_mod_stop(voice);
}

}  // namespace openrac::frontend
