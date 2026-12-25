# assets/online_map

A player's own map for Up Your Arsenal's online play: library `openrac_online_map`, namespace
`openrac::assets::online_map`. It reads the map file, checks it, and makes the changed level data
from the player's own. The format: [MULTIPLAYER_MAPS.md](../../../docs/port/MULTIPLAYER_MAPS.md).

A map file comes from a stranger. Every number is checked before it is used, and one wrong number
refuses the whole file.

## Interface

| File | |
|---|---|
| `map_file.h` | `read_map()`: the file's bytes to a `MapFile`, or why it is refused |
| `map_gameplay.h` | `apply_gameplay()`: objects, areas, spawn points, sky and fog put into the gameplay data |
| `map_collision.h` | `rebuild_collision()` and `check_collision()`: the solid ground |
| `map_scene.h` | `write_scene()`: the ground, buildings and plants players see, as a level folder |
| `terrain_file.h` | the extracted `terrain.glb`, read and written |
| `png_file.h` | a map's own picture as a PNG |

## Depends on

`assets` (the byte reader), `assets/disc` (SHA-256) and `common` (JSON, results). No game code: the
game calls it from [mp_map_store.cpp](../../game/rac3-pal/mp_map_store.cpp).

## State and threads

None of its own. The functions take bytes and return new ones, so any thread may call them.
`write_scene()` writes only into the folder it is given.

## Errors

Each function returns an error in plain words for the log. Nothing is thrown out of the module and
nothing is logged.

## Configuration

None: it reads no setting and no `OPENRAC_*` variable.

## Tests

`ctest -R online_map` (`tests/online_map/`): small files made in the tests, then the same with wrong
offsets and random wrong bytes. Run them with `-fsanitize=address,undefined` after a change to a
reader.

## Further reading

- [MULTIPLAYER_MAPS.md](../../../docs/port/MULTIPLAYER_MAPS.md): the format and how the game uses it
- [MP_PROTOCOL.md](../../game/rac3-pal/docs/MP_PROTOCOL.md), "Custom maps": how a map reaches a player
