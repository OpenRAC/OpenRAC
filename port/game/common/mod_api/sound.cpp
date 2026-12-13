// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mods' interface, area "sound": the api_<member> functions of the openrac_api members
// sdk/api/members.tsv puts in this area, and what only they use.

#include "mod_api/internal.h"

using namespace openrac;

namespace openrac::mods::detail {

// The most sounds the mods load together (OPENRAC_SOUNDS_MAX each).
// The 4 is room for four mods that each load their most.
constexpr std::size_t kSoundsMax = std::size_t{4} * OPENRAC_SOUNDS_MAX;

int api_hero_sound_play(openrac_mod* mod, int sound, int loop) {
    std::int32_t level = -1;

    // The hero's sounds play only in a level, in a game with the call.
    if (mod == nullptr || g_play == nullptr || g_play->hero_sound_play == nullptr || sound < 0
        || !in_level(phase_now(&level))) {
        return -1;
    }

    const int voice = g_play->hero_sound_play(sound, loop != 0 ? 1 : 0);
    const std::uint32_t loads = loads_now();

    // Voices of an earlier level load are gone, and a reused voice number is no longer theirs.
    std::erase_if(g_hero_voices, [&](const HeroVoice& v) {
        return v.loads != loads || v.voice == voice;
    });

    // Only a looping voice is kept: a sound played once ends by itself.
    if (voice >= 0 && loop != 0) {
        g_hero_voices.push_back({mod, loads, voice});
    }

    return voice;
}

void api_hero_sound_stop(openrac_mod* mod, int voice) {
    // A game without the call, or no voice.
    if (mod == nullptr || g_play == nullptr || g_play->hero_sound_stop == nullptr || voice < 0) {
        return;
    }

    std::erase_if(g_hero_voices, [&](const HeroVoice& v) { return v.voice == voice; });
    g_play->hero_sound_stop(voice);
}

int api_sound_load(openrac_mod* mod, const char* path) {
    // No sound output, or the mods together have loaded their most.
    if (mod == nullptr || g_sound_load == nullptr || g_sounds.size() >= kSoundsMax) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const auto own = std::count_if(g_sounds.begin(), g_sounds.end(), [&](const Sound& s) {
        return s.mod == mod;
    });
    const std::filesystem::path file = mod_file(mod, path);
    const std::filesystem::path ext = file.extension();

    // The mod's own most, a path outside its folder, or a kind other than WAV and Ogg.
    if (own >= OPENRAC_SOUNDS_MAX || file.empty() || (ext != ".wav" && ext != ".ogg")) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const int host = g_sound_load(file);

    // The host cannot read the file.
    if (host < 0) {
        log::warn("mods: {} could not read the sound {}", mod_id(mod), path);
        return OPENRAC_HOOK_UNKNOWN;
    }

    g_sounds.push_back({mod, host});

    // The sound's id is its index among all the mods' sounds.
    return static_cast<int>(g_sounds.size() - 1);
}

namespace {

// Voices that ended (the host's sound_set answers no more) are forgotten as new ones are asked for.
void forget_ended_voices() {
    // Volume and pitch -1 change nothing; the host answers 0 for a voice that ended.
    std::erase_if(g_voices, [](const auto& v) {
        return g_sound_set == nullptr || g_sound_set(v.second, -1.0f, -1.0f) == 0;
    });
}

}  // namespace

std::uint32_t api_sound_play(openrac_mod* mod, int sound, float volume, float pitch, int loop) {
    // No sound output, a sound that is not the mod's, or a volume or pitch not finite.
    if (mod == nullptr || g_sound_play == nullptr || sound < 0
        || sound >= static_cast<int>(g_sounds.size())
        || g_sounds[static_cast<std::size_t>(sound)].mod != mod || !std::isfinite(volume)
        || !std::isfinite(pitch)) {
        return 0;
    }

    forget_ended_voices();

    // Every voice the mods may hold is playing.
    if (g_voices.size() >= OPENRAC_SOUND_VOICES_MAX) {
        return 0;
    }

    // A negative volume or pitch plays as 0.
    const std::uint32_t voice = g_sound_play(
        g_sounds[static_cast<std::size_t>(sound)].host,
        std::max(volume, 0.0f),
        std::max(pitch, 0.0f),
        loop != 0
    );

    // 0 is no voice: the host could not play it.
    if (voice != 0) {
        g_voices.emplace_back(mod, voice);
    }

    return voice;
}

namespace {

// Whether `voice` is one the mod played.
bool own_voice(const openrac_mod* mod, std::uint32_t voice) {
    return mod != nullptr && voice != 0
           && std::find(g_voices.begin(), g_voices.end(), std::make_pair(mod, voice))
                  != g_voices.end();
}

}  // namespace

int api_sound_set(openrac_mod* mod, std::uint32_t voice, float volume, float pitch) {
    // No sound output, a voice that is not the mod's, or a volume or pitch not finite.
    if (g_sound_set == nullptr || !own_voice(mod, voice) || !std::isfinite(volume)
        || !std::isfinite(pitch)) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    // A negative volume or pitch is 0; the host answers 0 for a voice that ended.
    return g_sound_set(voice, std::max(volume, 0.0f), std::max(pitch, 0.0f)) != 0
               ? OPENRAC_HOOK_OK
               : OPENRAC_HOOK_UNKNOWN;
}

void api_sound_stop(openrac_mod* mod, std::uint32_t voice) {
    // Only a voice the mod played is stopped and forgotten.
    if (g_sound_stop != nullptr && own_voice(mod, voice)) {
        g_sound_stop(voice);
        std::erase(g_voices, std::make_pair(static_cast<const openrac_mod*>(mod), voice));
    }
}

int api_music_volume(openrac_mod* mod, float gain) {
    // A gain from 0 to 1, in a game whose music the port can turn down and that plays some now.
    if (mod == nullptr || !std::isfinite(gain) || gain < 0.0f || gain > 1.0f
        || g_music_gain == nullptr || g_play == nullptr || g_play->music_group == nullptr
        || g_play->music_group() < 0) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const std::uint32_t loads = loads_now();

    // The mod's earlier gain goes, and so do gains from an earlier level load.
    std::erase_if(g_music_gains, [&](const MusicGain& g) {
        return g.mod == mod || g.loads != loads;
    });

    // 1 is full volume: nothing to keep.
    if (gain < 1.0f) {
        g_music_gains.push_back({mod, loads, gain});
    }

    apply_music_gain();

    return OPENRAC_HOOK_OK;
}

int api_moby_sound_play(openrac_mod* mod, int slot, int sound, int loop) {
    std::int32_t level = -1;
    const gaddr moby = moby_address(slot);

    // A moby in that slot, a game with the call, and a level being played.
    if (mod == nullptr || moby == 0 || g_play == nullptr || g_play->moby_sound_play == nullptr
        || sound < 0 || !in_level(phase_now(&level))) {
        return -1;
    }

    const int voice = g_play->moby_sound_play(moby, sound, loop != 0 ? 1 : 0);
    const std::uint32_t loads = loads_now();

    // Voices of an earlier level load are gone, and a reused voice number is no longer theirs.
    std::erase_if(g_hero_voices, [&](const HeroVoice& v) {
        return v.loads != loads || v.voice == voice;
    });

    // Only a looping voice is kept, with its moby, so moby_sound_stop can find it.
    if (voice >= 0 && loop != 0) {
        g_hero_voices.push_back({mod, loads, voice, moby});
    }

    return voice;
}

void api_moby_sound_stop(openrac_mod* mod, int voice) {
    // A game without the call, or no voice.
    if (mod == nullptr || g_play == nullptr || g_play->moby_sound_stop == nullptr || voice < 0) {
        return;
    }

    const auto it =
        std::find_if(g_hero_voices.begin(), g_hero_voices.end(), [&](const HeroVoice& v) {
            return v.mod == mod && v.voice == voice && v.moby != 0;
        });

    // Only a looping moby voice of this mod's is stopped.
    if (it == g_hero_voices.end()) {
        return;  // not a looping voice of this mod's: a sound played once ends by itself
    }

    const gaddr moby = it->moby;

    g_hero_voices.erase(it);
    g_play->moby_sound_stop(moby, voice);
}

}  // namespace openrac::mods::detail
