# Photo mode

Photo mode stops the game and gives the player a free camera near Ratchet, to take a picture.
It is the developer freecam made safe for players.

## How to start it

- Menu: Game tab, **Photo mode**.
- Key: `Ctrl+F12` (change it in Controls, Hotkeys: `shortcut_photo_mode`).

It works only in a level. In a menu or a loading screen it says so and does nothing.

## What the game does

Nothing. The game is held the same way as Developer, Time, **Keep paused**: no tick runs, so the
game's memory does not change. Photo mode only changes what is drawn: the camera, the lens, the
HUD. When it ends, the pause is put back as it was.

A held frame only holds what the game prepared for its own camera. Objects the game did not draw
stay hidden, and nothing moves.

## The bar

A small bar at the bottom of the screen. Pick a chip with Left and Right, change it with Up and
Down, or click it.

| Chip | What it does |
|---|---|
| Mode | **Orbit** turns round Ratchet. **Free fly** goes anywhere near him (`F` switches). |
| Field of view | How wide the lens sees, 10 to 120 degrees. The mouse wheel changes it too. |
| Roll | Tilts the picture, up to 45 degrees each way. `Z` and `C` turn it too. |
| Speed | How fast the camera moves: Slow, Normal, Fast. |
| Limit | How far the camera may go from Ratchet: Near (6 units), Far (20), Off. |
| Walls | Keeps the camera out of the level's walls. |
| Grid | Lines that split the picture in thirds. They are not in the photo. |
| Reset | Puts the camera back where the game's was. |

## Keys

| Action | Keyboard | Controller | Touch |
|---|---|---|---|
| Move | `W` `A` `S` `D`, `E` up, `Q` down | Left stick, triggers | |
| Look | Hold the left or right mouse button and move | Right stick | Drag one finger |
| Nearer or further | `W` / `S` in orbit | Left stick | Pinch |
| Take photo | `Enter` | South (A / Cross) | Take photo chip |
| Hide the bar | `H` | West (X / Square) | Hide; tap to show again |
| Game HUD on or off | `U` | North (Y / Triangle) | Game HUD chip |
| Leave | `Esc` | East (B / Circle) | Leave |

`Shift` (or R1) moves faster, `Ctrl` (or L1) slower.

## The photo

Take photo saves the picture like the Screenshot key does, into the screenshots folder (Files
tab). The bar, the grid and the hint are not in it. The game's HUD is in it only when Game HUD is
on.

## Code

- `port/game/common/debug/photo_mode.cpp`: the state, the bar, keys and fingers.
- `port/game/common/frontend/debug_camera.cpp` (`apply_photo`): orbit, free fly, limit, walls,
  zoom and roll.
- `port/tests/camera_debug_test.cpp`: the camera's checks.
