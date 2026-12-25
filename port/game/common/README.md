# game/common

What every game's program shares: the entry point, the window and its menus, the player's
settings and controls, the mod loader and the mod interface's state, the debug overlay and the
port's own menu rows in the game's menus. Each game's program (`openrac-<id>`) builds these files
with its own profile (`profile.h`) and game tables; nothing here compares game ids or holds a
game's addresses outside the parts P3-02 still has to move into those tables. It is not the
game: the decompiled C and its hand fixes live in `port/game/<id>/` and `games/`.

The folders below it are modules of their own: `frontend/` (the window, scene capture and
pacing, with its README), `debug/` (the developer panels), `fonts/`, `lib/` (the PS2 libraries
the game links), `mod_api/` (the mod interface's calls), `program/` (the host program and its
control protocol), `touch/` (the on-screen pad's data) and `include/openrac/` (the C contracts).

## Interface

- `profile.h`: what the host asks of the game it runs, a game version's profile.
- `frontend.h`: the native game's window; the frame, input and image calls the host makes.
- `frame_pacing.h`: the frame cap from the settings and the display's refresh.
- `guest_read.h`: reads a value from a copy of the game's memory by its game address.
- `settings.h`: the player's settings (`settings.ini`): load, save and every value.
- `fixes.h`: the game fixes a player may switch back to the console's behaviour.
- `controls_store.h`: the player's controls on disk, the global file and the game's own.
- `options_menu.h`, `pause_options.h`, `menu_fit.h`: the port's rows in the game's own options.
- `menu_catalog.h`: the port's in-game menu as data (tabs, sections, options, notes).
- `exit_menu.h`, `exit_words.h`: the Exit item of the title's menu and its texts.
- `debug_menu.h`, `debug_overlay.h`, `debug_camera.h`, `review_camera.h`: developer features.
- `key_labels.h`, `key_prompts.h`, `button_labels.h`: key names and the game's button icons.
- `keyboard_mouse/*.hpp`: the built-in keyboard and mouse mod each game includes.
- `ui_colors.h`: the launcher's theme colours in the options drawer.
- `mods.h`: the native mod loader and the state the mod interface reads and writes.
- `mod_manifest.h`, `mod_library.h`, `built_in_mods.h`: mod files, libraries and built-in mods.
- `mod_scripts.h`: script mods in sandboxed Luau states.
- `mod_ui.h`, `mod_menu.h`, `mod_overlay.h`, `mod_touch.h`: what mods add to menus, the picture
  and the on-screen pad.
- `mod_play.h`, `mod_play_queries.h`: the mods' play calls (multiplayer) and their queries.
- `moby_proc.h`, `draw_distance_list.h`, `particle_texture_cache.h`: shared render helpers for
  mobys and particles.

`mod_weapon_wheel.inc`, `mod_weapon_native.inc` and `frontend/special_acquisition.inc` are parts
of one source file each, included once; they are not interfaces.

## Depends on

common, platform, runtime, scene, renderer, enhanced and assets, and this directory's own
`frontend/`, `program/`, `debug/` and `mod_api/` (section 18 of
[CODING_CONVENTIONS.md](../../../docs/CODING_CONVENTIONS.md)). Third-party: SDL through
platform, Dear ImGui for the overlay, Luau for script mods, stb_image and stb_image_write, and
the system's `dlopen` or `LoadLibraryW` for mod libraries.

## State and threads

Most state here is file-global, read by free functions with no state pointer: the settings, the
mod loader's tables, the menus' and the overlay's state. The game's thread runs the game, the
mods' calls and the menus; the window thread draws and reads input; the render worker
(`frontend/`) reads only the snapshot it is handed. Where a value crosses threads the header
says so (`settings.h`'s volume, `mods.h`'s "From any thread" calls). Moving this state into
objects is restructure work (section 11.4), not done yet.

## Errors

The mod loader checks every manifest and library before it opens one and logs why it refuses
one; a refused mod is left out and the game runs on. Settings and controls files that are
missing or unreadable give the defaults. Messages go through `common/log.h`.

## Configuration

`settings.ini` (`settings.h`), the controls files (`controls_store.h`,
[CONTROLS.md](../../../docs/port/CONTROLS.md)), the launcher's `plugins.json`
([MODS.md](../../../docs/port/MODS.md)), and the `OPENRAC_*` variables read through
`common/env.h`, among them `OPENRAC_DEVELOPER`, the dump and shot switches, `OPENRAC_UNCAPPED`
and `OPENRAC_UI_COLORS`; see [DEBUGGING.md](../../../docs/port/DEBUGGING.md).

## Tests

- `settings`, `game_fixes`: settings parse and save, fixes switch.
- `controls`, `key_prompts`, `button_labels`: controls files, prompts, labels.
- `keyboard_mouse_logic`, `keyboard_mouse_load`, `keyboard_mouse_rac2`: the
  keyboard and mouse mod.
- `menu_catalog`, `menu_fit`, `pause_options`, `exit_words`,
  `ui_colors`: the port's menu rows and colours.
- `mod_manifest`, `mod_loader`, `mod_scripts`, `mod_touch`,
  `mod_play`, `mod_play_queries`, `mod_ui_menus`, `mod_api`, `mod_boundary`: the mod loader and
  interface.
- `moby_fade`, `draw_distance_list`, `frame_pacing`: render helpers and pacing.

## Further reading

[MODS.md](../../../docs/port/MODS.md), [CONTROLS.md](../../../docs/port/CONTROLS.md),
[DEBUGGING.md](../../../docs/port/DEBUGGING.md), and `frontend/README.md` for the window.
