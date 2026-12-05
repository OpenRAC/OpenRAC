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
from game data, so they are not in the lists.

Some of the game's renderers the port replaces with its own can still be checked. The port
records each call of them (`ORLQ`), and the model runs the retail routine on its own EE and
VU0 (`openrac-gsref --elf PROGRAM`, the disc's program, found from the run's data). In rac1
NTSC these are the effect quads (glows, beams) and the particle renderer (`PartProc`).

- A call names its routine, arguments and the memory it reads. A routine that reads more
  (the particle renderer) gets the whole game memory: the changed 4 KB pages (`ORLM`).
- The model draws a call's output where the game put it in its list. The port notes the list
  pointer at the call and finds that tag when it walks the list (`ORLP`).
- The particle renderer also picks VRAM for its textures and queues their uploads, which the
  game writes to the list later. The port's own particles queue none, so the call carries the
  queue's routine (`UPLD`): the model writes the uploads right before the particles, in VRAM past
  the port's cursor, where the frame's later uploads do not reach.
- These records are written only near the shots (`OPENRAC_SHOT`), to keep the file small.

An oracle run makes both pictures hold the same things:

- The port hides the sky, terrain, ties, shrubs and mobys (`OPENRAC_HIDE_PASSES`) and clears
  to black (`OPENRAC_BLACK_CLEAR`). In a game without call records it also leaves out the
  effect quads (`OPENRAC_EFFECT_QUADS_OFF`).
- The game sends its own 2D packets (`OPENRAC_UI_REPLAY`), and the port draws those, so the
  model has the HUD and menus too. The port's own 2D layer is checked apart (below).
- The game's image uploads (`sceGsExecLoadImage`) go around the list, so the port also writes
  them into the stream (`ORLI` records). The model loads them as the GS would.
- The model clears the buffers it draws to at the start of each tick (`--clear 0` keeps them).
- The model leaves out whole-frame fills, the game's clear, as the port's renderer does: the
  port clears the frame itself (`--fills 1` draws them).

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
- `port only`, `model only`: pixels only one side drew, with nothing drawn on the other side
  within one pixel (scaling moves edges). A pixel over the line on one side and within 12 under
  it on the other (dark water, fog) counts as drawn by both.
- `colour off`: pixels both drew where no model pixel in the 3 x 3 around is within 12 in each
  channel (edges left out). The model's picture is scaled two ways for this, smooth and
  nearest, so thin lines (HUD frames, text) keep their colour.
- `flat diff`: the mean error where the model's colour is flat. Small steady errors (rounding,
  a factor) show here first.
- `parts missing`: on a wide shot (16:9, 21:9) the 4:3 middle is compared, and each part of the
  model's picture is also looked for across the whole shot, as HUD Edges moves it.

A tick whose list has unknown VIF codes or writes to no GS register is not the game's list (a
list the port cut short): the table says so, and the model writes it to `gs/broken.tsv`.

The list walked at tick N + 1 was built during tick N, with tick N's camera. The port draws
tick N with that camera, so shot N is compared with the model's ticks N and N + 1, and the
closer one counts (`lag` in the table). A tick whose list drew nothing (a camera cut) counts as a black
model picture.

Each route folder gets `oracle.json` and `oracle.png` (port, model, overlap: grey both, red
port only, green model only).

Going Commando runs repeat only with a fixed clock (`--env OPENRAC_CLOCK=...`): its menu seeds
random numbers from it.

## The port's own 2D layer

The port draws text, icons and panels itself (sharp at any size). To check them against the
game's packets, run the same routes twice and compare the shots:

```sh
python3 port/tools/regress/regress.py run --game rac1-ntsc --set wide --only 01-pause-0 --oracle 30 --out build/regress/runs/r
python3 port/tools/regress/regress.py run --game rac1-ntsc --set wide --only 01-pause-0 --oracle 30 --native-2d --out build/regress/runs/n
python3 port/tools/regress/regress.py native build/regress/runs/n build/regress/runs/r
```

Both shots are blurred a little first, as the port's text is sharper than the game's font.
`native` prints the boxes where they still differ.

`openrac-gsref STREAM OUT --at T,T` also works alone. It writes the model's picture of those
ticks, each primitive's state and box, and every GS state of the run.

## Covering everything

`inventory.py` lists what each level has to show, from the extracted level data, and makes
routes that show each item. Then a report says which items were seen and passed.

```
python3 port/tools/regress/inventory.py build --levels-dir build/ntsc-levels --out inv.json
python3 port/tools/regress/inventory.py routes inv.json --out routes-inv.json
python3 port/tools/regress/regress.py run --game rac1-ntsc --routes routes-inv.json \
    --set inventory --only 05-mobys --oracle 15:1000
python3 port/tools/regress/regress.py oracle build/regress/runs/RUN
python3 port/tools/regress/inventory.py report inv.json build/regress/runs/RUN --routes routes-inv.json
```

- The inventory holds each level's moby classes (name, count, a few places), tie and shrub
  classes, its liquid and death-floor surfaces, and the items.
- A level's route visits one place of each moby class with a model: the hero stands beside it
  and the camera looks at it from 4, 15 and 45 units, 30 ticks each (`OPENRAC_CAMERA` with a
  list of views).
- Going Commando (`build --game rac2 --levels-dir build/rac2-levels`, run with
  `--game rac2-ntsc`) has no outside camera yet: the hero stands 4, 15 and 45 units from the
  moby, turned to it, and the game's camera looks past him. Its classes go by number. A spot
  where standing opens a menu that holds the game (Maktar's arena list, `MENU_SPOTS`) sends
  the items near it to the end of the route.
- Edge cases come from rules. Each liquid in a level's collision (water, the sinking liquids)
  gets four views at up to three places: from above, skimming the surface, right under it and
  deep under it. A death floor (lava, a drop) is looked at from above (route `LL-surfaces`).
- The report pairs each shot with the view on screen. An item is `pass`, `differs` or `hole`
  (no shot yet: it needs a route).
- While the model has no mobys, ties or terrain, a moby's view checks what is drawn around it:
  its effects, particles, liquids and the HUD.

## Known differences

- The model's picture is on the PS2 grid (NTSC rac1: 512 x 416) and is scaled to the port's
  shot, so a one-pixel edge can differ.
- Neither side has the world under the list, so blends land on black in both. A blend over
  the world is not checked.
- The world, the sky and the frame's clear colour are not checked. Effect quads are checked
  in rac1 NTSC only.
- Things the port draws itself and the model cannot: the 3D models in menus (the pause menu's
  Ratchet, a vendor's weapon), the copy of the world behind the pause menu and the vendor.
- The model's picture is the buffer as tall as a picture that most of the tick drew to.
  Whole-frame copies do not count, and smaller buffers (the vendor's icon strip) are off
  screen. Off-screen buffers keep what earlier ticks drew, but the stream holds only the
  ticks near shots, so what the game drew there long before can be missing.
- The vendor's panel frames blend by destination alpha: with the world hidden and a black
  clear, the port draws none, so the vendor does not compare there.
- The model does not do dithering or edge antialiasing yet (`gs: not modelled yet`).

## Speed

- `OPENRAC_NO_RENDER` still walks the list (draw coverage and the list stream work), but it
  poses no mobys for a picture that is never drawn.
- The model takes about 13 to 22 ms a tick for a rac1 level's list on one core.
- A list stream takes about 1 MB a tick: a long route is over 1.5 GB. Compare a run and delete
  its `lists.orls` before the next one on a small disk.
