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
look, the HUD and Ratchet. When it ends, the pause is put back as it was.

A held frame only holds what the game prepared for its own camera. Objects the game did not draw
stay hidden, and nothing moves.

## The bar

A small bar at the bottom of the screen, in five tabs: Camera, Lens, Look, Light and Scene. Change
the tab with `Tab` / `Shift+Tab` (L1 / R1 on a controller) or click it. Pick a chip with Left and
Right, change it with Up and Down, or click it. A picked slider shows its track: drag it. The line
above the bar says what the picked chip does.

### Camera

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

### Lens

| Chip | What it does |
|---|---|
| Focus blur | Off, **Tilt-shift** (a sharp band) or **Round** (a sharp circle). Click or tap the picture to move the sharp part. |
| Blur | How strong the blur is. |
| Focus size | How large the sharp part is. |
| Aberration | Splits the colours at the edges. |

### Look

| Chip | What it does |
|---|---|
| Filter | A ready look: Vivid, Warm, Cool, Noir, Sepia, Faded, Dusk, Retro, Comic, Night vision, Bleach, Nebula. |
| Filter strength | How much of the filter is used. |
| Exposure | Brighter or darker, in stops. |
| Contrast, Highlights, Shadows | The tones. |
| Saturation, Temperature, Tint | The colours. |
| Vignette, Grain, Sharpen | Darker corners, film grain, crisper edges. |
| Colour pop | Keeps one colour and makes the rest grey. |

### Light

| Chip | What it does |
|---|---|
| Shade | Lifts or deepens the shaded parts. |
| Light | How strong the light is on the lit parts. |
| Light colour | Game, Warm, Cool, Dusk, Night, Neon. |
| Direction, Soft light | A soft light from one side of the picture. |
| Glow | Bright parts glow. |

The light works on the finished picture, not on the models: the game has no dynamic lights or
shadows to move.

### Scene

| Chip | What it does |
|---|---|
| Ratchet | Hides Ratchet, what he holds and his shadow. |
| Crop | The photo's shape: the picture's own, 16:9, 21:9, 4:5, 1:1, 9:16. The saved file is cut to it. |
| Frame | A border: Thin, Wide, Black, Film. |
| Reset look | Puts the lens, look and light back. |

The settings stay as they are until the game closes.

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

`Shift` moves faster, `Ctrl` slower. On a controller the Speed chip sets the speed.

## The photo

Take photo saves the picture like the Screenshot key does, into the screenshots folder (Files
tab). The bar, the grid and the hint are not in it. The lens, look, light, crop and frame are. The game's HUD is in it only when Game HUD is
on.

## Code

- `port/game/common/debug/photo_mode.cpp`: the state, the bar, keys and fingers.
- `port/renderer/ui/photo_look.cpp`: the lens, look and light, one pass over the window's picture.
- `port/game/common/frontend/debug_camera.cpp` (`apply_photo`): orbit, free fly, limit, walls,
  zoom and roll.
- `port/tests/camera_debug_test.cpp`: the camera's checks.
