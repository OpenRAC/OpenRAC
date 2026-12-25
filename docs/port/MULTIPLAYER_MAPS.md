# Multiplayer map files

A multiplayer map file holds a player's own map for *Up Your Arsenal*'s online play. The editor
writes it (**Share Map**), a server offers it, and the game downloads it by itself.

- [How it works](#how-it-works)
- [What keeps it safe](#what-keeps-it-safe)
- [The file](#the-file)
- [The blocks](#the-blocks)
- [How the game uses it](#how-the-game-uses-it)

## How it works

1. The maker edits one of the ten online maps in OpenRAC Editor and presses **Share Map**.
   They put the file in a release of a repository of their own and list it like a mod. After a
   maintainer's look the map is under Planets on [openrac.dev/mods](https://openrac.dev/mods).
2. A server with `CUSTOM_MAPS=true` takes the maps from there by itself. Its owner can also put a
   `.openrac-map` file into the server's `maps` folder.
3. A player picks the map in CREATE GAME. Everybody who joins gets the file by itself.
4. START works when everybody has the map.

The option is off by default. A server with it off sends nothing about maps, and the game shows
nothing about them.

Custom maps are for one player on each console. Two players on a split screen can use the disc's maps
only: the game has another copy of each map for them, which the file does not change.

A map always stands on one of the disc's maps 40 to 49, its **base map**. It runs that map's
program and can use only the kinds of objects that map has. The same file works for the European
and the USA disc: the data it changes is the same on both.

## What keeps it safe

A map comes from a stranger, so the file holds numbers and pictures, never code or game data.

- It has no scripts, no file names, no addresses and no raw game settings. An object is "a copy of
  object 12, here".
- The game checks every number before it uses any: counts, places in a table, finite floats, sizes.
  One wrong number refuses the whole file.
- The file is at most 32 MiB. The game takes it only from the server it is logged in to, over the
  same pinned key, and checks its SHA-256.
- Nothing of the disc is in the file. An unchanged part is a reference to the player's own disc.
- The map's SHA-256 is part of the game data check, so all players in a room have the same map, with
  the same parts of it in the game.
- `--mods` folders stay refused online.

## The file

All numbers are little endian. `f32` is a finite float: not a NaN and not infinite. Bytes marked
*zero* must be zero.

| At | Type | What |
| --- | --- | --- |
| 0 | 8 bytes | `ORACMAP1` |
| 8 | u32 | Size of the whole file |
| 12 | u16 | Base map, 40 to 49 |
| 14 | u16 | zero |
| 16 | 32 bytes | Name: 1 to 20 characters, then zeros |
| 48 | 32 bytes | Maker's name: 0 to 31 characters, then zeros |
| 80 | u32 | Number of blocks, 1 to 16 |
| 84 | 12 bytes | zero |
| 96 | 16 bytes each | Blocks: tag (4 letters), offset u32, size u32, zero u32 |

Names use the characters from space to `~`. They do not start or end with a space.

Blocks stand one after another in the table's order. The first starts where the table ends. Each
starts at a multiple of 16, with zeros between, and the last one ends the file. A tag appears once.
An unknown tag refuses the file with "This map needs a newer OpenRAC". Every block is optional, but a
file needs at least one of `OBJS`, `AREA`, `SPWN`, `SETT`, `COLL`, `TERR`, `TIES`, `SHRB`.

## The blocks

### OBJS: objects

| Type | What |
| --- | --- |
| u16 | Number of objects in the base map (must match) |
| u16 | Deleted objects |
| u16 | Changed objects |
| u16 | Added objects |
| u16 each | The deleted objects' numbers, rising; then zeros to a multiple of 4 |
| 56 bytes each | The changed objects, by rising number, then the added ones |

| At | Type | An object |
| --- | --- | --- |
| 0 | u16 | Changed: its number. Added: the object it copies |
| 2 | u16 | The object it takes its class and settings from, mostly the same number |
| 4 | s16 | Group, or -1 |
| 6 | u16 | zero |
| 8 | 3 f32 | Place |
| 20 | 3 f32 | Turn, in radians |
| 32 | f32 | Scale, above 0 |
| 36 | s32 | Draw distance |
| 40 | s32 | Update distance |
| 44 | s32 | Light set |
| 48 | 3 u8 | Colour |
| 51 | u8 | zero |
| 52 | u32 | zero |

The setup object, the flags, the bases and the node columns can move. They cannot be deleted,
copied or change their class. At most 1,351 objects.

- All numbers name objects of the base map, also deleted ones: an added object can copy one.
- An added object gets the lowest free spawn id from 0 to 2,047, so it is the same for everybody.
- A light is a number below the base map's count of light sets, or one its own objects have.
- An object that another one links to cannot be deleted.
- All changes together add at most 512 KiB to the base map's gameplay data.

### AREA: areas

u16 changed, u16 added, then 52 bytes each:

| At | Type | An area |
| --- | --- | --- |
| 0 | u8 | Kind: 0 box, 1 ball, 2 cylinder, 3 pill |
| 1 | u8 | zero |
| 2 | u16 | Changed: its number. Added: the area it copies, or 0xFFFF |
| 4 | 9 f32 | The three axes, x y z each |
| 40 | 3 f32 | The centre |

Changed areas rise by kind, then number. An added area gets the next free number of its kind. Areas are never deleted: the game finds them by
number.

### SPWN: spawn points

u16 count, 8 to 64, then a u16 for each: the number of a box, an added one too. No box twice.

### SETT: sky, fog and death height

u8 background red, green, blue, zero; u8 fog red, green, blue, zero; f32 fog near, fog far, near
strength, far strength, death height.

### COLL: the ground players stand on

The whole collision block, as steps over the base map's own one.

| Type | What |
| --- | --- |
| 32 bytes | SHA-256 of the result |
| u32 | Size of the result |
| u32 | Number of steps |
| steps | u32 `kind << 30 \| length`, then what the kind needs |

Kind 0 is the maker's bytes: they follow, then zeros to a multiple of 4. Kind 1 copies from the base
map's block: a u32 offset follows. Kind 2 is zeros. No length is 0.

The result is checked as a tree: every slab, row and leaf inside the block, every face on a vertex
its leaf has. The head can name two groups of walls that stop only players. A part of
them has at most 256 points and 1,024 triangles. The expanded form of the
single-player editor is refused.

### PHOT and PLAN: the menu pictures

256 colours of 4 bytes (RGBA, 255 is solid), then one byte for each pixel, rows from the top. `PHOT` is
256 x 128, `PLAN` is 256 x 256.

### TERR: the ground players see

| Type | What |
| --- | --- |
| 32 bytes | SHA-256 of the base ground's places (below) |
| u16 | Own pictures, 64 at most |
| u16 | Materials, 512 at most |
| u32 | Own points, 1,000,000 at most |
| u32 | Draws, 8,192 at most |
| u32 | Runs in all draws |
| u32 | Own triangles in all draws, 1,000,000 at most |
| pictures | u16 width, u16 height (8 to 512, powers of two), then RGBA bytes |
| materials | u16 picture, u8 wrap across, u8 wrap down |
| points | 3 f32 place, 2 f32 picture place, 4 u8 colour |
| draws | u16 piece, u16 material, u32 runs, u32 own triangles |
| runs | u32 first, u32 count: triangles of the base ground, in the draws' order |
| triangles | 3 u32 points, in the draws' order |

- A material's picture is the number of the base map's `terrain_NNNN`, or `0x8000 +` the number of an own
  picture. Wrap is 0 to repeat and 1 to hold the edge.
- The base ground is the extracted level's `terrain.glb`: all its nodes, their primitives and their
  triangles, in order, numbered from 0. A triangle's three corners are `3 * number` and the next two.
- The SHA-256 is over the corners' places in that order, 3 f32 each.
- A point number with the top bit set is a corner of the base ground.
- A point's colour is 128 for 1.0. Points have no normals: the game works them out.
- Draws with the same piece number make one piece. Pieces rise from 0 to 4,095. A piece with a
  number the base ground has is hidden and shown with that one; a higher one is always drawn.

### TIES and SHRB: buildings and plants

u16 number of instances in the base map (must match), u16 removed, u16 changed, u16 added; the removed
numbers, u16 each, rising, then zeros to a multiple of 4; then 52 bytes each for the changed and the
added:

| At | Type | An instance |
| --- | --- | --- |
| 0 | u16 | Changed: its number. Added: the instance it copies |
| 2 | u16 | zero |
| 4 | 12 f32 | The three axes and the place, x y z each |

At most 4,096 of each kind on a map.

## How the game uses it

- `port/assets/online_map/` reads and checks the file and makes the changed data. It uses no game code,
  so it has its own tests, also with damaged files.
- `port/game/rac3-pal/mp_map_store.cpp` downloads the file on its own thread and keeps it.
- The gameplay data and the collision change in memory, right after the game unpacks its own
  (`host/mp_custom_map.c`). Nothing on the disc or in the disc's sector lists changes, so the next
  stock map is the disc's. The new collision lies outside the console's 32 MB, which the largest maps
  fill.
- The ground, buildings and plants become a folder like a pack's level folder, written by the game
  itself in the player's cache.
- The game keeps downloaded maps in `custom-maps` in its data folder, by SHA-256, 1 GiB at most. The
  oldest go first.
- Matches on these maps give no ranked results.

The messages between the game and the server: "Custom maps" in
[MP_PROTOCOL.md](../../port/game/rac3-pal/docs/MP_PROTOCOL.md).
