# viewer

`openrac-viewer`, the native level viewer (roadmap P3,
[docs/port/ROADMAP.md](../../docs/port/ROADMAP.md)): one level extracted from
your own disc, drawn on the GPU through the port's renderer, with a free
camera. No game code runs.

```sh
python3 extractor/extract.py port baserom/SCES_509.16.iso build/port --level 0
openrac-viewer build/port/level_00
```

The editor's `port` export ([extractor/port.py](../../extractor/port.py)) writes
the editor export's meshes and textures (`terrain.glb`, `ties/`, `shrubs/`,
`mobys/`, `textures/`) plus `sky.glb` (the sky's shells),
`placements.json` (ties, shrubs, mobys: class, 4 × 4 matrix in game axes,
stored fields) and `manifest.json` (format 1: files, classes with moby class
scales and names, bounds). Never commit or share what it writes.

Controls: W A S D move, Q and E down and up, Shift faster, the mouse wheel
sets the speed; hold the right mouse button to look. 1 to 5 show or hide sky,
terrain, ties, shrubs and mobys; L toggles lighting; F11 borderless
fullscreen; Escape quits. Options: `--size WxH`, `--camera X,Y,Z,YAW,PITCH`
(game units, degrees), `--fullscreen`, `--borderless`, `--no-vsync`,
`--no-lighting`, `--texture-filter normal|edge-aware`, `--medial-axis`,
`--reflection-probes`, `--state FILE` (rac1 PAL's main memory at one frame: its
camera and live mobys). Without arguments it prints the usage.

Headless check: `--screenshot out.png --frames N` draws N frames in a hidden
window (SDL's offscreen driver when there is no display) and writes the last.

## How it draws

The scene module draws the level ([scene/README.md](../scene/README.md)). Each layer is a
`BucketRenderer` of the port's `Renderer`, in the game's
order: the sky's shells around the camera (rotation only, blended in order
over the level's background colour, no depth), then terrain, ties, shrubs
and mobys, instanced per class, with reversed depth (cleared to 0, GEQUAL)
and in the game's axes (Z up). Textures go through the renderer's texture
pool. A moby is its class mesh in the bind pose, scaled by the class scale
times its placement; a class without a mesh is a box coloured by class. In
the native port the live mobys are posed: each frame [`moby_pose.h`](../scene/moby_pose.h) evaluates
a moby's joint palette from its animation fields in game memory (the two keys
it points at, the blend between them, its class's skeleton), as the game's
VU0 evaluator did, and the vertex shader skins the class mesh with it (the
exporter's per-vertex joints and weights, the palettes in a float texture).

## Placeholder

The lighting is a fixed sun only so shapes read; the game's lights (tie and
shrub light indices, moby colours, the level's directional lights), fog,
level of detail, animation in the viewer itself (it has no game
to read poses from), the runtime pose layers and joint modifiers (moby +0x60
and +0x64: Ratchet's head and blinks, look-ats) and the collision layer are
not drawn yet.

RAC1 baked camera visibility is supported on Vulkan when the export has
`pvs.json` and `pvs.bin`. The normal exporter writes them; existing exports
can add just this metadata with `python extractor/occlusion.py DISC.iso LEVELS`.
The command verifies the disc/export identities and leaves meshes, placements
and GI bakes untouched. Other games and exports without PVS remain visible
subject to the existing frustum/distance tests.

## Interface

A program, not a library: nothing outside it includes its files except `camera.h`, whose names
`viewer_test` uses. The program and what only it and the game programs use; the level and its drawing are the scene
module's ([scene/README.md](../scene/README.md)), which the game programs draw with too.

| File | |
|---|---|
| `main.cpp` | the program: options, the window, the free camera's controls, the frame loop |
| `camera.h` | compatibility names for the shared `scene/fly_camera.h` |
| `third_party.c` | cgltf and stb, compiled once as C (`openrac_viewer_third_party`), for the scene |
| `shaders/` | the level renderer's shaders, embedded into `openrac_scene_renderer` |

The interface target `openrac_viewer_lib` links the scene and optional lighting, so tests that
draw a level link it alone. The free camera also serves the in-game developer tools. The program
and `viewer_test` also link `openrac_game_rac1_profile`, rac1's
reads of a running game's memory ([game/rac1](../game/rac1/README.md#the-games-profile)), for
`--state`'s memory picture.

## Depends on

The scene module and its renderer, through `openrac_viewer_lib`; `platform` for SDL, the window
and the clock; `renderer` for the frame buffer and the GL loader; `enhanced` for the scene's
lighting and the texture upscaler; rac1's profile (`game/rac1/game_state.h`) for `--state`.
`third_party.c` compiles cgltf and stb (`port/cmake/Dependencies.cmake`).

## State and threads

One thread. `main` reads the options; `run` and the functions it calls own everything else on
their stacks: the level, the window, the renderer, the scene, the camera and the frame buffer,
released at the end of the run.

## Errors

Exit status 2 and the usage when the command line cannot be read; 1, with the reason in the log,
when the level, SDL, the window, the GL functions, the upload, the renderer, the memory picture,
the frame buffer or the screenshot fails; 0 otherwise.

## Configuration

Its options above. It reads no `OPENRAC_*` variable itself; the window and renderer read theirs,
such as `OPENRAC_GL_API` ([DEBUGGING.md](../../docs/port/DEBUGGING.md)).

## Tests

- `viewer`, `viewer_es`, `viewer_vulkan`: `tests/viewer_test.cpp` writes a small level, loads it
  and draws it on OpenGL, OpenGL ES and Vulkan.
- `viewer_cli` (`tests/test_viewer_cli.py`): the program itself, on that level: the command lines
  it accepts and refuses, its exit statuses, and a headless screenshot.

## Further reading

[ROADMAP.md](../../docs/port/ROADMAP.md) (P3), [scene/README.md](../scene/README.md).
