# assets/disc

The disc, read straight from the player's image: library
`openrac_assets_disc`, namespace `openrac::assets::disc`. It is what the extractor
copies and checks, and what the other readers get their bytes from. Converted
from [ReRAC](https://github.com/re-rac/rerac)'s `rc-formats` (ISC License,
Copyright (c) 2026 ReRAC contributors), re-organised for every game. Each
file names its source and the spec it follows. It reads and writes the formats;
drawing, playing and running what it reads is other modules' work.

## Interface

| File | |
|---|---|
| `sector_map.h` | the disc as the extractor's files: `sectors.tsv` (tools/openrac_common/disc_files.py) maps every sector to the file that holds it; an `ImageSource`, so `IsoImage::open` takes a set-up's folder in place of an image and the port never opens the image |
| `iso9660.h` | the ISO 9660 file system and raw sector reads; plain 2048-byte images and raw 2352-byte dumps; reads only what is asked for |
| `boot.h` | `SYSTEM.CNF` (the boot executable, the serial, the disc version, the video mode) and reads from the boot executable's segments |
| `checksum.h` | SHA-1 and SHA-256, from the published algorithms: builds are named and extracted files checked by them |
| `toc.h` | the table of contents per version: the global header's fields, the level table, the level headers and their scene records |
| `disc.h` | a disc as a whole: its lumps, each level's files, and the plan of the extracted tree (`archive_files`: `boot/`, `toc.bin`, `global/`, `levels/NN/`), every file one byte range of the image |
| `wad.h` | Insomniac's WAD compression (LZ77 behind a 16-byte header), which every compressed lump uses |
| `level.h` | a level's data container, its core index and the named blocks of its core data |
| `overlay.h` | a level's program (`overlay.bin`): its sections, class tables, and the relocator that finds in any level the copy of a function another level's address names |
| `messages.h` | a level's messages (help boxes, banners, subtitles) per language |
| `scene.h` | the in-engine scenes (cutscenes): the scene table and its chunks |
| `transition.h` | the flight between planets' lump |
| `frontend.h` | the title world and the boot pictures |
| `save_game.h` | the saved game on the memory card: chunk descriptors, the file, its CRC-16, the disc's template |
| `volumes.h` | the gameplay file's volumes: cuboids, spheres, cylinders, pills, paths, grind paths |

### Games

| Version | Layout |
|---|---|
| rac1-ntsc | known: ReRAC's `docs/formats/disc_layout.md`, `wad_layouts_rac1.md` |
| rac1-pal | known: the same table of contents at sector 1500, as OpenRAC's own reader of the PAL disc gives it ([extractor/disc.py](../../../extractor/disc.py), [level.py](../../../extractor/level.py)) |
| rac2-ntsc, rac3-ntsc, rac3-pal, rac4-ntsc, rac4-pal | identified (serial and boot executable) but not readable: their tables of contents are not known yet, and `disc_layout()` refuses them |

Addresses in the comments are NTSC-U (SCUS_971.99) unless they say PAL.

## Depends on

`openrac_assets_core` (`assets/bytes.h`, the checked byte reader, and `assets/version.h`, the
table of versions), in the `assets` layer (section 18 of
[CODING_CONVENTIONS.md](../../../docs/CODING_CONVENTIONS.md)). No third-party library: SHA-1 and
SHA-256 are written here.

## State and threads

Readers are functions of the bytes they are given and keep nothing. An `IsoImage` owns its
`ImageSource` and takes a lock around each read; a `SectorMap` keeps a few files open behind its own
lock. So a `Disc`, read-only once opened, may be read from any thread: the music is streamed on
threads of its own.

## Errors

Every public function throws. A damaged or unexpected image or lump throws `AssetError`
(`assets/bytes.h`), with what was being read and where; a file that cannot be read (missing,
permissions, an I/O error, a short read) throws `IoError` (`iso9660.h`). A lookup that may find
nothing returns `std::optional` or null instead. Nothing is logged.

## Configuration

None: nothing here reads a setting or an `OPENRAC_*` variable.

## Tests

`tests/disc/`: synthetic images built in memory (`synthetic_disc.h`). Nothing is read from a disc;
nothing from a disc is in the tests.

| ctest | Proves |
|---|---|
| `disc_iso9660` | the ISO 9660 reader on 2048- and 2352-byte images, `SYSTEM.CNF`, ELF segment reads, and the hashes on their standard vectors |
| `disc_sector_map` | a set-up's folder read through its sector map gives the image's bytes, byte for byte |
| `disc_disc` | the table of contents, the per-version layouts and the lump plan |
| `disc_wad` | WAD decompression on hand-made packets, and compression round trips |
| `disc_formats` | the lump readers: messages, volumes, saves, scenes, the overlay's code masking, the core index, the transition and boot lumps |

## Further reading

[docs/engine/formats](../../../docs/engine/formats/): [DISC.md](../../../docs/engine/formats/DISC.md),
[WAD.md](../../../docs/engine/formats/WAD.md), [LEVEL.md](../../../docs/engine/formats/LEVEL.md) and
[LATER_GAMES.md](../../../docs/engine/formats/LATER_GAMES.md).
