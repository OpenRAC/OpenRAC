// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// WAV files made here: what a pack may replace a sound with, and what is refused.

#include "assets/sound/wav.h"

#include <cstdint>
#include <vector>

#include "tests/check.h"

using namespace openrac::assets;

namespace {

// Appends `x` as four little-endian bytes.
void put32(std::vector<u8>& v, u32 x) {
    // The lowest byte first, as RIFF stores it (documented).
    for (int i = 0; i < 4; ++i) {
        v.push_back(static_cast<u8>(x >> (8 * i)));
    }
}

// Appends `x` as two little-endian bytes.
void put16(std::vector<u8>& v, u16 x) {
    v.push_back(static_cast<u8>(x));
    v.push_back(static_cast<u8>(x >> 8));
}

// Appends the four-character chunk id `text`.
void tag(std::vector<u8>& v, const char* text) {
    v.insert(v.end(), text, text + 4);
}

// The header fields of a WAV file the tests write.
struct WavFields {
    u16 channels = 1;    // Channels in each frame.
    u32 rate = 44100;    // Frames a second.
    u16 bits = 16;       // Bits in each sample.
    u16 format = 1;      // The format code; 1 is PCM.
    bool extra = false;  // True for an odd-sized chunk before the format chunk.
};

// Returns a WAV file of `samples` with the header fields `f`. The RIFF size is left 0.
std::vector<u8> make_wav(const WavFields& f, const std::vector<s16>& samples) {
    const u16 channels = f.channels;
    const u32 rate = f.rate;
    const u16 bits = f.bits;
    const u16 format = f.format;
    const bool extra = f.extra;
    std::vector<u8> v;

    tag(v, "RIFF");
    put32(v, 0);
    tag(v, "WAVE");

    // Another chunk first, of odd size: its padding byte must be stepped over.
    if (extra) {
        tag(v, "LIST");
        put32(v, 3);
        v.insert(v.end(), {1, 2, 3, 0});
    }

    tag(v, "fmt ");
    put32(v, 16);
    put16(v, format);
    put16(v, channels);
    put32(v, rate);
    put32(v, rate * channels * bits / 8);
    put16(v, static_cast<u16>(channels * bits / 8));
    put16(v, bits);
    tag(v, "data");
    put32(v, static_cast<u32>(samples.size() * 2));

    // Little-endian, whatever the computer.
    for (const s16 s : samples) {
        put16(v, static_cast<u16>(s));
    }

    return v;
}

// Returns whether parse_wav refuses `file` with an AssetError.
bool refused(const std::vector<u8>& file) {
    // Only an AssetError counts as a refusal.
    try {
        (void)parse_wav(file);
        return false;
    } catch (const AssetError&) {
        return true;
    }
}

}  // namespace

// Checks parsing, the format alone, a cut file, the refusals and the mono conversion.
int main() {
    const std::vector<s16> samples{100, -200, 300, -400};
    const WavAudio stereo = parse_wav(make_wav({.channels = 2, .rate = 44100}, samples));

    CHECK(stereo.channels == 2);
    CHECK(stereo.sample_rate == 44100);
    CHECK(stereo.frames() == 2);
    CHECK(stereo.samples == samples);
    CHECK(parse_wav(make_wav({.channels = 1, .rate = 8000, .extra = true}, samples)).frames() == 4);

    // The format from a file's start alone: the data may be somewhere past what was read.
    const std::vector<u8> file = make_wav({.channels = 1, .rate = 22050}, samples);
    const WavFormat format = parse_wav_format(ByteView(file.data(), 44));

    CHECK(format.channels == 1);
    CHECK(format.sample_rate == 22050);
    CHECK(format.data_offset == 44);
    CHECK(format.data_bytes == 8);

    // A header that says more than the file has is cut to the file.
    std::vector<u8> cut = file;

    cut.resize(cut.size() - 4);
    CHECK(parse_wav(cut).frames() == 2);

    CHECK(refused({}));
    CHECK(refused({'R', 'I', 'F', 'F', 0, 0, 0, 0, 'A', 'V', 'I', ' '}));
    CHECK(refused(make_wav({.channels = 1, .rate = 44100, .bits = 8}, samples)));
    CHECK(refused(make_wav({.channels = 1, .rate = 44100, .format = 3}, samples)));
    CHECK(refused(make_wav({.channels = 3, .rate = 44100}, samples)));
    CHECK(refused(make_wav({.channels = 1, .rate = 100}, samples)));
    CHECK(!refused(make_wav({.channels = 1, .rate = 1030}, samples)));  // the disc's slowest effect
    CHECK(refused(make_wav({.channels = 1, .rate = 44100}, {})));

    // Mono: stereo's channels averaged, at the rate asked for.
    const std::vector<s16> mono = wav_to_mono(stereo, 44100);

    CHECK((mono == std::vector<s16>{-50, -50}));
    WavAudio ramp;

    ramp.channels = 1;
    ramp.sample_rate = 24000;
    ramp.samples = {0, 100, 200, 300};
    const std::vector<s16> doubled = wav_to_mono(ramp, 48000);

    CHECK(doubled.size() == 8);
    CHECK(doubled[0] == 0);
    CHECK(doubled[1] == 50);
    CHECK(doubled[2] == 100);
    CHECK(doubled[6] == 300);
    ramp.sample_rate = 96000;
    CHECK((wav_to_mono(ramp, 48000) == std::vector<s16>{0, 200}));

    return openrac::test::result();
}
