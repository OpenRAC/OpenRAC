# Up Your Arsenal: what every disc shares

The files of Up Your Arsenal that are not one disc's: the mods' script binding, the list of what
the port does differently from the PS2 game, and the reasons the discs' programs may bind a
function differently. The game's host C, its profile and its tables are not here: they live in
[rac3-pal](../rac3-pal/README.md), and [rac3-ntsc](../rac3-ntsc/README.md) builds the same C at its
own disc's addresses.

| File | |
|---|---|
| `script_binding.c` | the mods' script binding, generated from `sdk/bindings/rac3.json` by `sdk/tools/gen_binding.py`; never edited by hand |
| `differences.json` | what the port does differently from the PS2 game ([SETTINGS.md](../../../docs/port/SETTINGS.md)) |
| `built_in_mods.cpp` | the port's built-in mods for this game: the keyboard and mouse |
| `keyboard_mouse/` | the built-in keyboard and mouse ([KEYBOARD_MOUSE.md](../../../docs/port/KEYBOARD_MOUSE.md)): where the game is, its cameras, its weapons, its key icons |
| `parity.tsv` | why the discs' programs bind a function differently, where they do ([rac1](../rac1/README.md#parity)) |

## Interface

No header. `script_binding.c` defines `openrac_game_script_binding` of
`openrac/script_binding.h`, the binding the mod runtime asks for (`port/cmake/Games.cmake` builds it
into each disc's program). `differences.json` becomes the game
fixes' settings through `port/cmake/Differences.cmake`, and the launcher shows it.

## Depends on

The mod runtime of [game/common](../common/README.md), for the binding's types; the keyboard and
mouse on its shared code there, and on the host C's hooks in [rac3-pal](../rac3-pal/README.md)
(`host/mouse_cameras.h`). The data files depend
on nothing; they are read by the build (`port/cmake/Differences.cmake`, `port/cmake/Games.cmake`
through `port/trespasser/translator/match/parity.py`) and by the launcher.

## State and threads

None. The binding is constant tables.

## Errors

The build fails when a disc's program binds a function differently and `parity.tsv` has no row
for it, and when a setting the code reads is missing from `differences.json`.

## Configuration

None of its own. The game fixes listed in `differences.json` are settings; see
[SETTINGS.md](../../../docs/port/SETTINGS.md).

## Tests

- `mod_binding`: the generator writes the bindings their tables give, with the hook rows of each
  disc's `libraries.tsv`.
- `parity_tool`: the parity check itself. The check on this game's rows runs in each disc's build.

## Further reading

[MODS.md](../../../docs/port/MODS.md) for the binding, [SETTINGS.md](../../../docs/port/SETTINGS.md)
section 8 for the game fixes, and [rac1's parity section](../rac1/README.md#parity).
