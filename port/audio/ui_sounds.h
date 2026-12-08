// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The port's own menu sounds: short, rounded "pops" made here (no file, nothing of the game's),
// mixed over the game's sound by the output (program/sound.cpp). The menu plays them while the game is
// paused, when no tick runs the game's voices.
//
// play() is called from the window's thread, mix() from the output's: a lock between them. A held
// arrow moves the focus 20 times a second; its cursor sounds are thinned out and each new one fades
// the one before it out, so a fast scroll is a steady, quiet tick, never a pile of sounds.

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace openrac::audio::ui_sounds {

// The menu's sounds.
enum class Sound : std::uint8_t {
    Cursor,        // the focus moved to another row
    Confirm,       // a row or button pressed
    Back,          // a page goes back
    Denied,        // a value already at its end
    Open,          // the menu opens
    Close,         // the menu closes
    Page,          // another tab or page
    InfobotOpen,   // the Infobot opens
    InfobotClose,  // the Infobot closes
};

// The rate the sounds are made at and mixed at, in frames a second.
inline constexpr int kRate = 48000;

// Starts `sound`. A cursor sound within 55 ms of the last one is dropped, and the sound's own
// earlier voices fade out under it. The Infobot's sounds play their clip when one is set.
void play(Sound sound);
// Sets the clip the Infobot's sounds play, `mono` at `rate` resampled to kRate; an empty one
// clears it. The portable Infobot's mechanical cue, read from the player's Eudora intro.
// Closing reverses the same mechanism to match its reversed screen motion.
void set_infobot_audio(std::span<const std::int16_t> mono, unsigned rate);
// Sets `item`'s receiving clip, `mono` at `rate` resampled to kRate; an empty one clears it.
// Original receiving-scene audio, mixed dry rather than through the menu's effects.
void set_pickup_audio(int item, std::span<const std::int16_t> mono, unsigned rate);
// Starts the receiving clip set for `item`, stopping any before it. A negative `item` only stops
// it. False when no clip is set for `item`.
bool play_pickup_audio(int item);

// Adds what plays now to `interleaved` (stereo, kRate), saturating.
// Adds the menu's sounds to the output's float mix (1 = full scale), before its limiter; the 16-bit
// form adds them to 16-bit samples, clamped.
void mix(std::span<float> interleaved);
void mix(std::span<std::int16_t> interleaved);

// Whether anything is still sounding (tests).
bool sounding();

// Stops everything at once and forgets the cursor's last time (tests).
void reset();

}  // namespace openrac::audio::ui_sounds
