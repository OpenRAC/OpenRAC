# Renderer tests against the PS2 model

The port runs the game's own code, so every tick the game still builds its PS2 display list,
and the port walks it. A software model of the PS2's drawing side (`tools/interpreter`: VIF1,
VU1, the GIF and the GS) can draw that same list. Its picture is what the PS2 would show for
that tick, from the same game state. Comparing it with the port's picture finds drawing bugs
with no human and no emulator to line up.

The model is test-only. It is never built into the port, and the port emulates nothing.

## What it covers

The lists hold what the game still sends to the GS in the port: liquids, effect strips,
sprites and the 2D layer. The port draws terrain, ties, shrubs, mobys, the sky and particles
from game data, so they are not in the lists. An oracle run hides those passes in the port,
so both pictures hold the same things.

## Running it

Build the model once:

```sh
cmake -S tools/interpreter -B build/interpreter -G Ninja -DCMAKE_BUILD_TYPE=Release -DOPENRAC_RUNTIME_WINDOW=OFF
cmake --build build/interpreter --target openrac-gsref
```

Then a run and the comparison:

```sh
python3 port/tools/regress/regress.py run --game rac1-ntsc --levels 1 --oracle 50:2000
python3 port/tools/regress/regress.py oracle latest:rac1-ntsc
```

`--oracle EVERY[:FROM]` makes each route write every tick's list (`OPENRAC_LIST_STREAM`) and a
shot every EVERY frames from FROM, at the PS2's shape (4:3, one sample). `oracle` runs
`openrac-gsref` on each route and prints one line a shot:

- `overlap`: the share of drawn pixels both pictures drew.
- `port only`, `model only`: pixels only one side drew.
- `colour off`: pixels both drew whose colours differ by more than 16 (edges left out).

Each route folder gets `oracle.json` and `oracle.png` (port, model, overlap: grey both, red
port only, green model only).

`openrac-gsref STREAM OUT --at T,T` also works alone. It writes the model's picture of those
ticks, each primitive's state and box, and every GS state of the run.

## Known differences

- The model's picture is on the PS2 grid (NTSC rac1: 512 x 416) and is scaled to the port's
  shot, so a one-pixel edge can differ.
- The model has no world under the list: it blends over black and has no fog colour from the
  world. Far water then looks dark in the model and not in the port. Not a port bug.
- Particles and sprites the port draws from game data show as `port only`.
- The model does not do dithering or edge antialiasing yet (`gs: not modelled yet`).

## Speed

- `OPENRAC_NO_RENDER` still walks the list (draw coverage and the list stream work), but it
  poses no mobys for a picture that is never drawn.
- The model takes about 13 to 22 ms a tick for a rac1 level's list on one core.
