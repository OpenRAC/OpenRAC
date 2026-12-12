# extract

`openrac-extractor`: sets a game up from the image of the player's own
disc, the way OpenGOAL's extractor does for Jak and Daxter. It is the C++
form of [tools/extractor.py](../../tools/extractor.py), built with the port
so a player needs no Python: the same command line, the same layout and the
same failures (OpenGOAL's numbers), and it goes further, after
[ReRAC](https://github.com/re-rac/rerac)'s `rerac-extract` (ISC License,
Copyright (c) 2026 ReRAC contributors).

```sh
openrac-extractor IMAGE --game rac1 [--proj-path DIR] [--extract] [--validate] \
    [--decompile] [--compile] [--json]
```

| Step | What it does |
|---|---|
| `--extract` | copies the disc's files into `DIR/iso_data/GAME/`, hashing each as it is copied, and keeps the image there as `disc.iso` (a hard link where it can). Writes `buildinfo.json` as tools/extractor.py does. It does not write the lumps and sector map (`sectors.tsv`) the port reads: set a game up to play with tools/extractor.py (tools/openrac_common/disc_files.py) |
| `--validate` | refuses an image whose boot executable is not a build OpenRAC knows (the table in [assets/version.h](../assets/version.h), written from `games/*/game.json`); implied by `--extract`. It runs the whole of `--extract`, so it copies too. An unknown build prints the line a maintainer would add |
| `--decompile` | turns the disc into what the port reads, in `DIR/decompiler_out/GAME/`: `toc.bin`, every level's own files (`levels/NN/level_header.bin`, `overlay.bin`, `core_data.bin`, ...), their WAD-compressed lumps unpacked (`levels/NN/unpacked/`), and `lumps.tsv`, the place in `disc.iso` of every other lump (movies, music, speech, global lumps), which stay where they are. Needs the game's disc layout ([assets/disc](../assets/disc/README.md)): RAC1 today |
| `--compile` | builds the native port: not available yet (4060) |

With no step named it runs them all. `--json` prints one JSON object per
line for the launcher (progress, info, the disc, one final `done` or `error`;
[report.h](report.h)); the exit status is 0, or 1 after `error NNNN: ...`
(2 for a wrong command line).

Every file is written as `<name>.partial` and renamed when complete, and a
step's folder is built as `_temp` and renamed at the end: a run that is
killed never leaves a complete-looking wrong folder. Free space is checked
before anything is written.

Not done yet: the per-file SHA-1 table of a whole disc (ReRAC has one for
NTSC-U) to check every lump on `--decompile`; the launcher still runs
tools/extractor.py (`launcher/actions.json`) and moves to this program once
the port is packaged with it.

## Interface

The library `openrac_extract` (every file here but `main.cpp`, in `openrac::extract`) and the
program `openrac-extractor` (`main.cpp`), which only reads the command line and calls `run`.

| File | |
|---|---|
| [report.h](report.h) | the failures and their numbers; output for a person or as JSON lines |
| [extractor.h](extractor.h) | identify, validate, extract, decompile, and `run` |
| [main.cpp](main.cpp) | the command line |

## Depends on

`assets` (`openrac_assets`): the ISO 9660 reader, SYSTEM.CNF, the checksums, the disc layouts and
WAD unpacking of `assets/disc/`, and the table of known builds of `assets/version.h`. No
third-party library.

## State and threads

One thread. A run's state is on the stack of `run` and the steps it calls; the `Reporter` it is
given keeps only the output streams (the caller's) and the times of the start and of the last
progress line.

## Errors

Each step throws an `ExtractError` with one of the numbers below; `run` catches it (and a
`std::filesystem` error, as 4062), prints it once through the `Reporter` and returns 1.

| Code | |
|---|---|
| 4000 | no boot executable (no `SYSTEM.CNF`, or the file it names is missing) |
| 4001 | not a version of this game OpenRAC knows (another game, or another game of the series) |
| 4002 | the serial is known, its boot executable is not (another revision, or a damaged image) |
| 4020 | not an ISO 9660 image |
| 4030 | the disc's data is not what its layout says |
| 4040, 4041 | not a `.iso` file; too small for a PS2 disc |
| 4060 | a step that does not exist yet for this game (OpenRAC's own) |
| 4061, 4062, 4063 | not enough free space; cannot write; cannot read the image or it is truncated (OpenRAC's own) |

## Configuration

Its command line only. It reads no `OPENRAC_*` variable and no settings.

## Tests

- `extract_extractor` (`tests/extract/extractor.cpp`): synthetic discs written to a temporary
  folder, against a table of builds made for them: the JSON strings, the image checks, an extract
  then a decompile, the refusals, and a layout that is not known.
- `extract_steps_pin` (`tests/extract/steps_pin.cpp`): what each step prints and writes, for a
  person and as JSON lines (buildinfo.json, lumps.tsv, decompileinfo.json), and the refusals of
  identify and decompile, pinned as found.
- `extract_cli` (`tests/test_extractor_cli.py`): the program's command line, its help and its exit
  statuses.

## Further reading

[tools/extractor.py](../../tools/extractor.py), whose command line and layout this program keeps;
[assets/disc](../assets/disc/README.md) for the disc layouts.
