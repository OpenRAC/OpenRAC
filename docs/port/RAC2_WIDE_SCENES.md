# Going Commando: cutscenes in 16:9, a new design

A proposal. Nothing here is built yet.

## What the console does

- `DrawLetterboxBars` (`func_0027D900`) draws two black bars, `h` rows each, top and bottom of
  the 448-row picture. `h` lives at `0x1B15AC` and goes from 0 to 52.
- The flag at `0x1B15A8` says "bars wanted". Each frame `h` moves one step toward 52 (flag on) or
  0 (flag off). So bars slide in and out over 52 frames.
- A cutscene (game mode 2) sets the flag and `h = 52` at once, and clears both at once when it
  ends (`func_002F57A8`). No slide.
- Some gameplay cameras set the flag too. In Aranos, the rail camera after the first cutscene
  (`func_L00_00429568`, mode 0) turns it on, then off. Its bars slide in and out.
- The game's own 16:9 option (`0x1A7BB1`) does two things: no bars, and `UpdateViewContext`
  (`func_0027AB40`) makes the vertical view 0.75 as tall, for a TV that stretches the picture.
  It is on all the time, not only in cutscenes.

So on the console, a 4:3 cutscene is the same 4:3 view with its top and bottom covered.

## What the port does now

`host/cutscene_wide.c` sets the game's 16:9 byte while the flag or `h` is not 0, around
`UpdateViewContext` and `DrawLetterboxBars`. The frame then shows the game's view across the
full width (`openrac_game_full_width_view`).

## Bug 1: gameplay starts zoomed for about 2 seconds

Seen in a container run (NTSC, Aranos, new game):

| Ticks | Game mode | Flag | `h` | Port picture |
|---|---|---|---|---|
| 515-910 | 2 (cutscene) | 1 | 52 | wide |
| 910-1170 | 0 (rail camera) | 1 | 0 to 52 | wide |
| 1170-1222 | 0 (player has control, HUD on) | 0 | 52 to 0 | still wide |
| 1222+ | 0 | 0 | 0 | normal, with a jump |

The port stays wide while `h` slides out (52 ticks, about 1.7 s), and then jumps back.

## Bug 2: black triangles in the cockpit

Not reproduced in the container (GL and Vulkan, frames on ticks and between ticks).
A likely cause: with the byte set, the game's own view is not the one the port draws.
The game's vertical tangent is `0.775 × 0.75 = 0.581` of the horizontal one; the port's wide frame
uses `9/16 = 0.5625`. Parts the game places with its own view (2D packets, culling) then sit
about 3% off the port's 3D world. This needs a check on the user's machine.

## Bug 3: the game's memory changes

Same run, RAM at tick 1300, setting on vs off: 151 bytes differ (moby matrices and positions,
about 0.003 rad). Two runs with it off differ in 2 bytes (a timer). So today the setting changes
the game, not only the picture. The project rule says the game must stay 1:1.

## Options

**A. Keep the game's 16:9 byte, fix the end test.** Use only the flag, not `h`.
Small. But bugs 2 and 3 stay, and the switch is still a hard jump.

**B. Crop in the port only (recommended).** Never touch the game's byte. The game always builds
its normal 4:3 view. The port zooms its frame: the 4:3 view's width across the window, top and
bottom cut, the same picture the console shows between its bars.

- Signal: the flag at `0x1B15A8` (read only). The game's own start and end, nothing guessed.
- Ease: the port moves a value `t` from 0 to 1 (flag on) or 1 to 0 (flag off) over about 8
  ticks, and blends the frame's horizontal tangent from the normal wide view (`t = 0`) to the
  cropped one (`t = 1`). Gameplay widens right away when the flag goes off.
- Bars: while the setting is on, the bar packet is dropped after the game's own call (the count
  still runs). At `t = 1` the bars are in the cut part anyway (52 rows; about 61 are cut each
  side), so this only matters while `t` moves.
- 2D: game packets drawn in the world (effects, the monitor picture) get the same vertical zoom
  as the 3D world. The HUD and subtitles keep the full picture.
- Pros: game memory 1:1; one view for both the game and the port, so nothing is 3% off; smooth
  in and out; no `UpdateViewContext` wrap.
- Cons: the direct renderer needs a vertical picture scale for world packets, next to the
  existing horizontal one (`picture_scale_x`). That is the main work.

**C. Always wide, mask only.** Draw scenes with the normal wide view and just hide the bars.
Easiest, but cutscenes then show the sides the game never framed (objects popping, set edges).

## Plan for B

1. `cutscene_wide.c`: remove the byte writes and the `func_0027AB40` wrap (and its
   `libraries.tsv` rows). Each tick, read the flag and pass a target to the frontend.
2. Frontend: replace the `full_width` bool with an eased `t` (render state only).
   `prepare_target` blends the picture scale with it.
3. Direct renderer: add a vertical scale for world packets, set from `t`.
4. `letterbox.c`: drop the bar packet when the setting is on.
5. Tests: frame geometry test for `t`; RAM check (setting on and off must match); shots of the
   Aranos route (ticks 500-1300).
