# Mods: plugins, the SDK and the launcher

Named map mods have their own data-pack format (3), export workflow and startup
settings: [Map mods](https://github.com/OpenRAC/OpenRAC-Editor/blob/main/docs/MAP_MODDING.md). The launcher installs them as
packs; a map session uses a fresh game with campaign saves disabled.

How a mod changes what the native port does without being built into it: a
**native mod** is a shared library the port loads at start, through a small
versioned C interface; a **data mod** is a pack of textures, models, level
edits or sound, which the level editor and the overrides packs already cover ([extractor/MODDING.md](../../extractor/MODDING.md),
[extractor/AUDIO_MODDING.md](../../extractor/AUDIO_MODDING.md)). The launcher installs both,
switches them on and off, orders them and shows why one was not loaded. A
player who wants the game as the console plays it leaves the **Mods** switch
under Play off (the default) and nothing is loaded (Purist mode).

Mods live outside OpenRAC: [OpenRAC/openrac-mods](https://github.com/OpenRAC/openrac-mods)
holds Ratchet & Clank's, starting with the lock-strafe that was an option of
the port's own until 2026-10-21. The SDK to write one is [sdk/](../../sdk/README.md).

**Two kinds of documentation** (decided 2026-10-21). For modders, the
stable layer is documented in [sdk/docs](../../sdk/docs/README.md), shipped in
the SDK's archive: getting started, the manifest, settings, the hook model with
its stable ids, native mods in C and C++, script mods, packaging and releases,
install from a link, where mods live, troubleshooting, and an API reference
generated from the SDK's headers, bindings and type files
([sdk/tools/gen_reference.py](../../sdk/tools/gen_reference.py), checked in
CI). This page is the design and the internals: why things are as they are,
and how the port, the launcher and the generators do them. Marked
**experimental** in both: the behaviour catalogue and anything that names the
game's internals (moby classes and pvars, the fields exposed to scripts, game
functions and addresses), which follow the decompilation. Guides to the port's
internals wait for its move to C++.

Status words as in [DESIGN.md](DESIGN.md): **decided**, **proposed**, **open**.

## 1. What is decided (2026-10-21)

1. **The port stays the console's game; changes of play are mods.** What a
   mod does is not an option of the port. The port carries only the hook
   points a mod needs, and with no mod hooked they run the game's own code,
   so the game without mods is the retail game (and the game fixes of the
   Differences page, which stay the port's: they are switched there).
2. **A native mod is a shared library with a C interface**: `.dylib` on
   macOS, `.so` on Linux, `.dll` on Windows, exporting `openrac_mod_query`
   and `openrac_mod_load`. Everything it uses of the port comes through one
   table of functions the port hands it (`openrac_api`), never by linking
   against the port's own symbols. So a mod is built once per platform
   against the SDK's headers alone, as Reloaded-II's and BepInEx's plugins
   are built against an interface and not against the game.
3. **A mod only changes the game where the port lets it: named hook
   points.** A hook point is a game function the port's build declares
   hookable (`hook` in a version's `libraries.tsv`, as `wrap` is today). Its
   C is kept as `<name>__game`, and hostgen writes the function itself: it
   calls the mod's replacement when one is hooked, the game's C otherwise
   (section 4). A mod asks for a hook point by its name and signature; one
   the port does not have, or whose signature differs, is refused at load
   with the reason. There is no patching of machine code.
4. **One file says what a mod is, `openrac-mod.json`**, the same name as the
   overrides packs' manifest, with `"format": 2` (section 3). The launcher and
   the port check it by the same rules.
5. **The launcher writes the list, the port reads it.** The mods a game loads,
   their order and their settings are `<data>/plugins/plugins.json`, written
   by the launcher; the port writes back what it did with each one,
   `<data>/plugins/status.json` (section 5).
6. **Versioned, refused rather than guessed.** An interface version the port
   does not have, another game or disc, a platform the mod has no library
   for, a missing dependency or a conflict: the mod is not loaded, the game
   starts without it, the log and `status.json` say why, and the launcher shows
   it beside the mod.
7. **A crash names the mods.** The session log's header lists the mods
   loaded, and a crash report lists them and names the one whose code was
   running where the address lets the port tell (section 7).
8. **Purist mode loads no mods**: `--no-mods`, which the launcher passes while
   the Mods switch under Play is off. Enhanced graphics, listed in the Mods
   tab, stays off too (its `enhanced_rendering` setting is kept).

## 2. Where things are

```
OpenRAC
├── sdk/                               the SDK (section 8)
│   ├── include/openrac/openrac_mod.h  the interface: openrac_api, the entry points
│   ├── include/openrac/games/rac1.h   Ratchet & Clank's hook points and their signatures
│   ├── bindings/<game>.json           each game's hook points and fields (gen_binding.py)
│   ├── api/                           the ABI locks, and members.tsv: each member's area
│   ├── cmake/                         find_package(OpenRACMod): openrac_add_mod()
│   ├── template/                      a mod to copy
│   ├── examples/frame-counter/        a mod that uses each part of the interface
│   └── tools/                         package_mod.py (a mod's .zip), new_api.py and
│                                      bump_api.py (a new call, the version: MOD_API.md)
├── port/game/common/mods.{h,cpp}      the loader: the list, the checks, dlopen, the hooks
├── port/game/common/mod_api/          the table's calls, one file per area (MOD_API.md)
├── port/game/<game>/built_in_mods.cpp the mods built into the port (always loaded, even with
│                                      --no-mods; their settings are `<prefix>_<key>` lines of
│                                      the settings file, changed live from the game's menu or
│                                      the launcher): rac1's and rac2's keyboard_mouse
│                                      (KEYBOARD_MOUSE.md)
├── port/game/common/mod_manifest.*    manifests and the list, read and checked (tested alone)
├── port/game/<version>/libraries.tsv  `hook` rows: the hook points of each disc
└── launcher/core/src/plugins.rs       the launcher's side: install, list, order, settings

<install>/active/<game>/data/          a game's set-up folder (launcher/docs/INTEGRATION.md)
├── plugins/
│   ├── plugins.json                   the launcher's list: order, on or off, settings
│   ├── status.json                    the port's answer at its last start
│   └── <id>/                          one native mod, as installed
│       ├── openrac-mod.json
│       └── lib/<platform>/<library>
├── overrides/                         the data packs (unchanged: extractor/overrides.py)
└── mods/<version>/                    the packs stacked for one disc (unchanged)
```

`plugins/` is the game's, not a version's, as `overrides/` is: a mod lists the
discs it supports, and one mod folder serves both of a game's discs. The
folder is the player's own (in the install folder, a per-user folder by
default) and only the launcher writes it; the port reads it and writes
`status.json`.

**Where that is on each system.** The install folder is the launcher's
setting (Settings, "Install folder"); everything above lives in it, with the
player's games, and never beside a program. The launcher's own folder (an
AppImage, the macOS app, the Windows installer's folder) is read-only and
replaced by an update, so nothing a player adds goes there. Unless the player
chose another, the install folder is:

| System | Install folder | A game's mods |
|---|---|---|
| Linux (AppImage, deb, rpm, a checkout) | `~/OpenRAC` | `~/OpenRAC/active/rac1/data/plugins/` |
| macOS | `~/OpenRAC` | `~/OpenRAC/active/rac1/data/plugins/` |
| Windows | `%USERPROFILE%\OpenRAC` | `%USERPROFILE%\OpenRAC\active\rac1\data\plugins\` |

and when that folder cannot be made, the launcher's per-user data folder
(`~/.local/share/dev.openrac.launcher` on Linux, `~/Library/Application
Support/dev.openrac.launcher` on macOS, `%LOCALAPPDATA%\dev.openrac.launcher`
on Windows). The launcher's Settings show the folder in use.

**Neither side guesses.** The launcher starts the game with `--data <data>`
and `--plugins <data>/plugins/plugins.json` (or `--no-mods` in Purist mode),
the same in an installed launcher and a checkout; the port reads only what
those name and writes `status.json` beside the list. Run by hand without
`--plugins`, the port reads `<data>/plugins/plugins.json`. Nothing of a
source tree is read at run time.

**Android** carries the game inside the app and runs it there. A native mod
loads there when its release has an `android-arm64` build (the SDK's
workflow makes one with the NDK); one built before that shows in the Mods tab
as not built for this platform until its next release. The game opens the
library read-only, as Android 14 asks of code an app loads from its own
files. Script mods and data packs work there as elsewhere.

## 3. The manifest: `openrac-mod.json`

```jsonc
{
  "format": 2,                           // 1 is a data pack (extractor/MODDING.md)
  "id": "lock-strafe",                   // lower case, digits and hyphens; the folder's name
  "name": "Lock-strafe",
  "version": "1.0.0",                    // semantic version
  "author": "OpenRAC contributors",
  "description": "Strafe as in the later games: ...",
  "license": "GPL-3.0-or-later",
  "homepage": "https://github.com/OpenRAC/openrac-mods",
  "api": "1.0",                          // the interface it was built for (section 6)
  "games": { "rac1": ["pal", "ntsc"] },  // game id: the discs (game.json versions)
  "plugin": {                            // the library for each platform it was built for
    "macos-arm64": "lib/macos-arm64/lock_strafe.dylib",
    "macos-x86_64": "lib/macos-x86_64/lock_strafe.dylib",
    "linux-x86_64": "lib/linux-x86_64/lock_strafe.so",
    "windows-x86_64": "lib/windows-x86_64/lock_strafe.dll"
  },
  "hooks": ["Pad_ProcessReport", "Hero_TurnToHeading"],   // the hook points it takes
  "settings": [
    { "key": "mode", "name": "Mode", "type": "choice", "default": "lock",
      "choices": [ { "value": "lock", "name": "Lock with weapons" },
                   { "value": "hold", "name": "Hold L2 or R2" } ],
      "description": "..." }
  ],
  "requires": [ { "id": "some-library-mod", "version": ">=1.2.0" } ],
  "conflicts": [ { "id": "other-strafe", "reason": "both take L2 and R2" } ],
  "load": { "after": ["camera-tweaks"], "before": [] }
}
```

| Field | Required | Rule |
|---|---|---|
| `format` | yes | 2. A format-1 file is a data pack and goes to `overrides/` |
| `id` | yes | `[a-z0-9]+(-[a-z0-9]+)*`, at most 64 characters, the installed folder's name |
| `name`, `version` | yes | `version` is `MAJOR.MINOR.PATCH` with an optional `-suffix` |
| `author`, `description`, `license`, `homepage` | no | shown in the launcher; `homepage` only if `https://` |
| `api` | yes, with `plugin` | `MAJOR.MINOR`: the interface's version the mod was built against |
| `games` | yes | at least one game, each with at least one version. Several games: one mod for each of them (below) |
| `plugin` | no | platform → path inside the mod. Platforms: `macos-arm64`, `macos-x86_64`, `linux-x86_64`, `linux-aarch64`, `windows-x86_64`, `windows-arm64`, `android-arm64`. Without it the mod is data only (not used yet: section 10) |
| `hooks` | no | the hook points the mod takes, each by its id (`rac1.player.take_damage`) or an alias (`Hero_TakeDamage`; section 4). The launcher shows which mods share one; the port warns about a hook a mod takes but does not list; `package_mod.py` refuses one the SDK's table (`bindings/<game>.ids.lock`) does not have |
| `settings` | no | the mod's settings (below) |
| `multiplayer` | no | what the mod is to a multiplayer party (interface 1.14). `gameplay`, the default: it must be the same in every game of a party, its id, version and settings. `input`, `cosmetic`: each player's own. `solo`: it cannot be played in a party at all |
| `reads_games` | no | the games whose data folders the mod reads (interface 1.33, `openrac_api.game_data_dir`): a list of game ids (`"rac2"`). The running game needs no entry; another game's folder is refused unless it is named here. Read only: the mod keeps its own files in its data_dir |
| `requires` | no | mods that must be on and load before it; `version` is `>=X.Y.Z`, `=X.Y.Z` or absent |
| `conflicts` | no | mods it cannot run with; either side may list the other |
| `load` | no | `after` and `before`: ids it should load after or before when both are on (an order hint the launcher applies when a mod is installed or switched on) |
| `tool` | no | `{"page": "ui/index.html"}`: an HTML file inside the mod, shown as its own page in the launcher (section 9, "A mod's page"). A mod with only a page is never loaded by the game |
| `touch` | no | (1.13) a `.json` file in the mod with touch buttons and icons ("Touch controls" below) |

A setting is `{key, name, type, default, description?}` with `key` in
`[a-z0-9_]+`, and by type:

| `type` | Extra | Value in `plugins.json` |
|---|---|---|
| `bool` | | `true` / `false` |
| `int` | `min`, `max` | an integer |
| `float` | `min`, `max`, `step` | a number |
| `choice` | `choices`: `[{value, name}]`, two or more | one of the values (a string) |
| `string` | `max_length` | a string |
| `keybind` (1.2) | `binds` (1 or 2, default 2), `group` | up to `binds` names of `openrac/keys.h`, comma-separated: `"KeyW,ArrowUp"`; `""` binds nothing |

A `string` setting's default may be the placeholder `"${player_name}"`, the
launcher's Multiplayer name (Settings, General; the game also gets it as
`OPENRAC_PLAYER_NAME`, section 9). The launcher shows the current name as the
default and as the value until the player sets one, so a changed Multiplayer name
shows at once; "Reset to default" stores the placeholder again, not the name. A
value the player saved is never replaced. The port and the mod read the raw value,
so a mod treats a value that is still `${player_name}` as unset and falls back to
`OPENRAC_PLAYER_NAME`. It is the only placeholder.

A setting of a mod for several games may say `"games": ["rac1"]`, the games of
the mod's it is for: the launcher shows it in those games only, and the port gives
it its default in the others (`resolve_settings`), whatever the list says.

A `keybind` names keys by where they are, as the web's `KeyboardEvent.code`
does (`KeyW`, `Space`, `ShiftLeft`, `Digit1`, `ArrowUp`), mouse buttons
(`MouseLeft`, `MouseRight`, `MouseMiddle`, `MouseBack`, `MouseForward`) and
the wheel (`WheelUp`, `WheelDown`, `WheelLeft`, `WheelRight`). The launcher
shows it as "press a key" buttons and marks an input bound to two keybinds of
the same `group` (settings without one share the group `""`). The manifest
may also list `"presets": [{"id", "name", "values": {key: value}}]`: buttons
over the settings that set several at once, of any type, each value one its
setting takes. A preset covers the mod's keybinds and every setting one of its
presets names; of those, the ones it does not name go back to their defaults.
The launcher adds a Default button of its own, unless a preset's id is
`default`; the port and `package_mod.py` check the values as the launcher does.

A setting of a gameplay mod may say `"multiplayer": "own"`, each player's (a trace, a
spoiler log), or `"multiplayer": "host"`, not compared because the host's rules bring it (a
seed). The others must match the host's for a player to join, but for a `keybind` and a string
that defaults to `${player_name}`: those are each player's own without saying so. A mod code leaves
out what a party does not compare, the same list, so applying one always makes two games match.

A value that is missing, of the wrong type or out of range is the default
(the port logs it). Settings count from the game's next start.

### A mod for several games

A mod whose `games` names several games is one mod: one manifest, one release
(each platform's archive holds one library with every game's code), installed in
each game's `plugins/` from the same link. The port checks the game and disc as
for any mod, and gives the mod `openrac_api.game`, by which its load picks that
game's code. Its `hooks` name each game's hook points by id (an id names its game;
the launcher and the port count only the running game's), and a setting it cannot
honour in a game says which games it is for (above). openrac-mods'
[docs/MULTI_GAME.md](https://github.com/OpenRAC/openrac-mods/blob/master/docs/MULTI_GAME.md)
lays out such a mod's sources.

### Data packs in a party

`stack.json` in a stacked folder (`--mods`) says of each layer whether it
changes the game (`"gameplay"`: gameplay data, collision or a level's sectors, or
a map) and, if it does, its `"digest"`: a SHA-256 of those files of the pack, so
the same pack is the same number on either disc. `packs_info` and `packs_entry`
(interface 1.14) list those layers, and a party compares them as it does gameplay
mods. A pack of looks alone (textures, models, terrain) draws in the port only, is
each player's own, and is not listed.

### Assets

`"assets": "assets"` names a folder inside the mod (relative, with `/`) that
carries its own data. While the mod is loaded, the game reads each level from
its `assets/level_NN/` before the extracted level, by the same relative path: a
texture or a mesh there takes the place of the level's own, and a model there
names the level's textures it does not carry by their usual paths. The mods
loaded last come first, and every mod comes before the data packs (`--mods`).

`assets/level_NN/classes.json` adds render classes, or replaces the level's
of the same id, in the form of the level manifest's `"classes"`:
`{"moby": {"1234": {"mesh": "mobys/my_weapon.glb", "scale": 1}}}` (also `"tie"`
and `"shrub"`). Every class needs a `mesh`, read from the mod's folder; a
broken `classes.json` stops the level from loading, with the reason in the log.
The original manifests are never changed. `package_mod.py` checks the folder
and packs it whole (hidden files left out).

Going Commando's ship paints past the disc's 18 (numbers 18-255: the port reads
the paint as 8 bits of the ship's word, 16-23, where the disc reads 5) are a
mod's: `assets/level_NN/textures/ship_paint_18.png` onwards, in order (the first
one missing ends the list). The level draws the ship with the paint the game
names; the port loads nothing from the disc for these numbers. A mod puts a
paint on sale with `vendor_row_add` (mask `0x1F0000`, value `paint << 16`, its
price, skill points and name): the Ship Shack's list holds 54 rows, so with the
mods' rows it shows a window of them all that moves with the cursor. Its icon's
colour is `vendor_paint_color_set`'s (the game's table has the disc's paints).

### Touch controls

On a touch screen the pad can show action buttons with icons (drawer:
"Action buttons"; off shows the DualShock's buttons). The buttons change with
what the game is doing. Contexts: `foot`, `clank`, `giant_clank`, `swim`,
`grind`, `hoverboard`, `ship`, `jet`, `turret`, `cutscene`, `minigame`, `menu`,
`map`, `dialog`, `vendor`, `front_end`, `default` (rac2 also `look_around`). The sets are JSON in
`port/game/common/touch/sets/` (`common.json`, then `<game>.json`). A mod adds
its own on top:

```jsonc
{
  "contexts": {
    "kart": {                          // a new context
      "extends": "base",               // plus base's buttons (map, pause)
      "actions": [
        { "id": "go",    "icon": "kart_go", "press": ["cross"], "size": "large" },
        { "id": "hop",   "icon": "jump",    "press": ["r1"], "then": ["cross"] }
      ]
    },
    "foot": {                          // one button added to the game's
      "actions": [ { "id": "kart", "icon": "kart_go", "press": ["l3"], "when": "near_kart" } ]
    }
  },
  "icons": { "kart_go": "touch/kart_go.svg" }
}
```

An action needs `id`, `icon` and `press` (`cross`, `circle`, `square`,
`triangle`, `l1` .. `r3`, `start`, `select`, `up` .. `right`). Optional:

- `then`: buttons added 50 ms later, for a combo. A quick tap still plays it.
- `size`: `large`, `medium` or `small`.
- `side`: `arc` (right thumb), `left` (above the stick), `top` or `hint`.
- `at`: its own arc place, `0` to `7`, so it stays put across contexts. The
  game's sets give each button one place (cross 0, circle 1, triangle 2,
  R1 3 and 5, square 4). Without `at` it takes the next free place. With
  `"side": "left"` it is a place beside the stick, `0` (lowest) to `2`.
- `when`: shown only while this hint is up, in the `hint` places unless
  `side` says otherwise.
- `instead`: with `when`, takes this button's place and size while the hint
  is up. rac1 uses it for "press triangle" prompts: hints `board`, `buy` and
  `use` replace quick select.
- `toggle`: a tap holds it until the next tap.
- `wide`: a pill, for a wide icon.
- `stick`: sliding the held finger pushes the left stick (quick select ring).

`"dpad": true` on a context shows a d-pad instead of the stick. An action
with an existing `id` replaces it; `"replace": true` clears the context
first. Icons are SVG; `#ff8000` is drawn in the game's accent, the rest white.

The manifest's `"touch"` names the file. From code (1.13): `touch_define`
adds a set, `touch_icon` an icon, `touch_push(mod, context)` shows a context
until it pushes null (the last mod wins), `touch_hint(mod, hint, on)` sets a
hint. Scripts have the same under `openrac.`. A context shows after 6 frames,
a hint after 3, and the buttons wait until no finger is on them.

## 4. Hook points

A native mod does not have to take a game hook point. Common host callbacks such as
`openrac_api.on_pad` and `openrac_api.on_tick_boundary` are independent of the
per-game hook catalogue, and work in every game.

**Each game has its own table.** rac1's hook points are below. Ratchet & Clank:
Going Commando's are `rac2.<area>.<name>`, in
[sdk/bindings/rac2.json](../../sdk/bindings/rac2.json) (its lock
`rac2.ids.lock`), with `hook` rows in `port/game/rac2-ntsc/libraries.tsv` and
the same functions' rows in `rac2-pal` and `rac2-ntsc2` (the names
`release_carry.py` pairs them by), the C header `openrac/games/rac2.h` and the
script binding `port/game/rac2/script_binding.c`; they are anchored on the
NTSC-U v1.01 disc. A rac2 hook point that does a rac1 one's job keeps its
`<area>.<name>` (`rac1.player.take_damage`, `rac2.player.take_damage`), so a mod
for both games reads alike in each (section 3, "A mod for several games").
Ratchet & Clank: Up Your Arsenal's are `rac3.<area>.<name>`, in
[sdk/bindings/rac3.json](../../sdk/bindings/rac3.json) (`rac3.ids.lock`), with
`hook` rows in `port/game/rac3-pal/libraries.tsv`, carried to `rac3-ntsc` by
`release_carry_rac3.py` (NTSC-U's functions given PAL's prototypes through
`release/release.json`'s `signatures`), the C header `openrac/games/rac3.h` and
the script binding `port/game/rac3/script_binding.c`; they are anchored on the
PAL disc. Most are level functions: one catalogue row
(`config/levels/functions.tsv`) is one function in every level that has it, so
one hook point. A rac3 hook point that does a rac2 one's job keeps its
`<area>.<name>` (`rac2.item.give`, `rac3.item.give`).
`gen_binding.py` with no game named writes every table's files.

A hook point is declared in a disc's `libraries.tsv`, in the `port` column:

```
func_L00_002124E8	hero	Hero_TurnToHeading	hook	eases the facing toward the move yaw: ...
```

and hostgen writes, in the generated `hooks.c`:

```c
static void* hook_func_L00_002124E8;
void func_L00_002124E8(int a0, float a1, float a2, float a3) {
    if (hook_func_L00_002124E8 != 0) {
        ((void (*)(int, float, float, float))hook_func_L00_002124E8)(a0, a1, a2, a3);
        return;
    }
    func_L00_002124E8__game(a0, a1, a2, a3);
}
```

with the table the loader binds (`openrac_game_hook_points`): the name of the
third column, the function's symbol, its signature and the slot. The name is
the hook point's name for mods, the same for every disc of a game (rac1/pal's
`func_L00_002124E8` and rac1/ntsc's `FUN_L00_00211e30` are both
`Hero_TurnToHeading`), so a mod names it once. With no mod on it the slot is
null and the game's C runs: one load and a branch the processor predicts.

**Ids and aliases.** Every hook point has a **permanent id**, in lower case:
`<game>.<area>.<name>` (`rac1.pad.process_report`, `rac1.player.turn_to_heading`,
`rac1.camera.follow.apply_overrides`, `rac1.moby.bolt.update`). Its other
names are **aliases**: the name in `libraries.tsv` (`Hero_TurnToHeading`),
each disc's symbol (`func_L00_002124E8`, `FUN_L00_00211e30`), and every name
it has had before. The port's loader, the C++ layer and the scripts take
either, and `status.json` and the launcher speak in ids. The decompilation's
names will change (the port's C++ refactor renames functions); ids do not:

- [sdk/bindings/rac1.json](../../sdk/bindings/rac1.json) gives each hook point
  of its own its id; the catalogue's get theirs by a rule (section 11);
- each hook point is **anchored** to its function's place on the first disc
  (`pal:L00:002124E8`), which a rename does not move;
- [sdk/bindings/rac1.ids.lock](../../sdk/bindings/rac1.ids.lock) keeps every
  id ever given, with its anchor and every alias it has had. The generator
  reuses an anchor's id and keeps its old aliases, refuses a table that gives
  a locked hook point another id or reuses an id, and fails when an id of the
  lock is no longer given. So **an id is never removed, reused or changed**,
  and a mod written today against `Hero_TurnToHeading` (or the id) binds
  after the function is renamed;
- the launcher carries the names-to-ids table
  ([launcher/core/src/hook_ids.json](../../launcher/core/src/hook_ids.json),
  generated) to tell two mods that name one hook point differently that they
  share it, and to skip a mod version whose `hooks` name an id its port does
  not have yet: it installs the newest version that has them all, or says the
  mod needs a newer launcher. Hook points come without a new mod interface,
  so the interface alone does not tell.

A new hook point (a hand-written `hook` row, for the item randomizer's item
grants for example) is a row in each disc's `libraries.tsv` and an entry in
the table with its id, as the six are; the generator adds it to the lock.

**One hook point over a function's level copies.** Some jobs are a function
of their own in each family of levels: the hero's whole update is
`coordinate_hero_frame_update` in levels 0, 4, 7, 9, 10, 13 and 17,
`update_hero_frame` in 1, 2, 5, 11, 12 and 15 and `HeroL03_FrameUpdate` in 3, 6,
8, 14, 16 and 18 (the same steps, each family's own calls). Each copy has a
`hook` row of the same name (`Hero_Update`), and the table's entry lists the
others under `"copies"` (per disc; their symbols are aliases, the anchor the
first's). hostgen writes them one slot: a mod's replacement runs whichever copy
the game calls, and its `original` runs that copy (hooks.c notes the copy for
the call). The copies must share a signature. Going Commando's bolt burst
(`rac2.bolt.spawn_pickups`) is the executable's `moby_spawn_bolt_pickups` and
its copy in every level's code, `part_spawn_bolt_pickups`, which the level copy
of the death handler and the scripted bursts call (`port/game/rac2-*/tables/call_copies.tsv`).

**Signatures** are written the same way on both sides: the return type, then
the parameters, from `void`, `i32`, `u32` (a game address too), `i64`,
`u64`, `f32`, `i16`, `u16`, `i8`, `u8` (`void(i32,f32,f32,f32)`). The SDK's
game header gives each hook point's name, signature and a typedef
(`OPENRAC_RAC1_HOOK_Hero_TurnToHeading`). A mod passes the signature it was
written for; a different one is refused, though `i32` and `u32` count as one:
they have the same width, and the discs' prototypes differ in them.

**Several mods on one hook point** chain, as hooks do in Detours or
MinHook: a mod's `hook()` call gets the function it replaces, the game's C
or the replacement of a mod loaded before it, and calls it to go on. So the
mod loaded **last** runs **first**, and the order on the Mods tab (first to
last) is the order they wrap the game in. A mod that does not call the
original takes the call for itself; two such mods on one hook point are
legal, but the launcher shows that they share it.

**The behaviour catalogue's hook points (experimental).** Every update
function of the behaviour catalogue is a hook point: 637 of them in
Ratchet & Clank, on both discs, covering 1,114 classes' updates (a function
several classes share is one hook point; its replacement tells them apart by
the moby's class, `oclass`, an `i16` at +0xA6). Their ids are permanent; what
is experimental is everything else about them: their names follow the
decompilation, and the catalogue's pvar names follow its structs, both of
which the C++ refactor will change. Section 11 says how they are made; the
catalogue itself, shipped in the SDK archive:

- **`sdk/catalogue/rac1/classes.json`**, the stable table for bindings (the Luau
  tier) and tools: per class, its update functions with their hook names
  (`Moby_<Class>_Update`, aliases of the ids), status and signature, the classes
  sharing each, and its pvar fields (name, offset, type, meaning). Its format is
  documented in [sdk/tools/catalogue.py](../../sdk/tools/catalogue.py) and changes only
  with its `format` number;
- `sdk/catalogue/rac1/behaviour.json` (everything, may grow), `behaviour.tsv`, and
  [BEHAVIOUR.md](../../sdk/catalogue/rac1/BEHAVIOUR.md) to read.

`python3 sdk/tools/catalogue.py write` regenerates them; `check` fails when stale.

Hook points are added as mods need them; adding one changes nothing for a
game without mods. Which exist is the game header in the SDK, and the port
writes them in `status.json`. A version's table names a hook point only where
that disc has the function; a mod for both discs that needs one the other
disc lacks is refused there, with the reason.

**What a hook point can be.** Any function of the game with C (translated
from the decompilation or from its assembly) can be made one, by a `hook` row
for its symbol; nothing else in the port changes. That covers the three ways
mods change behaviour:

- **wrap**: the replacement does something, calls `original`, and does more
  after (lock-strafe's camera and pad hooks);
- **replace**: the replacement never calls `original` (a moby class's
  behaviour written anew);
- **after** or **before** a named function: a wrap that does its work only on
  one side of the call.

A function the game reaches through a code address rather than by name (a
moby class's update in its class table, a callback the game registers) is a
hook point the same way: the registry of functions by address
(`functions.c`) points at the hook's function, so a call through the table
reaches the mod's replacement too. The behaviour catalogue's class updates are
hook points this way (above).

**A function the port wraps too** (a `wrap` row of its own beside the `hook`
row: NanotechBallUpdate, for the wide-screen orb fix) keeps the port's
function, and hostgen writes the hook as `<name>__hooked`, which the port's
function calls where it called `<name>__game`: the mod replaces the game's
code under the port's fix, and the fix holds for the mod's update too. The
same holds for each copy of a hook point with copies: the hero's move-state
setters (`Hero_EnterMoveState`) are each wrapped by the multiplayer stand-in's
guard (`rac1/host/hero_grab.c`), and the mod's setter runs under it.

**A function the port writes itself** (a `host` row beside the `hook` row:
rac1's effect quad, `FX_DrawWorldQuad`, `rac1/host/effect_quad.c`) is the
original the mod's replacement calls: the port's C is defined as
`<name>__game`, and hostgen writes `<name>`, which every caller reaches.

## 5. The list and the answer

`<data>/plugins/plugins.json`, written by the launcher (also by hand: it is
plain JSON):

```json
{
  "format": 1,
  "mods": [
    { "id": "lock-strafe", "enabled": true, "settings": { "mode": "lock" } }
  ]
}
```

The order of `mods` is the load order. A mod's folder that is gone drops out;
a folder that is not in the list is shown, off, at the end.

The port, at start, unless `--no-mods`:

1. reads the list (`--plugins FILE` names another, for tests; default
   `<data>/plugins/plugins.json`). No file, or no mod on: nothing else runs;
2. reads each enabled mod's manifest and checks, in this order: the format,
   the game and the disc, the interface's version, a library for this
   platform, the dependencies (on, and earlier in the list), the conflicts
   (with any mod on, either side's list). A mod refused here is not opened;
3. opens each library that passed, in the list's order; checks that
   `openrac_mod_query` gives the same interface version and id as the
   manifest; calls `openrac_mod_load`. A mod that returns non-zero (or asks
   for a hook point that is not there) is closed again, with its hooks
   undone, and the mods after it that require it are refused;
4. writes `<data>/plugins/status.json`:

```json
{
  "format": 1,
  "time": "2026-10-21T14:02:11+02:00",
  "game": "rac1", "version": "pal", "platform": "macos-arm64",
  "api": "1.0", "openrac": "0.9.0",
  "purist": false,
  "mods": [
    { "id": "lock-strafe", "version": "1.0.0", "state": "loaded",
      "hooks": ["Pad_ProcessReport", "Hero_TurnToHeading"] },
    { "id": "other", "state": "refused", "reason": "needs interface 2.0; this OpenRAC has 1.0" }
  ],
  "hook_points": ["Pad_ProcessReport", "Hero_UpdateMotionInput", "..."]
}
```

States: `loaded`, `refused` (a check failed: the reason says which), `failed`
(its library could not be opened, or its load returned an error: the reason
is the system's or the mod's own), `off` is not written (the launcher knows).

## 6. The interface

`sdk/include/openrac/openrac_mod.h` is the contract; this is its shape.

```c
/* The mod's library exports two functions, and may export a third. */
OPENRAC_MOD_EXPORT void openrac_mod_query(openrac_mod_info* info);      /* the interface it was built for, its id */
OPENRAC_MOD_EXPORT int  openrac_mod_load(const openrac_api* api, openrac_mod* mod);  /* 0: loaded */
OPENRAC_MOD_EXPORT void openrac_mod_unload(void);                        /* optional, at exit */
```

`openrac_api` is a table of functions and facts that the port fills:

| Part | What |
|---|---|
| `size`, `api_major`, `api_minor` | the table's size and version: a mod built for 1.2 checks `api_minor >= 2` before using a 1.2 function; the port refuses a mod built for a minor above its own |
| `game`, `version`, `openrac_version`, `platform` | `"rac1"`, `"pal"`, `"0.9.0"`, `"macos-arm64"` |
| `memory` | the base of game memory: a game address `a` is `memory + a`, for the life of the program |
| `log(mod, level, text)` | a line in the session log, prefixed with the mod's id |
| `fail(mod, reason)` | during load: the reason `status.json` gives when load returns non-zero |
| `setting_bool/int/float/string(mod, key)` | the mod's settings, checked against its manifest |
| `hook(mod, name, signature, replacement, &original)` | take a hook point (section 4) |
| `on_frame(mod, fn, user)` | `fn(user)` after each game tick (50 or 60 a second), in load order |
| `on_pad(mod, fn, user)` | `fn(user, port, report, size)` for each pad report before the game reads it: the report as the console's pad library gives it, which the mod may change |
| `function(name)` | a game function by its name in this disc's build (`func_001F9F90`, `FUN_001f9dc8`), or null |
| `function_at(address)` | the function at a code address, of the level loaded (the game's own function pointers) |
| `relocate_data(a)`, `relocate_level_data(level, a)` | a global's address in the code loaded now (guest.h's `OPENRAC_DATA`, `OPENRAC_LDATA`) |
| `loaded_level()` | the level whose program is loaded, -1 for none |
| `stack_push(size, &saved)`, `stack_pop(saved)` | room on the game's stack for a call that takes a pointer to a local |
| `input()` (1.2) | the keyboard and mouse for the tick about to run (`openrac_input`): each key by its USB HID usage, held and pressed since the last tick; the mouse's buttons, its motion since the last tick (raw while captured) and its wheel; whether the window has focus, the cursor is captured, the port's overlay has the input. Never null: without a window nothing is held |
| `input()->pointer_x/y`, `pointer_inside` (1.3) | where the cursor is over the game's 4:3 picture (the middle of a wider one), 0..1 each way: `x * 512`, `y * 416` is the game's 2D pixel, for a mod that lets the mouse point at the game's menus. Check `size` first |
| `take_input(mod, devices)` (1.2) | during load: `OPENRAC_INPUT_KEYBOARD` stops the port's own keyboard table driving pad 0 (WASD, Space, ...), so the mod presses the pad's buttons through `on_pad`; a gamepad goes on as before, the port's window keys stay its own |
| `capture_mouse(mod, capture)` (1.2) | any time: ask for the cursor captured (hidden, held in the window, relative motion) or let go. The port lets it go anyway while the window has no focus or its overlay or debug menu is open |
| `graphics()` (1.4) | any time: what the port draws with (`openrac_graphics`): OpenGL with its `gl_proc`, or Vulkan with its instance, device and queue. Backend none before the window opens |
| `on_views(mod, &source)` (1.4) | during load, one mod: draw views of the game besides the window's each frame (a headset's eyes, a 2D panel) and copy them into the mod's GL texture or VkImage; `begin` before, `end` once the frame is submitted, `closing` before the context goes ([sdk/docs/views.md](../../sdk/docs/views.md)). While a mod has views, Vulkan renders on the game's thread |
| `setup_vulkan(mod, &setup)` (1.4) | during load, one mod: make the Vulkan instance and device through the mod (OpenXR's `xrCreateVulkanInstanceKHR`, `xrCreateVulkanDeviceKHR`). The mod's manifest says `"vulkan_device": true`, so the mods load before the window; otherwise they load after it, as before |
| `menu_entry(mod, label, fn, user)` (1.5) | during load: an entry in the game's front-end menu (at most `OPENRAC_MENU_ENTRIES_MAX`, 4, for all mods together) that opens a page of the mod's own. `fn(user, &frame)` runs once a frame while it is open, with pad 0's buttons held and pressed (`OPENRAC_PAD_*`) and whether the page just opened; it returns `OPENRAC_MENU_STAY` or `OPENRAC_MENU_CLOSE`, and closing goes back to the menu it came from, as the game's back button does. While the page is open the game sees no button of pad 0. In Ratchet & Clank the entry is in the title's Options list (main menu, Options), after the port's own Video and Planets |
| `menu_rect(mod, x, y, w, h, rgba)`, `menu_text(mod, x, y, size, rgba, text)` (1.5) | only inside the mod's own page callback: a filled rectangle, blended by its alpha, and ASCII text in the port's 5 by 7 font (each character 6 by 8 pixels times `size`, 1 to 8; letters as capitals; `\n` starts a line) on the page, `OPENRAC_MENU_WIDTH` by `OPENRAC_MENU_HEIGHT` (512 by 448) pixels from its top left, stretched over the whole window. Colours are `OPENRAC_RGBA(r, g, b, a)`; the page starts each frame black. The page is drawn as the developer level menu is (a picture made on the CPU, `port/renderer/ui/canvas.h`), so it needs no renderer work of the mod's |
| `on_tick_boundary(mod, fn, user)` (1.6) | `fn(user, tick)` after vertical-blank handlers have run, for a safe snapshot boundary |
| `savestate_size()` (1.6) | the byte size of this build's private RAC1 PAL/NTSC snapshot |
| `savestate_save(out, size)` / `savestate_load(data, size)` (1.6) | copy guest memory and port runtime state; only accepted from `on_tick_boundary`, and portable across launches of the same exact OpenRAC build and disc |
| `ui_page(mod, flags, fn, user)` (1.7) | during load: a page of the game's own menus (at most `OPENRAC_UI_PAGES_MAX`, 16, for all mods), empty until `ui_set`; returns its id. `fn(user, page, &event)` hears it: `OPENRAC_UI_SHOW` and `_HIDE` as it comes and goes, `_FRAME` each tick it is shown, `_CHOOSE` (Cross on a button), `_CHANGE` (a choice stepped), `_ANSWER` (a question answered, `value` 1 yes), and `_BACK` (Triangle) for a page made with `OPENRAC_UI_OWN_BACK`, which then goes back itself. The game draws it: in Ratchet & Clank a page the main menu opens has the Options page's frames, title and footer of hints, its list is the game's text list in the game's font, and a page opened from it has the Language page's, a level down (a third takes the second's place); a page's frames are widened, each about its centre, to its widest title, item and footer line as the game measures them, up to the screen's safe area (90% of its width), and grow while it is shown when its texts do. Up and Down move the cursor over buttons and choices (not lines of text), with the game's sounds |
| `ui_main_item(mod, after, label, page)` (1.7) | during load: an item of the title's main menu (at most `OPENRAC_UI_MAIN_ITEMS_MAX`, 2: the rows below the game's three) after `OPENRAC_UI_NEW_GAME`, `_LOAD_GAME` or `_OPTIONS`, opening the mod's `page`. Ratchet & Clank: the game's own frames and its row animations, the cursor going round the four (or five); the port's Exit row goes last while one of the two rows is free, and two mods' items leave it out. Going Commando (port/game/rac2/host/mod_pages.c): the item after the one it names in the main menu's list, opening a copy of the title's 16:9 options page whose panel shows the mod's page, drawn by the port in the game's font: its title, a window of eight rows that follows the cursor, the footer; a question in the rows' place (Cross yes, Triangle no); the port has the pad while it shows. Up Your Arsenal (port/game/rac3-pal/host/options.c): the items are the last rows of the title's Options, Video page, each opening the mod's page in the same list (its title, rows, footer or question; the port has the pad while it shows, Triangle goes back to the Video page) |
| `ui_pause_item(mod, label, page)` (1.9) | during load: an item of the pause menu's Options page in a level (at most `OPENRAC_UI_PAUSE_ITEMS_MAX`, 2), after the game's items and the port's Video, opening the mod's `page`. Ratchet & Clank: the page is a copy of the game's Camera options page (the Sound page's taller frames), made with the Options items of each level program as the port's Video page is (port/game/common/options_menu.cpp); its title box shows the page's title and its list a row per item, five at a time moving with the game's cursor: the label on the left and a choice's value on the right (none for a button or a line of text). The game moves the cursor and plays its sounds; Cross chooses a button and steps a choice on, Left and Right step a choice; Triangle goes back to Options, but on a page made with `OPENRAC_UI_OWN_BACK` and while a question is open, where the port keeps it from the game. A question (`ui_confirm`) is the title box with two rows, Yes and No. There `ui_open` swaps another of the mod's pages into its place (`OPENRAC_UI_GO_BACK` back to Options), `ui_cursor` only reads the cursor, and `ui_sound` plays nothing (port/game/common/mod_ui.cpp, namespace pause). Going Commando: a row of the pause menu's Options list after the port's Video, the list's rows drawn closer to fit, opening a copy of the game's Camera page whose panel shows the mod's page as the title's does |
| `ui_set(mod, page, &content)` (1.7) | any time: the page's title, items (`OPENRAC_UI_BUTTON`, `_CHOICE` with its values, `_TEXT`; `OPENRAC_UI_DISABLED` dims one, refuses it and keeps the cursor off it) and footer lines (none: the game's own hints, in its language), at most `OPENRAC_UI_ITEMS_MAX` (12) items and `OPENRAC_UI_FOOTER_MAX` (3) lines of `OPENRAC_UI_TEXT_MAX` (47) bytes; UTF-8 with the game's accented letters, and `OPENRAC_UI_CROSS`, `_CIRCLE`, `_TRIANGLE`, `_SQUARE` for the pad's glyphs |
| `ui_open(mod, page)`, `ui_confirm(mod, page, question, tag)`, `ui_cursor(mod, page, item)`, `ui_sound(mod, sound)` (1.7) | while one of the mod's pages is shown: show another (`OPENRAC_UI_GO_BACK` goes back a level); ask a yes/no question in the game's prompt box in place of the list (Cross yes, Triangle no); read or move the cursor; play one of the game's menu sounds (`OPENRAC_UI_SOUND_SELECT`, `_CURSOR`, `_DENIED`, `_OPEN`, `_PAGE`). What is asked happens after the event |
| `play_status(&status)`, `level_name(level)` (1.8) | what the game is doing: its phase (`OPENRAC_PLAY_FRONT_END`, `_LOADING`, `_PLAYING`, `_SCENE` a cutscene, movie or the ship's landing, `_MENU` paused or a vendor; `_NONE` for a game the port knows no play of), the level played or loading, the levels, and `loads` (the level programs loaded so far: a new count, a new level, whose figures are gone); a level's name ("Veldin") |
| `hero_pose(&pose)` (1.8) | the hero as he is drawn: position, rotation (z the yaw), scale, velocity (units a second), state, health, held item, and his animation (`seq`, `frame`, `next_frame`, `anim_time`, `anim_speed`, `OPENRAC_POSE_BLENDING`) |
| `figure_create(mod)`, `figure_pose(mod, id, &pose)`, `figure_remove(mod, id)` (1.8) | a figure: a moby of the hero's class in the level (at most `OPENRAC_FIGURES_MAX`, 8, for all mods) that never runs his logic, collides with nothing and is no target; `figure_pose` puts it where the pose says and gives it the pose's animation (a new `seq` blends in; the figure animates by itself and is put back on the pose's key when it drifts). A figure goes with its level: `figure_pose` then says so (`OPENRAC_HOOK_UNKNOWN`) and the mod makes another |
| `play_start(mod, level, save, size)`, `play_travel(mod, level)` (1.8) | after the frame: from the title, a new game in `level`, or a save (the memory card file's bytes) continued, nothing written to the card; in a level with the player in control (since 1.9 also in a scene or a menu: the pause menu, a vendor), the travel to `level` (the flight between planets, then the level; -1, since 1.9, back to the title as Quit Game). One at a time (`OPENRAC_HOOK_TAKEN` while one waits) |
| `save_capture(out, size)`, `save_slot(slot, &info)`, `save_read(slot, out, size)` (1.8) | the progress now as a save (the card file's bytes); what the card's save `slot` holds (level, bolts, gold bolts, time played; 1 a save, 0 empty, -1 past the last); its bytes, for `play_start` |
| `moby_list(out, max)`, `moby_slot(key)` (1.9) | the level's live mobys in slot order (the index in its moby array, this game's own), each with its slot, `key` (the record the level placed it from, -1 for none: the same moby has the same key in every game that loads the level), class, state, pose and `OPENRAC_MOBY_*` flags (`_UPDATES`, `_DRIVEN`, `_PLACED`, `_CREATURE`); how many there are (more than `max`: the rest left out), 0 outside a level; the slot of a placed moby by its key, -1 for none (killed) |
| `moby_drive(mod, slot, on)`, `moby_pose(mod, slot, &moby)`, `moby_kill(mod, slot)`, `moby_spawn(mod, oclass, &moby)` (1.9) | drive a moby (its own update no longer runs, its animation still plays and its collision follows it) or let it go; a drive ends with its level, and another mod's is `OPENRAC_HOOK_TAKEN`; put it in a pose; delete it as the game does (a placed one stays dead until its level loads again); make one of a class the level has, driven, and get its slot. A slot with no moby answers `OPENRAC_HOOK_UNKNOWN` |
| `figure_slot(mod, id)` (1.9) | the slot of the mod's figure `id`, or of the hero's moby with -1; -1 for none |
| `on_moby_update(mod, fn, user)`, `hero_stand_in(mod, position, figure)` (1.9) | the gate: `fn(user, slot, phase)` around each update the game runs (`OPENRAC_MOBY_BEFORE`, `_AFTER`; not for a driven moby); returning 1 before skips the update. Before one, `hero_stand_in` puts the hero at `position` (his moby the mod's `figure`, -1 his own) for that update, so the enemy sees, chases and hits another player; elsewhere it answers `OPENRAC_HOOK_UNKNOWN`. One mod's, taken only during `openrac_mod_load` (`OPENRAC_HOOK_TAKEN`, `OPENRAC_HOOK_TOO_LATE`) |
| `on_moby_hit(mod, fn, user)`, `moby_hit(mod, &hit)` (1.9) | the hit watcher: `fn(user, &hit)` for each hit the game posts (victim and attacker slots, weapon `mask`, damage, position, velocity); returning 1 takes it back, the victim never reads it. One mod's, during load only. `moby_hit` posts a hit of the mod's own to its victim, as the game would and not told to the watcher |
| `play_eyes(mod, xyz, count)`, `bolts(add)` (1.9) | up to `OPENRAC_EYES_MAX` (8) points besides the camera, which keep the mobys near them running (the world near other players), `count` 0 clears; adds to the player's bolts and returns them |
| `play_overlay_pause(mod, on)`, `moby_slot_of(moby)` (1.9) | while on, the level's mobys keep being updated under the game's pause menu and its freeze dialogs (the hero and the picture stay as the menu left them), so a game in a party never stops the others' world; the slot of the moby at a game address (a hook point's argument). The world calls always address the level's own mobys, also while the pause menu has its own up; `moby_list` lists a placed moby the game deleted with `OPENRAC_MOBY_DEAD`, so a death is learnt from the game, never from a moby missing |
| `play_skip(mod)` (1.9) | skips the scene playing (a cutscene, the ship's landing or take-off, the flight between planets) the way the game's own skip does, as Start with the port's Skip cutscenes: pressed over the next ticks until the scene is over; for a party whose scenes end together |
| `hero_held(&held)`, `figure_held(mod, id, &held)` (1.9) | what the hero wears and holds (at most `OPENRAC_HELD_MAX`, 8, pieces: in Ratchet & Clank the hand's item, the wrench or the weapon or gadget equipped, then Clank and the packs, the boots, the helmet; in Going Commando only the hand's item), each with the game's slot, item, class, the body's joint it follows, whether it is hidden or off the body (a thrown wrench, with its place) and its own animation; a figure made to wear and hold the same, each tick it is posed: each piece a moby of its class on the figure's joint, made when this game has its class loaded or can load it beside the hero's own (two weapon classes fit at once), the hand's item falling back to the wrench, taken off when left out, with the figure or with its level |
| `hero_shots(out, max)`, `figure_shot(mod, id, &shot)` (1.9) | the shots the hero fired since the last call (at most `OPENRAC_SHOTS_MAX`, 16, kept): the weapon's item, where it starts, its velocity and the game's aim angles (Ratchet & Clank: the Blaster's and the Bomb Glove's); a figure firing one as the hero would, the game's own projectile and its effects owned by the figure, which hit and break nothing in this game (`OPENRAC_HOOK_UNKNOWN` for a weapon the port cannot fire for a figure) |
| `play_notice(mod, text)` (1.9) | a line of text at the top of the game's picture (a notification of the port's) until the mod shows another or clears it (null or ""): what the game's own words cannot say, such as a party waiting for its players. The last mod's line shows |
| `scene_playing(&frame)`, `play_scene(mod, scene)` (1.9) | the level's own scene playing (a cutscene the level's mobys started, or play_scene: a person spoken to, a place reached, a level's opening; not a movie, the ship's landing or the pause menu's replays): its number in the level, the same in every game, and the frames played, -1 for none; and that scene started as the level's trigger starts it, from its start (its actors, camera, sound, the hero held), once the player is in control (the request waits through a menu or another scene, goes with the level, -1 drops it). A scene's actors are listed with `OPENRAC_MOBY_SCENE`. For a party whose games play the same scenes |
| `moby_hide(mod, slot, hidden)`, `moby_deletion(slot, &out)`, `camera_position(out)` (1.9) | a moby hidden from drawing as the game hides one (its update did, or a mod: `OPENRAC_MOBY_HIDDEN` in `moby_list`, also for one faded out; `OPENRAC_MOBY_DRAWN` for one drawn in the last frame) or shown again; the last deletion the game made of a slot in this level load: whose update did it (itself or another moby, by slot and class; -1 outside any update) or a mod's moby_kill, from rac1's DeleteMoby, for a mod that wants to know why a moby left the level; where the camera is. For a party's member, whose driven copies do not run the update that hides and shows them. Since 1.18 a piece the hero holds (`hero_held`) stays hidden while in its slot, though the game shows his pieces again each tick (rac1: `update_hero_item_moby_flags`, wrapped), for a mod's own model in its place (`prop_attach`) |
| `moby_run(slot, &out)` (1.9) | how the game ran the level's mobys in the last tick, for a report of why one stopped or left: the run list's camera, what the last menu update did with the world (`OPENRAC_RUN_MENU_*`: held, the pause menu's first tick, the level's camera put up, the menu's own left up, a freeze dialog) and the level's camera it puts up, the level's game mode and moby context, and the moby in `slot`: its update and draw distances, drawn or not, and how the run list treated it (`OPENRAC_MOBY_RUN_*`: left out by distance, run as drawn, always, near, near an eye, or by its group) |
| `developer_menu(mod, title, items, count)`, `take_developer_menu_action(mod)` (1.10) | add a tab of the mod's own to OpenRAC's menu (the overlay over the game), after the port's tabs; grouped items go on a card under their group's heading, and selections are queued for the mod's tick-boundary callback (sdk/docs/developer-menus.md) |
| `developer_menu_set_label(mod, action, label)` (1.10) | update an item's label from the owning mod's tick-boundary callback |
| `developer_menu_look(mod, action, look)` (1.28) | how a row of the mod's tab looks besides its label (`openrac_developer_menu_look`): a row to read (`OPENRAC_DEVELOPER_MENU_INFO`), a locked one drawn dim (`OPENRAC_DEVELOPER_MENU_LOCKED`), text at its right, a progress bar and an icon of the mods' (`touch_icon`); null a plain row again. From `openrac_mod_load` after `developer_menu` or the tick-boundary callback. The menu still draws the row; it never calls mod code |
| `developer_menu_switch(mod, action, on)`, `developer_menu_choice(mod, action, values, count, index)`, `developer_menu_value(mod, action)` (1.19) | an item of the mod's menu made a switch (on or off) or a choice among values (shown between two arrows), from `openrac_mod_load` after `developer_menu` or the mod's tick-boundary callback, which also set them again for a state the mod changed itself. The menu turns a switch over or moves a choice as soon as the player presses it, though opening the menu pauses the game and the mod's tick boundary waits for it to close, and queues the item's action as for a press; at its tick boundary the mod reads the state it was left in with `developer_menu_value` (a switch's 0 or 1, a choice's index; -1 for a plain item) |
| `hook_entry(name, signature)` (1.21) | the entry of a hook point, checked against its signature as `hook` checks it: the function the game calls there, so calling it runs the mods' replacements (the calling mod's own too, when it took the point) and then the game's own function. The same name on every disc, where `function()` needs the disc's own. Null for a hook point this OpenRAC lacks or another signature. At any time |
| `moby_material(mod, moby, material, rgb)` (1.23) | draws one live moby with a material of the mod's until the game removes it (it leaves the level's list of live mobys, or its slot holds another class), the level changes, the mod sets `OPENRAC_MOBY_MATERIAL_NONE` on it or is unloaded: `OPENRAC_MOBY_MATERIAL_TINT` multiplies its colours by `rgb` (0xRRGGBB, 0xFFFFFF none), `OPENRAC_MOBY_MATERIAL_PLATINUM` draws it as a cool white metal (its texture desaturated, brightened and turned a little blue, and so is its lit colour, where a moby lit in a colour, such as Going Commando's gold bolt coins, has it; a tight highlight and a bright rim; its glow packets silver; mesh.frag; a Going Commando bolt coin's trail of particles silver too), then tinted the same way; `OPENRAC_MOBY_MATERIAL_OBSIDIAN` (1.24) draws it as glossy black obsidian (its colours turned near black, a sharp white highlight, a glow from within, strongest where it faces the eye, in `rgb`'s colour, 0xFFFFFF the default violet-red; its glow packets and a Going Commando bolt coin's trail in that colour); `OPENRAC_MOBY_MATERIAL_PAINT_ACCENT_AT(level, accent_rgb)` (1.38) is the same paint with the model's strongly saturated texels (a visor, lamps) in `accent_rgb`; either with `OPENRAC_MOBY_MATERIAL_PAINT_EFFECTS` (1.39) draws the effects the moby makes in `rgb` too, as energy does; `OPENRAC_MOBY_MATERIAL_PAINT_AT(level)` (1.34) repaints it in `rgb` over its own shading, with a rim glowing in `rgb` by the level. Render-only and per mod (the last set wins on one moby): no game memory is written, every game's mobys, every back end. Going Commando's platinum bolts: mark the coin `rac2.bolt.spawn_pickup` returns, clear it in `rac2.bolt.collect`. At any time |
| `moby_copy_check(mod, slot)`, `moby_copy(mod, slot, index)` (1.25) | copies of a level's placed enemies, Going Commando's (another game answers `OPENRAC_HOOK_UNKNOWN`). Asked at the level's load, as `rac2.level.load` returns: the checks read the level's own data, which the game reuses later. `moby_copy_check` says whether the moby may be copied (`OPENRAC_COPY_OK`) or why not: not an enemy (its class not of the kind the bestiary and the kill streak count), not one the level placed or one with no reward, one its scripts need alone (a set piece's group: the waves, the arenas, the doors that open when a group is defeated, but not a squad of one class, which nearly every enemy is in; named by the level's scripts or another moby, or naming one), one of the port's table of classes never copied (bosses, turrets, spawners, the Y.E.T.I.s their spawners let out, Tabora's and Grelbin's crystal and moonstone creatures; `port/game/rac2/host/enemy_copies.c`), or data too large. `moby_copy` makes copy `index` of it at a clear spot beside it (its floor, in the open, 2.5 to 4 units away, out to 8.5 in a pack, 2 from others of its class; each index its own spot), with copies of the parts it spawned for itself (a trooper's torso and arms): the game's moby, never driven, that drops its original's bolts and experience and counts for the kill streak through the game's own path while the level's record of the original stays as it was; the pool keeps room for the level's own spawns. The copy's slot, or `OPENRAC_HOOK_UNKNOWN` |
| `data_dir(mod)`, `save_slot_current()` (1.11) | a folder of the mod's own for its files, beside the memory cards (`mod-data/<id>/`); the memory card slot the game in progress saves into, -1 for none |
| `game_data_dir(mod, game, out, size)` (1.33) | the data folder of an installed game (`rac2`, as its `<install>/active/<game>/data`, the same layout as the running game's own), read only, for a game the manifest declares in `reads_games` (else `OPENRAC_HOOK_REFUSED`, -6). Answers `OPENRAC_HOOK_UNKNOWN` when the port cannot say |
| `hero_set_pose(mod, &pose)` (1.12) | for the mod that has taken the hero's whole update (Ratchet & Clank: `rac1.player.update`, `Hero_Update`, `void()`), from its replacement, which does not call the original: the hero put in `pose` (an `openrac_pose`, as `hero_pose` gives it): his place, rotation (all three, z the yaw) and velocity (units a second) into his motion record and his matrices; a new `seq` started through the game's own `set_hero_animation` (the pose's `frame` its first key, blended in over 4 ticks), `anim_speed` his animation's speed; then what the update does after his movement to show him (his animation moved on, `update_hero_moby`, `update_hero_world_matrices`, `update_hero_equipped_items`, `begin_draw_frame`). With `OPENRAC_POSE_ON_GROUND` or `OPENRAC_POSE_IN_AIR` in the pose's flags, the ground fields the game's follow camera reads (his height above the ground, frames off it, past a jump's top) are set to match, so the camera follows him as on foot; on the ground, a jump, flip, fall or wrench slam state he kept becomes idle (state 0, as `hero_pose` then reports), since the camera keeps a mode of its own for each of them. His looping sounds from a state (the helipack's, a slide's) stop, as on a change of his control mode. The state machine, ledges, rails, the voice and the body's easing do not run: the mod moves him by its own rules. Going Commando: `rac2.player.update` (port/game/rac2/host/play.c); refused while a ship or vehicle drives him. Another mod, or outside a level: `OPENRAC_HOOK_UNKNOWN` |
| `hero_set_joints(mod, joints, count)` (1.12) | from any mod (to SDK 1.14.0 only from the same replacement): the hero's joints turned and moved on top of his animation (`openrac_joint_offset`: the joint, a unit quaternion composed after the animation's own turn, a translation in his model's units), as the game's joint modifiers compose; the list replaces the mod's last one and stays until the next call, 0 takes it off (at most `OPENRAC_JOINT_OFFSETS_MAX`, for all mods together); every mod's apply together, each mod's composed after those of the mods that set theirs first (the lock-strafe mod's hip twist beside a mod's riding stance). His drawing, shadow and what he carries follow. `OPENRAC_HOOK_UNKNOWN` outside a level, or, to SDK 1.14.0, for a mod without the hook |
| `collision_triangles(lo, hi, out, max)` (1.12) | the collision triangles in the box [lo, hi] (`openrac_collision_triangle`: corners, unit normal, the face's collision byte, `OPENRAC_COLLISION_LEVEL` or the moby's slot): the level's collision tree as port/game/rac1/host/collision.c decodes it, cell by cell (z, y, x), each cell's faces in the game's order, then the collision meshes of the mobys on the moby grid under the box whose bounding sphere meets it, by slot, where they are now; how many there are (more than `max`: the rest left out). It reads the game's memory only: no query of the game's runs, nothing the kernels keep (the stamp, the hit log, the vector registers) changes. A box is cut to 1024 units each way; the mobys' primitives (spheres and capsules on joints) are not triangles and are left out. Going Commando: port/game/rac2/host/collision_triangles.c |
| `prop_create(mod, mesh_path)`, `prop_pose(mod, id, &pose)`, `prop_hide(mod, id, hidden)`, `prop_remove(mod, id)` (1.12) | a prop: a `.glb` of the mod's folder, read as an assets `classes.json` mesh is (`scene::load_model`), drawn by the renderer each frame among the level's mobys (OpenGL and Vulkan alike), lit as a moby, at a pose of a 4 by 4 matrix (`OPENRAC_PROP_MATRIX`) or a place, unit quaternion and scale, tinted and blended (alpha or added) with `OPENRAC_PROP_TINT`; not a moby: the game never sees it. At most `OPENRAC_PROPS_MAX` (256) for all mods, hidden until posed, gone with its level (`prop_pose` then answers `OPENRAC_HOOK_UNKNOWN`). At most `OPENRAC_PROP_MESHES_MAX` (1024) distinct meshes per level load: a new mesh past that is refused (`prop_create` answers `OPENRAC_HOOK_UNKNOWN`, the log says why). The first prop of a mesh in a level load has the front end read the mesh and add it to the level that is up, when the next frame is captured (the level's scenery is not read again: the cost is the mesh's); a mesh stays until the level is left, and the next level load starts without it |
| `sound_load(mod, path)`, `sound_play(mod, sound, volume, pitch, loop)`, `sound_set(mod, voice, volume, pitch)`, `sound_stop(mod, voice)` (1.12) | a `.wav` (PCM 8 to 32 bits or float, mono or stereo, read by the port) or `.ogg` (Vorbis, through stb_vorbis, which the port already has with stb_image) of the mod's folder, decoded whole (`OPENRAC_SOUNDS_MAX`, 64, a mod); a voice of it (`OPENRAC_SOUND_VOICES_MAX`, 16, for all mods; 0 for none) mixed after the game's sounds and streams at the sound effects' master volume (group 0: the Options page's Sound volume, as the game lowers it under its menus), its volume and pitch (its speed: 2 an octave up) changed while it plays, looped or once, stopped (only the mod that played it can change or stop a voice). No sound output (no window): `sound_load` answers `OPENRAC_HOOK_UNKNOWN` |
| `camera_view(&out)`, `camera_set(mod, &camera)` (1.12) | the camera the game made itself for its last view in the level (`openrac_camera`: the eye, and the forward, left and up rows), kept just before its view build (`BuildViewMatrices`, port/game/rac1/host/camera_override.c); and a mod's camera written there in its place from the next build on, as `OPENRAC_CAMERA` is: the picture, the sky and what the game's logic reads of the camera all see it, while the game's own camera goes on underneath. Kept until the mod passes null or the level goes; not under the pause menu (its camera is its own). One mod at a time (`OPENRAC_HOOK_TAKEN`); rows that are not unit vectors: `OPENRAC_HOOK_UNKNOWN` |
| `camera_shake(mod, channel, amplitude, frames)` (1.33) | the game's own camera shake on the level's camera (the one its landings and blows shake): channel 0 moves the eye along the camera's up row, 1 along its forward row; `amplitude` 0 to 1 (Ratchet & Clank's own shakes use 0.1 for a light jolt and 0.15 for a landing); `frames` a countdown of 0 to `OPENRAC_CAMERA_SHAKE_FRAMES_MAX` (600) game ticks, converted as the game's `scale_ticks` (the game's `moby_ground_collision.c` trigger, which a landing uses, writes amplitude and frames only); the game's routine `apply_camera_shake` decays it, and 0 stops the channel. A new call replaces the channel's shake. The countdown runs only in play (Ratchet & Clank's `cinematic_mode` 0): a shake started in a cutscene or movie holds until play resumes. Outside a level, a bad channel, amplitude or count: `OPENRAC_HOOK_UNKNOWN`. Ends with the level. Ratchet & Clank PAL and NTSC-U (`RAC1_LEVEL_CAMERA_SHAKE`, written by `rac1/host/camera_override.c`). The camera the game gives id 6 is ended by the game at once, so a shake on it does nothing. |
| `haze_set(mod, patches, count)` (1.12) | heat haze over the picture, under the HUD (`openrac_haze`: a ball's place, radius and strength): the front end copies the world's picture and redraws each ball's square on the screen from the copy, read a few pixels aside by a wave that moves with the ticks and fades to the ball's edge (port/renderer/effects/haze.cpp, OpenGL and Vulkan alike). The list replaces the mod's last one and goes with the level; at most `OPENRAC_HAZE_MAX` (64) for all mods |
| `hud_text_set(mod, lines, count)` (1.12) | lines of text in the game's own HUD (`openrac_hud_text`: up to 63 characters, the line's centre on the 4:3 screen from 0 to 1, a size, a colour and flags for the small font and a shadow), drawn glyph by glyph from the game's font after its HUD's elements and hidden with them (Ratchet & Clank: port/game/rac1/host/hud.c; Going Commando: port/game/rac2/host/hud.c, printable characters only). The list replaces the mod's last one and goes with the level; at most `OPENRAC_HUD_TEXTS_MAX` (16) for all mods. Since 1.31 the button tokens 0x10 to 0x19 (`OPENRAC_UI_CROSS` ... `OPENRAC_UI_RIGHT_STICK`) are drawn too, from the font's icon cells, which show the player's keys on the keyboard and mouse as the game's own prompts do; the font's `#` `%` `@` are Square, Cross and Circle |
| `hero_sound_play(mod, sound, loop)`, `hero_sound_stop(mod, voice)` (1.12) | one of the hero's own sounds, the game's, played on him: Ratchet & Clank's entry `sound` of Ratchet's class sound table, through Moby_PlaySound (26 his jump, 36 his double jump, 27 and 53 his wrench swing, 13 landing on a rail, 0 the grind's loop; port/game/rac1/host/play.c). A looping one plays until stopped, or until the level or the mod goes; a voice is stopped only while it still plays on him |
| `hero_hurt(mod, damage)` (1.12) | hit points taken from the hero as a hit of the game's does, his health shown on the HUD (Ratchet & Clank: `hero_change_health`, at most 1 a hit). Not below 0, and his death is not started (his own update does that), so a mod that has taken that update hands a last hit to the game. His health after, or -1 outside a level |
| `mod_count()`, `mod_entry(index, &out)`, `mod_setting(index, setting, &out)` (1.14) | the mods loaded this run, in load order: id, name, version, what each is to a party (`OPENRAC_PARTY_MOD_*`, the manifest's `multiplayer`) and each setting as that mod reads it: its value as text (the same value, the same text in every game), in a player's words, what it is to a party (`OPENRAC_PARTY_SETTING_*`) and whether it is the default |
| `party_rules_publish(mod, data, size, text)`, `party_rules_read(index, out, size, &version)`, `party_rules_text(index)` (1.14) | the rules a mod plays by in this game, for a party this game hosts: up to `OPENRAC_PARTY_RULES_MAX` (1,024) bytes of the mod's own format and words for a player, published again when they change (`version` grows), read by the mod that carries them. With no party they change nothing |
| `on_party_rules(mod, fn, user)`, `party_rules_deliver(index, data, size)` (1.14) | `fn(user, data, size)` hears the host's rules for this mod (during load, one a mod); `party_rules_deliver` hands them to the same mod of this game, null and 0 when there are none any more and the mod's own settings count again |
| `party_replay(on)`, `party_replaying()` (1.14) | while on, what mods make the game do is another player's doing passed on, already decided in that player's game: a mod that changes what the game gives (a randomizer) lets it through as it is |
| `card_filter(mod, mode, folder)`, `card_slot_hint(mod, slot)`, `coop_save_write(mod, slot, bytes, size)`, `save_slot2(folder, slot, &out)`, `save_read2(folder, slot, out, size)`, `card_saves()`, `card_note_write(mod, slot, text)`, `card_note_read(folder, slot, out, size)` (1.14) | what the game's memory card writes do while a party plays (`OPENRAC_CARD_PASS`, `_DISCARD`, `_REDIRECT` into a card folder beside the game's), the party's own save slot written and read there, how many of the game's saves reached it, and a short note kept beside a slot. A write is whole or not at all (`port/game/common/lib/mc.c` says how); `card_filter` also makes the game save as one loaded from the card does, and answers `OPENRAC_HOOK_TAKEN` to `OPENRAC_CARD_PASS` until no write of the party's can still run |
| `shared_read(tag, out, size)`, `shared_give(tag, data, size)`, `mission_state_read(level, out)`, `mission_state_clear(level, flags)`, `mission_state_write(level, in)` (1.14) | the progress players share, a section per `OPENRAC_SHARED_*` tag (gold weapons, skill points, the levels' flags, special items; the same on both discs), merged upward only and silently, and one level's 16 bytes of the mission state the game keeps (0 not done, 0xFF done; the copy the level took when it loaded is left as it is) |
| `hero_stand_in_as(mod, as, figure)`, `hero_stand_in_read(mod, out)` (1.14) | a stand-in for the update of a moby that looks at more of the hero than where he is: it also sees that player's state, health and whether his feet are off the ground (`openrac_stand_in`), and in the gate's call after the update, what it did to him. Under every stand-in, whichever call made it, nothing an update does to the hero reaches this game's: his state, health, a kill, his rotation (Ratchet & Clank, both discs) |
| `hero_place(mod, position, yaw, flags)`, `hero_grab(mod, animation, flags)`, `hero_hold_at(mod, position, yaw)`, `hero_release(mod)`, `hero_revive(mod, position, flags)` (1.14) | the hero placed (`OPENRAC_PLACE_INVULNERABLE`, `_GROUND`, `_BESIDE`: on Ratchet & Clank, both discs, after the tick's moby loop once the player is in control, by the game's own teleport), held as a grab holds it (on Ratchet & Clank, both discs: a hold, or with `OPENRAC_GRAB_FATAL` a death in the holder's grip, once the player is in control and on foot; `hero_hold_at` each time the place moves, and he goes there a share of the way a tick), let go, and brought back (Ratchet & Clank, both discs: `OPENRAC_REVIVE_HOLD` keeps a hero who dies on his feet down, `_LET_GO` ends that, `_RESPAWN` sends him to his checkpoint) |
| `on_overlay(mod, fn, user)` (1.14) | `fn(user, overlay)` once a displayed frame, while a level is in play (no menu, no scene), to draw over the game: `project` a point of the level to the picture with the frame's own camera, `rect`, `text`, `text_width` and `fade` in the 512 x 448 picture. Text keeps its shape on a wide picture. Nothing is depth tested: what is drawn shows through walls. Works alike on OpenGL and Vulkan, and on both discs. Since 1.31 `text` draws the button tokens as the player's device has them (below) |
| `on_overlay_phases(mod, fn, user, phases)` (1.31) | the same callback, in the phases of `phases`: `OPENRAC_OVERLAY_PLAYING` (what `on_overlay` draws over), `_MENU` (a level with a menu up: the pause menu, the vendor, a dialog, the map) and `_SCENE` (a cutscene, the ship's landing); `overlay->phase` says which a frame is, the phase of the tick the frame was captured at. It replaces the mod's `on_overlay`. Over the finished picture, the game's 2D and menus (ui2d.c's quads) included. In a menu's frame `project` answers 0 unless the level is drawn live under it (the pause menu). Every game the frontend draws (Ratchet & Clank's discs, Going Commando's, Up Your Arsenal's) |
| `button_label(mod, button, out, size)` (1.31) | the label of one pad button (`OPENRAC_PAD_*`) for the player's device now, and which kind it is: `OPENRAC_BUTTONS_PLAYSTATION` (a PlayStation pad or none: the game's token for an icon of its font, else the name, "START"), `_LETTERS` (an Xbox, Switch or generic pad: "A", "LB", "RT", by place: Cross is the bottom button) or `_KEYS` (the keyboard and mouse: the key the built-in keyboard and mouse mod paints over that icon where the game is now, "F", "SPACE", "LMB"; a button whose icon keeps the game's own answers the PlayStation label). The overlay's `text` uses the same, the face buttons on a PlayStation pad as icons and a key in brackets ("[F]"). Port side: game/common/button_labels.cpp; the window sets the device, the keyboard and mouse mods the keys (`frontend::set_prompt_keys`) |
| `hero_shots2(out, max)`, `figure_shot2(mod, id, shot)`, `moby_list2(out, max)` (1.14) | shots with flags, a target's key, a second velocity and four values of the weapon's own (`openrac_shot2`: every weapon's, both discs; a weapon that is no single shot is a track, `OPENRAC_SHOT_START`, `MOVE`, `STOP`, each of which may be lost); the level's mobys with the mission that deletes them (`openrac_moby2`) |
| `level_line(from, to, &blocked)` (1.14) | whether the level's own walls and ground stand on a straight line, from the game's line query with the moby pass left out, without the game seeing a query: a name tag's question. A door or any other moby does not block it |
| `on_camera_script(mod, fn, user)`, `camera_script_view(eye, rotation, where, &stand_in)`, `camera_script_play(mod, id)`, `camera_script_show(mod, eye, rotation)` (1.14) | the game's camera scripts: told as they start and end, `id` the class of the moby running one, the same on both discs (the game has no list of them), with the view of the one running; and another game's shown here, only the camera moving, `camera_script_show` giving each tick's view, `OPENRAC_CAMERA_SCRIPT_END` easing back and `OPENRAC_CAMERA_SCRIPT_CUT` going straight behind the hero. A script a stand-in sets off (`hero_stand_in`) leaves this game's camera and hero alone: its views are `camera_script_view`'s, `stand_in` set |
| `play_scene_from(mod, scene, frame)`, `play_live_picture(mod, on)`, `on_metal_detect(mod, fn, user)` (1.14) | a slot kept for a scene started from a later frame, which no port does yet (it answers `OPENRAC_HOOK_UNKNOWN`: a scene is read from the disc as it plays), whether the world is drawn behind the pause menu while `play_overlay_pause` keeps it running (on until asked otherwise; off, the picture stands and the mobys go on), and the metal detector's finds |
| `packs_info(&out)`, `packs_entry(index, &out)`, `clipboard_set(text)`, `open_link(url)`, `world_family(out, size)`, `sim_digest(level, &out)`, `identity_key(out, size)`, `plugins_folder(out, size)` (1.14) | the data packs applied and their digest, the clipboard, a mod code's link handed to the system (only `openrac://modset/` and a code: the mod asks the player first, with a button of its own page), the world the disc belongs to (two discs with the same text are played together), a number for what a loaded level's games must agree on, and a key for the installation, and the folder the mods are in, where the launcher leaves `modset.json` for the game |
| `setting_set_bool(mod, key, value)`, `setting_set_int`, `setting_set_float`, `setting_set_string` (1.15) | the mod's own setting set, as an options page of the mod's would: read back from then on, and written into the launcher's list (`plugins.json`, the whole file beside it then renamed, every other mod and member kept), so the launcher shows it and the next start has it. Checked as the list's values are (the type, range, choices, length, binds); `OPENRAC_HOOK_UNKNOWN` for a key the manifest does not declare, another type, or a value it refuses. Without a list (purist mode) the value is the run's, and the log says so once |
| `on_settings(mod, fn, user)` (1.15) | `fn(user)` after the tick in which the launcher changed the mod's settings while the game runs: the port looks at the list's time about once a second, and reads it again when it changed. Only a mod that asks is given the new values; the mod's own `setting_set_*` is not told |
| `save_data_set(mod, bytes, size)`, `save_data_get(mod, out, size)` (1.16) | the mod's own data for the game in progress (at most `OPENRAC_SAVE_DATA_MAX`, 64 KiB), kept with the game's saves: written beside each save the game writes from then on (`<save>.moddata`: every mod's data by its id, with its version, as base64; the save file itself is never changed, and the game never lists the file), read back when the game plays a save it loaded (Load Game), none for a new game or a save made without the mod. The mod sets it whenever it changes: the port never asks. A blank slot keeps none |
| `on_save_data(mod, fn, user)` (1.16) | `fn(user)` after the tick in which the game in progress changed: a save loaded and played (its data now `save_data_get`'s) or a new game started (none). Told only while a level plays; a level loading changes nothing |
| `collision_line(from, to, flags, ignore, &hit)` (1.17) | the game's own segment query, the one its shots ask each tick (Ratchet & Clank: the port's `coll_line`, collision.c): the nearest of the level's walls and ground (`OPENRAC_LINE_LEVEL`) and of the mobys (`OPENRAC_LINE_MOBYS`: their collision meshes, doors and crates among them, and creatures' shapes on their joints), the moby in slot `ignore` passed over. `hit`: whether something is on the line, its point, the face's normal, its surface type (-1 for a creature's shape) and the moby's slot (-1 for the level). The game sees nothing of it: no hit is posted (a mod that wants damage posts it with `moby_hit`), so a mod's shot can ask it each tick. A line of any length is cut to the level's world box first. A line that starts inside a moby's shape hits it at once (distance 0): a shot passes over the hero who fires it, and a line from the camera's eye over the camera's own moby (rac1: `camera_object`, class 1007). `OPENRAC_HOOK_UNKNOWN` outside a level, for no flags or a game without it (rac1 has it) |
| `prop_attach(mod, id, slot, joint, flags, offset)` (1.18) | fixes a prop to a moby's joint: the renderer draws it each frame at the joint's frame as the moby is drawn, times `offset` (column-major, in the joint's frame), so it never lags behind the animation (a weapon in the hero's hand). `joint` is a joint of the moby's skeleton, or with `OPENRAC_ATTACH_HELD` one of the hero's attach points as `hero_held` names them (`openrac_held_piece.joint`: where the game puts the piece in his hand), which the port turns into the joint (rac1: the joint list his pieces are put on). Not drawn while the moby is not (hidden, culled, gone) or for a joint its class lacks; its tint and blend stay as `prop_pose` gave them, and `prop_pose` takes it off the joint |
| `prop_frame(mod, id, out)` (1.18) | where a prop of the mod's was drawn last: the matrix (column-major) that took its mesh to the world in the last frame drawn; for a prop fixed to a joint, the joint's frame then times its offset, so a mod knows where a weapon in the hero's hand points and where its muzzle is, through a somersault as through a walk; for a posed one, its pose. Refused for a prop not posed, or not drawn on its joint since it was fixed there |
| `model_create(mod, mesh_path)`, `moby_model_slot(mod, slot, &model)` (1.33) | a moby drawn with a mesh of the mod's instead of its class's model. `model_create` reads a `.glb` of the mod's folder as `prop_create` does (the same incremental load: no new read of the level), and gives a handle (at most `OPENRAC_MODELS_MAX`, 64, for all mods; the same path again answers the same handle; gone with its level and the mod's unload). `moby_model_slot` draws the moby in array `slot` (`moby_list`, `moby_slot_of`) with it from the next captured tick, until `model` is -1, the moby goes or the level does. Only the drawing changes: the game's update, collision, hits, shadow proxies, light and fade, animation and the moby's own scale and turn stay (the mesh is drawn in the space of the class's own model: `matrix`, column-major, takes the mesh into it, the identity for a mesh made in the same units). The mesh is rigid, as stored. The moby's culling sphere is not used (the mesh's bounds are) and the glow and object lights of the game's model are not carried over. The override is bound to the moby in the slot when it was set (address and class): a freed slot, or one taken by a moby of another class, drops it (a slot made again for the same class between two ticks is not told apart: the game can reuse a deleted moby's slot two ticks after the deletion, so clear the override with -1 once the moby is gone from `moby_list`). One mod per moby: another's answers `OPENRAC_HOOK_TAKEN`. `OPENRAC_HOOK_UNKNOWN` for no level, a slot with no moby, a model that is not the mod's or went with its level, a short `size`, unknown `flags` or a matrix that is not a number |
| `moby_material_class(mod, class, scope, material, rgb)` (1.34) | every moby of a class drawn with a material of the mod's (the materials and rules of `moby_material`), in a scope: `OPENRAC_MODEL_WORLD` and/or `OPENRAC_MODEL_MENU` (the menus' own pictures, which are not in the level's list: Going Commando's armour vendor's Ratchet). A moby's own `moby_material` wins. `OPENRAC_MOBY_MATERIAL_NONE` takes the mod's off; two mods on one class and scope, the last set wins. Only the class's own drawing: energy's effects stay `moby_material`'s. Gone with its level and the mod's unload. At any time |
| `moby_model_class(mod, class, scope, &model)`, `moby_model_at(mod, address, &model)` (1.33) | every moby of a class drawn with a mesh of the mod's instead of the class's model, in a scope: `OPENRAC_MODEL_WORLD` (the level's world) and/or `OPENRAC_MODEL_MENU` (the game's own pictures of the item in its menus. Ratchet & Clank: the bolt price icon, the Gadgetron vendor's item preview and its hologram, the pause menu's item previews). `moby_model_at` targets a single moby by guest address, whether or not the level's array holds it (such as menu preview mobys), and also supports `OPENRAC_MODEL_HIDE_NATIVE` (with `model` -1) to suppress the native model. A slot's or address's override wins over the class's. One mod per class and scope (`OPENRAC_HOOK_TAKEN` for another), gone with its level and the mod's unload. `model` -1 gives the original model back. |
| `particle_spawn_ex(mod, &spawn)` (1.33) | starts one of the game's own particle effects (`OPENRAC_PARTICLE_SMOKE`, `_BURST`, `_SPARK`) with the game's own options in `openrac_particle_spawn`: position, velocity, `particle_size`, `life_ticks`, `color`, `color_end`, `flags` (`OPENRAC_PARTICLE_CHILDREN`), `texture`, `blend` (-1 keeps the game's default), and `rot` (spin rate). The game's routine makes the particle and its update and renderer carry it until its life or level ends. Only in a level being played; `OPENRAC_HOOK_FULL` when the game's particle pool has no room. Refused for a null or short struct, unknown kind or flag, non-finite vectors, size or life out of range, texture or blend outside -1 to 255, or spin rate over 1 in magnitude. |
| `particle_texture_register(mod, &texture)` (1.33) | registers a 32 x 32 particle texture in the game's own format (`openrac_particle_texture`: its 1024 indices and its 1024-byte palette, as the game stores them) and returns its id, 128 to 255: the value a particle record's texture byte takes to draw it. The texture byte of a `particle_spawn_ex` SPARK or SMOKE takes the id, and so does a record the mod writes itself (a fade the game makes with its level's texture byte; the game's children inherit the parent's byte). The same content gets the same id; 128 ids in all, kept for the game. Only in a level being played. `OPENRAC_HOOK_FULL` when all are taken; `OPENRAC_HOOK_UNKNOWN` for a null texture, a size too small or no level played. Ids past the level's own 128-entry table are only drawn from here. |
| `sharp_cells(mod, pages, count)` (1.36) | sharper pictures of cells the mod paints in a texture of the 2D layer (the game's font, its icons), as the built-in keyboard and mouse's key prompts have them: each `openrac_sharp_page` is a texture's size (1 to 1024 texels a side), a `scale` (1 to 16, the picture at most 4096 a side) and its cells (`openrac_sharp_cell`: where, in texels; their colours as the painted texels make them, the palette applied, RGB; and the sharper picture, `scale` times as wide and tall, RGB). When a texture of that size has every cell of a page in its colours, the renderer draws it from a picture `scale` times as big: every texel scaled up smoothly, the cells' pictures put in, their opacity the texels'. Only the picture on the GPU changes: texels, hash and game memory stay, and a texture pack's picture of the texture wins. Replaces the mod's pages (0 clears them; the port copies them; at most 64 pages, 4096 cells a page and 64 MB in one call). The built-ins' pages and each mod's are kept apart and all used: the first matching page sets the scale and the matching pages of that scale add their cells, the built-ins' first, then the mods' in the order they first set pages, the earlier drawn over the later where cells overlap; a page of another scale waits until the first is gone. Set the pages before painting the texels: the renderer reads a texture when its texels change. Kept through level loads, gone with the mod's unload. `OPENRAC_HOOK_UNKNOWN` for a struct size below its type's, a value out of range or null data (the mod's pages stay as they were). Any thread. Port side: renderer/textures/sharp_cells.cpp |
| `set_motors(mod, port, small_motor, large_motor)` (1.37) | drives pad `port`'s motors (0 or 1, the controller's port as `on_pad` numbers it: the game's pad 1 and pad 2) as the game's own vibration does (libvib): `small_motor` 0 or 1 (the small motor off or on), `large_motor` 0 to 255 (the large motor's strength). The player's `pad_rumble` strength and `pad_rumble_style` apply. Each motor plays the stronger of the game's own value and every mod's, per port, so a mod adds to Going Commando's rumble and never takes it away (Ratchet \& Clank sends none). Like the game's, a command lasts 0.2 s unless sent again: a mod sends it every tick while it rumbles; 0, 0 stops its own. A mod's motors stop with its unload. Call it on the game's thread only (load, `on_frame`, a hook), never from a thread of the mod's: the window's input reads the values without a lock. Once a mod has made a call the port took (0, 0 included), the menu's vibration rows (strength, style, triggers, the phone), greyed out as "Not in this game" in Ratchet \& Clank, which has no rumble of its own, show and apply to its motors until the mod unloads (`mods::any_mod_motors`): a mod that will rumble sends 0, 0 at load so the player's vibration settings show in games without rumble of their own. `OPENRAC_HOOK_UNKNOWN` for a port or value out of range, or a port built without a window. Port side: game/common/mod_api/input.cpp, platform/input.cpp (`Input::set_extra_motors`), debug/menu_controls.cpp (`game_has_rumble`) |
| `menu_option_set(mod, option, state)` (1.37) | an option of the port's menu, by its stable name ([sdk/docs/menu-options.md](../../sdk/docs/menu-options.md): `"frame_rate"`, `"rumble_strength"`), turned `OPENRAC_MENU_OPTION_ON` (usable, even where the port greys it out), `_OFF` (greyed out with "(set by <the mod's name>)"; its keys, such as F2, F4, F11 and the developer keys, and its row on the game's own Video page leave it alone too) or `_DEFAULT` (the port's choice again). Panels, notes and Quit never change, and the volume, the window options and every Controls option are never turned off, only on. Each mod keeps its own state of an option and the newest call wins; a mod's `_DEFAULT` or unload gives back what another mod set, and the mods' reset forgets them all. `rumble_strength` turned on also shows the other vibration rows. A name the port does not know is taken and does nothing. `OPENRAC_HOOK_UNKNOWN` for no mod, a null or empty name, or another state. The launcher and the settings file can still change an option. Port side: game/common/mod_api/menus.cpp, menu_catalog.cpp (`option_name`), debug/menu_items.cpp (`mods_state`) |
| `overlay_image_create(mod, &image)`, `overlay_image_destroy(mod, id)` (1.41) | pictures of the mod's own for its overlay: an `openrac_overlay_image` is a size (1 to 4096 pixels a side), its RGBA pixels (top row first, straight alpha) and `OPENRAC_OVERLAY_IMAGE_SMOOTH` (bilinear with mipmaps) or 0 (the nearest pixel). The port copies it and returns its id (1 or more, never given again in the run); the overlay draws it with `openrac_overlay.image` and `image_quad` (below). At most 256 pictures and 128 MB a mod (`OPENRAC_HOOK_FULL` past them); kept through level loads, gone with `overlay_image_destroy` or the mod's unload. `OPENRAC_HOOK_UNKNOWN` for no mod or picture, a struct size below its type's, a side out of range, no pixels, an unknown flag, or (destroy) an id that is not the mod's. Any thread. Port side: renderer/ui/overlay_images.cpp, game/common/mod_api/graphics.cpp |
| `on_mods_loaded(mod, fn, user)` (1.42) | `fn(user)` once, after the last mod's `openrac_mod_load` and before the game's first tick, in load order: where a mod looks for other mods (`mod_count`, `mod_entry`, which during a load list only the mods loaded before it) and asks for their services. Nothing is taken there: hooks, callbacks and services are `OPENRAC_HOOK_TOO_LATE`. Only during load. A mod whose load fails is not called. Port side: game/common/mod_api/core.cpp (`run_mods_loaded`, from `mods::load`) |
| `service_provide(mod, name, version, table, size)` (1.42) | offers other mods `table` (a plain C struct, first member its `uint32_t size`, kept unchanged until the program ends) as `name`: the mod's own id, a slash and one or more of `a-z 0-9 - _ . /`, at most `OPENRAC_SERVICE_NAME_MAX` (128) characters (`"rumble/effects"`). `version` starts at 1 and grows when the table grows at its end; a change that breaks callers takes a new name. Only during load. `OPENRAC_HOOK_TAKEN` for a name offered already (the first stays), `OPENRAC_HOOK_UNKNOWN` for another form of name, a null table, or a size or version of 0. A mod whose load fails takes its services with it (`undo`), before its library closes; the mods' reset forgets them all. The port keeps only the pointer and the size. Port side: game/common/mod_api/core.cpp |
| `service_find(mod, name, min_version, &out)` (1.42) | the service `name` into `out` (`openrac_service`: its version, table, table size and provider's id), `OPENRAC_HOOK_SIGNATURE` for one older than `min_version` (its version and provider told, no table), `OPENRAC_HOOK_UNKNOWN` for none or a bad `out`. During a load only the services of the mods loaded before it are there; from `on_mods_loaded` on every one is, and an answer stays valid until the program ends (mods are not reloaded while the game runs). sdk/docs/mods-together.md shows a provider and a user. Port side: game/common/mod_api/core.cpp |
| `text_table(mod, texts, count)` (1.43) | the game's texts as the mod gives them: replaces the mod's table with `count` `openrac_text` (`kind`, `key`, `text`; the port copies them), 0 clears it. `OPENRAC_TEXT_ID` keys a text by the game's id, `OPENRAC_TEXT_LINE` a line the game has no id for by the FNV-1a of its text in the disc's first language (the C++ layer's `Mod::text_line_key`), `OPENRAC_TEXT_CAPTION` a caption the game shows as a picture (Ratchet & Clank: 0 to 18 the flight to that level's, 0x100 + k the story's caption k, 0 to 16, "Approaching Planet Veldin..."; drawn by the port in the large font for every language, a line break starting another line; game/rac1/host/flight_pictures.c). A text is in the game's own bytes (its accented letters' codes, its colour and button bytes), at most 1,023, and goes into game memory at its first showing; when the port's string region has too little room left the game's own text shows instead. Where two mods have the same text, the table set first wins. Ratchet & Clank shows them for `msg_string`, the help window (link_localized_display_text, Help_Update: the entry shown is pointed at the mod's text) and the travel scenes' subtitles (draw_subtitles: the line showing, given to the game as a list of its own). Any time; a mod's table goes with its unload. `OPENRAC_HOOK_UNKNOWN` for no mod, another game (none shows them yet), a count below 0, a null array with a count, a null or too long text or an unknown kind (nothing changes). Port side: game/common/mod_api/visuals.cpp, game/rac1/host/texts.c |

A call answers `OPENRAC_HOOK_UNKNOWN` (0 for a count or a size) in a game that has not got it, and `play_scene_from` always; Ratchet \& Clank has the others on both discs. The C++ layer's `has_save_filter()`, `has_shared_progress()`, `has_hero_place()`, `has_overlay()`, `has_shots2()`, `has_moby_list2()`, `has_camera_scripts()` and `has_metal_detect()` say whether the table has them, `has_overlay_phases()` whether it has `on_overlay_phases`, and `has_camera_shake()` whether it has `camera_shake` (1.33).

### Adding and subtracting light

The game itself takes colour away from what is on the screen (a darkening, a shadow, the colour
change of some of its own effects). From 1.33 a mod can do the same, and add light, in its overlay.
`src` is the colour drawn, `a` its alpha, `dst` what is on the screen.

| Blend | Result | Use |
|---|---|---|
| `OPENRAC_OVERLAY_BLEND_ALPHA` (0) | `src * a + dst * (1 - a)` | a panel, a fade |
| `OPENRAC_OVERLAY_BLEND_ADD` (1) | `dst + src * a` | a glow, a flash |
| `OPENRAC_OVERLAY_BLEND_SUBTRACT` (2) | `dst - src * a`, not below 0 | a darkening, a shadow, a "negative" glow, a colour taken out: cyan (0, 255, 255) leaves red alone and takes green and blue away |

- **Overlay.** `openrac_overlay.set_blend(context, blend)` says how the `rect` and `text` calls
  after it go over the frame, until the next call; each mod's callback starts as
  `OPENRAC_OVERLAY_BLEND_ALPHA`, whatever another mod's callback left. `set_blend` returns 0, and
  changes nothing, for a blend the port lacks. Calls are drawn in the order called, so a frame may
  mix the three. C++: `overlay_has_set_blend(overlay)`, `overlay_set_blend(overlay, blend)`.
- **Alpha.** The frame's own alpha is kept by all three. The screen holds colour between 0 and full:
  a subtraction stops at black on the usual 8-bit frame. On an HDR frame (half floats,
  `docs/port/HDR.md`) the blending itself does not stop at 0, as for the game's own subtracting
  effects there.
- **Backends.** One blend on OpenGL, OpenGL ES, Vulkan and Metal: `GL_FUNC_REVERSE_SUBTRACT` with
  the factors (source alpha, one) for the colour and (zero, one) for alpha, which the renderer's
  GL layer turns into the backend's own subtract operation, as it does for the game's.

A mod that must work with a port before 1.33 checks `overlay_has_set_blend()` and, without it,
draws with alpha.

**Pictures and the layer under the HUD (1.41).** `openrac_overlay.image(context, id, x, y, w, h,
angle, rgba)` draws one of the mod's pictures (`overlay_image_create`) centred on (x, y) of the
512 x 448 picture, `w` by `h` in its units *down*, so it keeps its shape on a wide frame as text does
(`w == h` is square as shown), turned `angle` radians counter-clockwise as shown, each texel times
`rgba`, blended as `set_blend` says. `image_quad(context, id, xy, uv, rgba)` stretches it over four
corners in the picture's units (top left, top right, bottom left, bottom right, not kept in shape)
from the places `uv` gives (0 to 1). Another mod's id draws nothing. `openrac_overlay.aspect` is the
frame's width to its height as shown.

`OPENRAC_OVERLAY_UNDER_HUD` with a mod's phases in `on_overlay_phases` asks for a second call each
frame, before the game's own 2D (HUD, text, menus) is drawn: what it draws goes over the world and
under the game's 2D, where heat haze goes, after the world the menus keep for their background is
taken. `openrac_overlay.layer` says which call it is (`OPENRAC_OVERLAY_LAYER_TOP` or `_UNDER_HUD`).
That call runs on the window thread as the frame is handed to the renderer, so its `project` always
answers 0; it is drawn only in a frame that draws the level. A mod's HUD can so put its pictures
under the game's own sprites and text, which it draws from its hooks as before. C++:
`overlay_has_images()`, `overlay_image()`, `overlay_image_quad()`, `overlay_layer()`, and the
`Mod`'s `has_overlay_images()`, `overlay_image_create()`, `overlay_image_destroy()`.

A mod for several discs carries its own table of the addresses and names it
uses on each, as the port's `rac1_version.h` does, and picks it by
`api->version`; one it has no table for it refuses (`fail`).

`openrac/keys.h` (1.2) names every key, mouse button and wheel direction
("binds") and tests them against `openrac_input`; the C++ layer has
`mod.input()`, `mod.take_input()`, `mod.capture_mouse()`, and scripts
`openrac.key(name)`, `pressed(name)`, `mouse()`, `window()`, `take_input(...)`
and `capture_mouse(on)`. The game's own state (in play, paused, the Quick
Select open) is the game's: a mod reads it from game memory as it reads
anything else of the game (openrac-mods' keyboard-mouse reads the game mode).

**Compatibility.** The major version changes when something in the table
changes or goes; a mod built for another major is refused. The minor version
grows when something is added at the end; a mod built for a minor at most
the port's loads. A mod reports the interface its manifest's `api` names,
not the SDK's: `openrac_add_mod` passes it in (`OPENRAC_MOD_TARGET_MINOR`), so
a 1.1 mod rebuilt with SDK 1.2 still loads on a port of 1.1. 1.2 (SDK 1.2.0)
added the keyboard and mouse (`input`, `take_input`, `capture_mouse`, the
`keybind` setting and manifest presets); 1.3 (SDK 1.3.0) the pointer over
the game's picture (`openrac_input.pointer_*`, appended to the state); 1.4
(SDK 1.4.0) the graphics context, views of the game and a Vulkan device made
with the mod (`graphics`, `on_views`, `setup_vulkan`, the manifest's
`vulkan_device`), for a VR mod; 1.5 (SDK 1.5.0) entries in the front-end
menu with a page of the mod's own (`menu_entry`, `menu_rect`, `menu_text`;
the C++ layer's `mod.menu_entry(label, [](const MenuPage&, const MenuFrame&)
{ ... return close; })`); 1.6 (SDK 1.6.0) the tick-boundary and snapshot
calls for an optional practice mod (`on_tick_boundary`, `savestate_size`,
`savestate_save`, `savestate_load`, after 1.5's at the end of the C table; the
C++ `Mod` wrapper's methods of the same names, and `has_savestates()`). They do
not run unless a mod registers and calls them. The separate `project-save-clank`
mod owns persistent slot files and Shift/Ctrl+Numpad 0–9 controls. Slots accept
only the same game, disc, and exact OpenRAC build that created them. 1.7 (SDK 1.7.0) pages of the game's own menus and items of
the title's main menu (`ui_page`, `ui_main_item`, `ui_set`, `ui_open`,
`ui_confirm`, `ui_cursor`, `ui_sound`, after 1.6's; the C++ layer's
`mod.ui_page([](const UiPage&, const UiEvent&) { ... })`, `mod.ui_main_item`,
`UiContent`, `UiItem::button`, `text`, `choice_of`, and `has_ui()`). 1.5's
page of the mod's own drawing stays as it was, in the Options list. 1.8 (SDK
1.8.0) play, the calls a multiplayer mod needs (`play_status`, `level_name`,
`hero_pose`, `figure_create`, `figure_pose`, `figure_remove`, `play_start`,
`play_travel`, `save_capture`, `save_slot`, `save_read`; the C++ layer's methods
of the same names, and `has_play()`), for Ratchet & Clank PAL and NTSC-U
(port/game/rac1/host/play.c). 1.9 (SDK 1.9.0) the world, for a mod that shares a
level between games: the level's mobys by slot and key (`moby_list`, `moby_slot`),
driving, posing, killing and making them (`moby_drive`, `moby_pose`, `moby_kill`,
`moby_spawn`, `figure_slot`), the gate around each moby's update with the hero
standing in for another player (`on_moby_update`, `hero_stand_in`), the hit
watcher and posted hits (`on_moby_hit`, `moby_hit`), `play_eyes` and `bolts`; the
C++ layer's methods of the same names, and `has_world()`; and what the hero and a
figure wear and hold and the shots they fire (`hero_held`, `figure_held`,
`hero_shots`, `figure_shot`; `has_held()`), a line over the picture (`play_notice`;
`has_notice()`), and items of the pause menu's Options page opening the mod's pages
there (`ui_pause_item`; `has_pause_items()`). 1.10 (SDK 1.10.0) optional top-level desktop
menus (`developer_menu`, `take_developer_menu_action`, and `developer_menu_set_label`), whose
selections are handled at tick boundaries. 1.11 (SDK 1.11.0) a folder of the mod's own for its files
(`data_dir`) and the memory card slot the game in progress saves into (`save_slot_current`;
`has_api_11()`). 1.12 (SDK 1.12.0) the calls a mod needs that replaces how the hero moves (a
hoverboard), for Ratchet & Clank PAL and NTSC-U: the hook point of the hero's whole update
(`rac1.player.update`, one over its three level copies), the hero put in a pose from it
(`hero_set_pose`) and his joints posed on top of his animation (`hero_set_joints`), the collision
triangles in a box (`collision_triangles`), props drawn by the
renderer (`prop_create`, `prop_pose`, `prop_hide`, `prop_remove`) and sounds of the mod's own
(`sound_load`, `sound_play`, `sound_set`, `sound_stop`); the C++ layer's methods of the same names,
and `has_api_12()` (`has_hero_drive()`, `has_collision()`, `has_props()`, `has_sounds()`). A game
where no mod takes the hook point or calls them runs as before: the hook point's slot stays null,
the triangles only read memory, a prop or a sound is only made when a mod asks.
1.13 (SDK 1.13.0) touch pad action buttons: `touch_define`, `touch_icon`, `touch_push`,
`touch_hint`, the manifest's `touch` file and `has_api_13()` ("Touch controls" above).
1.14 (SDK 1.14.0) has the mods a party has to agree on: the
loaded mods and their settings listed (`mod_count`, `mod_entry`, `mod_setting`; the C++ layer's
`mods()`, `mod_settings()`), rules a mod publishes for the host's game and the same mod takes in the
members' games (`party_rules_publish`, `party_rules_read`, `party_rules_text`, `on_party_rules`,
`party_rules_deliver`; `has_party_rules()`), `party_replay`, and the manifest's `multiplayer`, for
a mod and for a setting; and what a shared game needs of the port, additive: the card's writes filtered and a party's own save slot
(`card_filter`, `coop_save_write`, `save_slot2`, `save_read2`, `card_saves`, the card notes), shared progress and mission state,
the hero placed, held and revived, a picture drawn over the game (`on_overlay`), shots with more to
say (`hero_shots2`, `figure_shot2`), `moby_list2`, camera scripts, a slot kept for `play_scene_from`,
`play_live_picture`, `on_metal_detect`, the data packs (`packs_info`, `packs_entry`), `clipboard_set`,
`open_link`, `world_family`, `sim_digest` and `identity_key`.
1.15 (SDK 1.15.0) a mod's own settings set from the game and written into the launcher's list
(`setting_set_bool`, `_int`, `_float`, `_string`; the C++ layer's `set_setting<T>()`, scripts'
`openrac.set_setting`), and the launcher's changes while the game runs heard (`on_settings`,
`openrac.on_settings`); `has_settings_set()`.
1.16 (SDK 1.16.0) a mod's own data kept with the game's saves (`save_data_set`, `save_data_get`,
`on_save_data`; the C++ layer's `save_data_set()`, `save_data()`, `on_save_data()`,
`has_save_data()`), so loading an older save brings back what the mod had then.
1.17 (SDK 1.17.0) the game's own collision query asked by a mod (`collision_line`,
`OPENRAC_LINE_LEVEL`, `OPENRAC_LINE_MOBYS`, `openrac_line_hit`; the C++ layer's `collision_line()`,
`has_collision_line()`), so a mod's shots stop at walls, doors, crates and creatures as the game's do.
1.18 (SDK 1.18.0) a prop fixed to a moby's joint (`prop_attach`, `OPENRAC_ATTACH_HELD`; the C++
layer's `prop_attach()`, `has_prop_attach()`), drawn with the moby's animation each frame, and
where it was drawn (`prop_frame`, `prop_frame()`): the way a weapon in the hand points.
1.19 (SDK 1.19.0) switches and choices in a mod's developer menu (`developer_menu_switch`,
`developer_menu_choice`, `developer_menu_value`; the C++ layer's `menu_switch()`, `menu_choice()`,
`menu_value()`, `has_menu_switches()`), which the menu shows and changes at once while it pauses the
game, the mod reading their state at its next tick boundary.
1.20 (SDK 1.20.0) native Vulkan access only for a mod whose manifest asks for it (`"vulkan_queue": true`,
sdk/docs/views.md).
1.21 (SDK 1.21.0) a hook point called as the game calls it, the mods' replacements included
(`hook_entry`; the C++ layer's `hook_entry<HookPoint>()`, `has_hook_entry()`).
1.22 (SDK 1.22.0) render-only reward models (`moby_visuals`, `openrac_moby_visual`), guest text
(`guest_text`), a sprite tint (`sprite_tint`) and pickup presentations (`pickup_animation`).
These reward calls follow the 1.21 entry in the API table; check interface 1.22 before using them.
1.23 (SDK 1.23.0) a render-only material on one moby (`moby_material`, `OPENRAC_MOBY_MATERIAL_TINT`
and `_PLATINUM`; the C++ layer's `moby_material()`, `has_moby_material()`), after the 1.22 entries.
1.24 (SDK 1.24.0) obsidian, a third material for `moby_material` (`OPENRAC_MOBY_MATERIAL_OBSIDIAN`):
glossy black with an inner glow in `rgb`'s colour (0xFFFFFF the default violet-red). The table is
unchanged; a port older than 1.24 refuses the material, so a mod falls back to another.

1.25 (SDK 1.25.0) energy, a fourth material for `moby_material` (`OPENRAC_MOBY_MATERIAL_ENERGY`, or
`OPENRAC_MOBY_MATERIAL_ENERGY_AT(level)` with a level from 0 to 15): the moby's body keeps its colours
with a little of `rgb` and a glowing rim in it, and the effects it makes are drawn in `rgb` at their
own brightness: its glow packets, the world quads its draw callbacks draw and the particles tied to
it (attached, or naming it as their owner). A higher level draws them brighter and the particles
larger. Render-only; a port older than 1.25 refuses the material.
Also in 1.25, copies of a level's placed enemies (`moby_copy_check`, `moby_copy`, `OPENRAC_COPY_*`;
the C++ layer's `moby_copy_check()`, `moby_copy()`, `has_moby_copy()`), after `moby_material`; Going
Commando's (`port/game/rac2/host/enemy_copies.c`), which also makes a mod's moby with `moby_spawn`
(1.9) from this release on.
1.26 (SDK 1.26.0) copies that wake: the table is unchanged, but a copy is now put in the moby cells
and on its squad's group list, so it wakes, is alerted and is counted with its squad (a 1.25 port's
copies of a squad's enemies never woke, were never drawn and could not be hit), it dies once, and a
moby whose pvars hold another moby (a part of its own) is not copied. A mod that makes copies asks
for 1.26 (the C++ layer's `has_squad_copies()`).
1.27 (SDK 1.27.0) more room for spawned mobys (Going Commando): `moby_pool_raise(extra)` asks for up
to 512 more spare slots in every level loaded from then on, and `moby_pool_status` reads the
level's pool (slots in all, alive, free, added). The game makes every spawned moby (a bolt, a shot,
an effect, a copy) from the spare slots its level's file sets (200 to 400; Barlow's 398), and a spawn
with none free is lost; NG++'s copies of Barlow's enemies alone take 79. The port raises the count
as the level's gameplay file is decompressed (port/game/rac2/host/moby_pool.c), the way Ratchet &
Clank's bigger pool does. Ask in `load()` (the C++ layer's `has_moby_pool()`, `moby_pool_raise()`,
`moby_pool_status()`). A level gets what fits below the data the game keeps at the top of RAM for
every level (the ship's class first): its first load runs without the raise to measure it, then again
with what fits (Smolg 431 slots, Barlow 549, Boldan 727 on NTSC-U v1.01, the others the whole
request). Before, a raise past that room laid the level's lists over the ship's class and crashed in
its cockpit glass or the level's load.

1.28 (SDK 1.28.0) a row's look in a mod's tab (`developer_menu_look`): a row to read, not to press,
a locked one drawn dim, text at its right ("Earned", "24/40"), a progress bar under its label and an
icon a mod added with `touch_icon` (the menu draws it from its own texture, ImGui's, white with the
accent's ink tinted: port/renderer/ui/menu_icons.cpp). For a list of achievements or stats in
OpenRAC's menu, drawn as the port's own rows (the C++ layer's `menu_look()`, `menu_look_clear()`,
`has_menu_look()`).
1.29 (SDK 1.29.0) the hero's weapons and their shots (Going Commando, every disc):
`on_weapon_fire` tells a mod each shot the hero's weapon fires, after the tick that made it, with
its weapon, moby, gun, target and a serial; a weapon with no shot moby of its own is told the ticks
it spends rounds. From that call `weapon_refire(serial, yaw, pitch)` fires the shot again through
the game's own spawn for its class, turned, at no ammo; the copy is the game's shot and is never
told to `on_weapon_fire`. `on_shot_end` tells each such shot's end (an impact, its time out, gone,
the level left) and where. `moby_spawn_live` makes a shot of one of the nine classes the port knows
(the Minirocket Tube's and RYNO II's rockets, a seeker, a hoverbomb, a bomb, a gravity bomb, a
bomblet, a decoy, a miniturret) through the same spawns, so the game runs it; one of the rockets
can go off where it is made. `weapon_look(item, material, rgb)` draws a weapon's shots, what their
updates make (their blasts, debris and particles, detached ones too) and the gun's muzzle effects
with a moby material. `moby_status` freezes a moby (its update and animation left out but for one
update for each new hit, so it is hurt and dies) or slows it to a half or a third, and
`weapon_record(item)` gives a weapon's record in the level's weapon table (its shots' speed and rate,
its damage). The spawns are wrapped and the moby loop is the game's written as host C
(port/game/rac2/host/weapon_shots.c), which also calls the mods' gate (`on_moby_update`) on Going
Commando now; `moby_hit` there posts through the game's QueueMobyImpact. A shot fired again or made
live counts against 128 a tick and needs 32 spare moby slots (`moby_pool_raise`). The C++ layer's
`has_weapon_shots()`, `on_weapon_fire()`, `weapon_refire()`, `on_shot_end()`, `moby_spawn_live()`,
`weapon_look()`, `moby_status()`, `weapon_record()`.

1.30 (SDK 1.30.0) weapons whose targets are picked on screen or not (Going Commando, every disc):
`weapon_ignore_culling(item, enabled)`. The game picks a weapon's targets only among the mobys it
drew last frame (their drawn flag, set for the 4:3 view and the draw distance), and its drones aim
along the camera, so the auto-targeting weapons miss the enemies behind the camera or off screen.
For these items a mod may have those picks take every enemy in the weapon's range and in sight (no
wall of the level on the line, by the game's own line test) instead; the range and caps stay the
game's:

| Item | Weapon | What changes |
|---|---|---|
| 43 | Zodiac | its pulse |
| 28 | Plasma Coil | the arcs of the Plasma Coil's and the Plasma Storm's shots |
| 31 | Synthenoid | its drones and the Kilonoids (its Mega): their nearest enemy all around, not in the camera's cone; the hero's own target still first |
| 24 | Seeker Gun | its seekers homing |
| 41 | Miniturret Glove | its turrets and the Megaturrets |
| 45 | Shield Charger | the shield's damage and the Tesla Barrier's arcs |
| 18 | Tesla Claw | it keeps a held target that went off screen |

The port wraps the game's pick (SelectBestTargetInCone) and the Shield Charger's and Tesla Claw's
updates, and marks the enemies drawn around them only while that weapon's gun, shot, drone or turret
picks (port/game/rac2/host/weapon_culling.c); nothing else sees the flag change. The player-aimed
locks (the hero's aim, the Lancer, the Minirocket Tube, the Gravity Bomb, the RYNO II and the like)
follow the camera as the game has them. Several mods may ask; it holds while any does. The first
1.30 ports knew only 43 and 28 and refuse the rest. The C++ layer's `has_weapon_culling()`,
`weapon_ignore_culling()`.

1.31 (SDK 1.31.0) a mod's overlay over the game's menus and scenes, and the pad's buttons in its
text: `on_overlay_phases(fn, user, phases)` draws with the same callback over a level in play, a
level with a menu up (the pause menu, the Gadgetron vendor, a dialog) and a scene, as the mod asks,
and `openrac_overlay.phase` says which; `on_overlay` stays play's alone, so a mod that took it sees
no change. The phase is the one of the tick the frame was captured at, kept with the frame. The
button tokens 0x10 to 0x19 (`OPENRAC_UI_CROSS`, `_CIRCLE`, `_TRIANGLE`, `_SQUARE`, and new
`_L1`, `_R1`, `_L2`, `_R2`, `_LEFT_STICK`, `_RIGHT_STICK`) are drawn in `hud_text_set`'s lines
(Ratchet & Clank) and the overlay's text, each as the player's device has the button, and
`button_label(button, out, size)` gives the same label as text, for any OPENRAC_PAD_* button, and
the kind (`OPENRAC_BUTTONS_PLAYSTATION`, `_LETTERS`, `_KEYS`). Scripts have it as
`openrac.button_label(button)`. The C++ layer's `has_overlay_phases()`, `on_overlay_phases()`,
`has_button_label()`, `button_label()`.

1.33 (SDK 1.33.0) a set of additions, each its own calls at the end of the table (a port before 1.33
has none of them; ask in `load()` with the C++ layer's `has_*()`):
- props skinned with joint matrices of the mod's own (`prop_set_skin`, `OPENRAC_PROP_JOINTS_MAX`; the
  C++ layer's `prop_set_skin()`, `prop_clear_skin()`, `has_prop_skin()`);
- blends that take colour from the screen or add to it, as the game's own effects do:
  `OPENRAC_OVERLAY_BLEND_ADD` and `_SUBTRACT` through `openrac_overlay.set_blend`
  (`overlay_set_blend()`), for `rect` and `text`;
- a mesh of the mod's drawn in place of a moby's model: by slot, by class in the world or menus, or by
  address (`model_create`, `moby_model_slot`, `moby_model_class`, `moby_model_at`,
  `OPENRAC_MODEL_HIDE_NATIVE`);
- the game's own camera shake on the level's camera (`camera_shake`; `has_camera_shake()`);
- the game's own particle effects with options (`particle_spawn_ex`, `openrac_particle_spawn`,
  `OPENRAC_HOOK_FULL`) and custom 32 x 32 particle textures (`particle_texture_register`,
  `openrac_particle_texture`);
- the data folder of an installed game declared in the manifest's `reads_games` (`game_data_dir`,
  `OPENRAC_HOOK_REFUSED`);
- the gameplay camera's visibility culling bypassed on a mod's request (`camera_visibility_bypass`);
- for Ratchet & Clank: cooperative item id reservation (`rac1_reserve_item_ids`), native ammo panel
  offsets (`rac1_ammo_panel_offset`), and playable native-backed custom weapons
  (`rac1_weapon_register`, `rac1_weapon_grant`, `openrac_rac1_weapon`).

1.34 (SDK 1.34.0) paint, a fifth material for `moby_material` (`OPENRAC_MOBY_MATERIAL_PAINT`, or
`OPENRAC_MOBY_MATERIAL_PAINT_AT(level)` with a rim glow level from 0 to 15): the moby repainted in
`rgb` over its own shading (each texel's grey, its contrast raised a little, times the colour), a white
highlight and a rim in the colour by the level, its glow packets in the colour (mesh.frag's
`paint_texel`, `paint_colour`, `paint_shine`); a material on every moby of a class in the world and/or
the menus' own pictures (`moby_material_class`, the scopes of `moby_model_class`; a moby's own
`moby_material` wins; the C++ layer's `moby_material_class()`, `has_moby_material_class()`,
`has_paint()`); and Going Commando's armour vendor as hook points: its list
(`rac2.armor_vendor.build_list`), its purchase dialog (`rac2.armor_vendor.buy`) and the vendor's
preview of the row under the cursor (`rac2.vendor.preview`). The armour vendor is the weapon vendor's
menu in mode 3 (a Megacorp Vendor whose pvars +0x94 is 2): 12-byte rows {icon, price, armour} at
`g_vendorUi` +0x140, and its preview is Ratchet himself (class 0) in the row's armour, drawn with the
menu's camera, so a mod colours it with `moby_material_class(0, OPENRAC_MODEL_MENU, ...)`
(docs/port/RAC2_NOTES.md, "The armour vendor").

1.36 (SDK 1.36.0) sharper pictures of cells a mod paints in a texture of the 2D layer
(`sharp_cells`, `openrac_sharp_page`, `openrac_sharp_cell`): what the built-in keyboard and mouse's
key prompts do for the font's button icons, open to mods, so a mod's own glyphs or icons stay sharp
on a 4K screen. The renderer keeps the built-ins' pages and each mod's apart (a mod's no longer
replace the key prompts' or another mod's) and draws the cells of every matching page of one
scale. The C++ layer's `has_sharp_cells()`, `sharp_cells()`.

1.37 (SDK 1.37.0) the pads' motors driven by a mod (`set_motors`), as the game's libvib drives
them: each motor plays the stronger of the game's value and every mod's, held 0.2 s as the game's
are, the player's rumble settings applied, and a mod's stop with its unload. A mod that has made
a call (0, 0 at load will do) brings the menu's vibration settings back in a game without rumble
of its own. A mod also turns an option of the port's menu on or off by its stable name
(`menu_option_set`, `OPENRAC_MENU_OPTION_DEFAULT`, `_ON`, `_OFF`; sdk/docs/menu-options.md). The
C++ layer's `has_set_motors()`, `set_motors()`, `menu_option_set()`. Script mods get both as
`openrac.set_motors` and `openrac.menu_option_set`.

1.38 (SDK 1.38.0) an accent for the paint material (`OPENRAC_MOBY_MATERIAL_PAINT_ACCENT_AT(level,
accent_rgb)`): the model's strongly saturated texels (saturation 0.45 to 0.7 and up, not nearly
black: a visor, lamps, stripes; Carbonox's grey suit has red eyes and a teal lamp) are drawn in
`accent_rgb` instead of `rgb`, brighter by the texel's own value, and lit as the body is; the rest
of the model is painted as before and the rim keeps the body's colour. The accent keeps the top 3
bits of each channel. No new member: the material's bits 12 to 24 carry it (a port before 1.38
refuses them, so a mod checks `has_paint_accent()` first). mesh.frag's `paint_accent_mask`; the
instance's `mod_material` is a `uint16` now (`scene::paint_material`).

1.39 (SDK 1.39.0) paint that draws the moby's effects in its colour
(`OPENRAC_MOBY_MATERIAL_PAINT_EFFECTS`, a bit on `OPENRAC_MOBY_MATERIAL_PAINT_AT` or
`_ACCENT_AT`): the world quads the moby's draw callbacks draw and the particles tied to it take the
paint's `rgb` at their own brightness, brighter and larger with the paint's level, as energy's do;
the model is painted as before. `weapon_look` takes paint too, so a weapon's shots can be
repainted (a meteor turned into a shard of ice) with their trails and sparks in the same colour. No
new member: a port before 1.39 refuses the bit and paint in `weapon_look`, so a mod checks
`has_paint_effects()` first.

1.41 (SDK 1.41.0) pictures of a mod's own for its overlay (`overlay_image_create`,
`overlay_image_destroy`, `openrac_overlay_image`), drawn turned, tinted and kept in shape
(`openrac_overlay.image`) or over any four corners (`image_quad`), and a second overlay call under
the game's 2D (`OPENRAC_OVERLAY_UNDER_HUD`, `openrac_overlay.layer`), with the frame's aspect
(`openrac_overlay.aspect`). The overlay's rectangles and text are drawn as before, now through the
same textured program. The C++ layer's `has_overlay_images()`, `overlay_image_create()`,
`overlay_image_destroy()`, `overlay_has_images()`, `overlay_image()`, `overlay_image_quad()`,
`overlay_layer()`.

1.42 (SDK 1.42.0) what mods offer each other: a mod's **services**, tables of its own other mods
find by name and version (`service_provide`, `service_find`, `openrac_service`,
`OPENRAC_SERVICE_NAME_MAX`), and a call once every mod has loaded (`on_mods_loaded`), where a mod
sees every other mod whatever the load order. A base mod can so own something several mods change
(the pads' rumble, the hero's movement) and the others call it instead of hooking the same thing.
The C++ layer's `has_services()`, `provide()`, `service<T>()`, `on_mods_loaded()`, and `find()` and
`loaded()` over the 1.14 list; script mods get `openrac.mod_loaded(id)`, a mod's version or nil
(services are native only). sdk/docs/mods-together.md.
1.43 (SDK 1.43.0) the game's texts from a mod (`text_table`, `openrac_text`, `OPENRAC_TEXT_ID`,
`OPENRAC_TEXT_LINE`, `OPENRAC_TEXT_CAPTION`): a translation, or any text changed, wherever the game shows it, with no limit
but the port's string region; in Ratchet & Clank its messages, help window and travel scenes'
subtitles. The C++ layer's `has_text_table()`, `text_table()` and `Mod::text_line_key()`.

The port's own readers of the pad (the movie player) and its Start skip take the
report the mods leave, so a key a mod binds to Start skips as the pad's
does. The port keeps every hook point it has had, with its
signature, for as long as the major version lasts.

**What a mod must not do**: keep pointers into game memory across levels
(the level's program moves its globals: ask `relocate_*` each time), call into
the port from another thread, or unload itself. Everything happens on the
game's thread.

## 7. Safety and crashes

- **Before the game starts**: the checks of section 5. The launcher runs the
  same checks on what it can see (format, game and disc, interface version
  against its port's, a library for this platform, dependencies and
  conflicts) and shows the result on the mod's row before Play; the port's
  `status.json` adds what only loading tells (a hook point missing, the mod's
  own refusal).
- **The log**: the session header gets a `mods` line (`lock-strafe 1.0.0`, or
  `none`, or `none (purist mode)`), and each refused mod a warning.
- **A crash**: the report (`<data>/crashes`) lists the loaded mods (id,
  version, library) in a section of its own, and when the faulting address,
  or one of the host frames, lies in a mod's library (`dladdr`;
  `GetModuleHandleEx` on Windows), it says so: `in mod lock-strafe
  (lock_strafe.dylib+0x1a2c)`. The launcher's crash notice suggests trying
  again in Purist mode when mods were loaded.
- **Trust**: a native mod is a program and runs with the game's rights. The
  launcher says so when one is installed and shows where it came from
  (`homepage`); OpenRAC does not sign or vet mods. On macOS the launcher
  takes the download quarantine off the libraries it installs, which the
  system would otherwise refuse to open. On Linux and macOS the port does not
  load a library that another user of the computer could swap: the file, or a
  folder above it, owned by another user than you and root (links are
  followed). Your own that all may write in (a program started from Steam
  may run with umask 0) are closed to others (`chmod o-w`) and load. Disks that keep no
  owners (FAT, exFAT, NTFS, network and FUSE disks) are not checked.
- **No mods**: the port reads nothing but the list's absence, binds no hook,
  runs no callback, and the game is the retail game (with the port's fixes).

## 8. The SDK

`sdk/` in OpenRAC: the headers, a CMake package, a template and an example.
No copy of OpenRAC is needed to use it: each version is published as one
archive, `openrac-mod-sdk-<version>.zip`, on the release `sdk-v<version>`
of OpenRAC/OpenRAC, with its SHA-256 ([sdk-release.yaml](../../.crow/sdk-release.yaml),
[package_sdk.py](../../sdk/tools/package_sdk.py)). A stable SDK
`1.N.0` (made with a stable launcher) has interface 1.N; a dev SDK `1.N.P`
(made on master) may already have the next minor. The archive is the same
bytes wherever it is made, so a mod's build can pin it (openrac-mods does:
`sdk.lock`). To add a call to the table or see how versions are picked,
follow [MOD_API.md](https://github.com/OpenRAC/OpenRAC/blob/master/docs/port/MOD_API.md).

```sh
unzip openrac-mod-sdk-1.0.0.zip
cmake -S my-mod -B build -DOpenRACMod_DIR=$PWD/openrac-mod-sdk-1.0.0/cmake
cmake --build build
python3 openrac-mod-sdk-1.0.0/tools/package_mod.py build/package/*   # dist/<id>-<version>-<platform>.zip
```

`openrac_add_mod(<target> MANIFEST openrac-mod.json SOURCES ...)` makes the
shared library with the interface's headers, hidden symbols but the entry
points, no undefined symbols left for the port to fill (each platform's
linker is told so), and a `package` folder laid out as the mod's archive.
`package_mod.py` checks the manifest by the rules of section 3, puts the
library at its platform's path and writes the `.zip`; `--merge` joins the
archives of several platforms into one, which is what a mod's release
publishes. [sdk/README.md](../../sdk/README.md) has the steps for macOS,
Linux and Windows (Clang or MSVC).

## 9. The launcher

The Mods tab shows, for each game with a port, a **Mods** panel above the
level editor's steps and the packs:

- each installed mod, in load order: its name, version, author, a switch, and
  its state in a few words (Ready, Not for this disc, Needs OpenRAC with
  interface 2.0, Needs mod X, Conflicts with Y, Not loaded at the last start:
  the reason). Up and down move it in the order;
- the mod's settings, from its manifest, as the launcher's settings rows
  (a switch, a segmented control or radios, a number, a text field:
  [STYLE.md](../../launcher/docs/STYLE.md)), written to `plugins.json` as
  they change;
- **Add a mod**: a `.zip` or a folder (or one dropped on the page). A format-2
  manifest goes to `plugins/<id>` (an older version of the same id is
  replaced, its settings kept); a format-1 one is a data pack and goes to the
  packs below. A mod for another game is refused;
- **Remove**, in the row's menu, set apart in `--err`;
- **The Mods switch** under Play on the game's page (off by default): off, Play
  passes `--no-mods` (Purist mode, Enhanced graphics off as well); on, Play
  puts the packs together and passes `--plugins` and `--mods`. The Mods tab says when it is off.

Play passes nothing more: the port reads `plugins.json` from the data folder
it is given. The Rust side is `core/src/plugins.rs`, with tests on mods made
in a temporary folder.

**The player's multiplayer name.** Settings, General, has a **Multiplayer
name**: 3 to 16 letters, digits and underscores, made up at the launcher's
first start (an adjective, a noun and 2 or 3 digits: `SwiftLombax427`) and
changed there. It is the launcher's, not a mod's setting, since every online
mod shows the same one. Play starts the game with it in the environment as
`OPENRAC_PLAYER_NAME` (only a valid one: otherwise it is left out), and a
native mod reads it with `getenv` (openrac-mods' `multiplayer` does, with a
name of its own when there is none). The port itself does not read it. The
Rust side is `core/src/multiplayer.rs`.

Beside the name, Settings, General, has the **Multiplayer server**: the hub
online play starts at, a host and a port, the official `hub.openrac.dev:7177`
unless the player names another (anyone can host the OpenRAC/Server backend).
The hub logs players in and lists the game servers (OpenRAC/Server README,
"The hub"). Play gives it to every game as `OPENRAC_SERVER=host:port`
(`[v6]:port` for an IPv6 address), always, the official one included; a mod
reads it with `getenv`, as it reads the name (openrac-mods' `multiplayer` does
when its own `server` setting is empty, and falls back to
`game.openrac.dev:7770` when the variable is not set either: a game started
without the launcher; that mod still talks to a game server directly, not to
a hub). The port itself does not read it for mods; Up Your Arsenal's own
online play does, through the hub.

Beside the name the launcher keeps a key: 128 random bits, made once and never
shown, given to the game as `OPENRAC_IDENTITY_KEY`, which a mod reads with
`identity_key()` (interface 1.14). It is what a host bans, so a new name gets
round no ban. It proves nothing: it is a player's own word for who it is. A game
started without the launcher has none.

Above the installed mods, Ratchet & Clank's panel has one **built-in** entry,
**Enhanced graphics** (experimental): not a mod in `plugins/`, but the port's
own enhanced renderer (port/enhanced), shown with a mod's row and page. Its
switch and settings are keys of the game's settings file
(`enhanced_rendering`, `probe_lighting`, `enhanced_shadows`, `gtao`,
`gtao_quality`, `probe_gi_multiplier`, and under Advanced `gtao_strength`,
`gtao_radius`, `gtao_half_resolution`: [SETTINGS.md](SETTINGS.md)); with it
on, Play adds `OPENRAC_GL_API=vulkan` and `--probes <data>/probes/<version>`,
and the page runs and follows the `probe-bake` action that bakes the probes
from the player's own levels. Purist mode does not turn it off: it is not a
mod. The Rust side is `core/src/enhanced.rs`.

**A save says what it was played with.** While any mod is loaded, the port
writes a small file beside each save the game writes,
`<card>/<save folder>/save<N>.bin.mods`:

```json
{"format": 1, "saved": "2026-10-29T14:02:11", "mods": [{"id": "lock-strafe", "version": "1.0.0"}]}
```

Saving over the slot without mods removes it, so the mark is always what the
save was last written with. The save file itself is never touched: its header
has no room, every section carries a CRC, and a real memory card must still
take the file ([port/assets/disc/save_game.h](../../port/assets/disc/save_game.h)).
The game never sees the mark: `sceMcGetDir` leaves it out of a listing. The
mark is written by [lib/mc.c](../../port/game/common/lib/mc.c) from
`openrac_game_loaded_mods`, which the mod loader sets once at start
([mods.cpp](../../port/game/common/mods.cpp)). The launcher's Saves block
shows a **Mods** badge with the names on hover (`core/src/saves.rs`), and
Ratchet & Clank (PAL) shows the same badge on the game's own memory card page
([rac1/host/save_marks.c](../../port/game/rac1/host/save_marks.c), the
`Pause_DrawSaveSlots` wrap); the NTSC-U disc shows it in the launcher only,
until that page's draw is carried over.

### A mod's page

A mod can have its own page in the launcher, for work done outside the game
(for example, making a texture pack from the game's textures). Add
`"tool": {"page": "ui/index.html"}` to the manifest. The Mods tab then shows
an **Open** button, and the page opens in a frame. A mod with only a page (no
`plugin`, no scripts) is never switched on, because the game has nothing to
load.

The page is the mod's own code, so it is kept apart from the launcher
([core/src/mod_tools.rs](../../launcher/core/src/mod_tools.rs),
[src-tauri/src/mod_tool.rs](../../launcher/src-tauri/src/mod_tool.rs)):

- It is served from the mod's folder on its own address,
  `openrac-mod://localhost/<game>/<mod id>/<path>`
  (`http://openrac-mod.localhost/...` on Windows and Android). It cannot
  reach the launcher's page or commands.
- It can load only its own files (scripts, styles, pictures, WebAssembly,
  workers). It has no network.
- It asks the launcher for things by messages
  ([lib/modTool.ts](../../launcher/src/lib/modTool.ts) checks each one):

| Call | Arguments | Answer |
|---|---|---|
| `info` | | `{game, version, packId, mod: {id, name, version}, system}`. `packId` is the game's texture pack id (`rac1-pal`), `system` is `android` or `desktop` |
| `list` | `root`: `levels` or `dump` | `[{path, size}]`: the levels read from the disc, or the textures the game dumped. Only `.png .gif .glb .gltf .bin .json .txt` |
| `read` | `root`, `path`, optional `start` and `length` | the bytes (an `ArrayBuffer`, at most 64 MB), or that part of the file |
| `storeGet`, `storeSet` | `key` (`[a-z0-9_-]`, at most 64), `value` (JSON, at most 1 MB; null removes it) | the mod's own value, kept across updates |
| `save` | `name`, `extension` (`zip` or `json`), `bytes` | asks where to save. The saved name, or `""` if the player backed out |
| `saveStart` | `name`, `extension` | starts a large file sent in parts. A token, or `0` if the player backed out |
| `saveWrite` | `token`, `bytes` | the next part, in order |
| `saveEnd` | `token`, `keep` | the saved name, or `""` when dropped. A file not ended before the page closes is deleted |
| `open` | `extension` (`json`) | a small file the player picks (at most 1 MB), or null if they backed out |
| `close` | | goes back to the mod's page |

A message is `{openrac: 1, id, call, args}`, posted to `window.parent`. The
answer is `{openrac: 1, id, ok: true, value}` or
`{openrac: 1, id, ok: false, error}`. The page never names the game: the
launcher answers for the game it was opened for. Only the store and the files
the player saves are written.

Controller buttons go to the page as `{openrac: 1, event: "pad", button, down}`
(`up`, `down`, `left`, `right`, `accept`, `back`, `prev`, `next`, `more`), and
the page moves its own focus. Escape, the Back button or the `close` call
return to the mod's page.

### A mod's save data

A native mod that keeps its own state per save (in its data folder, `openrac_api.data_dir`, never
on the memory card) can describe that file under `save_data` in its manifest; the save editor then
shows its fields for the save opened, while the mod is on, and saves a change into the file
(launcher/core/src/mod_save_data.rs; Going Commando's editor so far). Saving there is refused while
the game runs: the mod keeps the record in memory and writes it at the next save.

```json
"save_data": {
  "file": "tiers.txt",
  "records": "clock-hex",
  "size": 56,
  "title": "Weapon tiers",
  "fields": [
    {"key": "item_30", "name": "Lancer", "offset": 30, "mask": 127, "max": 8,
     "choices": ["None", "Alpha", "Beta", "Gamma", "Delta", "Epsilon", "Zeta", "Eta", "Omega"]}
  ]
}
```

- `file`: a plain file name in the mod's data folder.
- `records`: the file's layout. `clock-hex`: a line per save, the save's clock (the 8 bytes the game
  stamps when it saves; Going Commando's chunk 4, `g_saveClock`) as 16 hex digits, a space, and the
  record's `size` bytes (at most 4096) as hex; the last line of a clock is its record. A save the
  file has no record of gets one, zeros but the fields set.
- `fields`: one byte each at `offset`; `mask` (255 when absent) the bits the field owns, the others
  kept; values `min` (0) to `max` (255), named by `choices` from 0 when it has them.
- `attach` (optional): show the field beside one of the editor's own elements instead of in the
  mod's section, `{"to": <kind>, "id": <number>, "as": <how>}`. Kinds so far: `item` (an item of the
  game's list by its item number: Going Commando's Lancer is 30), shown `as` `version` (the item's
  version picker goes on past the game's versions with the field's values above `min`, named by
  `choices` and grouped under the mod's name) or `row` (a control of its own in the item's row).
  A kind, item or way the editor does not know leaves the field in the mod's section, so a manifest
  can name targets a later launcher adds (planets, levels, sections). Several mods may attach to one
  item: their tiers stack in the picker, their row controls one after another, each tagged with its
  mod; when two mods both have a tier set, both are shown as a conflict, and picking either puts
  the other back to `min`.
- `requires` (optional, on an `as: "version"` field): `{"version": "last"}` ties the field's values
  above `min` to the game's last version of the item. Picking such a value also moves the item to its
  last version (V4, or V2 for a weapon with two), with the ammo and experience the game's upgrade
  leaves; picking a game version in the picker puts the field back to `min`.

The editor's Save writes the card (its own checks, backup and refusal while the game runs) and
then each mod's file by its own path; a mod's section keeps its own Save for the fields shown there.
NG++ attaches its 24 tiers this way:

```json
{"key": "item_30", "name": "Lancer", "offset": 30, "mask": 127, "max": 8,
 "choices": ["None", "Alpha", "Beta", "Gamma", "Delta", "Epsilon", "Zeta", "Eta", "Omega"],
 "attach": {"to": "item", "id": 30, "as": "version"}, "requires": {"version": "last"}}
```

## 10. Mods in a git repository

A player pastes a repository's address in the Mods tab (**Add from a
link**), and the launcher finds the mods in it, shows them, and installs the
one chosen, built: players have no compilers, and nothing is ever built on
their machine. For that, a repository keeps to these conventions; the SDK's
template ([sdk/template](../../sdk/template)) and
[openrac-mods](https://github.com/OpenRAC/openrac-mods) follow them.

**Where the manifests are.** One mod: `openrac-mod.json` at the top of the
repository. Several: one folder per mod at the top, each with its
`openrac-mod.json` (openrac-mods: `lock-strafe/openrac-mod.json`). A top-level
`openrac-mods.json`, `{"format": 1, "mods": ["lock-strafe", ...]}`, may list
the folders instead, and then only those are read. In a mod's folder:

```
openrac-mod.json        the manifest (section 3)
README.md, LICENSE      shown to players before they install
CMakeLists.txt, src/    a native mod's sources (built by the workflow, never by the launcher)
tests/                  its tests
level_NN/, ...          a data pack's files, as extractor/MODDING.md lays them out (format 1)
```

**Releases carry the built mods.** A tag `v<version>` (or, in a repository
of several mods released apart, `<id>-v<version>`) makes a GitHub release
with, for each mod:

| Asset | |
|---|---|
| `<id>-<version>-<platform>.zip` | the mod for one platform (`macos-arm64`, `linux-x86_64`, `windows-x86_64`, ...): what the launcher downloads |
| `<id>-<version>.zip` | every platform's joined, for installing by hand |
| `SHA256SUMS` | `sha256sum`'s format, a line per asset. Needed only for an asset GitHub gives no `digest` for (older uploads); the launcher refuses an asset with neither, or whose hash differs from either |

The SDK's template carries the workflow that makes them
([template/.github/workflows/build.yml](../../sdk/template/.github/workflows/build.yml):
build and test on macOS, Linux and Windows, package, join, publish on a tag),
so a modder pushes a tag and nothing else; openrac-mods uses the same file.

**What the launcher does** (`launcher/core/src/remote.rs`):

1. reads the address: `https://github.com/<owner>/<repo>` (with
   `/tree/<ref>` or `/releases/tag/<tag>` naming a version), or any other git
   host's address;
2. on GitHub, without git: the latest release (or the one named) through
   GitHub's HTTPS API, the repository's tree at its tag for the manifests, and
   each manifest's text. It shows each mod's name, version, author, the
   repository and its owner, the games and discs it is for, its interface
   version and whether this launcher's port can load it, before anything is
   installed, with the warning that a native mod runs code on this computer;
3. installs the chosen mod: a native mod is the release's
   `<id>-<version>-<platform>.zip` for this computer, checked against
   GitHub's `digest` for the asset and `SHA256SUMS`, then installed as a `.zip`
   is (section 9). A mod with no asset for this platform, neither a digest nor
   a `SHA256SUMS` line, a hash that differs, or a
   manifest in the archive that is not the one shown, is refused with that
   reason. A data pack (no `plugin`) comes from its asset when the release
   has one, else from the repository's archive at the release's tag (or the
   commit shown), its folder only;
4. other git hosts: a data pack through `git` (a shallow clone at the
   tag) when git is installed; a native mod needs a host with releases
   (GitHub today; GitLab, Gitea and Forgejo have the same and can follow);
5. remembers where each mod came from, `<data>/plugins/sources.json`:

```json
{ "format": 1,
  "mods": { "lock-strafe": { "url": "https://github.com/OpenRAC/openrac-mods",
                             "path": "lock-strafe", "version": "1.0.0",
                             "tag": "v1.0.0", "commit": null, "pin": false } } }
```

**Updates.** **Check for updates** (on the Mods tab, and once a day when the
launcher starts, which offers what it finds in one window) asks each source for its newest release with an asset for this
platform whose version is above the installed one (for a data pack with no
releases, a newer commit on its branch), and offers **Update** on the mod's
row. A pinned mod (**Keep this version**) is never offered one. An update
installs as a reinstall does: the mod's place, on/off and settings are kept.

**GitHub's limit.** Without a login GitHub's API answers 60 requests an hour
from one network, and reading a repository costs three (its releases, the
commit, the file tree). The launcher keeps each API answer for five minutes
(`remote::ApiCache`), so a check and **Update all** on a repository of many
mods read it once; manifests come from raw.githubusercontent.com and archives
from github.com, which the limit does not count. A `GH_TOKEN` or `GITHUB_TOKEN`
in the launcher's environment is sent to the API (5,000 an hour); it is never
stored or shown. When the limit is spent, the Mods tab says so and when it lifts.

### Mod codes

Friends match their mods in one step (`launcher/core/src/modset.rs`, `profile.rs`). The Mods tab's
**Share these mods** turns the mods that are on into a *set*: each at its exact version, with the
settings a party compares. A friend enters the code in the Add a mod field, or pastes it on the
page, or follows `openrac://modset/CODE`, sees what would change, and applies it.
A link may name a party too, `openrac://modset/CODE?party=PARTY`, which stays out of the set: once the
mods are applied, Play and join writes `<plugins>/modset-join.json`, which the Multiplayer mod reads
and removes on its next start to join that party.

| | Short code | Full code |
|---|---|---|
| Looks like | `K7M2-9QXR` | `ORMS1.` + base64url of the zlib-compressed JSON |
| Lives | on the Server's HTTP side-port (7771), 30 days from its last read | in itself |
| Needs | that server | nothing but GitHub for the downloads |

One parser reads both. The same set gets the same short code, whenever it is made. A short code's
characters are the party codes': no 0, O, 1 or I.

```json
{ "format": 1, "name": "Ada's mods", "created": "2026-10-31T12:00:00Z",
  "game": "rac1", "discs": ["ntsc", "pal"], "openrac": "0.20.0",
  "mods": [ { "id": "difficulty-mod", "version": "1.4.0", "kind": "gameplay",
              "source": { "url": "https://github.com/OpenRAC/openrac-mods", "path": "difficulty-mod",
                          "tag": "difficulty-mod-v1.4.0" },
              "sums": "<sha256 of the release's SHA256SUMS>",
              "settings": { "enemy_count": 2 } } ],
  "extras": [ ], "manual": [ { "id": "my-tweak", "version": "0.1.0", "name": "My tweak" } ],
  "packs": [ { "id": "hd-textures" } ] }
```

- `mods`: every gameplay and solo mod that is on, in load order. `settings`: the ones a party
  compares: no `multiplayer` of their own, no keybinds, not the player's name. The multiplayer mod
  brings none, for a party leaves it out of the check.
- `extras`: input and cosmetic mods the sharer suggests. Off until the receiver ticks them, and the
  receiver's own are never touched.
- `manual`: mods no catalogue holds. Named only: the review says to ask for the file.
- `packs`: data packs that are on, named as "also needed". A code never fetches one.

**What keeps it safe.** A code carries no address to download from. `source.url` is only which
repository: `https://github.com/<owner>/<repo>`, nothing else. OpenRAC's own need no asking, nor does
one the player installed from or said yes to; any other asks first, per repository
(`plugins/trusted_sources.json`). A mod is pinned by the hash of its release's `SHA256SUMS`, which
holds every platform's archive, so one code serves all of them and both discs, and a retagged or
rebuilt release is refused; one with no release is pinned to a commit. Nothing is replaced by a newer
version: a version that is gone is reported with the newest there is. Archives are checked after
download and kept by hash in `plugins/.cache` (512 MB), checked again when reused. Everything a set
holds is parsed strictly, unknown keys refused, 8 KB compressed, 64 KB inflated, 40 mods a list.

**Apply.** Nothing changes before it. All downloads come first and are checked; then what the mods
looked like is saved to `plugins/profiles/<id>.json`, with a copy of each mod it replaces; then mods
are installed, gameplay mods the set does not list are turned off (input, cosmetic and Multiplayer
are left alone), settings are set and the set's order taken. A failure from there puts everything
back. The last ten saved sets stay under the gameplay mods' **Earlier mods**.

**The game.** `plugins/modset.json`, written when a code is made or applied, tells it the code:

```json
{ "format": 1, "code": "K7M2-9QXR", "link": "openrac://modset/K7M2-9QXR",
  "created": "2026-10-31T12:00:00Z", "mods": [ { "id": "difficulty-mod", "version": "1.4.0" } ] }
```

`code` is null when the server could not be reached: `link` then holds the full code. `mods` lists
what a party's check lists, Multiplayer left out. The launcher removes the file when what a party
compares changes (a gameplay mod on, off, added or removed, a compared setting) and when a saved set
is restored; it says what the set was, not what is running, so a game shows the code only while its
gameplay mods match `mods`. `OPENRAC_MODSET_SERVER=host:port` points the launcher at another store.

## 11. Three ways to write a mod: C, C++ and Luau scripts

Decided 2026-10-21. The C interface (section 6) is the boundary that lasts:
the port's own code is to become C++, and the table, the entry points and the
hook points' signatures stay as they are through that. Two tiers sit on it.

### C++ (`sdk/include/openrac/mod.hpp`)

A header-only C++17 layer over `openrac_mod.h`, compiled into the mod, never
into the port: nothing of it crosses the boundary.

- `openrac::Mod` wraps the handle and the table: `log`, `fail`, typed settings
  (`setting<bool>("trace")`, `setting<std::string>("mode")`, ...).
- Hooks take lambdas or `std::function`, with the original as a typed callable:
  `mod.hook<openrac::rac1::Hero_TurnToHeading>([](auto original, int mode, float a, float d, float l) { ... original(mode, a, d, l); })`.
  Each hook point is a type in the generated `openrac/games/rac1.hpp`
  (its name, signature and function type), and a static thunk per hook point
  holds the callable, so the C slot still gets a plain function.
- `mod.ui_page(fn)` (1.7) returns an `openrac::UiPage` (`set(UiContent)`,
  `open()`, `back()`, `confirm(question, tag)`, `cursor()`, `sound(n)`) whose
  events reach `fn(page, event)`; `mod.ui_main_item(after, label, page)`;
  `mod.has_pause_items()` (1.9) and `mod.ui_pause_item(label, page)`.
- `mod.has_play()` (1.8), `mod.play_status()`, `mod.hero_pose(pose)`,
  `mod.figure_create()` (-1 for none), `mod.figure_pose(id, pose)`,
  `mod.play_start(level, save)`, `mod.save_read(slot)` and `mod.save_capture()`
  (byte vectors, empty for none): the play calls with the sizes set for the mod.
- `mod.has_world()` (1.9), `mod.moby_list()` (a vector of all the mobys),
  `mod.moby_slot(key)`, `mod.moby_drive(slot, on)`, `mod.moby_pose(slot, moby)`,
  `mod.moby_kill(slot)`, `mod.moby_spawn(oclass, moby)` (the slot, -1 for none),
  `mod.figure_slot(id)`, `mod.on_moby_update(fn, user)` and
  `mod.on_moby_hit(fn, user)` (plain functions, during load; they throw
  `openrac::Error` when refused), `mod.hero_stand_in(position, figure)`,
  `mod.moby_hit(hit)`, `mod.play_eyes(xyz)`, `mod.bolts(add)`, `mod.play_overlay_pause(on)`, `mod.moby_slot_of(moby)` and `mod.play_skip()`: the world
  calls with the sizes set for the mod, answering nothing on an older port.
- `mod.has_held()` (1.9), `mod.hero_held(held)`, `mod.figure_held(id, held)`,
  `mod.hero_shots()` (a vector) and `mod.figure_shot(id, shot)`: the held pieces
  and the shots, answering nothing on a port whose table ends before them.
- `mod.has_notice()` (1.9) and `mod.play_notice(text)`: a line over the game's picture, "" clears it.
- `mod.has_scenes()` (1.9), `mod.scene_playing(&frame)` and `mod.play_scene(scene)`: the level's
  scenes, answering none on a port whose table ends before them.
- `mod.has_moby_detail()` (1.9), `mod.moby_hide(slot, hidden)`, `mod.moby_deletion(slot, out)`
  and `mod.camera_position(out)`: false on a port whose table ends before them.
- `mod.has_moby_run()` (1.9) and `mod.moby_run(slot, out)`: false on a port whose table ends
  before it.
- `mod.has_camera()` (1.12), `mod.camera_view(out)`, `mod.camera_set(camera)`,
  `mod.camera_release()` and `mod.haze_set(patches)` (a vector; empty takes them off): false on a
  port whose table ends before them. `mod.hud_text_set(lines)` (1.12) the same for HUD text.
- `mod.has_api_12()` (1.12; `has_hero_drive()`, `has_collision()`, `has_props()`,
  `has_sounds()`, `has_camera()`), `mod.hero_set_pose(pose)`, `mod.hero_set_joints(joints)` (a vector; empty takes
  them off), `mod.collision_triangles(lo, hi, max)` (a vector),
  `mod.prop_create(path)` (-1 for none), `mod.prop_pose(id, position, rotation, scale)` or
  `mod.prop_pose(id, matrix)`, `mod.prop_hide(id, hidden)`, `mod.prop_remove(id)`,
  `mod.has_prop_skin()`, `mod.prop_set_skin(id, matrices, count)` or `mod.prop_set_skin(id, vector)`
  (the vector's size a whole number of joints, else refused) and `mod.prop_clear_skin(id)`
  (1.33; the joint matrices of 16 floats each, column-major),
  `mod.has_moby_models()`, `mod.model_create(path)` (-1 for none), `mod.moby_model_slot(slot, model,
  matrix)` and `mod.moby_model_clear(slot)` (1.33; a moby drawn with a mesh of the mod's),
  `mod.moby_model_class(class, scope, model, matrix)` and `mod.moby_model_class_clear(class, scope)`
  (1.33; every moby of a class in the world and/or the menus, `OPENRAC_MODEL_WORLD` or `_MENU`),
  `mod.particle_spawn_ex(spawn)` and `mod.particle_texture_register(indices, clut)` (1.33; the game's
  own smoke, burst or spark with options and custom 32 x 32 particle textures, in a level being played),
  `mod.sound_load(path)` (-1 for none), `mod.sound_play(sound, volume, pitch, loop)` (the voice, 0
  for none), `mod.sound_set(voice, volume, pitch)` and `mod.sound_stop(voice)`: false, empty or 0
  on a port whose table ends before them.
- `mod.on_frame(fn)`, `mod.on_pad(fn)`, `openrac::Memory` (typed reads and
  writes at game addresses), `openrac::StackFrame` (RAII over `stack_push` and
  `stack_pop`).
- **No exception crosses the C boundary**: every thunk catches, logs the error
  with the mod's id, and calls the original (a hook) or returns (a callback).
  `OPENRAC_MOD_CPP(id, version, load)` writes the two entry points, and turns
  an exception out of `load` into `fail()`.

The SDK template is C++ (`template/src/mod.cpp`); the lock-strafe in
openrac-mods is the reference C++ mod.

### Luau scripts

[Luau](https://luau.org) (Roblox's Lua, MIT), release 0.741 (commit
`2d88f9b5`), fetched and built by the port's CMake, its virtual machine and
compiler only ([port/cmake/Luau.cmake](../../port/cmake/Luau.cmake),
[THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md)). A script mod needs no
compiler and runs on every platform, Android included. The runtime is
[port/game/common/mod_scripts.cpp](../../port/game/common/mod_scripts.cpp).

```jsonc
{
  "format": 2, "id": "button-swap", "name": "Button swap", "version": "1.0.0",
  "type": "script",                 // "native" (the default) or "script"
  "api": "1.1",                     // scripts need interface 1.1 or later
  "scripts": ["main.luau"],         // run in this order at load, from the mod's folder
  "games": { "rac1": ["pal", "ntsc"] },
  "hooks": [], "settings": [ ... ]
}
```

Interface **1.1** is 1.0 with script mods: the C table is unchanged, and a port
of 1.1 loads mods built for 1.0. A script mod carries no `plugin`; its archive
is one for every platform, `<id>-<version>.zip`, and from a git repository the
repository's own files are the mod (no release asset, no build).

**What a script sees**: one global table, `openrac`, and the safe parts of
Luau's library: `math`, `string`, `table`, `buffer`, `bit32`, `utf8`,
`vector`, `coroutine`, `os.clock` and `debug.traceback`; `print` writes to the
log. There is no `io` (Luau has none), no other `os`, no `getfenv`, `setfenv`,
`load`, `loadstring` or `dofile`, and every library table and `openrac` itself
is read-only.

| | |
|---|---|
| `openrac.game`, `.version`, `.platform`, `.api` | as `openrac_api`'s (`api` is the port's, `"1.1"`) |
| `openrac.log(...)`, `openrac.warn(...)` | the session log, after the mod's id |
| `openrac.setting(key)` | the mod's setting, typed by the manifest (a boolean, a number or a string; nil for a key it does not declare) |
| `openrac.hook(name, fn)` | wrap or replace: `fn(original, ...)` gets the hook point's arguments as numbers; `original(...)` goes on down the chain and returns its result (`original()` with no arguments passes the call's own); `fn`'s return is the hook point's result (nil: the original's) |
| `openrac.before(name, fn)`, `openrac.after(name, fn)` | `fn(...)` with the arguments, before or after the rest of the chain, which runs whatever `fn` does |
| `openrac.on_frame(fn)` | after each game tick |
| `openrac.on_pad(fn)` | `fn(port, report)` for each pad report, `report` a `buffer` of the report's bytes, which the script may change |
| `openrac.read(type, address)`, `openrac.write(type, address, value)` | game memory, `type` one of `u8 i8 u16 i16 u32 i32 f32`; addresses in game RAM only (below 32 MB), anything else an error |
| `openrac.fields` | the game state exposed by name (`openrac.fields.hero.position.x`, `openrac.fields.bolts`): read and written as plain values; a read-only one, or one this disc does not have, is an error to write |
| `openrac.pvars(moby)` | with the behaviour catalogue (below): the pvars of the moby at that address by name (`.class` its class's name), nil for a class the catalogue does not have |
| `require(name)` | another `.luau` file of the mod's own folder (`"util"`, `"lib/util"`), run once; nothing outside the folder |

Hooks and callbacks are taken only while the scripts first run. Script and
native mods share one chain per hook point, in the list's order: a script mod
after a native one wraps it, and the other way round. At most eight script
mods take one hook point (`OPENRAC_SCRIPT_LINKS`): each place in a chain is a
C function of its own in the binding.

**The binding is generated**, so it follows the hook points and survives the
port's move to C++. Its source is a committed table per game,
[sdk/bindings/rac1.json](../../sdk/bindings/rac1.json):

```jsonc
{
  "format": 1, "game": "rac1", "discs": ["pal", "ntsc"],
  "catalogue": "sdk/catalogue/rac1/classes.json",       // the behaviour catalogue (optional)
  "catalogue_symbols": { "ntsc": "sdk/bindings/rac1.ntsc.tsv" },  // its functions on the other discs
  "catalogue_exclude": { "func_001E9768": "why it is not a hook point" },
  "hooks": [ { "id": "rac1.player.turn_to_heading",       // permanent (section 4)
               "name": "Hero_TurnToHeading", "aliases": [], "signature": "void(i32,f32,f32,f32)",
               "params": ["mode", "accel", "damping", "limit"],
               "symbols": { "pal": "func_L00_002124E8", "ntsc": "FUN_L00_00211e30" },
               "about": "..." } ],
  "bases": { "hero": { "pal": "0x0013F450", "ntsc": "0x0013F350" } },
  "fields": [ { "name": "hero.state", "type": "i32", "base": "hero", "offset": "0x2084",
                "readonly": true, "about": "..." },
              { "name": "bolts", "type": "i32", "address": { "pal": "0x0015EE98", "ntsc": "0x0015ED98" } } ]
}
```

A field's `type` is one of `u8 i8 u16 i16 u32 i32 f32`; its address is a
base's plus its offset, or its own per disc (none: not on that disc). The
table holds the six hook points and the fields the port's own C already
names: the hero's position, facing, move yaw and state, and the bolts.

[sdk/tools/gen_binding.py](../../sdk/tools/gen_binding.py) writes from it,
all committed:

- `port/game/<game>/script_binding.c`: for each hook point eight C
  functions of its signature that hand their arguments to the runtime
  (`openrac_script_dispatch`) and call what they go on to when no script
  handles the call, a caller of the signature for `original`, and the fields
  ([openrac/script_binding.h](../../port/game/common/include/openrac/script_binding.h));
  a game with none gets `script_binding_none.c`, which refuses script mods;
- `sdk/include/openrac/games/<game>.hpp`: the hook points as C++ types for
  the C++ layer;
- `sdk/types/<game>.d.luau`: the `openrac` global's types, for an editor's
  autocomplete (luau-lsp's `--definitions`).

`gen_binding.py --check` (ctest `mod_binding`) fails when an output is not what
the table gives, or when the table's hook points (with the catalogue's) are not
exactly the `hook` rows of every disc's `libraries.tsv`: a hook point added
there needs its line in the table, and the other way round.

**The behaviour catalogue** (the SDK's,
[sdk/catalogue/rac1/classes.json](../../sdk/catalogue/rac1/classes.json),
format 1 of [sdk/tools/catalogue.py](../../sdk/tools/catalogue.py)) is the
generator's other input, and experimental (section 4). From it:

- **hook points**: each update function, but those `catalogue_exclude` names
  with a reason, is a hook point (`void(u32)` with the moby, or `void()` for
  the one that gets none). The generator writes its `hook` row into each
  disc's `libraries.tsv`, in a block between `# ---- generated by
  sdk/tools/gen_binding.py ...` and `# ---- end of the generated hook points
  ----` that nothing else edits (hand-written rows stay above it). The other
  disc's symbol comes from `catalogue_symbols`
  ([rac1.ntsc.tsv](../../sdk/bindings/rac1.ntsc.tsv), made once with
  `port/tools/versionmap/carry.py names` from the two discs' map: 585 the
  same instructions, 60 changed at the same place); committed, so the
  generator needs no disc;
- **ids**: `rac1.moby.<name>.update`, `<name>` the function's own name less
  its `Update` when it ends so (`BlargTurretUpdate`: `rac1.moby.blarg_turret.update`),
  else its lowest class's name, else `class_<lowest class number>`; two new
  ones that would share an id each get `_<lowest class number>`. Once given,
  the lock keeps it (section 4). The catalogue's hook name
  (`Moby_<Class>_Update`) and the symbols are aliases;
- **pvars**: each class's typed pvar struct (the checked one where it has two)
  as `openrac.pvars(moby)`'s fields: numbers by their type, pointers as
  read-only `u32` addresses, a vector's lanes (`spot_x` ... `spot_w`), arrays
  of up to four numbers (`v_0` ...); larger arrays and nested structs are left
  out. 224 classes have some.

Left out, with the reason in the table: `Profile_Mark` (an empty routine 46
classes take as their update, which the engine also calls as a profiler mark:
a hook would run for every mark and never see a moby), and the seven update
functions the decompilation defines under another name (`..._r`, `..._impl`),
whose `hook` row hostgen does not check against the name it compiles.

What it costs, measured on the Mac (Apple clang, RelWithDebInfo):
643 hook points for Ratchet & Clank (6 + 637), each one load of its slot, a
compare and a branch the processor predicts while no mod takes it.
`hooks.c` is 0.22 MB of C per disc (from 3 KB) and compiles in 0.1 s;
`script_binding.c` is 0.45 MB (eight script links per hook point, one macro
line each) and compiles in 3.8 s per disc; the program's code (`__text`) grows
by 0.73 MB (10.59 to 11.31 MB, 6.9 %), the file by 1.8 MB with its debug
information. A fresh build of the whole port took 182 s at `-j 18`.
`games/rac1.hpp`, 0.31 MB of declarations, adds nothing a mod's build notices.

**Sandbox and budget.** Each script mod has its own Luau state, sandboxed
with `luaL_sandbox` and its scripts run in a thread of its own
(`luaL_sandboxthread`), so mods cannot see or change each other's globals.
Every call into a script (a hook, a callback, the first run) has a budget,
checked by Luau's interrupt: 2 ms by default (`OPENRAC_SCRIPT_BUDGET_MS`),
not counting the time spent in the game's own code that the script calls on to
(`original`). A script that runs over it, or raises an error, is stopped
there: the error and its traceback go to the log with the mod's id,
`status.json` marks the mod `failed` with the reason (`stopped while the game
ran: hook Hero_TurnToHeading: ...`), its hooks pass straight to the original
from then on, and its callbacks stop. A hook whose script stopped before
calling its original has the original run anyway. A crash report says which
script mod was running at the time, as it names a native one.

**Cost.** With no script mod on, no Luau state is made and nothing of it
runs. With one, a hook point the scripts did not take costs nothing more.

### In the launcher

A script mod installs from a `.zip`, a folder or a repository's address
(the repository's archive at the release's tag, or at the newest commit
without releases: its own files). Its row and its preview say **Runs scripts
(sandboxed)** where a native mod says it runs code on this computer.

### In the SDK

`sdk/template-script/` is a script mod's repository (manifest, `main.luau`,
the type definitions, the same workflow, which packages script mods without
building them), and openrac-mods' `button-swap` is the example: one `on_pad`
callback that swaps two buttons, chosen in its settings.

## 12. What is proposed or open

- **Proposed: settings in the game.** The in-game drawer showing the loaded
  mods and their settings. A mod's own page in the front-end menu is there
  since 1.5 (`menu_entry`, section 6), pages of the game's own menus, opened
  from the main menu, since 1.7 (`ui_page`, `ui_main_item`), and a mod writes
  its own settings back to `plugins.json` and hears the launcher's changes
  since 1.15 (`setting_set_*`, `on_settings`).
- **Proposed: more hook points** as mods ask for them, and a hook on the
  renderer's frame for mods that draw over the game in play. Simple drawing
  on a mod's own menu page (rectangles and text) is there since 1.5.
- **Decided (2026-10-21): the SDK is MIT.** Everything under `sdk/` (the
  headers, the CMake package, the templates, the tools, the guides) is under
  the MIT license ([sdk/LICENSE](../../sdk/LICENSE)), so mods can be under any
  license their authors choose; the port and the rest of OpenRAC stay
  GPL-3.0-or-later. openrac-mods is GPL-3.0-or-later.
- **Decided (2026-10-21): SDK releases stay in OpenRAC's release list**, as
  `sdk-v<version>`, never marked Latest (the workflow passes `--latest=false`,
  and the launcher reads only its own `launcher-v` releases). A repository of
  their own would need a token across repositories for the workflow.
- **Open: a mod index.** Mods are installed from files and repository
  addresses (section 10); a list to browse them from, as OpenGOAL's launcher
  has for its mods, waits on where it would be hosted.

## 13. How others do it

- **OpenGOAL** (Jak and Daxter) ships mods as whole builds of its game from
  a fork, listed in a JSON index its launcher reads; a mod is its own copy
  of the game. OpenRAC's mods are smaller: plugins to one build. The launcher
  side (installed per game, switched from the launcher, the game started with
  them) follows OpenGOAL's.
- **Reloaded-II** (a loader for Windows games): each mod a folder with a
  `ModConfig.json` (id, name, version, author, dependencies, supported
  applications), the loader resolving dependencies and order; mods talk to
  the game through interfaces the loader hands them. The manifest and the
  checks here are of that shape.
- **BepInEx** (Unity games): plugins with a declared id, version and
  dependencies (`BepInDependency`, `BepInIncompatibility`) and a
  per-plugin configuration with defaults and descriptions, which the
  settings schema mirrors.
- **SKSE and Detours-style hooks**: an entry point queried for its version
  before it is loaded, and a hook that returns the original to call. Here the
  hook points are declared by the port, so nothing patches code at run time,
  which keeps Apple Silicon, Windows and Android alike.

RAC1 reward display framing (interface 1.32): `OPENRAC_RAC1_OTHER_GAME_VISUAL` uses the
Gold Bolt mesh with independent vendor monitor and hologram defaults. It is a render-only
identity for another game's item; ordinary Gold Bolts retain their own display defaults.
