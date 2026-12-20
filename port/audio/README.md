# audio

The sound engine the games' sound library drives: library `openrac_audio`, namespace
`openrac::audio`. All four games use the same library, 989snd, whose work ran on the console's I/O
processor and sound processor; on the PC this engine does that work, and
`port/game/common/lib/snd.c` (the library replaced at its API) calls it. OpenGOAL did the same for
Jak and Daxter's build of the library, and this engine follows its behaviour
(https://github.com/open-goal/jak-project, `game/sound/989snd`; ISC License, Copyright (c)
2020-2026 OpenGOAL Team), with [ReRAC](https://github.com/re-rac/rerac)'s notes on RAC1's banks and
voices (ISC License, Copyright (c) 2026 ReRAC contributors). It is not an emulation of the program
or of the console: nothing runs the library's code or models the processors' memory, registers or
voices. The tones are mixed by a native float mixer. It is not the sound output either: the device,
the streams of music and speech and the mix's last steps are the game window's
(`port/game/common/lib/sound_engine.cpp`, `port/game/common/program/sound.cpp`).

## Interface

| Header | What it declares |
|---|---|
| `sound_player.h` | `SoundPlayer`: banks loaded, sounds played: each sound's grain script run at 240 Hz (tones, loops, registers, random choices, pitch bends, LFOs), tones allocated onto the library's 48 voices by priority (its policy, not a chip's channels), instance limits, master volume groups, pausing; the volume and pan curves computed, not copied (`make_volume`, `group_volume`); `replace_sound_sample` |
| `mixer.h` | the native mixer (`Mixer`, `Voice`, `Envelope`): each tone's sample decoded once to float at bank load, with its loop (`decode_sample`); its envelope read once from the bank's ADSR fields into rates and levels (`envelope_shape`); voices played at a speed through a cubic Hermite resampler, at a left and right gain, summed in float with the reverb |
| `limiter.h` | `Limiter`, the output's one limiter: the float mix (tones, reverb, streams, the mods' and the menu's sounds) kept under full scale; `to_int16` for the device |
| `pitch.h` | notes to speeds, pitch bend |
| `reverb.h` | `ReverbEffect`, a native stereo reverb with the character of each of the library's effect types (measured results, not the library's tables) |
| `ui_sounds.h` | the port's own menu sounds (not the game's): rounded pops (falling sines, a little filtered air) with a soft start, through a low-pass and a small room, mixed over the game's sound by the output, while the game is paused too; the Infobot's and the receiving scenes' clips |
| `sound_replacements.h` | `SoundReplacements`, the sounds packs replace (`audio/<key>.wav` of the mods folder, [extractor/AUDIO_MODDING.md](../../extractor/AUDIO_MODDING.md)): each sound's key, a hash of what it is, and its new sample |

The games drive it through `port/game/common/lib/sound_engine.cpp`: `snd.c` replaces the library at
its API (rac1's calls, and Going Commando's and Up Your Arsenal's client entry points, whose answers
go to their callbacks at the next `snd_Pump` as the library hands them on), loads banks, plays
sounds, sets volumes and the reverb; rac1's command flush passes the sounds the game batched; the
game window's audio output pulls the float mix (`openrac_sound_render_float`), adds the menu's
sounds, and limits it once. Music and speech (VAG streams) are played there too: each track read
from the disc and decoded on its own thread, a loop queued behind its intro, mixed after the sounds.
Not yet: reverb on streams, movie sound through this engine.

## Depends on

`openrac_assets` (the sound bank, ADPCM and WAV formats, the SHA-256 the keys are made from), the
one edge within its layer that [port/tools/layering/rules.tsv](../tools/layering/rules.tsv) allows,
and `openrac_common` (the log). CMake also links `openrac_media` (`cmake/Assets.cmake`), though no
file here includes it. No third-party library.

## State and threads

- `SoundPlayer` owns its banks, its playing sounds and its `Mixer`, which owns the voices and the
  `ReverbEffect`. Its owner (`sound_engine.cpp`) makes it. It holds no lock: the caller serialises
  the calls and `render()`.
- `SoundPlayer::prepare_bank` touches no player, so it can run on any thread. `sound_engine.cpp`
  parses and decodes a bank there before it takes its lock, and only `add_bank` runs under the
  lock, so the output's thread keeps mixing while a level's banks load.
- `Limiter` and `SoundReplacements` hold no lock either. `SoundReplacements` caches each sample it
  encodes, in a `const` call.
- `ui_sounds` keeps one state for the program behind a mutex: `play()` is called from the window's
  thread, `mix()` from the output's.

## Errors

`SoundPlayer::load_bank` and `load_bank_at` throw `assets::AssetError` for a bank that does not
parse, and `load_bank_at` for a handle that is 0, the largest, or in use. `SoundPlayer::play`
returns 0 when the sound does not exist, has no grains or its instance limit refuses it; the other
calls ignore a handle whose sound has ended. `decode_sample` returns null for a sample it cannot
decode. What the player meets but does not play (grain types, noise and reverb-only tones, a tone
with no voice) is counted in `SoundPlayer::unsupported()`, not logged.
`ui_sounds::play_pickup_audio` returns false when no clip is set for the item. `SoundReplacements` logs how many sounds a pack
replaces (info) and each file it cannot use (a warning; that sound stays the game's own).

## Configuration

This module reads no setting and no `OPENRAC_*` variable. `SoundReplacements::read` is given the
mods folder. `OPENRAC_AUDIO_STATS=1`, read by `sound_engine.cpp`, logs the mix's levels every 10 s,
the limiter's counts (`Limiter::take`) among them
([docs/port/DEBUGGING.md](../../docs/port/DEBUGGING.md)).

## Tests

The module's own tests are in `tests/audio/`:

- `audio_mixer`: samples decoded once with their loops, envelopes as rates and levels, the
  resampler at a speed, the float sum, the pitch as speeds, and the limiter keeping the sum under
  full scale.
- `audio_sound_player`: on banks built by the test, volume and pan, a tone keyed on a voice and
  released, register and skipping grains, instance limits, pausing, group volumes, unloading.
- `audio_sound_replacements`: the sounds packs replace and the keys, with the same answers as
  `extractor/test_audio.py`; a new sample as a voice plays it; what is left alone.
- `audio_ui_sounds`: the menu sounds' soft starts, quiet peaks and short ends, and a held arrow's
  repeats no louder than one.

Two tests of `port/game/common` use it: `snd_client` checks the native request client's
engine/callback ordering, synchronous waits, 64-bit callback arguments and dropping pending
callbacks on a program reset, without a game or device; `sound_engine` checks the VAG streams of
the game's sound engine on a disc made by the test.

## Further reading

- [docs/port/DESIGN.md](../../docs/port/DESIGN.md), section 2: where the platform services and
  the assets sit.
- [extractor/AUDIO_MODDING.md](../../extractor/AUDIO_MODDING.md): how a sounds pack is made and
  named.
- [docs/port/DEBUGGING.md](../../docs/port/DEBUGGING.md): `OPENRAC_AUDIO_STATS` and the other
  sound variables.
