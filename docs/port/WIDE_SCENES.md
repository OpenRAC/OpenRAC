# Cutscenes in a wide picture

The setting `expanded_cutscenes` (Expanded cutscenes), off by default. The picture only: the game
runs the same either way.

| | Off (default) | On |
|---|---|---|
| Ratchet & Clank | 4:3, bars at the sides | the whole picture |
| Going Commando, Up Your Arsenal | 16:9 with no letterbox bars; wider pictures get bars at the sides | the whole picture, with the game's letterbox bars |

- Why: past the frame a scene was made for, actors stand still or are missing.
- The first game's cutscenes fill the whole 4:3 frame. The later games cover the top and bottom, so
  their frame is 16:9.
- A picture of 4:3 changes nothing, and the menu hides the setting there.
- `GameProfile::cutscene_aspect` is the widest shape per game. `framed_scene_aspect`
  (`frontend/frame.cpp`) picks it for a tick, and `picture_box` (`frontend.cpp`) places it.
- Going Commando's flight between planets has no letterbox bars, but is shown in 16:9 too: its ship
  is made for the 4:3 view and stops past the sides.
- Up Your Arsenal's bars are in `rac3-pal/host/ui2d.c` (`letterbox_bars`). Its flights keep the
  wide view.
- Landings are not cutscenes to the games (another mode word), so they keep the wide view too.
- `cutscene_widescreen` is the older key. Going Commando reads it once: `0` becomes
  `expanded_cutscenes = 1`, the view the player had.

The rest of this page is about Going Commando.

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

## How the port does it

- `host/cutscene_wide.c` reads the flag each tick and passes it on (`openrac_game_scene_crop`).
  It writes nothing to the game.
- The frame moves a value toward 1 while the flag is on and toward 0 while it is off
  (`frontend/geometry.h`, `scene_crop_step`). At a camera cut it goes all the way at once: the
  shot changes anyway, so no jump is seen. With no cut (a play camera whose bars slide) it eases
  over 15 ticks instead, blended in the frames between ticks: in after 20 ticks without a cut, out
  at once.
- As a cutscene or flight ends it goes out in one step, cut or not. Waiting for a cut left play
  zoomed in for up to 35 ticks.
- On the Aranos route every change falls on a cut: the scene's first shot (tick 519) and the
  first gameplay frame after the rail camera (tick 1171, in the fade from black).
- At 1 the world camera's tangents are zoomed so the 4:3 view's width fills the picture: the top
  and bottom are cut, as the console's bars cut them (`scene_crop_zoom`, `set_camera`).
- A picture wider than 16:9 is cut as a 16:9 one is, so no more rows are lost. A cutscene also gets
  bars at the sides; a play camera that wants bars keeps the whole width.
- `host/letterbox.c` takes the bars' packet back while the setting is off. The game still counts
  `h`; at full zoom its 52 rows are in the cut part anyway (about 61 rows are cut each side).
- A picture narrower than 16:9 (16:10) is not cut enough by the zoom: it would show rows the
  console's bars hide. `letterbox.c` covers what is past 16:9 with two thin bars (about 22 of 448
  rows each at 16:10), which slide with the game's own.
- The HUD, subtitles and other 2D keep their usual place.

## The old design and its bugs

The first version set the game's 16:9 byte around `UpdateViewContext` and `DrawLetterboxBars`.

- **Late end.** It stayed wide while `h` slid out. After the Aranos rail camera that is about
  1.7 s of play with the view still zoomed, then a jump.
- **Game memory changed.** RAM at tick 1300 of the Aranos route, setting on vs off: 151 bytes
  differed (moby matrices and positions). The game's view feeds its own culling.
- **Two views.** The game's vertical tangent was `0.775 x 0.75 = 0.581` of the horizontal one,
  the port's wide frame used `9/16 = 0.5625`. Parts placed with the game's view sat about 3% off.
  A likely cause of black triangles seen in the Aranos cockpit (not reproduced in the container).

## Checks

- `frontend_geometry_test`: the crop's wait, ease, jump at a cut, and zoom.
- Aranos route (NTSC, new game, `--level 0`, ticks 500-1300), setting on and off: shots match
  the part between the bars; RAM at tick 1300 differs in 1 byte (a timer that differs between
  any two runs).
