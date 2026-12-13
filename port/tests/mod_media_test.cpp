// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A mod's sound files as game/common/frontend/mod_media.cpp reads them: the WAV forms it decodes to
// 16-bit samples, and the files it refuses. The sound engine's mod_add is stubbed here, so each
// test sees the samples, frames, channels and rate the loader hands it.
//
// These pin today's behaviour before the frontend refactor (CODING_CONVENTIONS.md, 24.2). The WAV
// layout is the RIFF WAVE format's (documented); the expected samples are worked out from the
// loader's rule: a sample made a float of -1 to 1, held there, times 32767, cut toward zero.

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "check.h"
#include "game/common/frontend/mod_media.h"
#include "openrac/sound_engine.h"

namespace {

// What the stubbed engine was last given, and how many times it was called.
struct Added {
    std::vector<std::int16_t> samples;  // Every sample, channels interleaved.
    std::size_t frames = 0;             // Frames, as the loader counted them.
    int channels = 0;                   // Channels a frame.
    std::uint32_t rate = 0;             // Frames a second.
    int calls = 0;                      // Calls of openrac_sound_mod_add.
};

// Returns the engine stub's record; only the test's one thread touches it.
Added& added() {
    static Added record;

    return record;
}

// The sound number the stub gives back.
constexpr int kSoundNumber = 7;

// Appends `v` to `out` as `bytes` little-endian bytes.
void put(std::vector<std::uint8_t>& out, std::uint32_t v, int bytes) {
    // Low byte first.
    for (int n = 0; n < bytes; ++n) {
        out.push_back(static_cast<std::uint8_t>(v >> (8 * n)));
    }
}

// Appends a chunk named `id` with `body`, and the pad byte an odd size takes (RIFF, documented).
void put_chunk(
    std::vector<std::uint8_t>& out, const char* id, const std::vector<std::uint8_t>& body
) {
    out.insert(out.end(), id, id + 4);
    put(out, static_cast<std::uint32_t>(body.size()), 4);
    out.insert(out.end(), body.begin(), body.end());

    // An odd-sized chunk is followed by one pad byte.
    if (body.size() % 2 != 0) {
        out.push_back(0);
    }
}

// The 16-byte body of a format chunk.
std::vector<std::uint8_t> format_body(
    std::uint32_t format, std::uint32_t channels, std::uint32_t rate, std::uint32_t bits
) {
    std::vector<std::uint8_t> body;
    const std::uint32_t block = channels * bits / 8;

    put(body, format, 2);
    put(body, channels, 2);
    put(body, rate, 4);
    put(body, rate * block, 4);
    put(body, block, 2);
    put(body, bits, 2);

    return body;
}

// A whole RIFF WAVE file of `chunks` (already laid out as chunks).
std::vector<std::uint8_t> riff(const std::vector<std::uint8_t>& chunks) {
    std::vector<std::uint8_t> out;

    out.insert(out.end(), {'R', 'I', 'F', 'F'});
    put(out, static_cast<std::uint32_t>(chunks.size() + 4), 4);
    out.insert(out.end(), {'W', 'A', 'V', 'E'});
    out.insert(out.end(), chunks.begin(), chunks.end());

    return out;
}

// A file of the format chunk and a data chunk of `data`.
std::vector<std::uint8_t> wav(
    std::uint32_t format,
    std::uint32_t channels,
    std::uint32_t bits,
    const std::vector<std::uint8_t>& data
) {
    std::vector<std::uint8_t> chunks;

    put_chunk(chunks, "fmt ", format_body(format, channels, 22'050, bits));
    put_chunk(chunks, "data", data);
    return riff(chunks);
}

// Writes `bytes` to a temporary file named `name` and loads it; the loader's result.
int load(const std::vector<std::uint8_t>& bytes, const std::string& name) {
    const std::filesystem::path path = std::filesystem::temp_directory_path() / name;

    {
        std::ofstream out(path, std::ios::binary);

        // ofstream writes chars; the bytes cross as they are.
        out.write(
            reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())
        );
    }

    added() = {};

    const int sound = openrac::frontend::mod_sound_load(path);
    std::error_code ignored;

    std::filesystem::remove(path, ignored);

    return sound;
}

// The bytes of `values` as 16-bit little-endian samples.
std::vector<std::uint8_t> pcm16(const std::vector<std::int16_t>& values) {
    std::vector<std::uint8_t> out;

    // Each sample's two bytes, low first.
    for (const std::int16_t v : values) {
        put(out, static_cast<std::uint16_t>(v), 2);
    }

    return out;
}

// A 16-bit mono file loads with its samples kept except the scale's rounding toward zero.
void test_pcm16_mono_keeps_its_samples() {
    const int sound = load(wav(1, 1, 16, pcm16({0, 16'384, -16'384, 32'767, -32'768})), "a.wav");

    CHECK(sound == kSoundNumber);
    CHECK(added().calls == 1);
    CHECK(added().channels == 1);
    CHECK(added().rate == 22'050u);
    CHECK(added().frames == 5u);
    // 16384 / 32768 * 32767 = 16383.5, cut to 16383; full scale both ways gives +-32767.
    CHECK((added().samples == std::vector<std::int16_t>{0, 16'383, -16'383, 32'766, -32'767}));
}

// A stereo file counts frames as samples over two.
void test_pcm16_stereo_counts_frames() {
    load(wav(1, 2, 16, pcm16({100, -100, 200, -200})), "b.wav");

    CHECK(added().channels == 2);
    CHECK(added().frames == 2u);
    CHECK(added().samples.size() == 4u);
}

// An 8-bit file is unsigned about 128.
void test_pcm8_is_unsigned_about_128() {
    load(wav(1, 1, 8, {128, 0, 255, 192}), "c.wav");

    // (s - 128) / 128 * 32767, cut toward zero: 0, -32767, 32511.0..., 16383.5.
    CHECK((added().samples == std::vector<std::int16_t>{0, -32'767, 32'511, 16'383}));
}

// 24-bit and 32-bit samples keep their top bits.
void test_pcm24_and_pcm32_keep_their_top_bits() {
    load(wav(1, 1, 24, {0x00, 0x00, 0x40, 0x00, 0x00, 0xC0}), "d.wav");
    // 0x400000 and -0x400000 are a half of full scale.
    CHECK((added().samples == std::vector<std::int16_t>{16'383, -16'383}));

    std::vector<std::uint8_t> data;

    put(data, 0x40000000u, 4);
    load(wav(1, 1, 32, data), "e.wav");
    CHECK((added().samples == std::vector<std::int16_t>{16'383}));
}

// Float samples are read as they are and held to -1..1.
void test_float_samples_are_held_to_full_scale() {
    std::vector<std::uint8_t> data;

    // 0.5, 2.0 and -3.0 as IEEE singles.
    for (const float v : {0.5f, 2.0f, -3.0f}) {
        std::uint32_t bits = 0;

        std::memcpy(&bits, &v, 4);
        put(data, bits, 4);
    }

    load(wav(3, 1, 32, data), "f.wav");
    CHECK((added().samples == std::vector<std::int16_t>{16'383, 32'767, -32'767}));
}

// The extensible form takes its real format from 24 bytes into its body.
void test_extensible_form_reads_the_inner_format() {
    std::vector<std::uint8_t> body = format_body(0xFFFE, 1, 8000, 16);

    put(body, 22, 2);  // cbSize
    put(body, 16, 2);  // valid bits
    put(body, 4, 4);   // channel mask
    put(body, 1, 2);   // the sub-format's tag: PCM
    body.resize(40, 0);

    std::vector<std::uint8_t> chunks;

    put_chunk(chunks, "fmt ", body);
    put_chunk(chunks, "data", pcm16({-16'384}));
    load(riff(chunks), "g.wav");

    CHECK(added().rate == 8000u);
    CHECK((added().samples == std::vector<std::int16_t>{-16'383}));
}

// Chunks before the format and an odd-sized one with its pad byte are stepped over.
void test_other_chunks_are_skipped() {
    std::vector<std::uint8_t> chunks;

    put_chunk(chunks, "LIST", {1, 2, 3});
    put_chunk(chunks, "fmt ", format_body(1, 1, 44'100, 16));
    put_chunk(chunks, "data", pcm16({8}));
    load(riff(chunks), "h.wav");

    CHECK(added().calls == 1);
    CHECK(added().rate == 44'100u);
    CHECK((added().samples == std::vector<std::int16_t>{7}));
}

// Files the loader refuses never reach the engine.
void test_refused_files_add_nothing() {
    CHECK(load({'R', 'I', 'F', 'F'}, "i.wav") == -1);
    CHECK(load(wav(2, 1, 16, pcm16({1})), "j.wav") == -1);        // ADPCM
    CHECK(load(wav(1, 3, 16, pcm16({1, 2, 3})), "k.wav") == -1);  // three channels
    CHECK(load(wav(3, 1, 16, pcm16({1})), "l.wav") == -1);        // 16-bit float
    CHECK(load(wav(1, 1, 16, {}), "m.wav") == -1);                // no samples

    std::vector<std::uint8_t> chunks;

    put_chunk(chunks, "data", pcm16({1}));
    CHECK(load(riff(chunks), "n.wav") == -1);  // data before any format

    std::vector<std::uint8_t> cut = wav(1, 1, 16, pcm16({1, 2}));

    cut.resize(cut.size() - 1);
    CHECK(load(cut, "o.wav") == -1);  // a data chunk past the end
    CHECK(added().calls == 0);
}

// A 16-bit file whose data chunk has an odd size drops the last half sample.
void test_odd_data_size_drops_the_half_sample() {
    load(wav(1, 1, 16, {0x00, 0x40, 0x7F}), "p.wav");

    CHECK((added().samples == std::vector<std::int16_t>{16'383}));
}

}  // namespace

// The engine's add, stubbed: records what it is given.
extern "C" int openrac_sound_mod_add(
    const int16_t* samples, size_t frames, int channels, uint32_t rate
) {
    added().samples.assign(samples, samples + frames * static_cast<std::size_t>(channels));
    added().frames = frames;
    added().channels = channels;
    added().rate = rate;
    ++added().calls;

    return kSoundNumber;
}

// The engine's other mod calls, stubbed: mod_media.cpp calls them and this test does not.
extern "C" uint32_t
openrac_sound_mod_play(int /*sound*/, float /*volume*/, float /*pitch*/, int /*loop*/) {
    return 0;
}

// Stub, as above.
extern "C" int openrac_sound_mod_set(uint32_t /*voice*/, float /*volume*/, float /*pitch*/) {
    return 0;
}

// Stub, as above.
extern "C" void openrac_sound_mod_stop(uint32_t /*voice*/) {}

// Runs the tests in the order they are written.
int main() {
    test_pcm16_mono_keeps_its_samples();
    test_pcm16_stereo_counts_frames();
    test_pcm8_is_unsigned_about_128();
    test_pcm24_and_pcm32_keep_their_top_bits();
    test_float_samples_are_held_to_full_scale();
    test_extensible_form_reads_the_inner_format();
    test_other_chunks_are_skipped();
    test_refused_files_add_nothing();
    test_odd_data_size_drops_the_half_sample();

    return openrac::test::result();
}
