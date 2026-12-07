# assets/world

What a level holds besides its geometry: library `openrac_assets_world`,
namespace `openrac::assets`. Every reader takes the `Game` and refuses the
games whose layouts are not known yet (`known_games.h`: RAC1 only today).
Built on [ReRAC](https://github.com/re-rac/rerac)'s research and `rc-formats`
(ISC License, Copyright (c) 2026 ReRAC contributors); each file names what it
draws on.

Not here, by design: game behaviour, which the decompilation supplies in the
port (which mobys the loader creates, which ship a level shows, how water
and the sea animate). The level programs' own tables for those (the water
strips and ripples, the sea) are read by the decompiled level code itself.

## Interface

| File | |
|---|---|
| `gameplay.h` | the gameplay file: its 37 sections, level settings (background, fog, the ship), moby instances, class lists, pvar blocks with the loader's moby links and shared data, environment transitions, point lights. The volumes and paths are [disc/volumes.h](../disc/volumes.h)'s |
| `collision.h`, `collision_query.h` | the level's collision mesh, and the queries the game runs on it (rays, spheres, capsules), in the PS2's arithmetic ([common/ps2_float.h](../../common/ps2_float.h)) or the host's |
| `occlusion.h` | precomputed visibility: the grid of 4-unit cells and their masks, the octant override, the gameplay mappings and how each terrain fragment, tie and moby resolves to its bit |
| `cameras.h` | the level's camera records and their parameter blocks |
| `font.h` | the three bitmap fonts' glyph tables, found in the level program by the call sites that print text |
| `hud.h` | the HUD's icons, frames, palettes and textures across its five banks |
| `pif.h`, `spaceships.h` | PIF pictures; the player's ship files |
| `known_games.h` | the check every reader makes: whether this module knows a game's layouts |

Images decode through [../image.h](../image.h), shared with the geometry.

## Depends on

`assets` (the byte reader, the versions, the images), `assets/disc` (the
level program's sections, which `font.h` scans) and `common` (`ps2_float.h`
for the console's arithmetic in the collision queries). No third-party
library.

## State and threads

None of its own. The readers are functions of the bytes they are given and
return values. `GameplayFile` and `PifImage` borrow their bytes, so the caller
keeps those alive; `HudSet` copies its tables and banks. `OcclusionState` is
the per-frame occlusion state of one level, owned and updated by its caller.
Any thread may call any of it; one object is not shared between threads
without the caller's own lock.

## Errors

A reader throws `AssetError` (`assets/bytes.h`) with a message naming the
part that is wrong when its input is damaged, cut short, or from a game whose
layout is not known. A section the level may lack reads as empty, and a
camera block too short for its class reads as nothing. The collision queries
return nothing for no hit and for a query outside the grid. Nothing is
logged.

## Configuration

None: it reads no setting and no `OPENRAC_*` variable.

## Tests

| ctest | Proves |
|---|---|
| `assets_world_collision` | the collision block reader on a synthetic block, and the queries on hand-built meshes |
| `assets_world_gameplay` | the gameplay file of a small invented level: its section table, level settings, moby instances and classes, and the pvar blocks with the loader's moby links and shared data |
| `assets_world_occlusion` | occlusion on a hand-made grid: the tree and its cells, the octant override, the mappings and how objects resolve to visibility bits |
| `assets_world_font` | the glyph tables found through the printing wrappers' call sites in a synthetic level program, and text widths |
| `assets_world_images` | PIF pictures, the spaceships files and the HUD's banks, on small invented pictures |

## Further reading

- [docs/engine/formats/LEVEL.md](../../../docs/engine/formats/LEVEL.md): the level files, the
  gameplay file among them.
- [docs/engine/formats/COLLISION.md](../../../docs/engine/formats/COLLISION.md): the collision
  block, and the editor's expanded leaves and offset tables.
- [docs/engine/formats/OCCLUSION.md](../../../docs/engine/formats/OCCLUSION.md): the occlusion grid
  and mappings.
