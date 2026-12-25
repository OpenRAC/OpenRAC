// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The VAG streams of the game's sound engine (port/game/common/lib/sound_engine.cpp) on a disc made
// here (one file and its sector map, as the extractor writes them): the time a stream has left,
// from the frame it starts on, which RAC1's music crossfade measures its fade against
// (games/rac1/decomp/src/game/audio/music.c, music_Update). And what the game reads back while the output
// mixes ahead of its device: the sound as it is heard.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "assets/bytes.h"
#include "audio/sound_replacements.h"
#include "openrac/sound_engine.h"
#include "tests/check.h"

// The host's C the engine reads: the disc's file list, the mods folder and its generation, set
// by the test as it goes.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables,readability-identifier-naming)
extern "C" const char* openrac_game_disc_files;
extern "C" const char* openrac_game_mods_dir;
extern "C" unsigned openrac_game_mods_generation;
const char* openrac_game_disc_files = nullptr;
const char* openrac_game_mods_dir = nullptr;
unsigned openrac_game_mods_generation = 0;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables,readability-identifier-naming)

namespace {

// The streams' sample rate in Hz, and their length in ms (28 samples a frame).
constexpr std::uint32_t kRate = 48000;
constexpr std::uint32_t kFrames = 2000;  // 16-byte ADPCM frames: 56,000 samples, 1,166 ms
constexpr std::int32_t kWholeMs = static_cast<std::int32_t>(kFrames * 28ull * 1000 / kRate);

// Writes `x` big-endian at `at` of `v`, as VAG headers keep their fields.
void put_be32(std::vector<std::uint8_t>& v, std::size_t at, std::uint32_t x) {
    // The four bytes, most significant first.
    for (int i = 0; i < 4; ++i) {
        v[at + i] = static_cast<std::uint8_t>(x >> (24 - 8 * i));
    }
}

// A VAG header at `sector` announcing kFrames frames, with `body_frames` of them written (silence).
void put_vag(std::vector<std::uint8_t>& disc, std::uint32_t sector, std::uint32_t body_frames) {
    const std::size_t at = static_cast<std::size_t>(sector) * 2048;

    disc.resize(std::max(disc.size(), at + 0x30 + static_cast<std::size_t>(body_frames) * 16), 0);
    disc[at] = 'V';
    disc[at + 1] = 'A';
    disc[at + 2] = 'G';
    disc[at + 3] = 'p';
    put_be32(disc, at + 4, 0x20);
    put_be32(disc, at + 12, kFrames * 16);
    put_be32(disc, at + 16, kRate);
}

// The output's frames not heard yet (openrac_sound_set_unheard).
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the hook has no context.
std::size_t g_unheard = 0;

// Stands in for the output's unheard count: returns the frames the test set in g_unheard.
std::size_t test_unheard(void*) {
    return g_unheard;
}

// Mixes `ms` milliseconds of stereo output, as the device would ask for it.
void render_ms(int ms) {
    std::vector<std::int16_t> out(static_cast<std::size_t>(kRate / 1000 * ms) * 2);

    openrac_sound_render(out.data(), out.size() / 2);
}

// A bank of one sound with one grain of `grain_type` (24: a stop grain), its 32 bytes of data, and
// the sample chunk `samples` (ADPCM frames).
std::vector<std::uint8_t> make_test_bank(
    std::uint32_t grain_type = 24,
    const std::vector<std::uint8_t>& grain_data = std::vector<std::uint8_t>(32),
    const std::vector<std::uint8_t>& samples = std::vector<std::uint8_t>(16)
) {
    openrac::assets::ByteWriter block;

    block.put_bytes(std::vector<std::uint8_t>{'S', 'B', 'l', 'k'});
    block.put<std::uint32_t>(1);
    block.put_at<std::int16_t>(0x16, 1);
    block.put_at<std::int16_t>(0x18, 1);
    block.put_at<std::int16_t>(0x1a, 1);
    block.put_at<std::uint32_t>(0x1c, 0x3c);
    block.put_at<std::uint32_t>(0x20, 0x48);
    block.resize(0x3c);
    block.put<std::uint8_t>(127);
    block.put<std::uint8_t>(0);
    block.put<std::int16_t>(0);
    block.put<std::uint8_t>(1);
    block.put<std::int8_t>(0);
    block.put<std::uint16_t>(0);
    block.put<std::uint32_t>(0);
    block.put<std::uint32_t>(grain_type);
    block.put<std::int32_t>(0);
    block.put_bytes(grain_data);

    openrac::assets::ByteWriter file;
    const auto block_size = static_cast<std::uint32_t>(block.size());
    const auto samples_size = static_cast<std::uint32_t>(samples.size());

    // The bank file's header: chunk count, then each chunk's offset and size.
    for (const std::uint32_t word : {3u, 2u, 0x18u, block_size, 0x18u + block_size, samples_size}) {
        file.put(word);
    }

    file.put_bytes(block.bytes());
    file.put_bytes(samples);

    return file.bytes();
}

// A bank whose one sound is a loud tone flagged for the reverb (a tone grain, type 1).
std::vector<std::uint8_t> make_reverb_test_bank() {
    constexpr std::uint32_t kToneGrain = 1;
    constexpr std::size_t kToneFrames = 200;  // 5,600 samples, about 117 ms
    std::vector<std::uint8_t> tone(32);

    tone[1] = 127;                              // volume
    tone[2] = static_cast<std::uint8_t>(-60);   // a sample at the console's rate
    tone[7] = 127;                              // the highest note it maps
    tone[10] = 0x0f;                            // ADSR 1: fastest attack, full sustain
    tone[13] = 0x1f;                            // ADSR 2: a long sustain
    tone[14] = openrac::assets::kToneToReverb;  // flags
    std::vector<std::uint8_t> samples(kToneFrames * 16, 0x4c);

    // Each frame: shift 0 and filter 0, no flags; the last one ends the sample.
    for (std::size_t f = 0; f < kToneFrames; ++f) {
        samples[f * 16] = 0;
        samples[f * 16 + 1] = f + 1 == kToneFrames ? 1 : 0;
    }

    return make_test_bank(kToneGrain, tone, samples);
}

// The sum of the absolute samples of `ms` milliseconds of output.
std::uint64_t render_energy_ms(int ms) {
    std::vector<std::int16_t> out(static_cast<std::size_t>(kRate / 1000 * ms) * 2);

    openrac_sound_render(out.data(), out.size() / 2);
    std::uint64_t sum = 0;

    // Every sample of both channels counts.
    for (const std::int16_t s : out) {
        sum += static_cast<std::uint64_t>(std::abs(static_cast<int>(s)));
    }

    return sum;
}

// snd_SetReverbEx as the game's batch carries it (core, type, depth, delay, feedback).
void send_reverb(std::int32_t type, std::int32_t depth) {
    const std::int32_t words[5] = {2, type, depth, 0, 0};  // core 2: both cores

    openrac_sound_command(OPENRAC_SND_SET_REVERB_EX, words, sizeof words);
}

// The disc's sectors, its first run in disc.bin and the rest in later.bin.
constexpr std::size_t kSectors = 320;

// The first sector of the loud stream a mods folder's WAV file replaces.
constexpr std::uint32_t kLoudSector = 300;

// Writes `bytes` to the file at `path`, as a binary file; returns false when it cannot be opened.
bool write_file(const std::filesystem::path& path, std::span<const std::uint8_t> bytes) {
    std::ofstream out(path, std::ios::binary);

    // Without the file nothing is written; the caller's CHECK reports it.
    if (!out.is_open()) {
        return false;
    }

    out.write(
        reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())
    );

    return true;
}

// Writes the disc of `disc` into `folder` as the extractor leaves it: the sector map and the
// first `first_run` sectors in disc.bin; returns false when disc.bin cannot be written.
bool write_disc(
    const std::vector<std::uint8_t>& disc,
    const std::filesystem::path& folder,
    std::size_t first_run
) {
    std::ofstream(folder / "sectors.tsv") << std::format(
        "# openrac sector map 1: first sector, sectors, bytes, file\n0\t{}\t{}\tdisc.bin\n"
        "{}\t{}\t{}\tlater.bin\n",
        first_run,
        disc.size(),
        first_run,
        kSectors - first_run,
        (kSectors - first_run) * 2048
    );
    const bool written = write_file(folder / "disc.bin", disc);

    CHECK(written);

    return written;
}

// Waits up to 5 s for stream `h`, read on its own thread, to fill its buffer.
void wait_for_buffer(std::uint32_t h) {
    // The stream reads on its own thread: wait up to 5 s for its buffer to fill.
    for (int i = 0; i < 500 && !openrac_stream_buffered(h); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

// Checks that a stream read on its own thread answers the whole track the frame it starts, and
// that the game's crossfade from that answer is at half an eighth in.
void test_a_threaded_stream_answers_the_whole_track() {
    // Read on its own thread, as in play: the answer the frame it starts is the whole track,
    // decoded or not (it was a made-up minute while the decode ran).
    openrac_stream_read_at_once(0);
    const std::uint32_t h = openrac_stream_play(4, 0x400, 1, 0, 0x20);

    CHECK(h != 0);
    const std::int32_t first = openrac_stream_remaining_ms(h);

    CHECK(first == kWholeMs);
    wait_for_buffer(h);
    CHECK(openrac_stream_buffered(h));
    CHECK(openrac_stream_remaining_ms(h) == first);

    // The game's crossfade (music_Update, case 2): the old music at vol * (interval - played) /
    // interval, interval a quarter of the first answer. An eighth in, it is at half, not cut.
    const std::int32_t interval = first / 4;

    render_ms(first / 8);
    const std::int32_t now = openrac_stream_remaining_ms(h);

    CHECK(now <= first - first / 8 + 1 && now >= first - first / 8 - 1);
    const std::int32_t fade = 0x400 * (interval - (first - now)) / interval;

    CHECK(fade > 0x400 / 2 - 0x20 && fade < 0x400 / 2 + 0x20);
    openrac_stream_stop(h);
    CHECK(!openrac_stream_live(h));
}

// Checks that a stream whose body is not on the image still answers the header's length, and that
// a snapshot brings back a bank unloaded after it; returns the bank.
std::uint32_t test_a_broken_stream_and_a_snapshot() {
    // Not decoded (here never: its body is not on the image): still the header's length.
    openrac_stream_read_at_once(1);
    const std::uint32_t broken = openrac_stream_play(200, 0x400, 1, 0, 0x20);

    CHECK(openrac_stream_remaining_ms(broken) == kWholeMs);
    openrac_stream_stop(0);

    std::vector<std::uint8_t> audio_snapshot(openrac_sound_snapshot_size());
    const auto bank_file = make_test_bank();
    const std::uint32_t bank = openrac_sound_load_bank(bank_file.data(), bank_file.size());

    CHECK(bank != 0);
    const std::uint32_t sound = openrac_sound_play(bank, 0, 0x400, -1, 0, 0);

    CHECK(sound != 0);
    CHECK(openrac_sound_snapshot_save(audio_snapshot.data(), audio_snapshot.size()) == 0);
    openrac_sound_unload_bank(bank);
    CHECK(openrac_sound_snapshot_load(audio_snapshot.data(), audio_snapshot.size()) == 0);
    CHECK(openrac_sound_play(bank, 0, 0x400, -1, 0, 0) != 0);
    CHECK(!openrac_stream_live(broken));

    return bank;
}

// Puts a loud stream at kLoudSector of `disc` and writes the sectors past `first_run` to
// later.bin in `folder`.
void write_loud_stream(
    std::vector<std::uint8_t>& disc, const std::filesystem::path& folder, std::size_t first_run
) {
    put_vag(disc, kLoudSector, kFrames);
    const std::size_t body = static_cast<std::size_t>(kLoudSector) * 2048 + 0x30;

    disc.resize(body + static_cast<std::size_t>(kFrames) * 16, 0);

    // Loud frames: shift 0, filter 0, the nibbles alternating.
    for (std::size_t f = 0; f < kFrames; ++f) {
        // Each frame's 14 data bytes; bytes 0 and 1 stay shift, filter and flags 0.
        for (std::size_t i = 2; i < 16; ++i) {
            disc[body + f * 16 + i] = 0x4c;
        }
    }

    // The sectors past the first run, whole.
    std::vector<std::uint8_t> later(disc.begin() + first_run * 2048, disc.end());

    later.resize((kSectors - first_run) * 2048, 0);
    const bool written = write_file(folder / "later.bin", later);

    // Without the second file the test goes on; the CHECK reports it.
    CHECK(written);
}

// Points the engine at the mods folder `folder` and tells it the folder changed.
void use_mods(const std::string& folder) {
    openrac_game_mods_dir = folder.c_str();
    ++openrac_game_mods_generation;
}

// Mixes a block of output, stops stream `playing`, and returns the block's loudest sample.
int peak(std::uint32_t playing) {
    std::vector<std::int16_t> out(2000);

    openrac_sound_render(out.data(), out.size() / 2);
    int most = 0;

    // The loudest sample of the block.
    for (const std::int16_t sample : out) {
        most = std::max(most, std::abs(static_cast<int>(sample)));
    }

    openrac_stream_stop(playing);

    return most;
}

// Appends `x` to `wav` as four bytes, least significant first, as WAV keeps them.
void put32(std::string& wav, std::uint32_t x) {
    // The four bytes, least significant first, as WAV keeps them.
    for (int i = 0; i < 4; ++i) {
        wav.push_back(static_cast<char>(x >> (8 * i)));
    }
}

// Appends `x` to `wav` as two bytes, least significant first.
void put16(std::string& wav, std::uint16_t x) {
    wav.push_back(static_cast<char>(x));
    wav.push_back(static_cast<char>(x >> 8));
}

// Returns a WAV file of one second of a constant stereo pair: left 8000, right -16000.
std::string make_stereo_wav() {
    std::string wav = "RIFF    WAVEfmt ";

    put32(wav, 16);
    put16(wav, 1);
    put16(wav, 2);
    put32(wav, 48000);
    put32(wav, 192000);
    put16(wav, 4);
    put16(wav, 16);
    wav += "data";
    put32(wav, 48000 * 4);

    // One second of a constant stereo pair: left 8000, right -16000.
    for (int i = 0; i < 48000; ++i) {
        put16(wav, static_cast<std::uint16_t>(8000));
        put16(wav, static_cast<std::uint16_t>(-16000));
    }

    return wav;
}

// Checks that a mod's scene ducks the group's streams (openrac_sound_set_stream_gain): eased, not
// cut, then held; another group is not touched; given back the same way.
void check_the_stream_gain() {
    std::vector<std::int16_t> sides(200);
    const std::uint32_t ducked = openrac_stream_play(kLoudSector, 0x400, 1, 0, 0x20);

    openrac_sound_set_stream_gain(1, 0.5f);
    openrac_sound_set_stream_gain(1, 0.5f);
    openrac_sound_set_stream_gain(-1, 0.0f);
    openrac_sound_set_stream_gain(99, 0.0f);
    std::vector<std::int16_t> ease(static_cast<std::size_t>(2) * 1200);

    openrac_sound_render(ease.data(), ease.size() / 2);
    CHECK(ease[0] == 8000);  // the first frame as it was
    CHECK(
        ease[std::size_t{2} * 1199] < 8000 && ease[std::size_t{2} * 1199] > 4000
    );  // a quarter of the way down
    std::vector<std::int16_t> rest(static_cast<std::size_t>(2) * 4800);

    openrac_sound_render(rest.data(), rest.size() / 2);
    openrac_sound_render(sides.data(), sides.size() / 2);
    CHECK(sides[100] == 4000);
    CHECK(sides[101] == -8000);
    openrac_sound_set_stream_gain(1, 1.0f);
    openrac_sound_render(rest.data(), rest.size() / 2);
    openrac_sound_render(sides.data(), sides.size() / 2);
    CHECK(sides[100] == 8000);
    openrac_stream_stop(ducked);
}

// Checks that the stereo WAV file in the mods folder plays in place of the stream, its own length
// and each side its own, also read on its own thread.
void check_the_stereo_file() {
    const std::uint32_t replaced = openrac_stream_play(kLoudSector, 0x400, 1, 0, 0x20);

    CHECK(openrac_stream_remaining_ms(replaced) == 1000);
    std::vector<std::int16_t> sides(200);

    openrac_sound_render(sides.data(), sides.size() / 2);
    CHECK(sides[100] == 8000);
    CHECK(sides[101] == -16000);
    openrac_stream_stop(replaced);

    check_the_stream_gain();

    // Read on its own thread as in play: the header's length, then the file's sound.
    openrac_stream_read_at_once(0);
    const std::uint32_t threaded = openrac_stream_play(kLoudSector, 0x400, 1, 0, 0x20);

    CHECK(openrac_stream_remaining_ms(threaded) == 1000);
    wait_for_buffer(threaded);
    CHECK(openrac_stream_buffered(threaded));
    openrac_stream_stop(threaded);
    openrac_stream_read_at_once(1);
}

// Checks that the WAV file `wav` at `file`, with a long chunk before its sound, still plays, and
// that its length is known before it is read; `folder` is the mods folder.
void check_a_long_head(
    std::string wav, const std::filesystem::path& file, const std::string& folder
) {
    // A long chunk before its sound, as an editor's notes can be: played all the same.
    wav.insert(
        12, std::string("LIST\x70\x11\x01", 7) + std::string(1, '\0') + std::string(70000, '\0')
    );
    std::ofstream(file, std::ios::binary) << wav;
    use_mods(folder);
    const std::uint32_t long_head = openrac_stream_play(kLoudSector, 0x400, 1, 0, 0x20);
    std::vector<std::int16_t> sides(200);

    openrac_sound_render(sides.data(), sides.size() / 2);
    CHECK(sides[100] == 8000);
    openrac_stream_stop(long_head);

    // Its length is known before it is read: the game's fades go by the first answer.
    openrac_stream_read_at_once(0);
    const std::uint32_t long_read = openrac_stream_play(kLoudSector, 0x400, 1, 0, 0x20);

    CHECK(openrac_stream_remaining_ms(long_read) == 1000);
    wait_for_buffer(long_read);
    openrac_stream_stop(long_read);
    openrac_stream_read_at_once(1);
}

// Checks a pack's WAV file in place of a stream, from a mods folder next to the disc at `path`:
// found by the stream's first sector, whatever the sector's number is.
void test_a_wav_file_replaces_a_stream(
    std::vector<std::uint8_t>& disc,
    const std::filesystem::path& folder,
    const std::filesystem::path& path,
    std::size_t first_run
) {
    write_loud_stream(disc, folder, first_run);

    // As extractor/audio.py works it out, from the stream's own bytes.
    const std::string key = std::format(
        "{:016x}",
        openrac::audio::stream_key(
            std::span<const std::uint8_t>(disc).subspan(
                static_cast<std::size_t>(kLoudSector) * 2048
            )
        )
    );
    const std::filesystem::path mods = path.string() + ".mods";

    std::filesystem::create_directories(mods / "audio");
    const std::string mods_folder = mods.string();
    const std::filesystem::path file = mods / "audio" / (key + ".wav");

    openrac_stream_read_at_once(1);

    // Without a file it plays as it did.
    use_mods(mods_folder);
    const std::uint32_t plain = openrac_stream_play(kLoudSector, 0x400, 1, 0, 0x20);
    const std::int32_t plain_ms = openrac_stream_remaining_ms(plain);
    const int plain_peak = peak(plain);

    CHECK(plain_peak > 1000);

    // A stereo file in its place: its own length, and each side its own.
    const std::string wav = make_stereo_wav();

    std::ofstream(file, std::ios::binary) << wav;
    use_mods(mods_folder);
    check_the_stereo_file();
    check_a_long_head(wav, file, mods_folder);

    // A file that is no sound: the stream stays its own, at its own length.
    std::ofstream(file, std::ios::binary) << "not a wav";
    use_mods(mods_folder);
    const std::uint32_t kept_own = openrac_stream_play(kLoudSector, 0x400, 1, 0, 0x20);

    CHECK(openrac_stream_remaining_ms(kept_own) == plain_ms);
    CHECK(peak(kept_own) == plain_peak);

    // No folder any more: as it was.
    openrac_game_mods_dir = nullptr;
    ++openrac_game_mods_generation;
    std::error_code ignored_folder;

    std::filesystem::remove_all(mods, ignored_folder);
}

// Checks that sounds mixed ahead play on for the game until their frames are heard, with `bank`
// the test bank, and that one the game stops ends at once.
void test_sounds_mixed_ahead(std::uint32_t bank) {
    // The test bank's sound ends by itself within half a second.
    openrac_sound_stop_all();
    const std::uint32_t heard_at_once = openrac_sound_play(bank, 0, 0x400, -1, 0, 0);

    CHECK(heard_at_once != 0);
    render_ms(500);
    CHECK(!openrac_sound_playing(heard_at_once));

    // Mixed ahead: a sound that ended in frames not heard yet still plays for the game, and still
    // takes its parameters, until those frames are heard.
    openrac_sound_set_unheard(&test_unheard, nullptr);
    const std::uint32_t ahead = openrac_sound_play(bank, 0, 0x400, -1, 0, 0);

    CHECK(ahead != 0);
    g_unheard = kRate;  // a second: everything rendered below
    render_ms(500);
    CHECK(openrac_sound_playing(ahead));
    CHECK(openrac_sound_set_params(ahead, 1, 0x200, 0, 0, 0) == ahead);
    g_unheard = 0;
    CHECK(!openrac_sound_playing(ahead));
    CHECK(openrac_sound_set_params(ahead, 1, 0x200, 0, 0, 0) == 0);

    // A sound the game stops ends for it at once, heard or not.
    const std::uint32_t stopped = openrac_sound_play(bank, 0, 0x400, -1, 0, 0);

    g_unheard = kRate;
    render_ms(500);
    CHECK(openrac_sound_playing(stopped));
    openrac_sound_stop(stopped);
    CHECK(!openrac_sound_playing(stopped));
}

// Checks that a stream's time left counts the frames not heard yet, and that a stream ended in
// such frames stays live until they are heard.
void test_a_streams_time_left_counts_unheard_frames() {
    // A stream's time left counts the frames it moved on in that are not heard yet: here all of
    // them, so it is the whole track still; and once they are heard, what is left after them.
    openrac_stream_read_at_once(1);
    const std::uint32_t music = openrac_stream_play(4, 0x400, 1, 0, 0x20);

    CHECK(openrac_stream_buffered(music));
    g_unheard = kRate;
    render_ms(200);
    CHECK(openrac_stream_remaining_ms(music) == kWholeMs);
    g_unheard = 0;
    const std::int32_t heard = openrac_stream_remaining_ms(music);

    CHECK(heard <= kWholeMs - 199 && heard >= kWholeMs - 201);
    // Ended in frames not heard yet: still live, with what is left of them.
    g_unheard = kRate;
    render_ms(kWholeMs);
    CHECK(openrac_stream_live(music));
    CHECK(openrac_stream_remaining_ms(music) > 0);
    g_unheard = 0;
    CHECK(!openrac_stream_live(music));
    openrac_sound_set_unheard(nullptr, nullptr);
}

// Checks that a stream counts the track it plays and those queued after it, as Up Your Arsenal's
// multiplayer music asks before it queues another song, and none once it has ended.
void test_a_stream_counts_its_tracks() {
    openrac_stream_read_at_once(1);
    // Two mono files played as stereo are one track.
    const std::uint32_t music = openrac_stream_play_stereo(4, 4, 0x400, 1, 0, 0);

    CHECK(openrac_stream_track_count(music) == 1);
    openrac_stream_play_stereo(4, 4, 0x400, 1, music, 8);
    CHECK(openrac_stream_track_count(music) == 2);
    // The first track has played: the queued one plays under the same handle.
    render_ms(kWholeMs + 10);
    CHECK(openrac_stream_track_count(music) == 1);
    render_ms(kWholeMs);
    CHECK(openrac_stream_track_count(music) == 0);
}

// Checks that pausing a group pauses its streams, as Going Commando's pause menu pauses its
// dialogue (group 2), and that continuing the group leaves a stream paused by its handle paused.
void test_a_group_pause_holds_its_streams() {
    // The voice group (2) and the music group (1), the groups Going Commando gives them.
    constexpr std::int32_t kVoice = 2;
    constexpr std::int32_t kMusic = 1;

    openrac_stream_read_at_once(1);
    const std::uint32_t voice = openrac_stream_play(4, 0x400, kVoice, 0, 0x20);
    const std::uint32_t music = openrac_stream_play(4, 0x400, kMusic, 0, 0x20);

    CHECK(openrac_stream_buffered(voice) && openrac_stream_buffered(music));
    // While its group is paused, the voice does not move on; the music does.
    openrac_sound_pause_groups(1u << kVoice);
    render_ms(200);
    CHECK(openrac_stream_remaining_ms(voice) == kWholeMs);
    CHECK(openrac_stream_remaining_ms(music) < kWholeMs - 150);
    // Continued, the voice moves on again from where it stopped.
    openrac_sound_continue_groups(1u << kVoice);
    render_ms(200);
    const std::int32_t moved = openrac_stream_remaining_ms(voice);

    CHECK(moved <= kWholeMs - 199 && moved >= kWholeMs - 201);
    // Paused by its handle, it stays paused when its group is paused and continued.
    openrac_stream_pause(voice, 1);
    openrac_sound_pause_groups(1u << kVoice);
    openrac_sound_continue_groups(1u << kVoice);
    render_ms(200);
    CHECK(openrac_stream_remaining_ms(voice) == moved);
    openrac_stream_stop(0);
}

// Checks that the readers stop when the program is leaving, and no track is read after that.
void test_the_readers_stop_at_exit() {
    // The program is leaving: the readers are stopped and waited for, and no track is read
    // after that (a reader that is still working when the program exits is a crash at quit).
    openrac_stream_read_at_once(0);
    const std::uint32_t late = openrac_stream_play(4, 0x400, 1, 0, 0x20);

    CHECK(late != 0);
    openrac_sound_stop_readers();
    // Stopping again is harmless, and the track is not read after the stop.
    openrac_sound_stop_readers();
    const std::uint32_t after = openrac_stream_play(4, 0x400, 1, 0, 0x20);

    CHECK(after != 0);
    CHECK(!openrac_stream_buffered(after));
    openrac_stream_stop(0);
}

// Checks the reverb RAC1 asks for through its batch (snd_SetReverbEx): without it, a tone flagged
// for the reverb leaves nothing once it ends; with it, its tail is still heard.
void test_the_reverb_leaves_a_tail() {
    const auto reverb_file = make_reverb_test_bank();

    const std::uint32_t reverb_bank =
        openrac_sound_load_bank(reverb_file.data(), reverb_file.size());
    CHECK(reverb_bank != 0);
    constexpr int kStudioC = 4;
    constexpr int kFullDepth = 0x7fff;
    constexpr int kToneMs = 200;  // longer than the tone
    constexpr int kTailMs = 100;

    send_reverb(0, 0);
    CHECK(openrac_sound_play(reverb_bank, 0, 0x400, -1, 0, 0) != 0);
    const std::uint64_t dry = render_energy_ms(kToneMs);
    const std::uint64_t dry_tail = render_energy_ms(kTailMs);

    CHECK(dry > 0);
    CHECK(dry_tail == 0);

    send_reverb(kStudioC, kFullDepth);
    CHECK(openrac_sound_play(reverb_bank, 0, 0x400, -1, 0, 0) != 0);
    render_energy_ms(kToneMs);
    CHECK(render_energy_ms(kTailMs) > 0);

    send_reverb(0, 0);
    openrac_sound_unload_bank(reverb_bank);
}

// Checks that a stall holds the sound and says how long it held, and that a game slower than the
// stall time does not stop its sound between ticks.
void test_a_stall_holds_the_sound() {
    using namespace std::chrono_literals;
    constexpr std::int64_t kStallNs = 50'000'000;

    openrac_sound_take_held_ns();
    openrac_sound_ticked();
    CHECK(openrac_sound_stall_ns() == kStallNs);
    render_ms(10);
    CHECK(openrac_sound_take_held_ns() == 0);

    // Past the stall time without a tick: 20 ms of silence, counted.
    std::this_thread::sleep_for(60ms);
    render_ms(20);
    CHECK(openrac_sound_take_held_ns() == 20'000'000);

    // A tick ends the hold.
    openrac_sound_ticked();
    render_ms(10);
    CHECK(openrac_sound_take_held_ns() == 0);

    // Ticks 40 ms apart: the sound plays on for longer than two of them would need at 50 ms.
    for (int i = 0; i < 24; ++i) {
        std::this_thread::sleep_for(40ms);
        openrac_sound_ticked();
    }

    CHECK(openrac_sound_stall_ns() > kStallNs);
}

}  // namespace

// Checks the streams on one disc made in a temporary folder, case by case in blocks of their own.
// NOLINTNEXTLINE(bugprone-exception-escape): a test; an exception ends it, and ctest counts a failure
int main() {
    std::vector<std::uint8_t> disc;

    put_vag(disc, 4, kFrames);  // a whole track
    put_vag(disc, 200, 0);      // a header whose body is past the image's end
    disc.resize(static_cast<std::size_t>(200) * 2048 + 0x30);
    const std::filesystem::path disc_folder =
        std::filesystem::temp_directory_path()
        / ("openrac_sound_engine_test_"
           + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(disc_folder);
    const std::filesystem::path path = disc_folder / "disc.bin";
    // The disc as the extractor leaves it: its first sectors in disc.bin, the rest in later.bin,
    // which a test below writes (until then a read there fails, as past the end of an image).
    const std::size_t first_run = (disc.size() + 2047) / 2048;

    // Without the disc file there is nothing to stream; its CHECK already failed.
    if (!write_disc(disc, disc_folder, first_run)) {
        return openrac::test::result();
    }

    const std::string files = disc_folder.string();

    openrac_game_disc_files = files.c_str();
    test_a_threaded_stream_answers_the_whole_track();
    const std::uint32_t bank = test_a_broken_stream_and_a_snapshot();

    test_a_wav_file_replaces_a_stream(disc, disc_folder, path, first_run);
    test_sounds_mixed_ahead(bank);
    test_a_streams_time_left_counts_unheard_frames();
    test_a_stream_counts_its_tracks();
    test_a_group_pause_holds_its_streams();
    test_the_readers_stop_at_exit();
    test_the_reverb_leaves_a_tail();
    test_a_stall_holds_the_sound();
    std::error_code ignored;

    std::filesystem::remove_all(disc_folder, ignored);

    return openrac::test::result();
}
