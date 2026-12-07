# Photo mode

Photo mode stops the game and gives the player a free camera near Ratchet, to take a picture.
It is the developer freecam made safe for players.

## How to start it

- Menu: Game tab, **Photo mode**.
- Key: `Ctrl+F12` (change it in Controls, Hotkeys: `shortcut_photo_mode`).

It works only in a level, cutscenes too. In a menu, a movie or a loading screen it says so and
does nothing. When the game's camera is far from Ratchet (a cutscene, a wide shot), photo mode
starts in Free fly with no limit, at that camera.

It works in every region of Ratchet & Clank, Going Commando and Up Your Arsenal. Deadlocked does not
reach its levels in the port yet, so there it only says it works in a level.

## What the game does

Nothing. The game is held the same way as Developer, Time, **Keep paused**: no tick runs, so the
game's memory does not change. Photo mode only changes what is drawn: the camera, the lens, the
look, the HUD and Ratchet. When it ends, the pause is put back as it was.

Next tick, slow motion and long exposure let ticks run. Each is a normal tick of the game, the same
as without photo mode; only the frames between them are drawn as a glide.

A held frame only holds what the game prepared for its own camera. Objects the game did not draw
stay hidden, and nothing moves.

## The bar

On a touch screen (Android) it is a panel on the right instead: the tabs at its top, the chips
one to a line (drag the list with a finger), the tip, then HUD, Hide, Leave and Take photo.

Tabs and actions are icons; the open tab also shows its name.

Elsewhere it is a small bar at the bottom of the screen, in five tabs: Camera, Lens, Look, Light and Scene. Change
the tab with `Tab` / `Shift+Tab` (L1 / R1 on a controller) or click it. Pick a chip with Left and
Right, change it with Up and Down, or click it. A picked slider shows its track: drag it. The line
above the bar says what the picked chip does. A row too long for the screen slides to keep the
picked chip in view; drag it sideways with a finger or the mouse to see the rest.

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
| View | Glides back to a kept view, 1 to 4 (`1` to `4`). |
| Keep view | Keeps the camera, zoom and roll as the picked view (`Shift+1` to `Shift+4`). |

Views are kept per level, also after the game closes.

### Lens

| Chip | What it does |
|---|---|
| Focus blur | Off, **Tilt-shift** (a sharp band), **Round** (a sharp circle) or **Depth** (a real lens: blur by distance). Click or tap the picture to focus there. |
| Blur | How strong the blur is. |
| Focus size | How large the sharp part is. With Depth: how deep it is. |
| Aberration | Splits the colours at the edges. |

Depth reads the world's depth, so it blurs what is behind and in front of the focus, and not the
HUD. Near blur spreads over sharp things behind it, bright points turn into round bokeh, and a new
focus pulls over a moment, like a camera's. While it is on the world is drawn without
anti-aliasing (the depth must be one sample a pixel).

### Look

| Chip | What it does |
|---|---|
| Filter | A ready look, made like a film stock or a film's colour grade (see below). |
| Filter strength | How much of the filter is used. |
| Exposure | Brighter or darker, in stops. |
| Contrast, Highlights, Shadows | The tones. |
| Saturation, Temperature, Tint | The colours. |
| Vignette, Grain, Sharpen | Darker corners, film grain, crisper edges. |
| Colour pop | Keeps one colour and makes the rest grey. |
| My look | Puts back a look you kept, 1 to 3: the Look and Light tabs. |
| Keep look | Keeps the Look and Light tabs as the picked look, for every game. |

The filters:

| Filter | Look | Good for |
|---|---|---|
| Warm film | Soft colour negative film: lifted blacks, olive greens, warm light | Any planet by day |
| Vivid slide | Slide film: deep blues, rich greens, strong contrast | Wide views, skies |
| Cool slide | Clean and crisp, cool shadows | Cities, metal, water |
| Tungsten night | Cinema film for lamp light: cool, with a red glow round lights | Night levels, lit cities |
| Blockbuster | Teal shadows, orange highlights | Action shots |
| Golden hour | Low sun: amber light, soft glow, violet shadows | Sunsets, portraits |
| Neon | Magenta lights, cyan shadows, glowing signs | Neon cities |
| Dream | Pastel colours in a soft mist | Calm, bright places |
| Super 8 | A home movie: faded warm colour, heavy grain | Old-film fun |
| Bleach bypass | Little colour, hard contrast | Gritty scenes, robots |
| Noir | Black and white through a red filter: dark skies, hard light | Drama |
| Silver | Soft black and white, fine grain | Portraits |
| Sepia | An old toned print | Old photos |
| Comic | Few tones, ink outlines, print dots | The cartoon look |

The filters work in linear light with a film curve (a soft roll-off in the whites), split toning,
per-colour hue and saturation, halation and a mist filter, so colours stay clean at any strength.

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
| Time | **Still** holds the moment. **Slow 1/4, 1/8, 1/16** let the game run on slowly and smoothly (`T`). |
| Next tick | Runs the game one tick on, gliding there (`N`, right stick press). |
| Reset look | Puts the lens, look and light back. |
| Size | The photo's size: the window's, or 2x, 3x, 4x larger. The world is drawn that large for the photo. A size too large for the device's memory is cut to the largest that fits (about 40 million pixels, 16 on Android). |
| Long exposure | Short, Long, Longer: the game runs on for 10, 30 or 60 ticks, slowly, and the photo is every frame of it together: trails of light and movement. |
| Pose | Ratchet in one of his own animations from the disc, by number; Game keeps his own pose. Ratchet & Clank and Going Commando (its packed animations are unpacked as the game does). |
| Pose frame | How far through that animation. |

The settings stay as they are until the game closes. Kept views and looks are saved in
`photo_mode.ini` in the settings folder (Files tab).

Lamps you place yourself are left out on purpose: the game has no dynamic shadows, so they look
fake. A time of day is not possible either: the levels' light is baked into their colours.

## Motion

Nothing jumps. The bar slides up when photo mode starts and down when it is hidden or ends. A new
tab slides its chips in from the side it is on. The highlight glides to the picked tab and chip,
a slider's track grows in, the tip line fades to the next one. Every change to the picture (a
filter, a slider, the crop, the zoom, the roll) eases in over a third of a second, and the look
fades out when photo mode ends. Take photo waits one frame for the lens to land, then flashes.
A view glides back round Ratchet (in Orbit) or in a line (in Free fly). A new pose blends in.

Next tick and slow motion glide: the frames between two ticks move from one to the next, as at a
high frame rate. One step takes about half a second with a soft start and end; slow motion keeps
one pace, so the steps join. Developer, Time, **Step one tick** glides the same way (the same code,
`frontend/step_glide.h`).

## Keys

| Action | Keyboard | Controller | Touch |
|---|---|---|---|
| Move | `W` `A` `S` `D`, `E` up, `Q` down | Left stick, triggers | |
| Look | Hold the left or right mouse button and move | Right stick | Drag one finger |
| Nearer or further | `W` / `S` in orbit | Left stick | Pinch |
| Take photo | `Enter` | South (A / Cross) | Take photo chip |
| Hide the bar | `H` | West (X / Square) | Hide; tap to show again |
| Game HUD on or off | `U` | North (Y / Triangle) | Game HUD chip |
| Gallery | `G` | Back / Select | Tap the last photo |
| Next tick | `N` | Right stick press | Next tick chip |
| Time | `T` | | Time chip |
| Views | `1` to `4`, `Shift` keeps | | View chips |
| Leave | `Esc` | East (B / Circle) | Leave |

`Shift` moves faster, `Ctrl` slower. On a controller the Speed chip sets the speed.

## The photo

Take photo saves the picture like the Screenshot key does, into the screenshots folder (Files
tab). The bar, the grid and the hint are not in it. The lens, look, light and crop are. The game's
HUD is in it only when Game HUD is on.

After a photo a small print of it rises in the corner for a moment. Click it, or press `G`, for the
gallery: the screenshots folder's pictures, newest first, over the blurred game. Left and Right
(or the wheel) browse, `G` or `Esc` closes. With a mouse or a finger, the left or right half of the
picture browses and outside it closes. It only shows them; it never deletes one.

While a photo is made (a large one or a long exposure) the bar waits and keys do nothing, except
`Esc` (East), which stops a long exposure. A long exposure also stops when the window changes size
or the menu opens. If a photo cannot be saved, a note says so.

## Code

- `port/game/common/debug/photo_mode.cpp`: the state, the bar, keys and fingers.
- `port/renderer/ui/photo_look.cpp`: the lens, look and light, one pass over the window's picture.
- `port/renderer/effects/photo_dof.cpp`: the Depth blur and its focus pull, over the world.
- `port/game/common/debug/photo_gallery.cpp`: the last photo's print and the gallery.
- `port/game/common/frontend/photo_capture.cpp`: large photos, read from the frame.
- `port/game/common/frontend/photo_pose.cpp`: Ratchet's poses.
- `port/game/common/frontend/step_glide.h`: the glide of a step (shared with Step one tick).
- `port/game/common/frontend/debug_camera.cpp` (`apply_photo`): orbit, free fly, limit, walls,
  zoom and roll.
- `port/tests/camera_debug_test.cpp`: the camera's checks.
