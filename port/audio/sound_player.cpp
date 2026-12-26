// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The sound player (sound_player.h). The sound library's grain scripts are run from here: a sound
// is a list of grains (tones, delays, loops, registers and so on) and every tick of the library
// advances each playing sound by whatever grains are due. A tone grain takes a voice of the mixer
// (spu.h) and starts the tone's sample on it; the volume, pan and pitch of a playing sound are
// recomputed from the caller's request, the sound's own settings, its LFOs and the group's master
// volume.
//
// The file has four parts: the volume and pan arithmetic, the sound control entry points (play,
// stop, pause, volume), the tick and the voice allocation, and the LFOs and grains.

#include "audio/sound_player.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>
#include <utility>

#include "audio/pitch.h"

namespace openrac::audio {

using assets::GrainType;

namespace {

// Pans are degrees on a circle: fold any sum of pans into 0..359.
int wrap_degrees(int pan) {
    pan %= 360;
    return pan < 0 ? pan + 360 : pan;
}

// The constant-power curve: entry i is 0x3fff * (cos, sin) of i / 2 degrees,
// truncated. The library keeps it as a table; it is computed here.
std::array<std::int16_t, 2> pan_curve(int i) {
    const double a = i * 0.5 * std::numbers::pi / 180.0;

    return {
        static_cast<std::int16_t>(0x3fff * std::cos(a)),
        static_cast<std::int16_t>(0x3fff * std::sin(a)),
    };
}

// The library's 8-bit fields and registers are signed by design (negative volumes and pans select
// registers): widens one, keeping its sign.
constexpr int widen(std::int8_t v) {
    return v;  // NOLINT(bugprone-signed-char-misuse): signed by design, the sign is kept
}

// The LFO sine: 2048 steps of 32767 cos.
int lfo_sine(int step) {
    return static_cast<int>(32767.0 * std::cos(2.0 * std::numbers::pi * step / 2048.0));
}

// The library's signed 16-bit volume as a voice's gain.
float voice_gain(std::int16_t v) {
    return static_cast<float>(v) / 32768.0f;
}

// A slot's left and right gain at a group's master volume.
std::array<float, 2> slot_gain(const std::array<std::int16_t, 2>& base, std::int32_t master) {
    return {voice_gain(group_volume(base[0], master)), voice_gain(group_volume(base[1], master))};
}

}  // namespace

// ---- Volume and pan ----

namespace {

// Places a volume (0..0x7ffe) at a pan in degrees (0..359) on the constant-power curve.
std::array<std::int16_t, 2> place_on_curve(int vol, int pan) {
    // 0 degrees is straight ahead: the curve starts a quarter turn left.
    pan = pan >= 270 ? pan - 270 : pan + 90;
    const bool mirrored = pan >= 180;
    const auto c = pan_curve(mirrored ? pan - 180 : pan);
    const auto a = static_cast<std::int16_t>(c[0] * vol / 0x3fff);
    const auto b = static_cast<std::int16_t>(c[1] * vol / 0x3fff);

    return mirrored ? std::array<std::int16_t, 2>{b, a} : std::array<std::int16_t, 2>{a, b};
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): six inputs, 989snd's MakeVolume, a public API
std::array<std::int16_t, 2> make_volume(
    int vol1, int pan1, int vol2, int pan2, int vol3, int pan3
) {
    int vol = vol1 * 258;

    vol = vol * vol2 / 0x7f;
    vol = vol * vol3 / 0x7f;

    // A silent sound needs no pan: skip the curve when the volume is zero.
    if (vol == 0) {
        return {0, 0};
    }

    return place_on_curve(vol, wrap_degrees(pan1 + pan2 + pan3));
}

std::int16_t group_volume(std::int16_t volume, std::int32_t master) {
    std::int32_t v = std::min<std::int32_t>(volume, 0x7ffe);

    v = v * master / 0x400;
    const int sign = v < 0 ? -1 : 1;

    return static_cast<std::int16_t>(v * v / 0x7ffe * sign);
}

void replace_sound_sample(
    assets::SoundBank& bank, std::size_t sound, const std::vector<std::uint8_t>& sample
) {
    // Samples start on frame boundaries, and the chunk need not end on one.
    const std::size_t at = (bank.samples.size() + assets::kAdpcmFrameBytes - 1)
                           / assets::kAdpcmFrameBytes * assets::kAdpcmFrameBytes;
    bank.samples.resize(at);
    bank.samples.insert(bank.samples.end(), sample.begin(), sample.end());
    const assets::SfxSound& sfx = bank.sounds.at(sound);
    const std::span<assets::Grain> grains(bank.grains.data() + sfx.first_grain, sfx.grain_count);

    // A script that picks one tone, or plays them in turn, needs them all to play the new sample.
    const bool picks = std::any_of(grains.begin(), grains.end(), [](const assets::Grain& g) {
        return g.type == GrainType::RandPlay || g.type == GrainType::GotoRandomMarker
               || g.type == GrainType::PlayCycle;
    });
    const bool loops = assets::sample_extent(sample, 0).looped;
    std::int64_t time = 0;
    std::int64_t last_tone = -1;

    // Each tone is pointed at the new sample; one that starts with the tone before it goes silent.
    for (assets::Grain& g : grains) {
        time += g.delay;

        // Other grains have no sample. After these two the tones before are over, whatever the time.
        if (!g.is_tone()) {
            // A key-off of the voices or the stop marker ends every tone before it.
            if (g.type == GrainType::KeyOffVoices || g.type == GrainType::OnStopMarker) {
                last_tone = -1;
            }

            continue;
        }

        // One that loops where the new sample does not, or the reverse, stays on its own sample,
        // silent: it lasts as long as it did, and nothing loops on past the sound's end.
        if (assets::sample_extent(bank.samples, g.tone().sample_offset).looped != loops) {
            g.data[1] = 0;
            continue;
        }

        const auto offset = static_cast<std::uint32_t>(at);

        g.data[2] = static_cast<std::uint8_t>(static_cast<std::int8_t>(-60));
        g.data[3] = 0;
        std::memcpy(g.data.data() + 16, &offset, sizeof offset);

        // Tones of one moment would all play the same sample: only the first one is heard.
        if (!picks && time == last_tone) {
            g.data[1] = 0;
        }

        last_tone = time;
    }
}

struct SoundPlayer::Bank {
    assets::SoundBank bank;
    // Each tone's sample, decoded once (by its offset in the sample chunk), and each envelope the
    // tones' ADSR fields describe (by the two fields).
    std::map<std::uint32_t, PcmData> pcm;
    std::map<std::uint32_t, EnvelopeShape> envelopes;
    // RAND_PLAY's last pick and PLAY_CYCLE's position live in the grain on
    // the console, shared by every play of the sound: here, per grain.
    std::vector<std::int16_t> grain_state;
};

struct SoundPlayer::Slot {
    SoundHandle owner = 0;
    std::uint32_t generation = 0;
    std::uint64_t started = 0;
    int priority = 0;
    assets::Tone tone;
    std::array<std::int16_t, 2> base{};  // before the group
    int tone_volume = 0;
    int tone_pan = 0;
};

// One LFO of a sound: its state while the sound plays. The shape and target numbers are the
// library's.
struct SoundPlayer::Lfo {
    std::uint8_t target = 0;  // 0 none, 1 volume, 2 pan, 3 pitch modulation, 4 pitch bend
    std::uint8_t shape = 0;   // 1 sine, 2 square, 3 triangle, 4 saw, 5 random
    std::uint16_t flags = 0;  // 1 inverted
    std::int32_t depth = 0;
    std::int32_t range = 0;
    std::uint32_t step_size = 0;
    std::int32_t next_step = 0;
    std::int32_t hold1 = 0;
    std::int32_t hold2 = 0;
    std::uint32_t ticks = 0;
};

struct SoundPlayer::Script {
    SoundHandle handle = 0;
    BankHandle bank_handle = 0;
    Bank* bank = nullptr;
    std::size_t sound = 0;
    std::span<const assets::Grain> grains;
    std::size_t first_grain = 0;  // in the bank's grain list
    int group = 0;
    std::uint64_t started = 0;
    bool done = false;
    bool paused = false;
    std::int32_t next = 0;
    std::int32_t countdown = 0;
    std::uint32_t to_play = 0;  // RAND_PLAY / PLAY_CYCLE: grains still to run, then skip
    std::uint32_t to_skip = 0;
    bool skipping = false;
    std::int32_t own_volume = 0;                                                  // the sound's
    std::int32_t volume = 0, pan = 0, pitch_mod = 0, pitch_bend = 0;              // in effect
    std::int32_t asked_volume = 0, asked_pan = 0, asked_mod = 0, asked_bend = 0;  // the caller's
    std::int32_t lfo_volume = 0, lfo_pan = 0, lfo_mod = 0, lfo_bend = 0;
    std::array<std::int8_t, 4> registers{};
    std::array<Lfo, 4> lfos{};
};

SoundPlayer::SoundPlayer() : m_mixer(kVoiceCount), m_slots(kVoiceCount) {
    m_master.fill(kFullVolume);
}

SoundPlayer::~SoundPlayer() = default;

// ---- Banks and sound control ----

BankHandle SoundPlayer::load_bank(
    std::span<const std::uint8_t> file, const BankReplacements& replaced
) {
    return load_bank_at(m_next_bank, file, replaced);
}

BankHandle SoundPlayer::load_bank_at(
    BankHandle handle, std::span<const std::uint8_t> file, const BankReplacements& replaced
) {
    return add_bank_at(handle, prepare_bank(file, replaced));
}

SoundPlayer::PreparedBank::PreparedBank(std::unique_ptr<Bank> bank) : m_bank(std::move(bank)) {}

SoundPlayer::PreparedBank::PreparedBank(PreparedBank&&) noexcept = default;

SoundPlayer::PreparedBank& SoundPlayer::PreparedBank::operator=(PreparedBank&&) noexcept = default;

SoundPlayer::PreparedBank::~PreparedBank() = default;

SoundPlayer::PreparedBank SoundPlayer::prepare_bank(
    std::span<const std::uint8_t> file, const BankReplacements& replaced, bool silent
) {
    auto b = std::make_unique<Bank>();

    b->bank = assets::parse_sound_bank(file);

    // New samples go in before the voices' copy of the samples is made.
    for (const auto& [sound, sample] : replaced) {
        // A sound past the bank's end is no sound of it.
        if (sample && sound < b->bank.sounds.size()) {
            replace_sound_sample(b->bank, sound, *sample);
        }
    }

    // The tones' samples to float and their envelopes to rates and levels, once.
    for (const assets::Grain& g : b->bank.grains) {
        // Only tones have a sample.
        if (!g.is_tone()) {
            continue;
        }

        const assets::Tone tone = g.tone();

        // A sample shared by several tones is decoded once.
        if (!b->pcm.contains(tone.sample_offset)) {
            b->pcm.emplace(
                tone.sample_offset,
                silent ? nullptr : decode_sample(b->bank.samples, tone.sample_offset)
            );
        }

        const std::uint32_t adsr = static_cast<std::uint32_t>(tone.adsr2) << 16 | tone.adsr1;

        // An envelope shared by several tones is read once.
        if (!b->envelopes.contains(adsr)) {
            b->envelopes.emplace(adsr, envelope_shape(tone.adsr1, tone.adsr2));
        }
    }

    b->grain_state.assign(b->bank.grains.size(), 0);

    return PreparedBank(std::move(b));
}

BankHandle SoundPlayer::add_bank(PreparedBank bank) {
    return add_bank_at(m_next_bank, std::move(bank));
}

BankHandle SoundPlayer::add_bank_at(BankHandle handle, PreparedBank bank) {
    // 0 means no bank, the largest handle leaves no next one, and a handle in use is refused.
    if (handle == 0 || handle == std::numeric_limits<BankHandle>::max()
        || m_banks.contains(handle)) {
        throw assets::AssetError("invalid or duplicate sound bank handle");
    }

    m_banks.emplace(handle, std::move(bank.m_bank));
    m_next_bank = std::max(m_next_bank, handle + 1);

    return handle;
}

void SoundPlayer::set_next_handles(BankHandle bank, SoundHandle sound) {
    m_next_bank = std::max<BankHandle>(bank, 1);
    m_next_sound = std::max<SoundHandle>(sound, 1);
}

void SoundPlayer::swap_snapshot_state(SoundPlayer& other) noexcept {
    using std::swap;
    swap(m_mixer, other.m_mixer);
    m_banks.swap(other.m_banks);
    m_scripts.swap(other.m_scripts);
    m_slots.swap(other.m_slots);
    m_master.swap(other.m_master);
    m_global_registers.swap(other.m_global_registers);
    m_unsupported.swap(other.m_unsupported);
    swap(m_next_bank, other.m_next_bank);
    swap(m_next_sound, other.m_next_sound);
    swap(m_ticks, other.m_ticks);
    swap(m_random, other.m_random);
    swap(m_frame_in_tick, other.m_frame_in_tick);
}

void SoundPlayer::unload_bank(BankHandle bank) {
    // Drop every sound of the bank: its grains and samples are about to go away.
    for (auto it = m_scripts.begin(); it != m_scripts.end();) {
        // Only the sounds that belong to this bank.
        if (it->second->bank_handle == bank) {
            // Silence the voices those sounds hold now, because their sample data is freed with the
            // bank.
            for (const std::size_t v : voices_of(*it->second)) {
                m_mixer.voice(v).stop();
                m_slots[v].owner = 0;
            }

            it = m_scripts.erase(it);
        } else {
            ++it;
        }
    }

    m_banks.erase(bank);
}

const assets::SoundBank* SoundPlayer::bank(BankHandle bank) const {
    const auto it = m_banks.find(bank);

    return it == m_banks.end() ? nullptr : &it->second->bank;
}

SoundHandle SoundPlayer::play(BankHandle bank_handle, std::uint32_t sound, const PlayRequest& r) {
    const auto it = m_banks.find(bank_handle);

    // Unknown banks and sound numbers are refused with handle 0, which no sound ever has.
    if (it == m_banks.end() || sound >= it->second->bank.sounds.size()) {
        return 0;
    }

    Bank& b = *it->second;
    const assets::SfxSound& sfx = b.bank.sounds[sound];
    const auto grains = b.bank.sound_grains(sound);

    // A sound without grains has nothing to play.
    if (grains.empty()) {
        return 0;
    }

    const std::int32_t volume = r.volume == kVolumeKeep ? 1024 : r.volume;

    // The instance limit (flag 8): at the limit, an older play may give way, or the new one does
    // not start.
    if (sfx.instance_limit > 0 && (sfx.flags & 8) && !make_room(bank_handle, sound, sfx, volume)) {
        return 0;
    }

    auto s = new_script(b, bank_handle, sound, r, volume);

    // Grains due at once run before play returns.
    while (s->countdown <= 0 && !s->done) {
        run_grain(*s);
    }

    const SoundHandle handle = s->handle;

    m_scripts.emplace(handle, std::move(s));

    return handle;
}

bool SoundPlayer::make_room(
    BankHandle bank_handle, std::uint32_t sound, const assets::SfxSound& sfx, std::int32_t volume
) {
    const Script* weakest = nullptr;
    int count = 0;

    // Count the plays of this sound already running, and find which one would give way.
    for (const auto& [h, s] : m_scripts) {
        // Only plays of this very sound count towards its instance limit.
        if (s->bank_handle != bank_handle || s->sound != sound) {
            continue;
        }

        ++count;

        // The weakest play is the first, or the quieter one with flag 0x10, or the older one
        // with flag 0x20.
        if (!weakest || ((sfx.flags & 0x10) && s->asked_volume < weakest->asked_volume)
            || ((sfx.flags & 0x20) && s->started < weakest->started)) {
            weakest = s.get();
        }
    }

    // Under the limit there is room already.
    if (count < sfx.instance_limit) {
        return true;
    }

    const bool replace =
        weakest && (((sfx.flags & 0x10) && weakest->asked_volume < volume) || (sfx.flags & 0x20));

    // Only the quieter (flag 0x10) or the older (flag 0x20) play gives way.
    if (replace) {
        stop(weakest->handle);
    }

    return replace;
}

std::unique_ptr<SoundPlayer::Script> SoundPlayer::new_script(
    Bank& b, BankHandle bank_handle, std::uint32_t sound, const PlayRequest& r, std::int32_t volume
) {
    const assets::SfxSound& sfx = b.bank.sounds[sound];
    const auto grains = b.bank.sound_grains(sound);
    auto s = std::make_unique<Script>();

    s->handle = m_next_sound++;

    // The handle counter wrapped around: skip 0, which means no sound.
    if (m_next_sound == 0) {
        m_next_sound = 1;
    }

    s->bank_handle = bank_handle;
    s->bank = &b;
    s->sound = sound;
    s->grains = grains;
    s->first_grain = static_cast<std::size_t>(grains.data() - b.bank.grains.data());
    s->group = widen(sfx.volume_group);
    s->started = m_ticks;
    s->own_volume = widen(sfx.volume);
    s->volume = std::min((widen(sfx.volume) * volume) >> 10, 127);
    s->pan = r.pan == kPanReset || r.pan == kPanKeep ? sfx.pan : r.pan;
    s->asked_volume = volume;
    s->asked_pan = s->pan;
    s->pitch_mod = s->asked_mod = r.pitch_mod;
    s->pitch_bend = s->asked_bend = r.pitch_bend;
    s->registers = r.registers;
    s->countdown = grains[0].delay;

    return s;
}

bool SoundPlayer::playing(SoundHandle sound) const {
    return m_scripts.contains(sound);
}

void SoundPlayer::stop(SoundHandle sound) {
    const auto it = m_scripts.find(sound);

    // An unknown or finished sound needs no stopping.
    if (it == m_scripts.end()) {
        return;
    }

    // Release the voices rather than cutting them, so the tone's envelope can fade out.
    finish(*it->second);
}

void SoundPlayer::stop_all() {
    // Cut every sound at once: the voices stop at once and are free for the next sound.
    for (auto& [h, s] : m_scripts) {
        // Each voice of the sound is stopped and its owner cleared.
        for (const std::size_t v : voices_of(*s)) {
            m_mixer.voice(v).stop();
            m_slots[v].owner = 0;
        }
    }

    m_scripts.clear();
}

void SoundPlayer::set_volume_pan(SoundHandle sound, std::int32_t volume, std::int32_t pan) {
    // Ignore sounds that already ended: the handle may be stale.
    if (const auto it = m_scripts.find(sound); it != m_scripts.end()) {
        apply_volume(*it->second, volume, pan);
    }
}

void SoundPlayer::set_pitch_mod(SoundHandle sound, std::int32_t pitch_mod) {
    // Ignore sounds that already ended: the handle may be stale.
    if (const auto it = m_scripts.find(sound); it != m_scripts.end()) {
        it->second->asked_mod = pitch_mod;
        apply_pitch(*it->second);
    }
}

void SoundPlayer::set_pitch_bend(SoundHandle sound, std::int32_t pitch_bend) {
    // Ignore sounds that already ended: the handle may be stale.
    if (const auto it = m_scripts.find(sound); it != m_scripts.end()) {
        it->second->asked_bend = pitch_bend;
        apply_pitch(*it->second);
    }
}

void SoundPlayer::set_master_volume(std::size_t group, std::int32_t volume) {
    // Group numbers beyond the library's volume groups do not exist.
    if (group >= kVolumeGroups) {
        return;
    }

    m_master[group] = volume;

    // Each sound of the group is updated to the new master volume.
    for (auto& [h, s] : m_scripts) {
        // Sounds of other groups keep their volume, and paused ones stay silent until they
        // continue.
        if (s->group != static_cast<int>(group) || s->paused) {
            continue;
        }

        // Each voice of the sound gets its volume again, scaled by the new master.
        for (const std::size_t v : voices_of(*s)) {
            const Slot& slot = m_slots[v];

            m_mixer.voice(v).set_gain(slot_gain(slot.base, volume));
        }
    }
}

void SoundPlayer::pause_groups(std::uint32_t mask) {
    // Pausing silences every sound of the groups in the mask.
    for (auto& [h, s] : m_scripts) {
        // Sounds of other groups, and ones already paused, are left alone.
        if ((mask >> (s->group & 31) & 1) == 0 || s->paused) {
            continue;
        }

        s->paused = true;

        // Pausing mutes the voice and stops its sample, so the position stays where it was.
        for (const std::size_t v : voices_of(*s)) {
            m_mixer.voice(v).set_gain({0.0f, 0.0f});
            m_mixer.voice(v).set_speed(0.0f);
        }
    }
}

void SoundPlayer::continue_groups(std::uint32_t mask) {
    // Continuing resumes every paused sound of the groups in the mask.
    for (auto& [h, s] : m_scripts) {
        // Sounds of other groups, and ones that are not paused, are left alone.
        if ((mask >> (s->group & 31) & 1) == 0 || !s->paused) {
            continue;
        }

        s->paused = false;
        const std::int32_t master =
            s->group < static_cast<int>(kVolumeGroups) ? m_master[s->group] : kFullVolume;

        // Each voice gets its volume back (with the master as it is now), and apply_pitch restores
        // the pitch.
        for (const std::size_t v : voices_of(*s)) {
            const Slot& slot = m_slots[v];

            m_mixer.voice(v).set_gain(slot_gain(slot.base, master));
        }

        apply_pitch(*s);
    }
}

// ---- Ticking and voices ----

void SoundPlayer::render(std::span<float> interleaved) {
    // One iteration per stereo frame; a trailing odd sample is left alone.
    for (std::size_t i = 0; i + 1 < interleaved.size(); i += 2) {
        // The library's tick comes every kFramesPerTick frames, so the grains run at the library's
        // rate.
        if (m_frame_in_tick == 0) {
            tick();
        }

        m_frame_in_tick = (m_frame_in_tick + 1) % kFramesPerTick;
        const auto out = m_mixer.mix();

        interleaved[i] = out[0];
        interleaved[i + 1] = out[1];
    }
}

void SoundPlayer::tick() {
    ++m_ticks;

    // Each playing sound is advanced once per tick; finished ones are removed on the way.
    for (auto it = m_scripts.begin(); it != m_scripts.end();) {
        // A finished sound whose voices have all faded out is removed.
        if (tick_script(*it->second)) {
            it = m_scripts.erase(it);
            continue;
        }

        ++it;
    }
}

bool SoundPlayer::tick_script(Script& s) {
    // Paused sounds keep their LFO where it is.
    if (!s.paused) {
        tick_lfos(s);
    }

    // A finished sound is removed once all its voices have faded out.
    if (s.done) {
        // Voices are still releasing: keep the sound until they are done.
        if (!voices_of(s).empty()) {
            return false;
        }

        // Asked for by keep_ended(): the finished sound's handle waits for take_ended().
        if (m_keep_ended) {
            m_ended.push_back(s.handle);
        }

        return true;
    }

    // A paused sound runs no grains.
    if (s.paused) {
        return false;
    }

    --s.countdown;

    // Run every grain that is due now; delays of zero make several grains run in one tick.
    while (s.countdown <= 0 && !s.done) {
        run_grain(s);
    }

    return false;
}

void SoundPlayer::keep_ended(bool on) {
    m_keep_ended = on;

    // Turned off, the handles not yet taken are dropped.
    if (!on) {
        m_ended.clear();
    }
}

std::vector<SoundHandle> SoundPlayer::take_ended() {
    return std::exchange(m_ended, {});
}

std::size_t SoundPlayer::sounds_playing() const {
    return m_scripts.size();
}

bool SoundPlayer::owns(const Script& s, std::size_t v) const {
    const Slot& slot = m_slots[v];
    const Voice& voice = m_mixer.voices()[v];

    return slot.owner == s.handle && voice.generation() == slot.generation && voice.active();
}

std::vector<std::size_t> SoundPlayer::voices_of(const Script& s) const {
    std::vector<std::size_t> out;

    // Voices are matched against the sound's slots one by one.
    for (std::size_t v = 0; v < kVoiceCount; ++v) {
        // Only voices the sound still plays, not ones a newer sound has taken over.
        if (owns(s, v)) {
            out.push_back(v);
        }
    }

    return out;
}

std::optional<std::size_t> SoundPlayer::allocate_voice(int priority) {
    // A free voice, else the lowest-priority one at or below this tone's,
    // the oldest first.
    std::optional<std::size_t> best;

    // Look at every voice for a free one, and else the best one to take over.
    for (std::size_t v = 0; v < kVoiceCount; ++v) {
        // A free voice is always used at once.
        if (!m_mixer.voices()[v].active()) {
            return v;
        }

        const Slot& slot = m_slots[v];

        // A voice playing something of higher priority is never taken over.
        if (slot.priority > priority) {
            continue;
        }

        // Prefer the lowest priority, and among equals the one that started first.
        if (!best || slot.priority < m_slots[*best].priority
            || (slot.priority == m_slots[*best].priority
                && slot.started < m_slots[*best].started)) {
            best = v;
        }
    }

    return best;
}

std::int32_t SoundPlayer::random() {
    // A deterministic stand-in for the IOP's rand(): the same LCG as
    // newlib's 15-bit rand, seeded with 1.
    m_random = m_random * 0x41c6'4e6du + 0x3039u;
    return static_cast<std::int32_t>((m_random >> 16) & 0x7fff);
}

std::int8_t& SoundPlayer::reg(Script& s, std::int32_t which) {
    // Negative numbers select the global registers, which all sounds share.
    if (which < 0) {
        return m_global_registers[static_cast<std::size_t>(std::min(-which - 1, 31))];
    }

    return s.registers[static_cast<std::size_t>(std::min(which, 3))];
}

std::int32_t SoundPlayer::register_value(const Script& s, std::int32_t selector, int scale) {
    std::int32_t raw = 0;

    // -1..-4 are the sound's own registers; others are random or global ones.
    if (selector >= -4) {
        raw = widen(s.registers[static_cast<std::size_t>(-selector - 1)]);
    } else if (selector == -5) {
        return random() % (scale == 0 ? 0x7f : scale);
    } else {
        raw = widen(m_global_registers[static_cast<std::size_t>(std::min(-selector - 6, 31))]);
    }

    return scale == 0 ? raw : scale * raw / 127;
}

void SoundPlayer::unsupported(const char* what) {
    ++m_unsupported[what];
}

void SoundPlayer::start_tone(Script& s, const assets::Tone& tone) {
    s.volume = std::clamp(((s.asked_volume * s.own_volume) >> 10) + s.lfo_volume, 0, 127);
    s.pan = wrap_degrees(s.asked_pan + s.lfo_pan);

    // Noise tones are not supported: count them so the gap shows in the report, and play nothing.
    if (tone.flags & assets::kToneNoise) {
        unsupported("noise tone");
        return;
    }

    // Reverb-only tones are not supported: count them and play nothing.
    if (tone.flags & assets::kToneReverbOnly) {
        unsupported("reverb-only tone");
        return;
    }

    const int vol =
        std::max(tone.volume < 0 ? register_value(s, tone.volume, 0) : widen(tone.volume), 0);
    const int pan = wrap_degrees(tone.pan < 0 ? register_value(s, tone.pan, 360) : tone.pan);
    const auto v = allocate_voice(tone.priority);

    // No voice to take: the tone is dropped, and counted so the gap can be seen.
    if (!v) {
        unsupported("tone dropped: no voice");
        return;
    }

    Slot& slot = m_slots[*v];

    slot.owner = s.handle;
    slot.started = m_ticks;
    slot.priority = widen(tone.priority);
    slot.tone = tone;
    slot.tone_volume = vol;
    slot.tone_pan = pan;
    slot.base = make_volume(127, 0, s.volume, s.pan, vol, pan);
    Voice& voice = m_mixer.voice(*v);
    const auto pcm = s.bank->pcm.find(tone.sample_offset);

    const auto shape =
        s.bank->envelopes.find(static_cast<std::uint32_t>(tone.adsr2) << 16 | tone.adsr1);
    voice.key_on(
        pcm != s.bank->pcm.end() ? pcm->second : nullptr,
        tone_speed(tone, s.pitch_bend, s.pitch_mod),
        shape != s.bank->envelopes.end() ? shape->second : envelope_shape(tone.adsr1, tone.adsr2)
    );
    slot.generation = voice.generation();
    voice.set_reverb((tone.flags & assets::kToneToReverb) != 0);
    const std::int32_t master =
        s.group < static_cast<int>(kVolumeGroups) ? m_master[s.group] : kFullVolume;
    voice.set_gain(slot_gain(slot.base, master));
}

void SoundPlayer::apply_volume(Script& s, std::int32_t volume, std::int32_t pan) {
    // A volume of 0 or more is the library's own scale, a negative one a 127-based fraction of
    // 1024.
    if (volume >= 0) {
        // The keep marker leaves the volume as it was.
        if (volume != kVolumeKeep) {
            s.asked_volume = volume;
        }
    } else {
        s.asked_volume = -1024 * volume / 127;
    }

    // The reset marker goes back to the pan the sound has in the bank; the keep marker changes
    // nothing.
    if (pan == kPanReset) {
        s.asked_pan = s.bank->bank.sounds[s.sound].pan;
    } else if (pan != kPanKeep) {
        s.asked_pan = pan;
    }

    const std::int32_t new_volume =
        std::clamp(((s.asked_volume * s.own_volume) >> 10) + s.lfo_volume, 0, 127);
    const std::int32_t new_pan = wrap_degrees(s.asked_pan + s.lfo_pan);

    // Nothing changed after the LFO and clamp: skip the volume writes.
    if (new_volume == s.volume && new_pan == s.pan) {
        return;
    }

    s.volume = new_volume;
    s.pan = new_pan;
    const std::int32_t master =
        s.group < static_cast<int>(kVolumeGroups) ? m_master[s.group] : kFullVolume;

    // Every voice of the sound is recomputed from the new sound volume and pan.
    for (const std::size_t v : voices_of(s)) {
        Slot& slot = m_slots[v];

        slot.base = make_volume(127, 0, s.volume, s.pan, slot.tone_volume, slot.tone_pan);

        // Paused sounds stay silent: they get the volume when they continue.
        if (!s.paused) {
            m_mixer.voice(v).set_gain(slot_gain(slot.base, master));
        }
    }
}

void SoundPlayer::apply_pitch(Script& s) {
    s.pitch_mod = s.asked_mod + s.lfo_mod;
    s.pitch_bend = std::clamp<std::int32_t>(s.asked_bend + s.lfo_bend, -0x8000, 0x7fff);

    // Paused sounds stay silent: they get the pitch when they continue.
    if (s.paused) {
        return;
    }

    // Every voice of the sound plays at the tone's pitch plus the sound's bend and modulation.
    for (const std::size_t v : voices_of(s)) {
        m_mixer.voice(v).set_speed(tone_speed(m_slots[v].tone, s.pitch_bend, s.pitch_mod));
    }
}

// ---- LFOs and grains ----

namespace {

// The triangle LFO at `step` of 2048: up from 0 to the top, down to the bottom, back up to 0.
int triangle_wave(int step) {
    // The first quarter rises from 0 to the top.
    if (step < 512) {
        return 0x7fff * step / 512;
    }

    // The last quarter rises from the bottom back to 0; the half between falls.
    if (step >= 1536) {
        return 0x7fff * (step - 1536) / 512 - 0x7fff;
    }

    return 0x7fff - 65'534 * (step - 512) / 1024;
}

// The value of a fixed LFO shape (sine, square, triangle or saw) at `step` of 2048; `duty` is where
// the square falls. Other shapes give 0.
int fixed_wave(std::uint8_t shape, int step, int duty) {
    // The library's shape numbers.
    switch (shape) {
        case 1:
            return lfo_sine(step);
        case 2:
            return step >= duty ? -32'767 : 32'767;
        case 3:
            return triangle_wave(step);
        case 4:
            return step >= 1024 ? 0x7fff * (step - 1024) / 1024 - 0x7fff : 0x7fff * step / 1023;
        default:
            return 0;
    }
}

// The LFO's range: its depth scaled by what the target can move (volume, degrees, or pitch
// units); 0 for an unknown target.
std::int32_t lfo_range(std::uint8_t target, std::int32_t depth, std::int32_t own_volume) {
    // The library's target numbers.
    switch (target) {
        case 1:
            return (own_volume * depth) >> 10;
        case 2:
            return (180 * depth) >> 10;
        case 3:
            return (6096 * depth) >> 10;
        case 4:
            return (0x7fff * depth) >> 10;
        default:
            return 0;
    }
}

// Searches `grains` from `from` in one direction for a grain of `type` (and marker number `mark`,
// if given); returns its index.
std::optional<std::int32_t> find_grain(
    std::span<const assets::Grain> grains,
    GrainType type,
    std::int32_t from,
    std::int32_t direction,
    std::optional<std::int16_t> mark = {}
) {
    const auto count = static_cast<std::int32_t>(grains.size());

    // Step through the grains until one matches or the list ends.
    for (std::int32_t i = from; i >= 0 && i < count; i += direction) {
        const assets::Grain& g = grains[static_cast<std::size_t>(i)];

        // A match of the type, and of the marker's number when one is asked for.
        if (g.type == type && (!mark || g.params()[0] == *mark)) {
            return i;
        }
    }

    return std::nullopt;
}

std::int8_t clamp8(std::int32_t v) {
    return static_cast<std::int8_t>(std::clamp(v, -128, 127));
}

// Whether TestRegister skips the next grain: `mode` 0 when value >= against, 1 when they differ,
// else when against >= value.
bool register_test_skips(std::int32_t value, std::int32_t mode, std::int32_t against) {
    // Mode 0: at least `against`.
    if (mode == 0) {
        return value >= against;
    }

    // Mode 1: other than `against`; any other mode: at most `against`.
    if (mode == 1) {
        return value != against;
    }

    return against >= value;
}

}  // namespace

void SoundPlayer::tick_lfos(Script& s) {
    // Each of the sound's four LFOs moves on.
    for (Lfo& l : s.lfos) {
        ++l.ticks;

        // The library's LFOs move every other tick.
        if (l.target == 0 || (l.ticks & 1) == 0) {
            continue;
        }

        const std::int32_t step = l.next_step >> 16;

        l.next_step += static_cast<std::int32_t>(2 * l.step_size);

        // The phase is a 27-bit fixed-point number: wrap it at the end of a cycle.
        if (l.next_step > 0x7ffffff) {
            l.next_step -= 0x8000000;
        }

        std::int32_t wave = lfo_wave(l, step);

        // An inverted LFO flips the wave upside down.
        if (l.flags & 1) {
            wave = -wave;
        }

        apply_lfo(s, l, wave);
    }
}

std::int32_t SoundPlayer::lfo_wave(Lfo& l, std::int32_t step) {
    // The fixed shapes need no state; the random one keeps its value for half a cycle.
    if (l.shape != 5) {
        return fixed_wave(l.shape, step, l.hold1);
    }

    // A new random value is drawn once per half cycle, when the phase crosses 1024.
    if (step >= 1024 && l.hold2 == 1) {
        l.hold2 = 0;
        l.hold1 = 2 * ((random() & 0x7fff) - 0x3fff);
    } else if (step < 1024 && l.hold2 == 0) {
        l.hold2 = 1;
        l.hold1 = -(random() & 0x7fff) * (random() & 1);
    }

    return l.hold1;
}

void SoundPlayer::apply_lfo(Script& s, const Lfo& l, std::int32_t wave) {
    // The LFO's target decides which of the sound's four controls the wave moves.
    switch (l.target) {
        case 1:
            // Volume: only recompute the voices when the LFO's value actually changed.
            if (const std::int32_t v = (l.range * (wave - 0x7fff)) >> 16; v != s.lfo_volume) {
                s.lfo_volume = v;
                apply_volume(s, kVolumeKeep, kPanKeep);
            }

            break;
        case 2:
            // Pan: only recompute the voices when the LFO's value actually changed.
            if (const std::int32_t p = (l.range * wave) >> 15; p != s.lfo_pan) {
                s.lfo_pan = p;
                apply_volume(s, kVolumeKeep, kPanKeep);
            }

            break;
        case 3:
            // Pitch modulation: only update the pitch when the LFO's value actually changed.
            if (const std::int32_t m = (wave * l.range) >> 15; m != s.lfo_mod) {
                s.lfo_mod = m;
                apply_pitch(s);
            }

            break;
        case 4:
            // Pitch bend: only update the pitch when the LFO's value actually changed.
            if (const std::int32_t b = (wave * l.range) >> 15; b != s.lfo_bend) {
                s.lfo_bend = b;
                apply_pitch(s);
            }

            break;
        default:
            break;
    }
}

void SoundPlayer::run_grain(Script& s) {
    const auto at = static_cast<std::size_t>(s.next);
    const std::int32_t extra_delay = apply_grain(s, at);
    const auto count = static_cast<std::int32_t>(s.grains.size());

    // A random or cycle choice counts the grains it has run, and then skips the rest of the
    // options.
    if (s.skipping && --s.to_play == 0) {
        s.next += static_cast<std::int32_t>(s.to_skip);
        s.skipping = false;
    }

    ++s.next;

    // Past the last grain the sound is over.
    if (s.next >= count) {
        s.done = true;
        return;
    }

    s.countdown = s.grains[static_cast<std::size_t>(s.next)].delay + extra_delay;
}

// NOLINTNEXTLINE(readability-function-size): a dispatch, one statement a case
std::int32_t SoundPlayer::apply_grain(Script& s, std::size_t at) {
    const assets::Grain& g = s.grains[at];
    const auto p = g.params();

    // Each type of grain does one thing of its own; the control grains move s.next.
    switch (g.type) {
        case GrainType::Tone:
        case GrainType::Tone2:
            start_tone(s, g.tone());
            return 0;
        case GrainType::LfoSettings:
            set_lfo(s, g.lfo());
            return 0;
        case GrainType::LoopEnd:
            loop_back(s);
            return 0;
        case GrainType::LoopContinue:
            leave_loop(s);
            return 0;
        case GrainType::Stop:
            finish(s);
            return 0;
        case GrainType::RandPlay:
            rand_play(s, at, p);
            return 0;
        case GrainType::PlayCycle:
            play_cycle(s, at, p);
            return 0;
        case GrainType::RandDelay:
            return random() % std::max(g.rand_delay_amount(), 1);
        case GrainType::RandPitchBend:
            bend_to(s, p[0] * ((0xffff * (random() % 0x7fff)) / 0x7fff - 0x8000) / 100);
            return 0;
        case GrainType::AddPitchBend:
            bend_to(
                s, std::clamp<std::int32_t>(s.pitch_bend + 0x7fff * p[0] / 127, -0x8000, 0x7fff)
            );
            return 0;
        case GrainType::PitchBend:
            bend_to(s, p[0] >= 0 ? 0x7fff * p[0] / 127 : -0x8000 * p[0] / -128);
            return 0;
        case GrainType::SetRegister:
            reg(s, p[0]) = static_cast<std::int8_t>(p[1]);
            return 0;
        case GrainType::SetRegisterRand:
            reg(s, p[0]) = static_cast<std::int8_t>(random() % std::max(p[2] - p[1] + 1, 1) + p[1]);
            return 0;
        case GrainType::IncRegister:
            reg(s, p[0]) = clamp8(reg(s, p[0]) + 1);
            return 0;
        case GrainType::DecRegister:
            reg(s, p[0]) = clamp8(reg(s, p[0]) - 1);
            return 0;
        case GrainType::AddRegister:
            reg(s, p[1]) = clamp8(reg(s, p[1]) + p[0]);
            return 0;
        case GrainType::CopyRegister:
            reg(s, p[1]) = reg(s, p[0]);
            return 0;
        case GrainType::TestRegister:
            test_register(s, p);
            return 0;
        case GrainType::GotoMarker:
            go_to_marker(s, p[0]);
            return 0;
        case GrainType::GotoRandomMarker:
            go_to_marker(
                s, static_cast<std::int16_t>(random() % std::max(p[1] - p[0] + 1, 1) + p[0])
            );
            return 0;
        case GrainType::WaitForAllVoices:
            return wait_for_voices(s);
        case GrainType::KeyOffVoices:
            key_off_voices(s);
            return 0;
        case GrainType::KillVoices:
            kill_voices(s);
            return 0;
        case GrainType::OnStopMarker:
            s.next = static_cast<std::int32_t>(s.grains.size()) - 1;
            return 0;
        case GrainType::Null:
        case GrainType::ControlNull:
        case GrainType::LoopStart:
        case GrainType::Marker:
            return 0;
        case GrainType::XrefId:
        case GrainType::XrefNum:
            unsupported("cross-bank reference grain");
            return 0;
        case GrainType::StartChildSound:
        case GrainType::StopChildSound:
        case GrainType::Branch:
            unsupported("child sound or branch grain");
            return 0;
        case GrainType::PluginMessage:
            unsupported("plugin message grain");
            return 0;
    }

    return 0;
}

void SoundPlayer::set_lfo(Script& s, const assets::LfoSettings& set) {
    Lfo& l = s.lfos[set.which & 3];

    l = Lfo{};
    l.target = set.target;

    // A target of 0 switches the LFO off, so nothing else is set.
    if (l.target == 0) {
        return;
    }

    l.shape = set.shape;
    l.flags = set.flags;
    l.depth = set.depth;
    l.step_size = set.step_size;
    l.hold1 = l.shape == 2 ? set.duty_cycle : 0;
    l.next_step = (set.flags & 2) ? (random() & 0x7ff) << 16 : set.start_offset << 16;

    // Random LFOs start with a random hold value, and say that the next half cycle gets a new one.
    if (l.shape == 5) {
        l.hold1 = -(random() & 0x7fff) * (random() & 1);
        l.hold2 = 1;
    }

    l.range = lfo_range(l.target, l.depth, s.own_volume);
}

void SoundPlayer::loop_back(Script& s) {
    // A loop end jumps back to the loop start before it; without one the sound goes on.
    if (const auto start = find_grain(s.grains, GrainType::LoopStart, s.next - 1, -1)) {
        s.next = *start - 1;
    }
}

void SoundPlayer::leave_loop(Script& s) {
    // A loop continue skips to the loop end after it; without one the sound goes on.
    if (const auto end = find_grain(s.grains, GrainType::LoopEnd, s.next + 1, 1)) {
        s.next = *end;
    }
}

void SoundPlayer::finish(Script& s) {
    s.done = true;
    key_off_voices(s);
}

void SoundPlayer::choose(Script& s, std::int32_t offset, std::uint32_t run, std::uint32_t skip) {
    s.next += offset;
    s.to_play = run;
    s.to_skip = skip;
    s.skipping = true;
}

void SoundPlayer::rand_play(Script& s, std::size_t at, const std::array<std::int16_t, 4>& p) {
    const std::int32_t options = std::max<std::int32_t>(p[0], 1);
    std::int16_t& previous = s.bank->grain_state[s.first_grain + at];
    std::int32_t pick = random() % options;

    // Avoid picking the same option twice in a row: step to the next one (wrapping).
    if (pick == previous) {
        pick = (pick + 1) % options;
    }

    previous = static_cast<std::int16_t>(pick);
    choose(
        s,
        pick * p[1],
        static_cast<std::uint32_t>(p[1] + 1),
        static_cast<std::uint32_t>((options - 1 - pick) * p[1])
    );
}

void SoundPlayer::play_cycle(Script& s, std::size_t at, const std::array<std::int16_t, 4>& p) {
    std::int16_t& position = s.bank->grain_state[s.first_grain + at];
    const std::int32_t current = position;

    position = static_cast<std::int16_t>(current + 1 == p[0] ? 0 : current + 1);
    choose(
        s,
        p[1] * current,
        static_cast<std::uint32_t>(p[1] + 1),
        static_cast<std::uint32_t>((p[0] - 1 - current) * p[1])
    );
}

void SoundPlayer::bend_to(Script& s, std::int32_t bend) {
    s.asked_bend = bend;
    apply_pitch(s);
}

void SoundPlayer::test_register(Script& s, const std::array<std::int16_t, 4>& p) {
    // Skips the next grain unless the test holds.
    if (register_test_skips(widen(reg(s, p[0])), p[1], p[2])) {
        ++s.next;
    }
}

void SoundPlayer::go_to_marker(Script& s, std::int16_t mark) {
    // The marker must exist in this sound; without it the jump is ignored.
    if (const auto m = find_grain(s.grains, GrainType::Marker, 0, 1, mark)) {
        s.next = *m - 1;
    }
}

std::int32_t SoundPlayer::wait_for_voices(Script& s) {
    // While the sound's voices still play, run this grain again next tick.
    if (voices_of(s).empty()) {
        return 0;
    }

    --s.next;

    return 1;
}

void SoundPlayer::key_off_voices(Script& s) {
    // Release every voice of the sound; envelopes fade out.
    for (const std::size_t v : voices_of(s)) {
        m_mixer.voice(v).key_off();
    }
}

void SoundPlayer::kill_voices(Script& s) {
    // Cut every voice of the sound: release and mute.
    for (const std::size_t v : voices_of(s)) {
        m_mixer.voice(v).key_off();
        m_mixer.voice(v).set_gain({0.0f, 0.0f});
    }
}

}  // namespace openrac::audio
