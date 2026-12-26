# Ratchet & Clank: what every disc shares

One copy of the port's own C for Ratchet & Clank, built into every disc's program
(`openrac-rac1-pal`, `-ntsc`, `-pal1`, `-jp`). A fix here holds for every disc; a disc decides
only its own names and addresses.

| File | |
|---|---|
| `host/*.c` | the shared host C, in games/rac1's names: overlay hook, direct start, 2D and world hand-off, collision, hardware routines, folded-function variants, HUD, options |
| `game_state.*`, `profile.cpp` | the game's profile (below) |
| `profile_rac1-pal1.h`, `profile_rac1-jp.h` | the profile's address tables for those discs (generated) |
| `differences.json` | what the port does differently from the PS2 game ([SETTINGS.md](../../../docs/port/SETTINGS.md)) |
| `parity.tsv` | why the discs' programs bind a function differently, where they do (below) |

Each disc's own folder holds only what differs: `hostgen.json`, `libraries.tsv`,
`split_places.tsv`, `hand/`, and in `host/` its table (`rac1_version.h`) and C only it needs.

## Writing shared C

Each file includes [rac1.h](host/rac1.h), which reads the disc's translation and then its table.

- **Functions** by games/rac1's names: `func_001F8B6C`, `func_L00_002A8A20`, and
  `func_0022C9A8__game` for the game's C under a `wrap`. A disc that names them otherwise maps them
  in its table.
- **Addresses** in `RAC1_ADDR(0x...u)`, one literal each; a level's in `RAC1_LADDR(NN, 0x...u)`.
  A disc with no entry for an address does not compile.
- **Left out on a disc**: `#if !RAC1_OMIT(func_...)` around the code, and the reason in that
  disc's table (or `release.json` `omit`).
- **Other C types**: `RAC1_TYPE_<name>_<what>` in each table. **Names in strings**:
  `RAC1_NAME(func_...)`.

[hostnames.py](../../trespasser/translator/match/README.md) checks a table against the shared C: every name
and address used has an entry, every entry is used, no address sits outside `RAC1_ADDR`. ctest
runs it as `rac1-*_host_table`.

`host/screen_cover.{h,c}` provides the address-free native cover helpers tested by
`rac1_screen_cover`. Retail activation is blocked on the state/target proof in
[RAC1_COVERS.md](../../../docs/port/RAC1_COVERS.md); these helpers add no retail wrappers.

## The game's profile

The host's C++ reads the running game (camera, fog, live mobys, display list) through this
profile ([host::GameProfile](../common/profile.h)):

- `game_state.h`, `game_state.cpp`: the address tables (one per disc for the executable, one per
  level) and the reads (`read_game_state`, `read_live_moby`, `shown_chain`, ...).
- `profile.cpp`: one profile per disc over those tables, picked by id in `host::game_profile()`.

Programs, the viewer and its tests link them as `openrac_game_rac1_profile`
([Window.cmake](../../cmake/Window.cmake)). A new disc adds its table and profile here; nothing else
changes.

## Carried releases

PAL v1.00 (`rac1-pal1`) and NTSC-J (`rac1-jp`) are built from PAL v2.00's C, with rac1-decomp's
own C where their code differs (`src/versions/<v>/`, a folder two versions share such as
`us_pal_v1/`, and `#if defined(VERSION_...)` in the shared C; `hostgen.json` names the folders and
the macro). Their tables are generated: only `release.json` and the README are written by hand.
Never edit the rest; CI checks them with `release_rac1.py --tables --check` (no disc needed).

From a built rac1-decomp (`tools/build_sn.sh`, `tools/gen_progress_report.py --no-build`,
`tools/version_src.py build --version <v>`), with `<disc>` `pal1` or `jp` and `<v>` its rac1-decomp
version (`pal_v1` or `jp`):

```sh
python3 port/trespasser/translator/catalogue/version_relocs.py --source <rac1-decomp> --version <v> --out build/relocs-<v>
python3 port/trespasser/translator/catalogue/versionmap.py build rac1/pal rac1/<disc> --out build/versionmap/rac1-pal--rac1-<disc>.json \
    --entries port/game/rac1-pal/libraries.tsv --entries port/game/rac1/host/hand.c
python3 port/trespasser/translator/catalogue/release.py build --game port/game/rac1-<disc>/hostgen.json --source games/rac1/decomp \
    --relocs build/relocs-<v> --map build/versionmap/rac1-pal--rac1-<disc>.json
python3 port/trespasser/translator/match/release_rac1.py --game port/game/rac1-<disc> --primary port/game/rac1-pal \
    --map build/versionmap/rac1-pal--rac1-<disc>.json
python3 port/trespasser/translator/match/data_moves.py write build/versionmap/rac1-pal--rac1-<disc>.json port/game/rac1-<disc>/release/data_moves.tsv
```

| File | |
|---|---|
| `release.json` | by hand: ids, `$gp`, main segment start, save folder, rows for functions only this disc has, `omit` |
| `release_names.json` | each PAL v2.00 name and this disc's, and what it rests on (`how`) |
| `release_carry.json` | what rests on less than the check or the same code |
| `data_moves.tsv` | how the disc moved PAL v2.00's data, from versionmap's map (addresses only) |
| `hostgen.json`, `libraries.tsv`, `split_places.tsv`, `port_symbols.txt`, `hand/`, `host/` | rac1-pal's, in this disc's names and places |

Names come from rac1-decomp's check first: `tools/version_check.py` places each C function at its
counterpart and compares bytes, and every relocation of an exact function gives a name's address.
Then versionmap's `exact` pairs (same instruction, same code), then `between` (two neighbours that
moved alike). Anything else is marked `D_V2_...`. `func_E1_...` (PAL v1) and `func_J_...` (NTSC-J)
are the disc's own functions.

## Parity

[parity.py](../../trespasser/translator/match/README.md) compares every rac1 program: what each binds per
function, each row's C type, and every carried data address (against `release_names.json` and
`data_moves.tsv`, each on its own). A difference not in `parity.tsv` fails the build and CI.

## Interface

- `host/rac1.h`: what every file of the shared host C includes (the disc's translation, then its
  table). The other headers of `host/` declare one file's functions to the files beside it.
- `game_state.h`: the profile's address tables and the reads of the running game.
- `shrub_proc.h`: ShrubProc's culls, alphas and billboards, replayed from the game's memory.
- `ship_visor.h`: the glass fitted to the canopy frames of the ships it knows.
- `gameplay_lighting.h`: the classes the enhanced renderer gives its coloured rim.
- `keyboard_mouse/keyboard_mouse.h`: the built-in keyboard and mouse mod's two entries.
- `editor_runtime/editor_runtime.h`: the built-in player of what OpenRAC Editor packs with a map.

## Depends on

game/common (its profile, host interface, built-in mods and `lib/`), runtime, scene, the
renderer's scene layer and enhanced, through their headers (section 18 of
[CODING_CONVENTIONS.md](../../../docs/CODING_CONVENTIONS.md)). The host C reaches hostgen's
output for each disc (`game_protos.h`) through `host/rac1.h`. No third-party library of its own.

## State and threads

The host C keeps its state in file-global C variables and runs on the game's thread, inside the
calls the game's code makes. The profile's reads hold no state of their own; they read game
memory for whoever asks through `host::GameProfile`. The keyboard and mouse mod and the editor
runtime keep file-global state, called from the game's thread through the mod interface.
Moving that state into objects is restructure work (section 11.4), not done yet.

## Errors

The host C has no failure to report to a caller: it answers the game's own calls. Its trace and
debug messages go to stdout and stderr with `printf`, under the switches below; moving them to
the log is restructure work. The editor runtime leaves a level as the game has it when the map's
pack has no cutscene or behaviour file; a file that does not parse, or an entry it cannot use,
is logged through the mod interface's `log` and left out.

## Configuration

Trace and debug switches read through `openrac/host_env.h`: `OPENRAC_UI_LOG`,
`OPENRAC_DIRECT`, `OPENRAC_CAMERA`, `OPENRAC_COLL_CHECK`, `OPENRAC_COLL_CHECK_PRINT`,
`OPENRAC_COLL_TRACE`, `OPENRAC_HIT_LOG`, `OPENRAC_ITEMS_DEBUG`, `OPENRAC_SOUND_LOG`,
`OPENRAC_ANIM_TRACE` and `OPENRAC_TRACE_WAD`; see [DEBUGGING.md](../../../docs/port/DEBUGGING.md).
The keyboard and mouse mod reads the controls file
([KEYBOARD_MOUSE.md](../../../docs/port/KEYBOARD_MOUSE.md)).

## Tests

- `rac1-*_host_table`, `rac1-*_call_abi`, `rac1-*_stub_calls`: each disc's table against the
  shared C, and the calls between the C and hostgen's output.
- `rac1_shared`, `rac1_particle_ids`, `rac1_hud_panels`, `rac1_letterbox`, `rac1_screen_cover`,
  `water_host`, `water_interactions`: host C helpers.
- `camera_script`, `effect_quad`, `figure_tracks`, `figure_shots`, `hero_grab`, `hero_place`,
  `hero_guard`, `hero_killed`, `hero_attachments`, `moby_pool`, `moby_view`, `expanded_moby_grid`,
  `scene_actors`, `sim_digest`, `play_card`, `world_menu`, `frame_list_owner`,
  `ship_destination`: the host C that runs without the game.
- `shrub_proc`, `camera_target`, `game_fixes`, `viewer`: the profile and its reads.
- `keyboard_mouse_logic`, `keyboard_mouse_load`: the keyboard and mouse mod.
- `editor_runtime_timeline`, `editor_runtime_presets`: the editor runtime's timeline and presets.

## Further reading

[RAC1_COVERS.md](../../../docs/port/RAC1_COVERS.md),
[KEYBOARD_MOUSE.md](../../../docs/port/KEYBOARD_MOUSE.md),
[DEBUGGING.md](../../../docs/port/DEBUGGING.md), and [LAYOUT.md](../../../docs/LAYOUT.md) for
how a disc's folder relates to this one.
