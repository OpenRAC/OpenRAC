# Photo mode

Photo mode pauses the game and gives you a free camera near Ratchet.

## Start

- Menu: Game tab, **Photo mode**.
- Key: `Ctrl+F12` (Controls, Hotkeys: `shortcut_photo_mode`).

It works in levels and cutscenes of Ratchet & Clank, Going Commando and Up Your Arsenal.
Deadlocked does not reach its levels in the port yet.

## Game logic

Photo mode does not change the game. It holds the game like Developer, Time, **Keep paused**: no
tick runs. Only the picture changes.

Next tick, slow motion and long exposure run normal game ticks. Only the frames between them are
drawn as a smooth glide.

A held frame only has what the game drew for its own camera. Turn far away and some objects are
missing. Nothing moves.

## The bar

- Desktop: a small bar at the bottom.
- Touch: a panel on the right.

Tabs and actions are icons. Switch tabs with `Tab` / `Shift+Tab` (L1 / R1) or a click. Pick a
setting with Left / Right, change it with Up / Down, or drag its slider. Drag a long row to scroll.

| Tab | Settings |
|---|---|
| Camera | Orbit or free fly, field of view, roll, speed, distance limit, walls, grid, reset, 4 saved views |
| Lens | Blur: tilt-shift, round or depth (tap to focus), blur strength, focus size, colour fringe |
| Look | 14 film-style filters, exposure, contrast, colours, vignette, grain, sharpen, colour pop, 3 saved looks |
| Light | Shade, light strength, light colour, a soft side light, glow |
| Scene | Hide Ratchet, crop, slow motion, next tick, photo size 2-4x, long exposure, poses, photo details |

Notes:

- Light works on the finished picture. The game has no dynamic lights or shadows.
- Depth blur turns off anti-aliasing while it is on.
- Poses are Ratchet's own animations. They work in Ratchet & Clank and Going Commando.
- Large photos are capped at about 40 million pixels (16 on Android).
- Saved views and looks go to `photo_mode.ini` in the settings folder.

## Keys

| Action | Keyboard | Controller | Touch |
|---|---|---|---|
| Move | `W` `A` `S` `D`, `E` / `Q` | Left stick, triggers | |
| Look | Hold a mouse button and move | Right stick | Drag |
| Zoom | Mouse wheel | | Pinch |
| Take photo | `Enter` | A / Cross | Camera button |
| Hide the bar | `H` | X / Square | Hide button |
| Game HUD | `U` | Y / Triangle | HUD button |
| Gallery | `G` | Select | Tap the last photo |
| Next tick | `N` | Right stick press | |
| Slow motion | `T` | | |
| Views | `1`-`4`, `Shift` saves | | |
| Leave | `Esc` | B / Circle | Leave button |

`Shift` moves faster, `Ctrl` slower.

## Photos

Photos go to the screenshots folder (Files tab). The bar and grid are not in them. The HUD is in
them only when Game HUD is on. The gallery shows that folder, newest first. It never deletes.

`Esc` stops a long exposure. If a photo cannot be saved, a note says so.

## Photo details

Each photo's PNG says how it was made, so the shot can be made again. It is on by default. Turn it
off with Scene > Photo details (`photo_metadata` in the settings file).

The text is in PNG text chunks. Most image viewers show it; so do `exiftool photo.png` and
`magick identify -verbose photo.png`.

| Chunk | Holds |
|---|---|
| `Software` | The OpenRAC version |
| `Description` | Game, level and tick, in one line |
| `OpenRAC photo` | Build, game, level, tick, picture size, how many times larger it was drawn (`drawn_at`), camera, focus point, Ratchet's place, rotation and state (`hero`, `hero_state`), and every bar setting that changes the photo |
| `OpenRAC settings` | The settings that change the picture, as `settings.ini` writes them |

The `camera` line has the same numbers as a saved view in `photo_mode.ini`: position, yaw, pitch,
orbit distance and height, orbit (1) or free fly (0), zoom and roll. Choices are written by name,
sliders by number. `pose` and `pose_frame` are photo mode's pose (`0`: the game's own, set by
`hero_state` and the tick).

Nothing personal goes in: no names, no folders, no device.

## Code

- `port/game/common/debug/photo_mode.cpp`: state, bar, input.
- `port/game/common/debug/photo_gallery.cpp`: last photo and gallery.
- `port/renderer/ui/photo_look.cpp`: lens, look and light.
- `port/renderer/effects/photo_dof.cpp`: depth blur.
- `port/game/common/frontend/photo_capture.cpp`: large photos.
- `port/game/common/frontend/photo_pose.cpp`: poses.
- `port/game/common/frontend/step_glide.h`: the step glide.
- `port/common/png_text.cpp`: text chunks in a PNG.
- `port/game/common/frontend/debug_camera.cpp` (`apply_photo`): the camera.
