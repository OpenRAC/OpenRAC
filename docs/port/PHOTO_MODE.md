# Photo mode

Hidden for now: its menu row, key and L3+R3 sit in hidden blocks (`// hidden:`), and the freecam
(Developer > Freecam, [DEBUGGING.md](DEBUGGING.md#freecam)) is back. The code stays.

Photo mode pauses the game and gives you a free camera. It is also the port's freecam: set Time
to Live and the game runs on under it, for filming.

## Start

- Menu: Game tab, **Photo mode** (the first row).
- Key: `Ctrl+F12` (Controls, Hotkeys: `shortcut_photo_mode`).
- Developer mode: L3+R3 on a controller.

It needs the level on screen. With the game's own pause menu open it says "Close the game's menu
first".

It works in levels and cutscenes of Ratchet & Clank, Going Commando and Up Your Arsenal.
Deadlocked does not reach its levels in the port yet.

## Game logic

Photo mode does not change the game. It holds the game like Developer, Time, **Keep paused**: no
tick runs. Only the picture changes.

It starts by running one tick with the free camera on, so the held frame keeps objects behind the
game's camera. The game gets no buttons in that tick, as with any free camera.

Live, Next tick, slow motion and long exposure run normal game ticks. Steps and slow ticks are
drawn as a smooth glide. The game's sound is off, except in Live.

A held frame only has what the game updated for its own camera. Objects the game stopped drawing
stay hidden. Nothing moves.

## The panel

One panel on the right, on every device. Tabs on top, the open tab's rows in the middle, what the
picked row does under them, what Enter saves, then the actions and **Take photo** at the foot. The UI rules are in
[PHOTO_MODE_UI.md](PHOTO_MODE_UI.md).

- Switch tabs with `Tab` / `Shift+Tab` (L1 / R1), their keys at the top, or a click.
- Pick a row with Up / Down, change it with Left / Right.
- Drag a slider anywhere on its track. Click a choice to move on; its left arrow goes back.
- Scroll the rows with the mouse wheel (up and down, or sideways), a touchpad or a drag.

| Tab | Settings |
|---|---|
| Camera | Orbit or free fly, speed (1 to 200 units/s), field of view, roll, 4 saved views, Face Ratchet with its distance and height, distance limit, walls, grid, leave by glide or jump, glide time, culling view (developer), reset |
| Lens | Blur: tilt-shift, round or depth (tap to focus), blur strength, focus size, colour fringe |
| Look | 3 saved looks, 14 film-style filters, exposure, contrast, colours, vignette, grain, sharpen, colour pop, reset look |
| Light | Shade, light strength, light colour, a soft side light, glow |
| Scene | Time (Live, Still, slow), next tick, hide Ratchet, hide enemies, poses, resolution, shape, file type, long exposure, photo details |

Saved views and looks are boxes: a full box goes back to it, an empty box saves there. Right
click a box to save over it.

The limit keeps the camera 6 or 20 units from where Ratchet stood. When it stops the camera, the
tip line says so.

Notes:

- Light works on the finished picture. The game has no dynamic lights or shadows.
- Depth blur turns off anti-aliasing while it is on.
- Poses are Ratchet's own animations. They work in Ratchet & Clank and Going Commando.
- Hide enemies hides every creature the game marks so (people too). Ratchet & Clank and Going
  Commando only. Their shadows may stay.
- Saved views and looks go to `photo_mode.ini` in the settings folder.

## Keys

| Action | Keyboard | Controller | Touch |
|---|---|---|---|
| Move | `W` `A` `S` `D`, `E` / `Q` | Left stick, triggers | |
| Look | Hold a mouse button and move, or hold `Alt` | Right stick | Drag |
| Zoom | Mouse wheel over the picture | | Pinch |
| Roll | `Z` / `C` | | |
| Tabs | `Tab` / `Shift+Tab` | L1 / R1 | Tap |
| Pick, change | Up / Down, Left / Right | D-pad | Tap, drag |
| Take photo | `Enter` | A / Cross | Camera button |
| Hide the panel | `H` | X / Square | Hide button |
| Game HUD | `U` | Y / Triangle | HUD button |
| Gallery | `G` | Select | Tap the last photo |
| Next tick | `N` | Right stick press | |
| Time | `T` | | |
| Views | `1`-`4`, `Shift` saves | | |
| Leave | `Esc` | B / Circle | Leave button |

`Shift` moves faster, `Ctrl` slower.

## Filming

Photo mode replaces the old Developer > Freecam. For video: set Scene > Time to **Live**, Limit
to Off, hide the panel with `H`. The game runs and its sound plays; the game gets no buttons while
photo mode is on. Leave by glide or jump (Camera tab) sets how the view goes back.

## What Enter saves

Three buttons sit over Take photo in every tab, so the photo is never a guess:

- **Resolution**: Window, SD, HD, Full HD, QHD, 4K, 5K or 8K. The name is the photo's short side
  (4K is 3840x2160 at 16:9, 2160x2160 at 1:1). With the panel hidden, the hint shows the exact
  pixels.
- **Shape**: Picture (the window's own), 16:9, 16:10, 4:3, 3:2, 1:1, 4:5, 9:16, 21:9 or 32:9.
- **File**: PNG, JPG, BMP or TGA.

Click a button to move on. Its left arrow or a right click goes back. The same three are rows in
the Scene tab, for keys and controllers. They are kept in the settings file.

A resolution other than Window draws the world at the size the photo needs for one frame, then cuts the
photo from its middle. It does not depend on the window or Render scale.

The frame can be at most the GPU's largest texture (16384 pixels at most) and about 40 million
pixels (16 million on Android). Past that, the photo is made smaller with the same shape, and the
word Resolution turns gold. A long exposure is always the window's size.

## Photos

Photos go to the screenshots folder (Files tab). The panel, the grid and the frame counter are
not in them. The HUD is in
them only when Game HUD is on. The gallery shows that folder, newest first. It never deletes.

`Esc` stops a long exposure. If a photo cannot be saved, a note says so.

## Photo details

Each photo says how it was made, so the shot can be made again. It is on by default. Turn it off
with Scene > Photo details (`photo_metadata` in the settings file).

A PNG has it in text chunks. A JPG has it in comments. BMP and TGA have no room for text, so it
goes into a `.txt` file of the same name beside the photo. Most image viewers show the PNG and JPG
text; so do `exiftool photo.png` and `magick identify -verbose photo.png`.

| Chunk | Holds |
|---|---|
| `Software` | The OpenRAC version |
| `Description` | Game, level and tick, in one line |
| `OpenRAC photo` | Build, game, level, tick, picture size, the photo's pixels (`photo`), the frame it was cut from (`frame`, or `window`), camera, focus point, Ratchet's place, rotation and state (`hero`, `hero_state`), and every panel setting that changes the photo |
| `OpenRAC settings` | The settings that change the picture, as `settings.ini` writes them |

The `camera` line has the same numbers as a saved view in `photo_mode.ini`: position, yaw, pitch,
orbit distance and height, orbit (1) or free fly (0), zoom and roll. Choices are written by name,
sliders by number. `pose` and `pose_frame` are photo mode's pose (`0`: the game's own, set by
`hero_state` and the tick).

Nothing personal goes in: no names, no folders, no device.

## Code

- `port/game/common/debug/photo_mode.cpp`: state, panel, input.
- `port/game/common/debug/photo_gallery.cpp`: last photo and gallery.
- `port/renderer/ui/photo_look.cpp`: lens, look and light.
- `port/renderer/effects/photo_dof.cpp`: depth blur.
- `port/game/common/frontend/photo_capture.cpp`: sized photos.
- `port/game/common/frontend/photo_output.cpp`: sizes, shapes, file types and the pixels they make.
- `port/scene/screenshot.cpp`: writing PNG, JPG, BMP and TGA.
- `port/common/jpeg_text.cpp`: text in a JPG.
- `port/game/common/frontend/photo_pose.cpp`: poses.
- `port/game/common/frontend/step_glide.h`: the step glide.
- `port/common/png_text.cpp`: text chunks in a PNG.
- `port/game/common/frontend/debug_camera.cpp` (`apply_photo`): the camera.
