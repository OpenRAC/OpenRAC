# assets/sound

The games' sound and movie containers: library `openrac_assets_sound`,
namespace `openrac::assets`. Converted from [ReRAC](https://github.com/re-rac/rerac)'s
`rc-formats` and its specs (ISC License, Copyright (c) 2026 ReRAC
contributors); each file names its source. It reads and writes the formats;
playing a sound or showing a movie is the work of media and audio.

## Interface

| File | |
|---|---|
| `adpcm.h` | the console's sound ADPCM: 16-byte frames, their prediction filters, where a sample ends and loops (the same in all four games), and an encoder for what a pack replaces a sound with |
| `vag.h` | VAG files: music and speech streams |
| `sound_bank.h` | 989snd banks: the SFX block (sounds and their grain scripts) and the sample chunk; grain types as OpenGOAL names them for Jak's build of the same library |
| `level_sounds_rac1.h` | what a RAC1 level says about its sounds beside the bank: the sound definitions and their remap, sound instances, environment sample points |
| `pss.h` | PSS movies split into the video stream and the audio channels (MPEG-2 program stream, a public standard) |
| `wav.h` | WAV files: what a pack replaces a sound with, 16-bit PCM only |

The movies are decoded by [media](../../media/README.md); the banks played by
[audio](../../audio/README.md).

## Depends on

`openrac_assets_core` (`assets/bytes.h`, the checked byte reader), in the `assets` layer (section
18 of [CODING_CONVENTIONS.md](../../../docs/CODING_CONVENTIONS.md)). No third-party library.

## State and threads

None: every reader is a function of the bytes it is given, and the views it returns point into
them. Any thread may call any of it.

## Errors

A damaged or unexpected file throws `AssetError` (`assets/bytes.h`), with what was being read and
where. A lookup that may find nothing returns `std::optional` or null instead. Nothing is logged.

## Configuration

None: nothing here reads a setting or an `OPENRAC_*` variable.

## Tests

`tests/sound/`: synthetic data built from the layouts; nothing from a disc.

| ctest | Proves |
|---|---|
| `sound_adpcm` | the SPU ADPCM decoder against values computed by hand, and the sample walk |
| `sound_vag` | the VAG header |
| `sound_sound_bank` | the 989snd bank reader on a synthetic two-sound bank |
| `sound_level_sounds_rac1` | RAC1's sound remap, the gadget defs, the lookup by owner and the two sound sections of the gameplay file |
| `sound_pss` | the PSS demuxer and the audio channels' header and decode |
| `sound_wav` | what a pack may replace a sound with, and what is refused |

## Further reading

[SOUND_BANKS.md](../../../docs/engine/formats/SOUND_BANKS.md) and
[PSS.md](../../../docs/engine/formats/PSS.md) under docs/engine/formats, and
[MODS.md](../../../docs/port/MODS.md) for the sounds a pack replaces.
