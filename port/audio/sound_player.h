// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Behaviour after OpenGOAL's reimplementation of the same library
// (https://github.com/open-goal/jak-project, game/sound/989snd: the block
// sound handler, its grains, the voice manager and the LFOs; ISC License,
// Copyright (c) 2020-2026 OpenGOAL Team), adapted to the banks of RAC1 with
// ReRAC's notes on them (https://github.com/re-rac/rerac; ISC License,
// Copyright (c) 2026 ReRAC contributors).
//
// The sound player the games' sound library (989snd) drives: what the
// library's IOP side did, on the PC. A bank is loaded once; playing one of
// its sounds starts a script of grains that runs at 240 Hz and keys tones
// onto the native mixer's voices (mixer.h) at the speed, gain and pan the
// script and the caller ask for. How many voices there are and which tone
// gives way to which are the library's policy (its 48 voices, by priority),
// kept here; nothing of the console's sound processor is. The game's commands (port/game/common/lib/snd.c)
// map one for one onto the calls below.
//
// Not played yet, as in RAC1's banks they never occur: cross-bank references
// (grain types 2, 3), child sounds and branches (5, 6, 8), plugin messages
// (7), noise and reverb-only tones. They are counted (unsupported()).

#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "assets/sound/sound_bank.h"
#include "audio/mixer.h"

namespace openrac::audio {

// The library's voice budget: at most this many tones sound at once, a new one taking the voice of
// the lowest priority (allocate_voice).
inline constexpr std::size_t kVoiceCount = 48;

// A bank's ADPCM sample chunk, or a replacement sample encoded the same way.
using SampleData = std::shared_ptr<const std::vector<std::uint8_t>>;

// Handles are never 0: 0 is what play() and the lookups return for "none".
using BankHandle = std::uint32_t;
using SoundHandle = std::uint32_t;

// The library's sentinels: keep the volume, reset or keep the pan.
inline constexpr std::int32_t kVolumeKeep = 0x7fffffff;
inline constexpr std::int32_t kPanReset = -1;
inline constexpr std::int32_t kPanKeep = -2;

// Script ticks: 240 a second, 200 output frames each.
inline constexpr int kTicksPerSecond = 240;
inline constexpr int kFramesPerTick = kOutputRate / kTicksPerSecond;

// Master volume groups, 0x400 = full.
inline constexpr std::size_t kVolumeGroups = 16;
inline constexpr std::int32_t kFullVolume = 0x400;

// New samples for a bank's sounds, by the sound's number, at the console's rate; their loop flags
// are the encoder's (assets/sound/adpcm.h). sound_replacements.h finds them.
using BankReplacements = std::map<std::size_t, SampleData>;

// Plays SAMPLE in place of the sound's tones' own, at the console's rate and the tones' other
// settings: every tone where the script picks one or plays them in turn, the first of those that
// start together otherwise, the others silent so that the new sound does not play over itself. A
// tone that loops where SAMPLE does not, or the reverse, stays silent on its own sample.
void replace_sound_sample(
    assets::SoundBank& bank, std::size_t sound, const std::vector<std::uint8_t>& sample
);

// How a play starts: the caller's volume, pan, pitch and the sound's four registers.
struct PlayRequest {
    std::int32_t volume = kVolumeKeep;       // 1024 = the sound's own volume
    std::int32_t pan = kPanReset;            // degrees, or a sentinel
    std::int32_t pitch_mod = 0;              // 1/128 semitones
    std::int32_t pitch_bend = 0;             // -0x8000..0x7fff over the tone's bend range
    std::array<std::int8_t, 4> registers{};  // the sound's four registers at its start
};

// The left and right volume a tone starts at, before its group: 989snd's
// MakeVolume (three volumes 0..127 multiplied, three pans in degrees added,
// the sum placed on a constant-power curve).
std::array<std::int16_t, 2> make_volume(int vol1, int pan1, int vol2, int pan2, int vol3, int pan3);

// A volume scaled by a group's master volume (square law, as the library).
std::int16_t group_volume(std::int16_t volume, std::int32_t master);

// The player: owns the loaded banks, the playing sounds and the mixer their tones go to. It is not
// thread-safe: the caller serialises the calls and render().
class SoundPlayer {
    // A loaded bank, with its samples decoded and envelopes read.
    struct Bank;

public:
    // A bank file parsed, the sounds packs replace swapped in and its samples decoded: the slow
    // part of a load, made with no player, so it can run while another thread plays (add_bank).
    class PreparedBank {
    public:
        PreparedBank(PreparedBank&&) noexcept;
        PreparedBank& operator=(PreparedBank&&) noexcept;
        ~PreparedBank();

    private:
        friend class SoundPlayer;
        explicit PreparedBank(std::unique_ptr<Bank> bank);

        std::unique_ptr<Bank> m_bank;  // never null until moved from
    };

    // Makes the library's 48 voices, every group at full volume.
    SoundPlayer();
    ~SoundPlayer();
    SoundPlayer(const SoundPlayer&) = delete;
    SoundPlayer& operator=(const SoundPlayer&) = delete;

    // A bank file (assets/sound/sound_bank.h), with the sounds packs replace; throws
    // assets::AssetError.
    BankHandle load_bank(std::span<const std::uint8_t> file, const BankReplacements& replaced = {});
    // Loads a bank under `handle`, as load_bank() does. Throws assets::AssetError for a handle of
    // 0, the largest handle, or one in use. Later load_bank() calls hand out handles past it.
    BankHandle load_bank_at(
        BankHandle handle, std::span<const std::uint8_t> file, const BankReplacements& replaced = {}
    );
    // Prepares a bank file for add_bank(), as load_bank() reads it; throws assets::AssetError.
    // A `silent` bank has its sounds and none of their samples, for a program nobody hears.
    static PreparedBank prepare_bank(
        std::span<const std::uint8_t> file,
        const BankReplacements& replaced = {},
        bool silent = false
    );
    // Adds a prepared bank under the next handle and returns it. Cheap: nothing is decoded here.
    BankHandle add_bank(PreparedBank bank);
    // Adds a prepared bank under `handle`; throws as load_bank_at() does for the handle.
    BankHandle add_bank_at(BankHandle handle, PreparedBank bank);
    // Sets the next bank and sound handles to give out; 0 counts as 1.
    void set_next_handles(BankHandle bank, SoundHandle sound);
    // Swaps the banks, sounds, voices, volumes, registers, handles and ticks with `other`. The
    // keep_ended() switch and the ended sounds stay with each player.
    void swap_snapshot_state(SoundPlayer& other) noexcept;

    // Returns the handle the next load_bank() gives.
    BankHandle next_bank_handle() const { return m_next_bank; }

    // Returns the handle the next sound played gets.
    SoundHandle next_sound_handle() const { return m_next_sound; }

    // Removes a bank. Its sounds are cut first: their voices stop at once.
    void unload_bank(BankHandle bank);
    // Returns the loaded bank, or null when the handle is not loaded.
    const assets::SoundBank* bank(BankHandle bank) const;

    // Starts sound `sound` of `bank`; 0 when there is no such sound, it has
    // no grains, or its instance limit refuses it.
    SoundHandle play(BankHandle bank, std::uint32_t sound, const PlayRequest& request = {});
    // True until the sound is gone: its script done (or stopped) and its voices released.
    bool playing(SoundHandle sound) const;
    // Keys the sound's voices off; it ends when they have released.
    void stop(SoundHandle sound);
    // Cuts every sound at once: the voices stop with no release, and no sound is kept as ended.
    void stop_all();

    // Sets a sound's volume and pan as PlayRequest takes them (kVolumeKeep, kPanReset, kPanKeep).
    // A sound that has ended is ignored.
    void set_volume_pan(SoundHandle sound, std::int32_t volume, std::int32_t pan);
    // Sets a sound's pitch modulation, in 1/128 semitones. A sound that has ended is ignored.
    void set_pitch_mod(SoundHandle sound, std::int32_t pitch_mod);
    // Sets a sound's pitch bend, -0x8000..0x7fff. A sound that has ended is ignored.
    void set_pitch_bend(SoundHandle sound, std::int32_t pitch_bend);

    // Sets a group's master volume (kFullVolume = full) and applies it to the group's sounds now;
    // a paused sound gets it when it continues. A group past kVolumeGroups is ignored.
    void set_master_volume(std::size_t group, std::int32_t volume);
    // Pauses the sounds of the groups in `mask` (bit g = group g): their voices go silent and hold
    // their place.
    void pause_groups(std::uint32_t mask);
    // Continues the paused sounds of the groups in `mask`, at the volume and pitch they have now.
    void continue_groups(std::uint32_t mask);

    // Renders interleaved stereo at 48 kHz (float, 1 = full scale, unlimited), running the
    // scripts every 200 frames.
    void render(std::span<float> interleaved);
    // One script tick, without rendering (tests, and callers that mix).
    void tick();

    // Returns the mixer the sounds' tones play on.
    Mixer& mixer() { return m_mixer; }

    // With `on`, the sounds that end by themselves (their script done and their voices released)
    // are kept for take_ended(); stop() and the others that end a sound at the caller's word keep
    // none. Off by default, so a caller that never takes them keeps nothing.
    void keep_ended(bool on);
    // The sounds that ended by themselves since the last take, in order.
    std::vector<SoundHandle> take_ended();

    // Returns how many sounds are playing, voices still releasing included.
    std::size_t sounds_playing() const;

    // Grain types and tone kinds met but not played, with counts.
    const std::map<std::string, std::uint32_t>& unsupported() const { return m_unsupported; }

private:
    // A playing sound: its grain script, its settings and its LFOs.
    struct Script;
    // One LFO of a sound: its settings and where it is in its cycle.
    struct Lfo;
    // What a voice plays: the sound that owns it and its tone's settings.
    struct Slot;

    // At the instance limit, stops the play of `sound` that gives way to a new one at `volume`;
    // false when none may, so the new one does not start.
    bool make_room(
        BankHandle bank_handle,
        std::uint32_t sound,
        const assets::SfxSound& sfx,
        std::int32_t volume
    );
    // A new script for `sound` of bank `b` as the request asks, at `volume` (1024 = the sound's own),
    // with the next handle.
    std::unique_ptr<Script> new_script(
        Bank& b,
        BankHandle bank_handle,
        std::uint32_t sound,
        const PlayRequest& r,
        std::int32_t volume
    );
    // Moves one sound on one tick; true when it is over and its voices are silent, to be removed.
    bool tick_script(Script& s);
    // Runs the grain at the script's position and moves the position on.
    void run_grain(Script& s);
    // Does what the grain at `at` does; returns the ticks it adds to the next grain's delay.
    std::int32_t apply_grain(Script& s, std::size_t at);
    // Sets up one of the sound's LFOs, or switches it off (target 0).
    void set_lfo(Script& s, const assets::LfoSettings& set);
    // LoopEnd: jumps back to the loop start before it, if there is one.
    void loop_back(Script& s);
    // LoopContinue: skips to the loop end after it, if there is one.
    void leave_loop(Script& s);
    // Ends the sound and releases its voices.
    void finish(Script& s);
    // Sets up RAND_PLAY / PLAY_CYCLE: play `run` grains from `offset` on, then skip `skip`.
    void choose(Script& s, std::int32_t offset, std::uint32_t run, std::uint32_t skip);
    // RandPlay: picks one of p[0] options of p[1] grains, never the last pick twice.
    void rand_play(Script& s, std::size_t at, const std::array<std::int16_t, 4>& p);
    // PlayCycle: plays the next of p[0] options of p[1] grains, in turn.
    void play_cycle(Script& s, std::size_t at, const std::array<std::int16_t, 4>& p);
    // Sets the sound's asked pitch bend and applies it.
    void bend_to(Script& s, std::int32_t bend);
    // TestRegister: skips the next grain when the comparison p[1] of register p[0] with p[2] holds.
    void test_register(Script& s, const std::array<std::int16_t, 4>& p);
    // Jumps to the sound's marker `mark`, if it has one.
    void go_to_marker(Script& s, std::int16_t mark);
    // WaitForAllVoices: holds the script on this grain while the sound's voices play; returns the
    // extra delay.
    std::int32_t wait_for_voices(Script& s);
    // Releases every voice of the sound.
    void key_off_voices(Script& s);
    // Releases and mutes every voice of the sound.
    void kill_voices(Script& s);
    // Keys `tone` onto a voice for the sound. A noise or reverb-only tone, or one with no voice
    // free for its priority, plays nothing and is counted in unsupported().
    void start_tone(Script& s, const assets::Tone& tone);
    // Applies a volume and pan as set_volume_pan() takes them, with the LFOs, to the sound's
    // voices.
    void apply_volume(Script& s, std::int32_t volume, std::int32_t pan);
    // Applies the asked and LFO pitch modulation and bend to the sound's voices, unless paused.
    void apply_pitch(Script& s);
    // Moves the sound's four LFOs on one tick and applies what they change.
    void tick_lfos(Script& s);
    // The LFO's wave at `step` of 2048, -0x7fff..0x7fff; the random shape draws its values here.
    std::int32_t lfo_wave(Lfo& l, std::int32_t step);
    // Moves the control the LFO targets by `wave`, when the value it gives changed.
    void apply_lfo(Script& s, const Lfo& l, std::int32_t wave);
    // Returns a free voice, else the lowest-priority voice at or below `priority`, the oldest
    // first; none when every voice plays something of a higher priority.
    std::optional<std::size_t> allocate_voice(int priority);
    // True when `voice` still plays a tone of the sound, not one a newer key on took over.
    bool owns(const Script& s, std::size_t voice) const;
    // Returns the voices the sound still owns.
    std::vector<std::size_t> voices_of(const Script& s) const;
    // Returns a tone's volume or pan selector: -1..-4 a sound register, -5 random, below that a
    // global register. `scale` 0 gives the register as it is, otherwise register * scale / 127.
    std::int32_t register_value(const Script& s, std::int32_t selector, int scale);
    // Returns the next of a fixed sequence, 0..0x7fff, the same each run.
    std::int32_t random();
    // Returns a register: 0..3 the sound's own, negative ones the global registers.
    std::int8_t& reg(Script& s, std::int32_t which);
    // Counts one more `what` met but not played.
    void unsupported(const char* what);

    // The voices and the reverb that every sound's tones are keyed onto.
    Mixer m_mixer;
    // The loaded banks, by handle.
    std::map<BankHandle, std::unique_ptr<Bank>> m_banks;
    // The playing sounds, by handle.
    std::map<SoundHandle, std::unique_ptr<Script>> m_scripts;
    // Per voice: which sound owns it and the tone's settings, to recompute volume and pitch.
    std::vector<Slot> m_slots;
    // The master volume of each group, kFullVolume when never set.
    std::array<std::int32_t, kVolumeGroups> m_master{};
    // The registers every sound shares (negative selectors of the register grains).
    std::array<std::int8_t, 32> m_global_registers{};
    // What unsupported() returns.
    std::map<std::string, std::uint32_t> m_unsupported;
    // The next handles to give out, and the script ticks since the start (the age of a sound).
    BankHandle m_next_bank = 1;
    SoundHandle m_next_sound = 1;
    std::uint64_t m_ticks = 0;
    // State of the deterministic random() below.
    std::uint32_t m_random = 1;
    // Frames rendered since the last script tick.
    int m_frame_in_tick = 0;
    // keep_ended's switch and the sounds kept.
    bool m_keep_ended = false;
    std::vector<SoundHandle> m_ended;
};

}  // namespace openrac::audio
