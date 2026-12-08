# media

The games' movies: library `openrac_media`, namespace `openrac::media`. An MPEG-2 video decoder of
OpenRAC's own, from the public standard (ISO/IEC 13818-2), converted from
[ReRAC](https://github.com/re-rac/rerac)'s `rc-video` (ISC License, Copyright (c) 2026 ReRAC
contributors), and a movie layer over it that opens a PSS file and plays it against a clock.
Nothing here comes from Sony's movie library or its sample players. It is not the movie's output:
the game's program (`port/game/common/program/movie.cpp`) queues the audio and shows the frames.

## Interface

| Header | What it declares |
|---|---|
| `bit_reader.h` | `BitReader`, big-endian bit reading, and `next_start_code` |
| `vlc.h` | `VlcTable`, the standard's variable-length code tables (Annex B), as direct lookups (`mpeg2_codes`, `mpeg2_vlc_tables`) |
| `idct.h` | `inverse_dct`, the 8x8 inverse DCT (Annex A), meeting IEEE 1180-1990 |
| `mpeg2.h` | `Mpeg2Decoder`, the decoder, scoped to what the games' movies use (Main Profile at Main Level, 4:2:0, frame pictures; I, P and B); anything else is an error, never a guess |
| `movie.h` | `Movie`, a movie opened for playback: PSS split ([assets/sound/pss.h](../assets/sound/pss.h)), one audio channel to 48 kHz stereo, frames as RGBA (`frame_to_rgba`); `MoviePlayer`, the frame due at a time |

RAC1's movies are surveyed (all 84 decode within this scope); the other games' have not been
checked yet.

## Depends on

`openrac_assets` (the PSS split and the ADPCM audio, `assets/sound/pss.h`; `assets/bytes.h`), the
one edge within its layer that [port/tools/layering/rules.tsv](../tools/layering/rules.tsv) allows.
No third-party library.

## State and threads

- `Mpeg2Decoder` owns its stream, its reference frames and the frames waiting to be handed out. It
  holds no lock: one thread calls it at a time.
- `Movie` owns its decoder and its decoded audio. Only `Movie::open` makes one; it is move-only.
- `MoviePlayer` owns its `Movie`. Its audio cursor is atomic, so `read_audio()` may run on the audio
  thread while the game's thread calls `frame_at()`; the rest is the game's thread's.
- `mpeg2_vlc_tables()` builds the code tables once, on the first call, and keeps them.

## Errors

`Movie::open` throws `assets::AssetError` for a PSS it cannot split and `VideoError` for a video
stream it cannot read. `Mpeg2Decoder::sequence` and `next_frame` throw `VideoError`, which carries
the byte offset in the elementary stream where the problem was found. `VlcTable`'s constructor
throws `std::logic_error` when one code is a prefix of another. Nothing here logs.

## Configuration

None: it reads no settings and no `OPENRAC_*` variables.

## Tests

The tests are under `port/tests/media/`.

- `media_bit_reader`: the bit reader and the start-code search.
- `media_vlc`: the code tables are prefix codes with the expected sizes and code spaces, and a few
  decodes by hand.
- `media_idct`: the IDCT against IEEE 1180's generator, input ranges and limits.
- `media_mpeg2`: the decoder on a small synthetic I, P, B stream written by the test itself, against
  samples computed by hand from the standard.
- `media_movie`: BT.601 colour, the resampler, and a synthetic PSS opened, its channel chosen by
  language, and played against the audio clock.

## Further reading

No page under `docs/port` covers it yet. The sources are ISO/IEC 13818-2 (the MPEG-2 video
standard), IEEE 1180-1990 (the IDCT's accuracy) and ReRAC's `crates/rc-video`.
